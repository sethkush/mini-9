/* Host-only shim so src/btserial/btd_side.c can be exercised natively by
 * test/test_btsring.c: one Gestalt selector, kept in a variable the test can
 * read and clear. Not ABI-accurate; never for anything but the host test. */
#ifndef OS9LIVES_BTSSHIM_GESTALT_H
#define OS9LIVES_BTSSHIM_GESTALT_H
#include "MacMemory.h"
extern long gShimGestaltValue;
extern int gShimGestaltSet;
static inline OSErr Gestalt(unsigned long sel, long *v) {
	(void)sel;
	if (!gShimGestaltSet) return -5551;      /* gestaltUndefSelectorErr */
	*v = gShimGestaltValue;
	return noErr;
}
static inline OSErr NewGestaltValue(unsigned long sel, long v) {
	(void)sel;
	if (gShimGestaltSet) return -5552;       /* gestaltDupSelectorErr */
	gShimGestaltValue = v;
	gShimGestaltSet = 1;
	return noErr;
}
#endif
