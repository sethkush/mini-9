/* os9lives -- harness controller. Runs on the other end of the cable: Linux or
 * macOS, plain C99 and sockets. Build it where it runs:  make -C src/harness host
 * Exit status is 0 only if the Mac said the thing worked. */

#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <net/if.h>
#include <netpacket/packet.h>
#endif

#include "protocol.h"
#include "../bcm/sha1.h"

static int      gSock;
static struct sockaddr_in gMac;

/* "eth:IFACE" instead of an IP address: the same packets as raw Ethernet
 * frames (EtherType kHarnessEtherType), which reach the Mac whatever its
 * TCP/IP is set to. Linux only, and it needs root (CAP_NET_RAW). The first
 * request is broadcast; after the Mac answers, it is addressed to the Mac. */
static int      gRaw;
#ifdef __linux__
static struct sockaddr_ll gLl;
#endif

static ssize_t netSend(const void *b, size_t n) {
#ifdef __linux__
	if (gRaw) return sendto(gSock, b, n, 0, (struct sockaddr *)&gLl, sizeof(gLl));
#endif
	(void)gRaw;
	return sendto(gSock, b, n, 0, (struct sockaddr *)&gMac, sizeof(gMac));
}

static ssize_t netRecv(uint8_t *b, size_t cap) {
#ifdef __linux__
	if (gRaw) {
		for (;;) {
			struct sockaddr_ll from;
			socklen_t fl = sizeof(from);
			ssize_t r = recvfrom(gSock, b, cap, 0, (struct sockaddr *)&from, &fl);
			if (r < 0) return r;
			if (from.sll_pkttype == PACKET_OUTGOING) continue;
			/* Short frames come padded to Ethernet's minimum of 46 bytes. */
			if (r >= kHarnessHdr) {
				uint32_t L = HarnGet32(b + 8);
				if ((size_t)kHarnessHdr + L <= (size_t)r) r = (ssize_t)(kHarnessHdr + L);
			}
			memcpy(gLl.sll_addr, from.sll_addr, 6);   /* the Mac, from now on */
			return r;
		}
	}
#endif
	return recvfrom(gSock, b, cap, 0, NULL, NULL);
}
static uint32_t gSeq;
static int      gDrop;             /* percent, for testing: HARNESS_DROP */

static char     gText[65536];
static uint32_t gTextLen;
static uint32_t gGot;              /* bytes of gText filled by the last answer */

static int lost(void) { return gDrop > 0 && rand() % 100 < gDrop; }

/* Log lines the Mac sends, unasked, while a start-up stage runs. */
static uint32_t gTlogNext, gTlogLines, gTlogLost;
static double   gTlogFirst, gAnswerAt;     /* seconds; 0 = not yet */

