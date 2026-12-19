/* ndif: unpack and repack the Disk Copy (NDIF) image that Apple Software
 * Restore restores from, so that the mini's install CD can carry the harness
 * (see scripts/make-mini-cd.sh). macOS's hdiutil no longer reads NDIF.
 *
 *   ndif unpack DATA RSRC RAW          image forks -> raw volume
 *   ndif repack DATA RSRC RAW NEWDATA NEWBCEM
 *                                      raw volume -> image, reusing every
 *                                      unchanged chunk's original bytes and
 *                                      storing changed chunks uncompressed
 *   ndif check DATA RSRC               print what the checksums say
 *
 * Format (Disk Copy 6, resource 'bcem' 128): version u16, name Str63,
 * ? u16 @0x42, sectors u32 @0x44, ? u32, ? u32, CRC-32 of the raw volume u32 @0x50,
 * ..., chunk count u32 @0x7c, chunks of 12 bytes from 0x80:
 * start sector u24, type u8, data-fork offset u32, length u32.
 * Types: 0x00 zeros, 0x02 raw, 0x83 ADC, 0xFF end. Chunks are 512 sectors.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *p, long *n) {
	FILE *f = fopen(p, "rb");
	uint8_t *b;
	if (!f) { perror(p); exit(1); }
	fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
	b = malloc(*n + 1);
	if (fread(b, 1, *n, f) != (size_t)*n) { perror(p); exit(1); }
	fclose(f);
	return b;
}

static void spit(const char *p, const uint8_t *b, long n) {
	FILE *f = fopen(p, "wb");
	if (!f || fwrite(b, 1, n, f) != (size_t)n || fclose(f)) { perror(p); exit(1); }
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint32_t crcTab[256];
static uint32_t crc32(uint32_t c, const uint8_t *p, long n) {
	if (!crcTab[1])
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t v = i;
			for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320 ^ (v >> 1) : v >> 1;
			crcTab[i] = v;
		}
	c = ~c;
	while (n--) c = crcTab[(c ^ *p++) & 0xFF] ^ (c >> 8);
	return ~c;
}

/* Disk Copy 4.2's checksum: add each big-endian word, rotate right. */
static uint32_t dc42(uint32_t s, const uint8_t *p, long n) {
	for (long i = 0; i + 1 < n; i += 2) {
		s += be16(p + i);
		s = s >> 1 | s << 31;
	}
	return s;
}

/* ------------------------------------------------------- resource fork --- */

typedef struct { uint8_t type[4]; int16_t id; long off, len; } Res;   /* off: of the data, after its length */
static Res gRes[32];
static int gNRes;

static void readRes(const uint8_t *r) {
	uint32_t dOff = be32(r), mOff = be32(r + 4);
	const uint8_t *m = r + mOff;
	uint16_t tl = be16(m + 24);
	int nt = be16(m + tl) + 1;
	gNRes = 0;
	for (int i = 0; i < nt; i++) {
		const uint8_t *t = m + tl + 2 + 8 * i;
		int nr = be16(t + 4) + 1;
		const uint8_t *e = m + tl + be16(t + 6);
		for (int j = 0; j < nr; j++, e += 12) {
			Res *x = &gRes[gNRes++];
			uint32_t o = dOff + (be32(e + 4) & 0xFFFFFF);
			memcpy(x->type, t, 4);
			x->id = (int16_t)be16(e);
			x->len = be32(r + o);
			x->off = o + 4;
		}
	}
}

static Res *res(const char *type) {
	for (int i = 0; i < gNRes; i++)
		if (!memcmp(gRes[i].type, type, 4)) return &gRes[i];
	fprintf(stderr, "no '%s' resource\n", type); exit(1);
}

/* ------------------------------------------------------------------ ADC --- */

