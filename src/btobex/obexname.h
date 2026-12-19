/*
 * os9lives -- file names and types for received Bluetooth files: the pure
 * part of obexfile.c, so the host test can run it.
 */
#ifndef BTOBEX_OBEXNAME_H
#define BTOBEX_OBEXNAME_H

#include <stdint.h>

enum { kObexHfsMax = 31 };

/* The name to try for a received file, as a Pascal string (out[0] = length,
 * at most 31): 'name' (Mac Roman, from the sender) with ':' and control
 * characters removed and leading periods dropped (the Finder refuses them),
 * "Untitled" (plus an extension for the MIME type, if known) when nothing is
 * left; for dup > 0, " <dup>" goes before the extension, as the Finder does.
 * Too long, the name loses characters from the end of its base, keeping the
 * extension (".jpg") whole. */
void ObexHfsName(const char *name, const char *mime, unsigned dup, unsigned char out[kObexHfsMax + 1]);

/* Type and creator from the built-in table, by the name's extension, then
 * by the MIME type. Returns 0 (and '????' '????') when neither is known;
 * any text/ type is 'TEXT' 'ttxt'. */
int ObexBuiltinType(const char *name, const char *mime, uint32_t *type, uint32_t *creator);

#endif
