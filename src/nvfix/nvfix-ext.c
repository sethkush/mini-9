/* os9lives -- Mini NVRAM Fix: a background-only application in the Extensions
 * folder. Mac OS launches it once at startup; it makes Mac OS's own NVRAM saves
 * (Startup Disk, PRAM, Open Firmware settings) stick on the Mac mini G4, then
 * quits. The patch stays in the system heap. What it did goes to
 * Preferences:Mini NVRAM Fix Log. See src/common/nvfix.c. */

#include <stdio.h>
#include <string.h>

#include <Files.h>
#include <Folders.h>
#include <Processes.h>
#include <Gestalt.h>

/* How far it got, for the harness: Gestalt 'nvFx'. */
static void step(long n) { if (ReplaceGestaltValue('nvFx', n) != noErr) (void)NewGestaltValue('nvFx', n); }

#include "../common/nvfix.h"

static void writeLog(const char *line) {
	static const char kText[] = "Mini NVRAM Fix Log";
	unsigned char kName[32];
	short v, ref; long d, n = (long)strlen(line);
	FSSpec spec;
	OSErr err;

	kName[0] = (unsigned char)(sizeof(kText) - 1);
	memcpy(kName + 1, kText, sizeof(kText) - 1);
	if (FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d) != noErr) return;
	err = FSMakeFSSpec(v, d, kName, &spec);
	if (err == fnfErr) err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
	if (err != noErr && err != fnfErr) return;
	if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr) return;
	(void)SetEOF(ref, 0);
	(void)FSWrite(ref, &n, line);
	FSClose(ref);
}

int main(void) {
	char msg[200], line[240];
	OSStatus err;
	step(1);
	writeLog("Mini NVRAM Fix 1.0: starting\r");
	step(2);
	err = NvFixApply(1, msg, sizeof(msg));
	step(err == noErr ? 3 : 1000 + (long)(err < 0 ? -err : err));
	snprintf(line, sizeof(line), "Mini NVRAM Fix 1.0: %s%s\r", msg,
	         err == noErr ? "" : " (Startup Disk will not stick)");
	writeLog(line);
	step(4);
	ExitToShell();
	return 0;
}
