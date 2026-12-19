/* os9lives -- Bluetooth PAN: where the OT module finds its log and its frames
 *
 * The WiFi port's OT module finds both on its card's Name Registry node,
 * published by the driver. The Bluetooth PAN port has no node and no driver
 * loaded before Open Transport: its frames come from the Bluetooth host
 * (src/btd), an application that starts after OT has scanned its ports and
 * perhaps opened ours. So both are Gestalt values here, and whichever side
 * comes first makes them: the scanner or the module (the log), the module or
 * the host (the handoff). System heap, never freed: the other side may hold
 * the pointer for as long as the machine is up.
 *
 * The same functions as src/common/findlog.c and findhandoff.c, so otmodule.c
 * and dlpi.c build unchanged against them. Task time only: Gestalt and the
 * Memory Manager. */

#include <string.h>
#include <Gestalt.h>
#include <MacMemory.h>

#include "../common/findhandoff.h"
#include "../common/findlog.h"
#include "../ndrv/log.h"
#include "btpan.h"

static void *GetOrMake(OSType sel, long size, int *made) {
	long v = 0;
	Ptr p;
	*made = 0;
	if (Gestalt(sel, &v) == noErr && v) return (void *)v;
	p = NewPtrSysClear(size);
	if (p == NULL) return NULL;
	if (NewGestaltValue(sel, (long)p) != noErr) { DisposePtr(p); return NULL; }
	*made = 1;
	return p;
}

LogRing *FindPublishedLog(void) {
	int made;
	LogRing *r = (LogRing *)GetOrMake(kPanLogSelector, sizeof(LogRing), &made);
	if (r && made) { r->magic = kLogMagic; r->size = kLogBufSize; }
	return r;
}

void AttachToPublishedLog(void) {
	static int attached;
	LogRing *r;
	if (attached) return;
	r = FindPublishedLog();
	if (r != NULL) { LogAttach(r); attached = 1; }
}

static BcmHandoff *gHandoff;

BcmHandoff *FindPublishedHandoff(void) {
	int made;
	BcmHandoff *h = (BcmHandoff *)GetOrMake(kPanHandoffSelector, sizeof(BcmHandoff), &made);
	if (h == NULL) return NULL;
	if (made) BcmHandoffInit(h);
	if (h->magic != kBcmHandoffMagic || h->version != kBcmHandoffVersion) {
		LogPrintf("pan: handoff at %p is not ours (magic %08lx version %lu)\n", (void *)h,
		          (unsigned long)h->magic, (unsigned long)h->version);
		return NULL;
	}
	return h;
}

BcmHandoff *AttachToPublishedHandoff(BcmHandoffNotify notify, void *notifyCtx) {
	if (gHandoff != NULL) return gHandoff;
	gHandoff = FindPublishedHandoff();
	if (gHandoff == NULL) return NULL;
	gHandoff->notifyCtx = notifyCtx;
	gHandoff->notify = notify;
	LogPrintf("pan: attached to the handoff at %p (host %s, link %s)\n", (void *)gHandoff,
	          gHandoff->transmit ? "there" : "not yet", gHandoff->linkUp ? "up" : "down");
	return gHandoff;
}

BcmHandoff *AttachedHandoff(void) {
	return gHandoff;
}

void DetachFromPublishedHandoff(void) {
	if (gHandoff == NULL) return;
	gHandoff->notify = NULL;
	gHandoff->notifyCtx = NULL;
	LogPrintf("pan: detached -- staged %lu, delivered %lu, dropped %lu\n",
	          (unsigned long)gHandoff->rxStaged, (unsigned long)gHandoff->rxDelivered,
	          (unsigned long)gHandoff->rxDropped);
	gHandoff = NULL;
}