static double now(void) {
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

static void logLines(const uint8_t *q, uint32_t k) {
	uint32_t idx = HarnGet32(q + 12), i;
	if (k < 4 || idx < gTlogNext) return;            /* a repeat */
	if (idx > gTlogNext) {
		gTlogLost += idx - gTlogNext;
		printf("[%lu log packets lost here; `log all` has them]\n",
		       (unsigned long)(idx - gTlogNext));
	}
	gTlogNext = idx + 1;
	if (gTlogFirst == 0) gTlogFirst = now();
	fwrite(q + 16, 1, k - 4, stdout);
	for (i = 16; i < 12 + k; i++) gTlogLines += q[i] == '\n';
	fflush(stdout);
}

/* One request, repeated until answered or `seconds` have gone by. Returns 1 OK,
 * 0 the Mac said no, -1 silence. */
static int exchange(uint32_t tag, uint32_t seq, const void *body, uint32_t n,
                    int seconds, uint32_t at) {
	uint8_t p[kHarnessMaxPacket], q[2048];
	time_t end = time(NULL) + seconds;
	int wait = 250;

	HarnPut32(p, tag); HarnPut32(p + 4, seq); HarnPut32(p + 8, n);
	if (n) memcpy(p + kHarnessHdr, body, n);

	while (time(NULL) <= end) {
		struct timeval tv;
		if (!lost())
			(void)netSend(p, kHarnessHdr + n);
		tv.tv_sec = wait / 1000; tv.tv_usec = (wait % 1000) * 1000;
		setsockopt(gSock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		for (;;) {
			ssize_t r = netRecv(q, sizeof(q));
			uint32_t tg, k;
			if (r < 0) break;
			if (r < 16 || lost()) continue;
			tg = HarnGet32(q); k = HarnGet32(q + 8);
			if (HarnGet32(q + 4) != seq || k > (uint32_t)r - 12) continue;
			if (tg == kHarnLogLines) { logLines(q, k); continue; }
			k -= 4;
			if ((tg != kHarnOk && tg != kHarnErr) || k > (uint32_t)r - 16) continue;
			gAnswerAt = now();
			gTextLen = HarnGet32(q + 12);
			if (gTextLen >= sizeof(gText)) gTextLen = sizeof(gText) - 1;
			if (at + k > gTextLen) k = gTextLen > at ? gTextLen - at : 0;
			memcpy(gText + at, q + 16, k);
			gText[at + k] = 0;
			gGot = at + k;
			return tg == kHarnOk;
		}
		if (wait < 2000) wait *= 2;
	}
	return -1;
}

static int ask(uint32_t tag, const void *body, uint32_t n, int seconds) {
	uint32_t seq = ++gSeq, have;
	int r = exchange(tag, seq, body, n, seconds, 0);

	if (r < 0) return r;
	while ((have = (uint32_t)strlen(gText)) < gTextLen) {
		uint8_t m[8];
		HarnPut32(m, seq); HarnPut32(m + 4, have);
		if (exchange(kHarnCmdMore, ++gSeq, m, 8, 15, have) < 0 ||
		    strlen(gText) == have) return -1;
	}
	return r;
}

/* Ask, print, and turn the result into an exit status. */
static int run(uint32_t tag, const void *body, uint32_t n, int seconds) {
	int r = ask(tag, body, n, seconds);
	if (r < 0) { fprintf(stderr, "no answer from %s\n", inet_ntoa(gMac.sin_addr)); return 1; }
	fputs(gText, r ? stdout : stderr);
	return r ? 0 : 1;
}

static int wifi(const char *c, int seconds) {
	return run(kHarnCmdWifi, c, (uint32_t)strlen(c), seconds);
}

static int field(const char *name, char *out, size_t cap) {
	const char *p = strstr(gText, name);
	size_t n;
	if (!p) return 0;
	p += strlen(name);
	n = strcspn(p, "\n");
	if (n >= cap) n = cap - 1;
	memcpy(out, p, n); out[n] = 0;
	return 1;
}

static long uptime(void) {
	char t[32];
	if (ask(kHarnCmdPing, NULL, 0, 3) != 1 || !field("uptime: ", t, sizeof(t))) return -1;
	return atol(t);
}

/* Send the data with many packets in flight. Writes land at their offset, so a
 * repeat or a reordering does no harm; anything unanswered is sent again. The
 * window grows while answers come back and halves when one goes missing. */
#define kWinMax 64
static int sendData(const uint8_t *buf, uint32_t size) {
	uint32_t chunks = (size + kHarnessChunk - 1) / kHarnessChunk;
	uint32_t next = 0, done = 0, slotChunk[kWinMax], slotSeq[kWinMax];
	double slotAt[kWinMax], win = 8, t0 = now(), shown = t0;
	int slotTries[kWinMax], used[kWinMax] = {0}, inflight = 0, i;
	unsigned long resent = 0;

	while (done < chunks) {
		uint8_t p[kHarnessMaxPacket], q[2048];
		struct timeval tv = {0, 20000};
		double t = now();
		for (i = 0; i < kWinMax; i++) {         /* send: new chunks, or again */
			uint32_t c, n;
			int again = used[i] && t - slotAt[i] > 0.4;
			if (!again && (used[i] || inflight >= (int)win || next >= chunks)) continue;
			if (again) {
				if (++slotTries[i] > 40) {
					fprintf(stderr, "no answer for the data at %lu\n",
					        (unsigned long)slotChunk[i] * kHarnessChunk);
					return 1;
				}
				win = win / 2 < 2 ? 2 : win / 2;
				resent++;
			} else {
				used[i] = 1; inflight++; slotTries[i] = 0;
				slotChunk[i] = next++;
			}
			c = slotChunk[i];
			n = size - c * kHarnessChunk;
			if (n > kHarnessChunk) n = kHarnessChunk;
			slotSeq[i] = ++gSeq;
			slotAt[i] = t;
			HarnPut32(p, kHarnCmdData); HarnPut32(p + 4, slotSeq[i]);
			HarnPut32(p + 8, n + 4); HarnPut32(p + 12, c * kHarnessChunk);
			memcpy(p + 16, buf + (size_t)c * kHarnessChunk, n);
			if (!lost())
				(void)netSend(p, 16 + n);
		}
		setsockopt(gSock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		for (;;) {                               /* take every answer waiting */
			ssize_t r = netRecv(q, sizeof(q));
			uint32_t tg, sq;
			if (r < 0) break;
			if (r < 16 || lost()) continue;
			tg = HarnGet32(q); sq = HarnGet32(q + 4);
			for (i = 0; i < kWinMax; i++)
				if (used[i] && slotSeq[i] == sq) break;
			if (i == kWinMax) continue;
			if (tg == kHarnErr) {
				uint32_t k = HarnGet32(q + 8);
				fprintf(stderr, "%.*s", (int)(k > 4 && k - 4 <= (uint32_t)r - 16 ? k - 4 : 0),
				        (const char *)q + 16);
				return 1;
			}
			if (tg != kHarnOk) continue;
			used[i] = 0; inflight--; done++;
			win += 1 / win;
			if (win > kWinMax) win = kWinMax;
			tv.tv_usec = 1000;
			setsockopt(gSock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		}
		if (now() - shown > 5 || done == chunks) {
			double s = now() - t0;
			shown = now();
			printf("  %3lu%%  %lu KB/s%s\n", (unsigned long)((uint64_t)done * 100 / chunks),
			       (unsigned long)((double)done * kHarnessChunk / 1024 / (s > 0 ? s : 1)),
			       done == chunks ? "" : "");
			fflush(stdout);
		}
	}
	if (resent) printf("  %lu packets sent again\n", resent);
	return 0;
}

/* `where` is a folder code, or 'P' with `path` ("Music:Installers"). */
static int put(const char *path, char where, const char *dest) {
	FILE *f = fopen(path, "rb");
	uint8_t *buf, b[kHarnessChunk + 4];
	long size;
	uint32_t crc, n = 1;
	int slow;

	if (!f) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); return 1; }
	fseek(f, 0, SEEK_END); size = ftell(f); rewind(f);
	buf = malloc((size_t)size + 1);
	if (!buf || size < 128 || fread(buf, 1, (size_t)size, f) != (size_t)size) {
		fprintf(stderr, "%s: cannot read it\n", path); fclose(f); free(buf); return 1;
	}
	fclose(f);
	crc = HarnCrc(0, buf, (uint32_t)size);
	printf("%s (%ld bytes)\n", path, size);
	slow = 60 + (int)(size >> 20) * 2;      /* checking and copying: ~1 MB/s, worst */

	HarnPut32(b, (uint32_t)size);
	if (run(kHarnCmdBegin, b, 4, 30)) { free(buf); return 1; }
	if (sendData(buf, (uint32_t)size)) { free(buf); return 1; }
	free(buf);
	HarnPut32(b, (uint32_t)size); HarnPut32(b + 4, crc);
	if (run(kHarnCmdEnd, b, 8, slow)) return 1;
	b[0] = (uint8_t)where;
	if (where == 'P') {
		n = (uint32_t)strlen(dest);
		if (n > 200) { fprintf(stderr, "path too long\n"); return 2; }
		memcpy(b + 1, dest, n++);
	}
	return run(kHarnCmdInstall, b, n, slow * 2);
}

/* Restart and wait for it to come back. Proven by the Mac's own clock: ticks
 * since boot must have gone DOWN. An answer alone could be the old session. */
/* The harness's session, or "" if it does not answer. A new session is a new
 * start of the harness: a restart, a crash that recovered, a power cycle. */
static void session(char *out, size_t cap) {
	out[0] = 0;
	if (ask(kHarnCmdPing, NULL, 0, 3) == 1 && !field("session: ", out, cap))
		snprintf(out, cap, "old harness, uptime %ld", uptime());
}

/* Until the harness answers from a session other than `before`. */
static int awaitNew(const char *before, int seconds) {
	char now[64];
	time_t t0 = time(NULL);
	printf("waiting"); fflush(stdout);
	while (time(NULL) - t0 < seconds) {
		sleep(2);
		session(now, sizeof(now));
		if (now[0] && strcmp(now, before) != 0 && strncmp(now, "old", 3) != 0) {
			printf(" back after %ld seconds\n", (long)(time(NULL) - t0));
			return 0;
		}
		putchar('.'); fflush(stdout);
	}
	printf("\n"); fprintf(stderr, "it did not come back within %d seconds\n", seconds);
	return 1;
}

/* Restart and wait for it to come back. */
static int restart(int seconds) {
	char before[64];
	session(before, sizeof(before));
	if (!before[0]) { fprintf(stderr, "no answer\n"); return 1; }
	if (run(kHarnCmdRestart, NULL, 0, 10)) return 1;
	return awaitNew(before, seconds);
}

static int update(const char *path, int seconds) {
	char before[64] = "", after[64] = "";
	if (ask(kHarnCmdPing, NULL, 0, 5) != 1) { fprintf(stderr, "no answer\n"); return 1; }
	field("build: ", before, sizeof(before));
	if (put(path, 'S', NULL) || restart(seconds)) return 1;
	if (ask(kHarnCmdPing, NULL, 0, 5) != 1) return 1;
	field("build: ", after, sizeof(after));
	printf("was: %s\nnow: %s\n", before, after);
	if (strcmp(before, after) == 0)
		printf("(same build as before; a different file would show a new date)\n");
	return 0;
}

static int driver(const char *dir) {
	static const char *const f[] = { "BCM43xx.ndrv.bin", "BCM43xxOT.bin",
	                                 "BCM43xxScanner.bin" };
	char p[1024];
	int i;
	/* All three or none: they share structures and must be the same build. */
	for (i = 0; i < 3; i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, f[i]);
		if (access(p, R_OK)) { fprintf(stderr, "%s: %s\n", p, strerror(errno)); return 1; }
	}
	for (i = 0; i < 3; i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, f[i]);
		if (put(p, 'E', NULL)) return 1;
	}
	printf("installed. It loads at the next restart.\n");
	return 0;
}

