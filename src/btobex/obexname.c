/*
 * os9lives -- file names and types for received Bluetooth files (see
 * obexname.h). Plain C: runs in the host test and in btd.
 */
#include <string.h>
#include "obexname.h"

#define FOUR(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* What a Mac OS 9.2.2 install opens each with: PictureViewer ('ogle'),
 * QuickTime Player ('TVOD'), SimpleText ('ttxt'), Internet Explorer
 * ('MSIE'), Acrobat Reader ('CARO'), StuffIt Expander ('SITx'), Word and
 * Excel for the Office formats. Internet Config's own table, when there is
 * one, comes first (obexfile.c); this is the fallback. */
static const struct {
	const char *ext;                /* lower case, no dot */
	const char *mime;
	uint32_t type, creator;
} kTypes[] = {
	{ "jpg",  "image/jpeg",       FOUR('J','P','E','G'), FOUR('o','g','l','e') },
	{ "jpeg", "image/pjpeg",      FOUR('J','P','E','G'), FOUR('o','g','l','e') },
	{ "png",  "image/png",        FOUR('P','N','G','f'), FOUR('o','g','l','e') },
	{ "gif",  "image/gif",        FOUR('G','I','F','f'), FOUR('o','g','l','e') },
	{ "tif",  "image/tiff",       FOUR('T','I','F','F'), FOUR('o','g','l','e') },
	{ "tiff", NULL,               FOUR('T','I','F','F'), FOUR('o','g','l','e') },
	{ "bmp",  "image/bmp",        FOUR('B','M','P','f'), FOUR('o','g','l','e') },
	{ "pct",  "image/pict",       FOUR('P','I','C','T'), FOUR('o','g','l','e') },
	{ "pict", NULL,               FOUR('P','I','C','T'), FOUR('o','g','l','e') },
	{ "txt",  "text/plain",       FOUR('T','E','X','T'), FOUR('t','t','x','t') },
	{ "vcf",  "text/x-vcard",     FOUR('T','E','X','T'), FOUR('t','t','x','t') },
	{ "vcs",  "text/x-vcalendar", FOUR('T','E','X','T'), FOUR('t','t','x','t') },
	{ "ics",  "text/calendar",    FOUR('T','E','X','T'), FOUR('t','t','x','t') },
	{ "vnt",  "text/x-vnote",     FOUR('T','E','X','T'), FOUR('t','t','x','t') },
	{ "html", "text/html",        FOUR('T','E','X','T'), FOUR('M','S','I','E') },
	{ "htm",  NULL,               FOUR('T','E','X','T'), FOUR('M','S','I','E') },
	{ "rtf",  "application/rtf",  FOUR('T','E','X','T'), FOUR('M','S','W','D') },
	{ "pdf",  "application/pdf",  FOUR('P','D','F',' '), FOUR('C','A','R','O') },
	{ "mp3",  "audio/mpeg",       FOUR('M','P','G','3'), FOUR('T','V','O','D') },
	{ "wav",  "audio/x-wav",      FOUR('W','A','V','E'), FOUR('T','V','O','D') },
	{ "aif",  "audio/x-aiff",     FOUR('A','I','F','F'), FOUR('T','V','O','D') },
	{ "aiff", NULL,               FOUR('A','I','F','F'), FOUR('T','V','O','D') },
	{ "mid",  "audio/midi",       FOUR('M','i','d','i'), FOUR('T','V','O','D') },
	{ "m4a",  "audio/mp4",        FOUR('M','4','A',' '), FOUR('T','V','O','D') },
	{ "amr",  "audio/amr",        FOUR('a','m','r',' '), FOUR('T','V','O','D') },
	{ "mov",  "video/quicktime",  FOUR('M','o','o','V'), FOUR('T','V','O','D') },
	{ "mp4",  "video/mp4",        FOUR('m','p','g','4'), FOUR('T','V','O','D') },
	{ "3gp",  "video/3gpp",       FOUR('3','g','p','p'), FOUR('T','V','O','D') },
	{ "mpg",  "video/mpeg",       FOUR('M','P','E','G'), FOUR('T','V','O','D') },
	{ "avi",  "video/x-msvideo",  FOUR('V','f','W',' '), FOUR('T','V','O','D') },
	{ "zip",  "application/zip",  FOUR('Z','I','P',' '), FOUR('S','I','T','x') },
	{ "sit",  "application/x-stuffit", FOUR('S','I','T','!'), FOUR('S','I','T','x') },
	{ "hqx",  "application/mac-binhex40", FOUR('T','E','X','T'), FOUR('S','I','T','x') },
	{ "doc",  "application/msword", FOUR('W','8','B','N'), FOUR('M','S','W','D') },
	{ "xls",  "application/vnd.ms-excel", FOUR('X','L','S','8'), FOUR('X','C','E','L') },
};
enum { kNTypes = sizeof(kTypes) / sizeof(kTypes[0]) };

