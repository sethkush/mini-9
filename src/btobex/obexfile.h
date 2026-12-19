/*
 * os9lives -- the Mac side of Bluetooth File Exchange: the task-level file
 * hooks for the OBEX server (obex.h).
 *
 * A received file goes in the startup disk's Desktop Folder (FindFolder
 * kDesktopFolderType), named as the sender named it (":" removed, cut to 31
 * characters keeping the extension, " 1", " 2"... before the extension if
 * the name is taken), typed by Internet Config's extension mapping
 * (ICMapFilename, InternetConfigLib loaded at run time: a Mac without it
 * still works) or else a built-in table. When it is complete a Notification
 * Manager note names it; a file that is aborted or fails is deleted.
 *
 * Use:
 *     ObexHooks h;
 *     memset(&h, 0, sizeof(h));
 *     h.send = MySend; h.log = Log;           (stack level: obex.h)
 *     ObexFileHooks(&h, Log);                 (fills ref, begin, data, end, abort)
 *     ObexInit(&gObex, &h);
 * and at quit, after the transport is closed and ObexDrain has run:
 *     ObexFileQuit();
 *
 * All of this runs at task level only (from ObexDrain).
 */
#ifndef BTOBEX_OBEXFILE_H
#define BTOBEX_OBEXFILE_H

#include "obex.h"

/* log may be NULL. It is called at task level only. */
void ObexFileHooks(ObexHooks *h, void (*log)(const char *fmt, ...));
void ObexFileQuit(void);

#endif
