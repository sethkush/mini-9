/* os9lives -- see findhandoff.h */

#include <stddef.h>

#include "findhandoff.h"
#include "findprop.h"
#include "../ndrv/log.h"

static BcmHandoff *gHandoff;

BcmHandoff *FindPublishedHandoff(void) {
	BcmHandoff *h = (BcmHandoff *)FindPublishedPointer(kBcmHandoffProperty);

	if (h == NULL) return NULL;

	/* Validated before it is returned, not after. A caller that got an
	 * unvalidated pointer would have to remember to check, and the one place
	 * that forgot would be the one that stages frames into it. */
	if (h->magic != kBcmHandoffMagic) {
		LogPrintf("handoff: found a property but magic is %08lx, not %08lx"
		          " -- ignoring it\n",
		          (unsigned long)h->magic, (unsigned long)kBcmHandoffMagic);
		return NULL;
	}
	if (h->version != kBcmHandoffVersion) {
		/* No negotiation, deliberately. The two fragments are built from the
		 * same tree and shipped together; a version difference means somebody
		 * installed half an update, and the useful response is to say so and
		 * carry no frames rather than to guess at a layout. */
		LogPrintf("handoff: version %lu, expected %lu -- driver and OT module"
		          " are from different builds\n",
		          (unsigned long)h->version, (unsigned long)kBcmHandoffVersion);
		return NULL;
	}
	return h;
}

BcmHandoff *AttachToPublishedHandoff(BcmHandoffNotify notify, void *notifyCtx) {
	if (gHandoff != NULL) return gHandoff;

	gHandoff = FindPublishedHandoff();
	if (gHandoff == NULL) return NULL;

	/* The notify hook is what makes this a two-way arrangement rather than a
	 * buffer the driver writes into and nobody reads. Registered last, after
	 * everything else about the handoff has been accepted: the driver calls it
	 * at interrupt level the moment it is non-NULL, so it must not become
	 * visible before we are ready to be called. */
	gHandoff->notifyCtx = notifyCtx;
	gHandoff->notify = notify;

	LogPrintf("handoff: attached at %p (mac %s, link %s)\n", (void *)gHandoff,
	          gHandoff->haveAddress ? "known" : "unknown",
	          gHandoff->linkUp ? "up" : "down");
	return gHandoff;
}

BcmHandoff *AttachedHandoff(void) {
	return gHandoff;
}

void DetachFromPublishedHandoff(void) {
	if (gHandoff == NULL) return;

	/* The function pointer goes first and the context second -- the exact
	 * reverse of the order they were installed in, and for the same reason.
	 * The driver tests `notify` before calling it, so clearing that first
	 * closes the window; clearing the context first would leave a live hook
	 * with a NULL argument for as long as the two stores take. */
	gHandoff->notify = NULL;
	gHandoff->notifyCtx = NULL;

	LogPrintf("handoff: detached -- staged=%lu delivered=%lu dropped=%lu\n",
	          (unsigned long)gHandoff->rxStaged,
	          (unsigned long)gHandoff->rxDelivered,
	          (unsigned long)gHandoff->rxDropped);
	LogPrintf("handoff: mgmt staged=%lu delivered=%lu dropped=%lu oversize=%lu\n",
	          (unsigned long)gHandoff->mgmtStaged,
	          (unsigned long)gHandoff->mgmtDelivered,
	          (unsigned long)gHandoff->mgmtDropped,
	          (unsigned long)gHandoff->mgmtOversize);
	gHandoff = NULL;
}