static char Lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static int SameNoCase(const char *a, const char *b) {
	for (; *a && *b; a++, b++) if (Lower(*a) != Lower(*b)) return 0;
	return *a == *b;
}

/* The extension (after the last '.', not counting a leading one), or NULL. */
static const char *Ext(const char *name) {
	const char *dot = strrchr(name, '.');
	return dot && dot != name && dot[1] ? dot + 1 : NULL;
}

int ObexBuiltinType(const char *name, const char *mime, uint32_t *type, uint32_t *creator) {
	const char *ext = name ? Ext(name) : NULL;
	int i;
	if (ext)
		for (i = 0; i < kNTypes; i++)
			if (SameNoCase(ext, kTypes[i].ext)) { *type = kTypes[i].type; *creator = kTypes[i].creator; return 1; }
	if (mime && *mime) {
		for (i = 0; i < kNTypes; i++)
			if (kTypes[i].mime && SameNoCase(mime, kTypes[i].mime)) { *type = kTypes[i].type; *creator = kTypes[i].creator; return 1; }
		if (strncmp(mime, "text/", 5) == 0) { *type = FOUR('T','E','X','T'); *creator = FOUR('t','t','x','t'); return 1; }
	}
	*type = FOUR('?','?','?','?'); *creator = FOUR('?','?','?','?');
	return 0;
}

void ObexHfsName(const char *name, const char *mime, unsigned dup, unsigned char out[kObexHfsMax + 1]) {
	char clean[256], suffix[12];
	const char *ext;
	unsigned n = 0, baseLen, extLen, sufLen = 0, room, i;
	for (; name && *name && n + 1 < sizeof(clean); name++) {
		unsigned char c = (unsigned char)*name;
		if (c < 0x20 || c == 0x7F || c == ':') continue;
		if (c == '.' && n == 0) continue;
		clean[n++] = (char)c;
	}
	clean[n] = 0;
	if (n == 0) {
		strcpy(clean, "Untitled");
		n = 8;
		if (mime && *mime)
			for (i = 0; i < kNTypes; i++)
				if (kTypes[i].mime && SameNoCase(mime, kTypes[i].mime)) {
					clean[n++] = '.';
					strcpy(clean + n, kTypes[i].ext);
					n += (unsigned)strlen(kTypes[i].ext);
					break;
				}
	}
	ext = Ext(clean);
	extLen = ext ? (unsigned)(n - (ext - 1 - clean)) : 0;      /* with the dot */
	if (extLen > 12) extLen = 0;        /* not an extension worth keeping whole */
	baseLen = n - extLen;
	if (dup) {
		unsigned d = dup, k = 0;
		char digits[10];
		do { digits[k++] = (char)('0' + d % 10); d /= 10; } while (d && k < sizeof(digits));
		suffix[sufLen++] = ' ';
		while (k) suffix[sufLen++] = digits[--k];
	}
	room = kObexHfsMax - extLen - sufLen;
	if (baseLen > room) {
		baseLen = room;
		/* no trailing space left by the cut before " 2" or ".jpg" */
		while (baseLen > 1 && clean[baseLen - 1] == ' ') baseLen--;
	}
	memcpy(out + 1, clean, baseLen);
	memcpy(out + 1 + baseLen, suffix, sufLen);
	memcpy(out + 1 + baseLen + sufLen, clean + n - extLen, extLen);
	out[0] = (unsigned char)(baseLen + sufLen + extLen);
}