static long adc(const uint8_t *in, long n, uint8_t *out, long cap) {
	long i = 0, o = 0;
	while (i < n) {
		uint8_t b = in[i++];
		if (b & 0x80) {
			long len = (b & 0x7F) + 1;
			if (o + len > cap || i + len > n) return -1;
			memcpy(out + o, in + i, len); o += len; i += len;
		} else {
			long len, dist;
			if (b & 0x40) { len = (b & 0x3F) + 4; dist = be16(in + i) + 1; i += 2; }
			else { len = ((b >> 2) & 0xF) + 3; dist = ((b & 3) << 8 | in[i]) + 1; i += 1; }
			if (dist > o || o + len > cap) return -1;
			for (long k = 0; k < len; k++, o++) out[o] = out[o - dist];
		}
	}
	return o;
}

/* ---------------------------------------------------------------- image --- */

static const uint8_t *gRsrc, *gBcem;
static long gBcemLen;
static uint32_t gSectors, gChunks;

static void loadMap(const uint8_t *rsrc) {
	Res *b;
	gRsrc = rsrc;
	readRes(rsrc);
	b = res("bcem");
	gBcem = rsrc + b->off; gBcemLen = b->len;
	gSectors = be32(gBcem + 0x44);
	gChunks = be32(gBcem + 0x7C);
	if (be16(gBcem) != 11 || 0x80 + 12 * (long)gChunks > gBcemLen) {
		fprintf(stderr, "unexpected bcem (version %u, %u chunks)\n", be16(gBcem), gChunks); exit(1);
	}
}

static const uint8_t *chunk(uint32_t i, uint32_t *sec, uint8_t *type, uint32_t *off, uint32_t *len) {
	const uint8_t *e = gBcem + 0x80 + 12 * i;
	*sec = (uint32_t)e[0] << 16 | e[1] << 8 | e[2];
	*type = e[3]; *off = be32(e + 4); *len = be32(e + 8);
	return e;
}

/* Chunk i's sectors as raw bytes, into out (sized for 512 sectors). */
static long expand(const uint8_t *data, long dataLen, uint32_t i, uint8_t *out) {
	uint32_t sec, off, len, nsec, nsec2, d;
	uint8_t t;
	chunk(i, &sec, &t, &off, &len);
	{ uint8_t t2; chunk(i + 1, &nsec, &t2, &d, &d); (void)t2; }
	nsec2 = nsec - sec;
	if ((long)off + len > dataLen) { fprintf(stderr, "chunk %u past the end\n", i); exit(1); }
	switch (t) {
	case 0x00: case 0x01: memset(out, 0, nsec2 * 512L); break;
	case 0x02: memcpy(out, data + off, nsec2 * 512L); break;
	case 0x83:
		if (adc(data + off, len, out, nsec2 * 512L) != nsec2 * 512L) {
			fprintf(stderr, "chunk %u: ADC data does not expand to %u sectors\n", i, nsec2); exit(1);
		}
		break;
	default: fprintf(stderr, "chunk %u: unknown type %02x\n", i, t); exit(1);
	}
	return nsec2 * 512L;
}

static uint8_t *unpackAll(const uint8_t *data, long dataLen, long *rawLen) {
	uint8_t *raw;
	long o = 0;
	*rawLen = gSectors * 512L;
	raw = calloc(1, *rawLen + 512 * 512L);
	for (uint32_t i = 0; i + 1 < gChunks; i++) {
		uint32_t sec, off, len; uint8_t t;
		chunk(i, &sec, &t, &off, &len);
		if (t == 0xFF) break;
		if (sec * 512L != o) { fprintf(stderr, "chunk %u starts at sector %u, expected %ld\n", i, sec, o / 512); exit(1); }
		o += expand(data, dataLen, i, raw + o);
	}
	if (o != *rawLen) { fprintf(stderr, "chunks cover %ld bytes, not %ld\n", o, *rawLen); exit(1); }
	return raw;
}

static void printSums(const uint8_t *data, long dataLen, const uint8_t *raw, long rawLen) {
	Res *c = res("cSum");
	printf("raw volume: CRC-32 %08x, DC42 %08x (bcem says %08x)\n",
	       crc32(0, raw, rawLen), dc42(0, raw, rawLen), be32(gBcem + 0x50));
	printf("data fork:  CRC-32 %08x, DC42 %08x\n", crc32(0, data, dataLen), dc42(0, data, dataLen));
	printf("cSum:       ");
	for (long k = 0; k < c->len; k++) printf("%02x", gRsrc[c->off + k]);
	printf("\n");
}