static const char *const kStages[] = { "", "hwtest", "chip", "core", "frames" };

/* Lines arrive while it runs; the answer brings the rest. */
static int start(const char *upTo) {
	uint8_t last = 4;
	int r;

	if (upTo) {
		for (last = 1; last <= 4 && strcmp(upTo, kStages[last]); last++) { }
		if (last > 4) {
			fprintf(stderr, "stages: hwtest chip core frames\n");
			return 2;
		}
	}
	gTlogNext = gTlogLines = gTlogLost = 0;
	gTlogFirst = gAnswerAt = 0;
	r = ask(kHarnCmdStart, &last, 1, 300);
	if (r < 0) {
		fprintf(stderr,
		        "\nno answer. If the lines above stop, the Mac hung or crashed"
		        " there.\nPress its power button; once it is back, `status`"
		        " names the stage it died in.\n");
		return 1;
	}
	fputs(gText, r ? stdout : stderr);
	printf("streamed: %lu lines arrived while it ran, %lu packets lost",
	       (unsigned long)gTlogLines, (unsigned long)gTlogLost);
	if (gTlogFirst > 0)
		printf(", the first %.1f s before the answer", gAnswerAt - gTlogFirst);
	printf("\n");
	return r ? 0 : 1;
}

/* A file from the Mac, by its path from the startup disk's root, with ':'
 * between folders -- "StdLog", "System Folder:Preferences:os9lives-start.log".
 * Binary-safe, unlike ask(), which measures answers with strlen. */
static int fetchRaw(uint32_t tag, const char *path, size_t n, const char *out);
static int fetchAs(uint32_t tag, const char *path, const char *out) {
	return fetchRaw(tag, path, strlen(path), out);
}
static int fetchRaw(uint32_t tag, const char *path, size_t n, const char *out) {
	uint8_t b[300];
	uint32_t off = 0, size, len, seq;
	FILE *f;
	int r;

	if ((n == 0 && tag == kHarnCmdFetch) || n > 250) { fprintf(stderr, "path too long\n"); return 2; }
	f = out ? fopen(out, "wb") : stdout;
	if (!f) { fprintf(stderr, "%s: %s\n", out, strerror(errno)); return 1; }
	memcpy(b + 4, path, n);
	do {
		HarnPut32(b, off);
		seq = ++gSeq;
		r = exchange(tag, seq, b, (uint32_t)n + 4, 20, 0);
		if (r < 0) { fprintf(stderr, "no answer\n"); goto bad; }
		if (r == 0) { fputs(gText, stderr); goto bad; }
		while (gGot < gTextLen) {
			uint8_t m[8];
			uint32_t had = gGot;
			HarnPut32(m, seq); HarnPut32(m + 4, had);
			if (exchange(kHarnCmdMore, ++gSeq, m, 8, 15, had) < 0 || gGot <= had) {
				fprintf(stderr, "the transfer stalled\n");
				goto bad;
			}
		}
		if (gTextLen < 4) { fprintf(stderr, "short answer\n"); goto bad; }
		size = HarnGet32((uint8_t *)gText);
		len = gTextLen - 4;
		if (fwrite(gText + 4, 1, len, f) != len) { perror("write"); goto bad; }
		off += len;
	} while (len > 0 && off < size);
	if (out) { fclose(f); fprintf(stderr, "%s: %lu bytes\n", out, (unsigned long)off); }
	return 0;
bad:
	if (out) fclose(f);
	return 1;
}

static int fetch(const char *path, const char *out) { return fetchAs(kHarnCmdFetch, path, out); }

/* A command whose answer is text then binary: all of it into a file. */
static int fetchCmdRaw(uint32_t tag, const char *body, const char *out) {
	uint32_t seq = ++gSeq;
	FILE *f;
	int r = exchange(tag, seq, body, (uint32_t)strlen(body), 15, 0);
	if (r < 0) { fprintf(stderr, "no answer\n"); return 1; }
	if (r == 0) { fputs(gText, stderr); return 1; }
	while (gGot < gTextLen) {
		uint8_t m[8];
		uint32_t had = gGot;
		HarnPut32(m, seq); HarnPut32(m + 4, had);
		if (exchange(kHarnCmdMore, ++gSeq, m, 8, 15, had) < 0 || gGot <= had) {
			fprintf(stderr, "the transfer stalled\n"); return 1;
		}
	}
	f = fopen(out, "wb");
	if (!f || fwrite(gText, 1, gTextLen, f) != gTextLen) { perror(out); if (f) fclose(f); return 1; }
	fclose(f);
	fprintf(stderr, "%s: %lu bytes\n", out, (unsigned long)gTextLen);
	return 0;
}

/* extensions (default), startup, system, macsbug, controlpanels */
static int folderCode(const char *f) {
	if (f == NULL || !strcmp(f, "extensions")) return 'E';
	if (!strcmp(f, "startup")) return 'S';
	if (!strcmp(f, "system"))  return 'Y';
	if (!strcmp(f, "macsbug")) return 'M';
	if (!strcmp(f, "controlpanels")) return 'C';
	if (!strcmp(f, "controlstrip")) return 'T';
	fprintf(stderr, "folders: extensions startup system macsbug controlpanels controlstrip\n");
	return 0;
}

static int moveFile(uint32_t tag, const char *name, int where) {
	char b[40];
	size_t n = strlen(name);
	if (where != 'E' && where != 'C' && where != 'T') { fprintf(stderr, "folder: extensions, controlpanels or controlstrip\n"); return 2; }
	if (n == 0 || n > 31) { fprintf(stderr, "a Mac file name is 1 to 31 characters\n"); return 2; }
	b[0] = (char)where;
	memcpy(b + 1, name, n);
	return run(tag, b, (uint32_t)n + 1, 15);
}

static int removeFile(const char *name, int where) {
	char b[40];
	size_t n = strlen(name);
	if (!where) return 2;
	if (n == 0 || n > 31) { fprintf(stderr, "a Mac file name is 1 to 31 characters\n"); return 2; }
	b[0] = (char)where;
	memcpy(b + 1, name, n);
	return run(kHarnCmdRemove, b, (uint32_t)n + 1, 15);
}

/* Save the network for WiFi Autojoin: the passphrase never leaves this
 * machine, only the derived key does. */
static int saveNet(const char *ssid, const char *pass) {
	uint8_t pmk[32];
	char c[160], line[80];
	int i, r;
	if (pass == NULL || strcmp(pass, "-") == 0) {
		size_t n;
		if (!fgets(line, sizeof(line), stdin)) { fprintf(stderr, "no passphrase on stdin\n"); return 1; }
		n = strcspn(line, "\r\n"); line[n] = 0;
		pass = line;
	}
	if (strlen(pass) < 8 || strlen(pass) > 63) {
		fprintf(stderr, "a WPA2 passphrase is 8 to 63 characters\n"); return 1;
	}
	Pbkdf2Sha1((const uint8_t *)pass, (uint32_t)strlen(pass),
	           (const uint8_t *)ssid, (uint32_t)strlen(ssid), 4096, pmk, 32);
	strcpy(c, "save ");
	for (i = 0; i < 32; i++) sprintf(c + 5 + 2 * i, "%02x", pmk[i]);
	snprintf(c + 5 + 64, sizeof(c) - 5 - 64, " %s", ssid);
	r = wifi(c, 10);
	memset(c, 0, sizeof(c));
	memset(line, 0, sizeof(line));
	memset(pmk, 0, sizeof(pmk));
	return r;
}

static int connectTo(const char *ssid, const char *pass) {
	uint8_t pmk[32];
	char c[160], st[32], line[80];
	int i;

	/* "-": the passphrase is the first line of stdin, so that it is never on
	 * a command line (ps, shell history, the session log). */
	if (pass && strcmp(pass, "-") == 0) {
		size_t n;
		if (!fgets(line, sizeof(line), stdin)) { fprintf(stderr, "no passphrase on stdin\n"); return 1; }
		n = strcspn(line, "\r\n"); line[n] = 0;
		pass = line;
	}
	if (wifi("scan", 30)) return 1;
	if (pass) {
		if (strlen(pass) < 8 || strlen(pass) > 63) {
			fprintf(stderr, "a WPA2 passphrase is 8 to 63 characters\n"); return 1;
		}
		Pbkdf2Sha1((const uint8_t *)pass, (uint32_t)strlen(pass),
		           (const uint8_t *)ssid, (uint32_t)strlen(ssid), 4096, pmk, 32);
		strcpy(c, "pmk ");
		for (i = 0; i < 32; i++) sprintf(c + 4 + 2 * i, "%02x", pmk[i]);
		if (wifi(c, 10)) return 1;
	}
	memset(line, 0, sizeof(line));
	memset(pmk, 0, sizeof(pmk));
	snprintf(c, sizeof(c), "ssid %s", ssid);
	if (wifi(c, 10)) return 1;
	for (i = 0; i < 15; i++) {
		sleep(1);
		if (ask(kHarnCmdStatus, NULL, 0, 5) != 1 || !field("link: ", st, sizeof(st))) continue;
		if (strcmp(st, "up") == 0) { fputs(gText, stdout); return 0; }
	}
	fprintf(stderr, "the link did not come up; the log says why:\n");
	(void)run(kHarnCmdLog, NULL, 0, 15);
	return 1;
}

static int check(const char *what, int failed, int *bad) {
	printf("%s  %s\n", failed ? "FAIL" : "pass", what);
	*bad += failed;
	return failed;
}

/* Every check can fail. `loopback` adds the one that needs an emulator build. */
static int test(int loopback) {
	int bad = 0;
	char t[32];
	if (check("answers", ask(kHarnCmdPing, NULL, 0, 5) != 1, &bad)) return 1;
	check("has an IP address", strstr(gText, "ip: waiting") != NULL, &bad);
	check("driver loaded", ask(kHarnCmdStatus, NULL, 0, 10) != 1 ||
	      strstr(gText, "driver: loaded\n") == NULL, &bad);
	check("driver status readable", !field("wifi: ", t, sizeof(t)), &bad);
	check("driver log readable", ask(kHarnCmdLog, "A", 1, 20) != 1 ||
	      strstr(gText, "os9lives BCM43xx NDRV") == NULL, &bad);
	check("scan runs to completion", ask(kHarnCmdWifi, "scan", 4, 30) != 1, &bad);
	if (loopback) {
		check("frames go down through DLPI and come back",
		      ask(kHarnCmdLoop, NULL, 0, 30) != 1, &bad);
		printf("      %s", gText);
	}
	printf(bad ? "%d FAILED\n" : "all passed\n", bad);
	return bad != 0;
}