/* New image: every chunk whose sectors are unchanged keeps its original
 * bytes; changed ones are stored raw, 512 sectors at a time. Writes the data
 * fork and the new 'bcem' (the caller rebuilds the resource fork). */
static int repack(const uint8_t *data, long dataLen, const uint8_t *old, long oldLen,
                  const char *rawPath, const char *outData, const char *outBcem) {
	long newLen, dOut = 0, nEnt = 0, kept = 0, raws = 0;
	uint8_t *nw = slurp(rawPath, &newLen), *nd, *map;
	if (newLen != oldLen) { fprintf(stderr, "volume size changed\n"); return 1; }
	nd = malloc(dataLen + newLen);
	map = malloc(0x80 + 12L * (gChunks + newLen / 512 / 512 + 8));
	memcpy(map, gBcem, 0x80);
	for (uint32_t i = 0; i + 1 < gChunks; i++) {
		uint32_t sec, off, len, next, d; uint8_t t, t2;
		chunk(i, &sec, &t, &off, &len);
		if (t == 0xFF) break;
		chunk(i + 1, &next, &t2, &d, &d);
		long a = sec * 512L, n = (next - sec) * 512L;
		if (!memcmp(old + a, nw + a, n)) {
			uint8_t *e = map + 0x80 + 12 * nEnt++;
			memcpy(e, gBcem + 0x80 + 12 * i, 12);
			if (t != 0x00 && t != 0x01) { memcpy(nd + dOut, data + off, len); put32(e + 4, dOut); dOut += len; }
			kept++;
		} else {
			for (long s2 = a; s2 < a + n; s2 += 512 * 512L) {
				long m = a + n - s2 < 512 * 512L ? a + n - s2 : 512 * 512L;
				uint8_t *e = map + 0x80 + 12 * nEnt++;
				uint32_t ss = s2 / 512;
				long z = 0;
				while (z < m && nw[s2 + z] == 0) z++;
				e[0] = ss >> 16; e[1] = ss >> 8; e[2] = ss;
				if (z == m) { e[3] = 0x00; put32(e + 4, dOut); put32(e + 8, 0); continue; }
				e[3] = 0x02;
				put32(e + 4, dOut); put32(e + 8, m);
				memcpy(nd + dOut, nw + s2, m); dOut += m;
				raws++;
			}
		}
	}
	{	/* the end marker */
		uint8_t *e = map + 0x80 + 12 * nEnt++;
		uint32_t ss = gSectors;
		e[0] = ss >> 16; e[1] = ss >> 8; e[2] = ss; e[3] = 0xFF;
		put32(e + 4, dOut); put32(e + 8, 0);
	}
	put32(map + 0x7C, nEnt);
	spit(outData, nd, dOut);
	spit(outBcem, map, 0x80 + 12 * nEnt);
	printf("%ld chunks kept, %ld raw chunks written; data fork %ld -> %ld bytes\n",
	       kept, raws, dataLen, dOut);
	return 0;
}

int main(int argc, char **argv) {
	long dataLen, rsrcLen, rawLen;
	uint8_t *data, *rsrc, *raw;
	if (argc < 4) { fprintf(stderr, "usage: see the top of ndif.c\n"); return 2; }
	data = slurp(argv[2], &dataLen);
	rsrc = slurp(argv[3], &rsrcLen);
	loadMap(rsrc);
	raw = unpackAll(data, dataLen, &rawLen);
	if (!strcmp(argv[1], "check")) { printSums(data, dataLen, raw, rawLen); return 0; }
	if (!strcmp(argv[1], "unpack") && argc == 5) {
		spit(argv[4], raw, rawLen);
		printf("%ld bytes, CRC good\n", rawLen);
		return 0;
	}
	if (!strcmp(argv[1], "repack") && argc == 7) return repack(data, dataLen, raw, rawLen, argv[4], argv[5], argv[6]);
	fprintf(stderr, "usage: see the top of ndif.c\n");
	return 2;
}