static int usage(void) {
	fprintf(stderr,
	"usage: harnessctl <mac-ip>[:port] <command>\n"
	"       harnessctl eth:<interface> <command>   raw Ethernet, beside TCP/IP\n"
	"                                             (Linux, as root)\n\n"
	"  ping                        is it there, which build, how long up\n"
	"  status                      the above, plus the driver and the link\n"
	"  cards                       every PCI device, with IDs; needs no driver\n"
	"  log [all]                   driver log: new lines, or everything held\n"
	"  driver <dir>                install the three driver files from <dir>\n"
	"  install <file.bin> [folder] install one MacBinary file; folder is\n"
	"                              extensions (default), startup, system, macsbug,\n"
	"                              controlpanels, or a path from a volume such as\n"
	"                              Music:Installers (made if missing)\n"
	"  list [path]                 a folder: \"System Folder:Extensions\" (from\n"
	"                              the startup disk) or \"Music:Installers\"\n"
	"  pram [addr count]           read parameter RAM (all 256 bytes by default)\n"
	"  pram <addr> = <hex>...      write it, and read it back\n"
	"  nvram dump [file]           the raw NVRAM flash, both 8 KB banks (read only)\n"
	"  nvram check|write <bank>    check, then write, an 8 KB bank (from\n"
	"                              scripts/nvram-edit.py) into the older bank\n"
	"  nvram fixcheck [file]       check Mac OS's NVRAM plugin; save the AMD routine\n"
	"  nvram fix                   patch it, so Mac OS's NVRAM saves stick\n"
	"  processes                   the running processes\n"
	"  launch <full path>          launch an application\n"
	"  peek <addr> <len> <file>    read Mac memory (must be mapped)\n"
	"  poke ADDR HEX               one 32-bit word into Mac memory (hex)\n"
	"  gpoke SEL OFFSET HEX...     write bytes into the block Gestalt SEL points at\n"
	"  display off|on              the screen off (on again at any mouse or key)\n"
	"  sndvol [0-7]                the old global sound level: show or set\n"
	"  sdevplay [SECS] [hs]        a stereo tone through the Bluetooth Audio output\n"
	"                              (hs: the headset's earpiece)\n"
	"  sdevlist                    the sound output devices and the default\n"
	"  sdevinfo SUBT SEL [list]    GetSoundOutputInfo on an output\n"
	"  sdevfile PATH [default] [loud]  an AIFF (16-bit stereo 44.1 kHz) through Bluetooth Audio\n"
	"  record list | SECS [RATE [SIZE]]  the sound inputs; or record from Bluetooth Headset as an app would\n"
	"                              (default: through the output the Sound control panel chose)\n"
	"  keys                        key events the harness got in front since last asked\n"
	"  nvram id                    the flash chip's ID and CFI table (changes nothing)\n"
	"  regprop <entry> <property> <file>  one Name Registry property, raw\n"
	"  bootdevice [path]           read or set Open Firmware's boot-device, e.g.\n"
	"                              \"cd:,\\\\:tbxi\" (CD) or \"hd:,\\\\:tbxi\"\n"
	"  bootdevice <volume>         the startup disk, set as Startup Disk does it\n"
	"                              (e.g. Tiger); it lasts through a restart\n"
	"  registry <path>             a Name Registry entry, read only, e.g.\n"
	"                              Devices:device-tree:options\n"
	"  trash <full path>           move a file or folder to its volume's Trash\n"
	"  disable|enable <name> [extensions|controlpanels|controlstrip]\n"
	"                              move it to or from the (Disabled) folder\n"
	"  remove <name> [folder]      delete a file from that folder\n"
	"  crash [trap|access]         crash the Mac on purpose, to test recovery\n"
	"  gestalt SEL [BYTES]         a Gestalt value, and BYTES of memory at it if\n"
	"                              it points into RAM (e.g. gestalt MmAf 368)\n"
	"\nMac OS X (the same harness protocol, src/osxharness):\n"
	"  exec <shell command>        run it as root; its output and exit status\n"
	"  gexec <shell command>       run it in the logged-in user's session (open,\n"
	"                              osascript, screencapture)\n"
	"  shot [out.png]              the screen\n"
	"  install <file> </posix/path> write the file there; a MacBinary file and a\n"
	"                              folder: unpacked with resource fork and type\n"
	"  fetch </posix/path> [out]   list </posix/path>   launch </posix/path>\n\n"
	"  wait [seconds]              wait for the harness to start again: after a\n"
	"                              crash or a power cycle (default 600)\n"
	"  fetch [rsrc] <path> [outfile] copy a file (or its resource fork) back, e.g. \"StdLog\" or\n"
	"                              \"System Folder:Preferences:os9lives-start.log\"\n"
	"  start [stage]               start the card, a stage at a time, through\n"
	"                              hwtest, chip, core or frames (default: all);\n"
	"                              the log arrives while each stage runs\n"
	"  restart                     restart the Mac and wait for it to return\n"
	"  update <harness.bin>        replace the harness itself, then restart\n"
	"  scan | join <n> | disconnect\n"
	"  stats                       driver counters and radio state, to the log\n"
	"  power info|watch|handlers  what the Power Manager can do, its sleep queue;\n"
	"                              watch: log every sleep message (then info)\n"
	"  power pmu CMD [BYTES]       send one raw PMU command (hex), print the reply\n"
	"  power stay on|off           harness keeps the Mac awake (on, default) or lets idle sleep happen\n"
	"  power quit SIGN             ask the application with that 4-letter signature to quit\n"
	"  power timer SECS|off        set the wake-up timer and read it back (no sleep)\n"
	"  power sleep-wake [SECS [os9]] PMU wake alarm SECS ahead (120; 0 = none), then\n"
	"                              sleep; os9 also sets OS 9's own wake timer\n"
	"  trace                       the last 512 frame events with timestamps, to the log\n"
	"  dhcp                        send a DHCP DISCOVER over the WiFi link and\n"
	"                              show whether the router answered\n"
	"  tcpip [set PORT [MODULE [boot]]] show TCP/IP's port and the OT ports, or change it\n"
	"  tcpip keep                  confirm a switch (otherwise undone at next launch)\n"
	"  atalk [set PORT | on | off] AppleTalk's port and address; move it (radio = AirPort)\n"
	"  ui shot | click X Y [double] | move X Y | type [cmd] TEXT   see and drive the screen\n"
	"  usb [proto REF IF 0|1]      USB devices and interfaces; HID SET_PROTOCOL\n"
	"  wapi [scan | join SSID [PW]] call the AirPort library (WirelessAPI) as the app does\n"
	"  wapi ap SSID [KEY] | apoff   be a base station on channel 6 (radio only, no gateway)\n"
	"  wapi ibss SSID [KEY]         create a computer-to-computer network on channel 6\n"
	"  wapi swap SSID [PW] | swapoff  Software Base Station with its gateway, as the app starts it\n"
	"  bt [hci | open | cmd HEX...] the Bluetooth module: list; switch it to HCI\n"
	"                              mode; configure it; send one HCI command\n"
	"  bt scan [S] | pair ADDR [PIN] | keep | log | stop   background inquiry and\n"
	"                              pairing; keep stores the new link key\n"
	"  say voices | say [voice] text | say stop\n"
	"                              the Speech Manager: list the voices, or speak\n"
	"                              (first word a voice name: Zarvox, Bad_News...)\n"
	"  http A.B.C.D[:P] /path [s]  download over TCP/IP, report the speed\n"
	"  tcpsend A.B.C.D:P KB [s]    upload KB to a TCP sink, report the speed\n"
	"  serial SECS TEXT            open the Bluetooth Serial port as an app would,\n"
	"                              send TEXT (\\r: return), print what comes in SECS s\n"
	"  otlist                      list the modules on a stream through bcmwl\n"
	"  otdhcp                      the same through the Open Transport module,\n"
	"                              the way TCP/IP would send it\n"
	"  save <ssid> [passphrase|-]   store the network WiFi Autojoin joins at startup\n"
	"  connect <ssid> [passphrase|-] scan, set the key, join, wait for the link;\n"
	"                              - reads the passphrase from stdin\n"
	"  test [loopback]             check everything above that is harmless\n"
	"  loopback                    just the loopback check\n");
	return 2;
}

int main(int argc, char **argv) {
	char host[64], *colon, c[64];
	const char *cmd, *a;

	if (argc < 3) return usage();
	snprintf(host, sizeof(host), "%s", argv[1]);
	memset(&gMac, 0, sizeof(gMac));
	gMac.sin_family = AF_INET;
	gMac.sin_port = htons(kHarnessPort);
	if (strncmp(host, "eth:", 4) == 0) {
#ifdef __linux__
		unsigned idx = if_nametoindex(host + 4);
		if (idx == 0) { fprintf(stderr, "no interface %s\n", host + 4); return 2; }
		gSock = socket(AF_PACKET, SOCK_DGRAM, htons(kHarnessEtherType));
		if (gSock < 0) { perror("raw socket (run as root)"); return 1; }
		memset(&gLl, 0, sizeof(gLl));
		gLl.sll_family = AF_PACKET;
		gLl.sll_protocol = htons(kHarnessEtherType);
		gLl.sll_ifindex = (int)idx;
		gLl.sll_halen = 6;
		memset(gLl.sll_addr, 0xFF, 6);                  /* until the Mac answers */
		if (bind(gSock, (struct sockaddr *)&gLl, sizeof(gLl)) != 0) {
			perror("bind"); return 1;
		}
		gRaw = 1;
		colon = host + 3; *colon = '-';                  /* for the lock file name */
#else
		fprintf(stderr, "raw Ethernet needs Linux\n");
		return 2;
#endif
	} else {
		if ((colon = strchr(host, ':')) != NULL) {
			*colon = 0;
			gMac.sin_port = htons((uint16_t)atoi(colon + 1));
		}
		if (inet_pton(AF_INET, host, &gMac.sin_addr) != 1) {
			fprintf(stderr, "%s is not an IP address\n", host);
			return 2;
		}
		gSock = socket(AF_INET, SOCK_DGRAM, 0);
		if (gSock < 0) { perror("socket"); return 1; }
	}
	srand((unsigned)time(NULL) ^ (unsigned)getpid());
	gSeq = (uint32_t)time(NULL) * 4096u + ((uint32_t)rand() & 0xFFF);
	if (getenv("HARNESS_DROP")) gDrop = atoi(getenv("HARNESS_DROP"));

	/* One conversation with a Mac at a time. Two transfers at once share the
	 * Mac's one staging file and wreck each other. */
	{
		char lockPath[96];
		int fd;
		snprintf(lockPath, sizeof(lockPath), "/tmp/harnessctl-%s.lock", host);
		fd = open(lockPath, O_RDWR | O_CREAT, 0666);
		if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
			fprintf(stderr, "(waiting for another harnessctl talking to %s)\n", host);
			(void)flock(fd, LOCK_EX);
		}
	}

	cmd = argv[2];
	a = argc > 3 ? argv[3] : NULL;
	if (!strcmp(cmd, "ping"))       return run(kHarnCmdPing, NULL, 0, 5);
	if (!strcmp(cmd, "status"))     return run(kHarnCmdStatus, NULL, 0, 10);
	if (!strcmp(cmd, "cards"))      return run(kHarnCmdCards, NULL, 0, 10);
	if (!strcmp(cmd, "log"))        return run(kHarnCmdLog, "A", a && !strcmp(a, "all"), 20);
	if (!strcmp(cmd, "restart"))    return restart(300);
	if (!strcmp(cmd, "loopback"))   return run(kHarnCmdLoop, NULL, 0, 30);
	if (!strcmp(cmd, "test"))       return test(a && !strcmp(a, "loopback"));
	if (!strcmp(cmd, "scan"))       return wifi("scan", 30);
	if (!strcmp(cmd, "stats"))      return wifi("stats", 10);
	if (!strcmp(cmd, "trace"))      return wifi("trace", 10);
	if (!strcmp(cmd, "otdhcp")) {   /* otdhcp [PORT]: DHCP through an OT port's module */
		char b[64];
		snprintf(b, sizeof(b), a ? "otdhcp %s" : "otdhcp", a);
		return wifi(b, 20);
	}
	if (!strcmp(cmd, "otlist"))     return wifi("otlist", 20);
	if (!strcmp(cmd, "usb") || !strcmp(cmd, "tcpip") || !strcmp(cmd, "atalk") || !strcmp(cmd, "ui") || !strcmp(cmd, "sym") || !strcmp(cmd, "say") || !strcmp(cmd, "bt") || !strcmp(cmd, "wapi")) {
		/* usb [proto REF IF 0|1]; tcpip [set ...]; say [voice] text */
		char b[320];
		snprintf(b, sizeof(b), "%s", cmd);
		int i;
		int r;
		for (i = 3; i < argc; i++) {
			const char *w = argv[i];
			char line[80];
			/* "ui type -": the text is the first line of stdin, for a
			 * password typed into a dialog without it on a command line. */
			if (!strcmp(cmd, "ui") && i == argc - 1 && !strcmp(w, "-") &&
			    argc > 3 && !strcmp(argv[3], "type")) {
				if (!fgets(line, sizeof(line), stdin)) { fprintf(stderr, "nothing on stdin\n"); return 1; }
				line[strcspn(line, "\r\n")] = 0;
				w = line;
			}
			strncat(b, " ", sizeof(b) - strlen(b) - 1);
			strncat(b, w, sizeof(b) - strlen(b) - 1);
			memset(line, 0, sizeof(line));
		}
		r = wifi(b, 20);
		memset(b, 0, sizeof(b));
		return r;
	}
	if (!strcmp(cmd, "http") || !strcmp(cmd, "tcpsend") || !strcmp(cmd, "serial")) {   /* transfers: up to 60 s */
		char b[320];
		int i;
		snprintf(b, sizeof(b), "%s", cmd);
		for (i = 3; i < argc; i++) {
			strncat(b, " ", sizeof(b) - strlen(b) - 1);
			strncat(b, argv[i], sizeof(b) - strlen(b) - 1);
		}
		return wifi(b, 100);
	}
	if (!strcmp(cmd, "dhcp")) {     /* send a DISCOVER, wait, show the result */
		if (wifi("dhcp", 10)) return 1;
		sleep(4);
		if (wifi("stats", 10)) return 1;
		return run(kHarnCmdLog, NULL, 0, 15);
	}
	if (!strcmp(cmd, "disconnect")) return wifi("disconnect", 10);
	if (!strcmp(cmd, "power") && a && !strcmp(a, "cpup") && argc > 5) {
		char b[48];
		snprintf(b, sizeof(b), "power cpup %s %s", argv[4], argv[5]);
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "plug")) return wifi("power plug", 30);
	if (!strcmp(cmd, "power") && a && !strcmp(a, "pmu8f") && argc > 4) {
		char b[120] = "power pmu8f";
		for (int i = 4; i < argc && i < 12; i++) { strcat(b, " "); strncat(b, argv[i], 8); }
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "keys")) return wifi("keys", 10);
	if (!strcmp(cmd, "sndvol")) { char b[16]; snprintf(b, sizeof(b), "sndvol %s", a ? a : ""); return wifi(b, 10); }
	if (!strcmp(cmd, "sdevlist")) return wifi("sdevlist", 10);
	if (!strcmp(cmd, "sdevinfo") && a) { char b[64]; snprintf(b, sizeof(b), "sdevinfo %s %s %s", a, argc > 4 ? argv[4] : "", argc > 5 ? argv[5] : ""); return wifi(b, 10); }
	if (!strcmp(cmd, "sdevplay")) { char b[32]; snprintf(b, sizeof(b), "sdevplay %s %s", a ? a : "3", argc > 4 ? argv[4] : ""); return wifi(b, 30); }
	if (!strcmp(cmd, "record") && a) {
		char b[80] = "record";
		for (int i = 3; i < argc && i < 6; i++) { strcat(b, " "); strncat(b, argv[i], 12); }
		return wifi(b, 40);
	}
	if (!strcmp(cmd, "sdevfile") && a) {
		char b[300] = "sdevfile";
		for (int i = 3; i < argc; i++) { strcat(b, " "); strncat(b, argv[i], 250 - strlen(b)); }
		return wifi(b, 90);
	}
	if (!strcmp(cmd, "display") && a && (!strcmp(a, "on") || !strcmp(a, "off")))
		return wifi(a[1] == 'n' ? "display on" : "display off", 15);
	if (!strcmp(cmd, "power") && a && !strcmp(a, "autosleep") && argc > 4)
		return wifi(!strcmp(argv[4], "on") ? "power autosleep on" : "power autosleep off", 30);
	if (!strcmp(cmd, "power") && a && !strcmp(a, "idle")) {
		char b[40];
		snprintf(b, sizeof(b), "power idle%s%s", argc > 4 ? " " : "", argc > 4 ? argv[4] : "");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "vbl"))
		return wifi(argc > 4 && !strcmp(argv[4], "on") ? "power vbl on" : "power vbl", 30);
	if (!strcmp(cmd, "power") && a && !strcmp(a, "fcr5")) {
		char b[48];
		snprintf(b, sizeof(b), "power fcr5%s%s", argc > 4 ? " " : "", argc > 4 ? argv[4] : "");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "find") && argc > 6) {
		char b[80];
		snprintf(b, sizeof(b), "power find %s %s %s", argv[4], argv[5], argv[6]);
		return wifi(b, 60);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "poke") && argc > 5) {
		char b[64];
		snprintf(b, sizeof(b), "power poke %s %s", argv[4], argv[5]);
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "mpic")) {
		char b[48];
		snprintf(b, sizeof(b), "power mpic%s%s%s%s", argc > 4 ? " " : "", argc > 4 ? argv[4] : "",
		         argc > 5 ? " " : "", argc > 5 ? argv[5] : "");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "watchdog") && argc > 4) {
		char b[48];
		snprintf(b, sizeof(b), "power watchdog %s", argv[4]);
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "mask") && argc > 4) {
		char b[48];
		snprintf(b, sizeof(b), "power mask %s%s%s", argv[4], argc > 5 ? " " : "", argc > 5 ? argv[5] : "");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "send") && argc > 5) {
		char b[48];
		snprintf(b, sizeof(b), "power send %s %s", argv[4], argv[5]);
		return wifi(b, 60);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "skip")) {
		char b[48];
		snprintf(b, sizeof(b), "power skip %s %s", argc > 4 ? argv[4] : "-", argc > 5 ? argv[5] : "-");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "pmu")) {
		char b[120] = "power pmu";
		int i;
		for (i = 4; i < argc && strlen(b) < 100; i++) { strcat(b, " "); strncat(b, argv[i], 8); }
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "quit") && argc > 4 && strlen(argv[4]) == 4) {
		char b[32];
		snprintf(b, sizeof(b), "power quit %s", argv[4]);
		return wifi(b, 20);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "stay")) {
		char b[40];
		snprintf(b, sizeof(b), "power stay %s", argc > 4 && !strcmp(argv[4], "off") ? "off" : "on");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "timer")) {
		char b[40];
		snprintf(b, sizeof(b), "power timer %s", argc > 4 ? argv[4] : "off");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && !strcmp(a, "sleep-wake")) {
		char b[40];
		snprintf(b, sizeof(b), "power sleep-wake %d%s", argc > 4 ? atoi(argv[4]) : 120,
		         argc > 5 && !strcmp(argv[5], "os9") ? " os9" : "");
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "power") && a && (!strcmp(a, "sleep") || !strcmp(a, "wake") ||
	                                       !strcmp(a, "info") || !strcmp(a, "watch") ||
	                                       !strcmp(a, "handlers") || !strcmp(a, "ask") ||
	                                       !strcmp(a, "slots") || !strcmp(a, "pci") ||
	                                       !strcmp(a, "intrepid"))) {
		char b[16];
		snprintf(b, sizeof(b), "power %s", a);
		return wifi(b, 30);
	}
	if (!strcmp(cmd, "join") && a) {
		snprintf(c, sizeof(c), "join %d", atoi(a));
		return wifi(c, 10);
	}
	if (!strcmp(cmd, "connect") && a) return connectTo(a, argc > 4 ? argv[4] : NULL);
	if (!strcmp(cmd, "save") && a)    return saveNet(a, argc > 4 ? argv[4] : NULL);
	if (!strcmp(cmd, "driver") && a)  return driver(a);
	if ((!strcmp(cmd, "exec") || !strcmp(cmd, "gexec")) && a) {
		/* Mac OS X: the rest of the line, to /bin/sh. */
		char b[1100];
		int i;
		b[0] = cmd[0] == 'g' ? 'G' : 'R'; b[1] = 0;
		for (i = 3; i < argc; i++) {
			if (i > 3) strncat(b, " ", sizeof(b) - strlen(b) - 1);
			strncat(b, argv[i], sizeof(b) - strlen(b) - 1);
		}
		return run(kHarnCmdExec, b, (uint32_t)strlen(b), 620);
	}
	if (!strcmp(cmd, "shot")) {       /* Mac OS X: the screen, as a PNG */
		static const char take[] = "G/usr/sbin/screencapture -x /tmp/os9lives-shot.png";
		if (run(kHarnCmdExec, take, (uint32_t)strlen(take), 30)) return 1;
		return fetch("/tmp/os9lives-shot.png", a ? a : "shot.png");
	}
	if (!strcmp(cmd, "install") && a) {
		const char *f = argc > 4 ? argv[4] : NULL;
		int w = f && (strchr(f, ':') || f[0] == '/') ? 'P' : folderCode(f);
		return w ? put(a, (char)w, f) : 2;
	}
	if (!strcmp(cmd, "pram")) {      /* pram | pram ADDR COUNT | pram ADDR = HEX... */
		uint8_t b[260];
		int i, k = 2;
		if (argc > 5 && !strcmp(argv[4], "=")) {
			b[0] = 'W'; b[1] = (uint8_t)strtol(a, NULL, 0);
			for (i = 5; i < argc && k < 258; i++) b[k++] = (uint8_t)strtol(argv[i], NULL, 16);
			return run(kHarnCmdXPRam, b, (uint32_t)k, 10);
		}
		b[0] = 'R'; b[1] = a ? (uint8_t)strtol(a, NULL, 0) : 0;
		b[2] = argc > 4 ? (uint8_t)atoi(argv[4]) : 0;
		return run(kHarnCmdXPRam, b, 3, 10);
	}
	if (!strcmp(cmd, "nvram") && a && !strcmp(a, "dump"))
		return fetchAs(kHarnCmdNvRead, "", argc > 4 ? argv[4] : "nvram-dump.bin");
	if (!strcmp(cmd, "nvram") && a && (!strcmp(a, "check") || !strcmp(a, "write")) && argc > 4) {
		FILE *f = fopen(argv[4], "rb");
		uint8_t bank[8192], b[8];
		char how = a[0] == 'w' ? 'W' : 'C';
		if (!f || fread(bank, 1, sizeof(bank), f) != sizeof(bank) || fgetc(f) != EOF) {
			fprintf(stderr, "%s: must be exactly one 8 KB bank\n", argv[4]); if (f) fclose(f); return 2;
		}
		fclose(f);
		HarnPut32(b, sizeof(bank));
		if (run(kHarnCmdBegin, b, 4, 30) || sendData(bank, sizeof(bank))) return 1;
		HarnPut32(b, sizeof(bank)); HarnPut32(b + 4, HarnCrc(0, bank, sizeof(bank)));
		if (run(kHarnCmdEnd, b, 8, 30)) return 1;
		return run(kHarnCmdNvWrite, &how, 1, 30);
	}
	if (!strcmp(cmd, "nvram") && a && !strcmp(a, "fixcheck"))
		return fetchCmdRaw(kHarnCmdNvFix, "C", argc > 4 ? argv[4] : "nvflash.bin");
	if (!strcmp(cmd, "nvram") && a && !strcmp(a, "fix"))
		return run(kHarnCmdNvFix, "W", 1, 15);
	if (!strcmp(cmd, "processes"))
		return run(kHarnCmdProcs, NULL, 0, 10);
	if (!strcmp(cmd, "launch") && a)
		return run(kHarnCmdLaunch, a, (uint32_t)strlen(a), 20);
	if (!strcmp(cmd, "peek") && a && argc > 5) {
		uint8_t q[8];
		HarnPut32(q, (uint32_t)strtoul(a, NULL, 0));
		HarnPut32(q + 4, (uint32_t)strtoul(argv[4], NULL, 0));
		return fetchRaw(kHarnCmdPeek, (const char *)q, 8, argv[5]);
	}
	if (!strcmp(cmd, "poke") && a && argc > 4) {
		char b[60];
		snprintf(b, sizeof(b), "poke %s %s", a, argv[4]);
		return wifi(b, 10);
	}
	if (!strcmp(cmd, "gpoke") && a && argc > 5) {
		uint8_t q[600];
		uint32_t n = 8;
		int i;
		const char *s;
		if (strlen(a) != 4) { fprintf(stderr, "SEL is four characters\n"); return 2; }
		HarnPut32(q, (uint32_t)a[0] << 24 | (uint32_t)a[1] << 16 | (uint32_t)a[2] << 8 | (uint8_t)a[3]);
		HarnPut32(q + 4, (uint32_t)strtoul(argv[4], NULL, 0));
		for (i = 5; i < argc; i++)
			for (s = argv[i]; s[0] && s[1] && n < sizeof(q); s += 2) {
				unsigned x;
				if (sscanf(s, "%2x", &x) != 1) { fprintf(stderr, "bad hex %s\n", argv[i]); return 2; }
				q[n++] = (uint8_t)x;
			}
		return run(kHarnCmdGPoke, (const char *)q, n, 10);
	}
	if (!strcmp(cmd, "nvram") && a && !strcmp(a, "id"))
		return run(kHarnCmdNvId, NULL, 0, 15);
	if (!strcmp(cmd, "regprop") && a && argc > 5) {
		char q[256];
		size_t la = strlen(a), lp = strlen(argv[4]);
		if (la + lp + 1 > 250) { fprintf(stderr, "too long\n"); return 2; }
		memcpy(q, a, la); q[la] = 0; memcpy(q + la + 1, argv[4], lp); q[la + 1 + lp] = 0;
		return fetchRaw(kHarnCmdRegProp, q, la + 1 + lp, argv[5]);
	}
	if (!strcmp(cmd, "bootdevice"))
		return run(kHarnCmdBootDev, a ? a : "", a ? (uint32_t)strlen(a) : 0, 15);
	if (!strcmp(cmd, "registry") && a)
		return run(kHarnCmdReg, a, (uint32_t)strlen(a), 15);
	if (!strcmp(cmd, "trash") && a)
		return run(kHarnCmdTrash, a, (uint32_t)strlen(a), 20);
	if (!strcmp(cmd, "list"))
		return run(kHarnCmdList, a ? a : "", a ? (uint32_t)strlen(a) : 0, 20);
	if ((!strcmp(cmd, "disable") || !strcmp(cmd, "enable")) && a)
		return moveFile(cmd[0] == 'd' ? kHarnCmdDisable : kHarnCmdEnable, a,
		                folderCode(argc > 4 ? argv[4] : NULL));
	if (!strcmp(cmd, "remove") && a)
		return removeFile(a, folderCode(argc > 4 ? argv[4] : NULL));
	if (!strcmp(cmd, "wait")) {
		char before[64];
		session(before, sizeof(before));
		if (!before[0]) strcpy(before, "down");
		return awaitNew(before, a ? atoi(a) : 600);
	}
	if (!strcmp(cmd, "gestalt") && a && strlen(a) == 4) {
		uint8_t b[8];
		HarnPut32(b, (uint32_t)a[0] << 24 | (uint32_t)a[1] << 16 | (uint32_t)a[2] << 8 | (uint8_t)a[3]);
		HarnPut32(b + 4, argc > 4 ? (uint32_t)atol(argv[4]) : 0);
		return run(kHarnCmdGestalt, b, 8, 10);
	}
	if (!strcmp(cmd, "crash")) {
		char how = a && !strcmp(a, "access") ? 'A' : 'T';
		return run(kHarnCmdCrash, &how, 1, 10);
	}
	if (!strcmp(cmd, "start"))        return start(a);
	if (!strcmp(cmd, "fetch") && a)   return fetch(a, argc > 4 ? argv[4] : NULL);
	if (!strcmp(cmd, "update") && a)  return update(a, 300);
	return usage();
}
