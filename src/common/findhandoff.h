/* os9lives -- locate the driver's published frame handoff from the OT fragment
 *
 * The mirror of findlog.h, for the structure that carries frames rather than
 * log lines. The NDRV publishes a BcmHandoff on its device node; the Open
 * Transport module finds it here and registers its notify hook into it.
 *
 * WHY THE VALIDATION IS STRICTER THAN THE LOG'S
 * --------------------------------------------
 * A wrong log pointer scribbles text into somebody else's memory, which is bad.
 * A wrong handoff pointer gets Ethernet frames memcpy'd into it at interrupt
 * level, and its `notify` field called as a function pointer. So this checks
 * the magic AND the version before returning anything, and a mismatch returns
 * NULL rather than being repaired -- there is no version negotiation here and a
 * driver that disagrees with us about the layout is one we cannot safely talk
 * to at all.
 */

#ifndef OS9LIVES_FINDHANDOFF_H
#define OS9LIVES_FINDHANDOFF_H

#include "handoff.h"

/* Walk the Name Registry for the published handoff. Returns NULL if there is
 * none, or if what was found is not a handoff we recognise. */
BcmHandoff *FindPublishedHandoff(void);

/* Find the handoff and, if this is the first time, register `notify` into it.
 *
 * Cheap to call repeatedly and safe to call from any entry point that runs at
 * task time -- which is the point, exactly as with AttachToPublishedLog: a
 * fragment does not get to choose which of its entry points OT calls first, and
 * the driver may not have loaded yet when the earliest one runs.
 *
 * MUST NOT be called at interrupt level: it walks the Name Registry. */
BcmHandoff *AttachToPublishedHandoff(BcmHandoffNotify notify, void *notifyCtx);

/* The handoff we attached to, or NULL. For the paths that must not walk the
 * registry -- the put and service routines -- which need the pointer but cannot
 * go looking for it. */
BcmHandoff *AttachedHandoff(void);

/* Withdraw the notify hook. Called when the OT module is being torn down.
 *
 * NOT optional. The hook is a function pointer into this fragment, and the
 * driver calls it from its interrupt handler; leaving it installed across an
 * unload means the next received frame calls into memory that no longer holds
 * our code, at interrupt level, on a system with no memory protection. That is
 * a machine that dies with no log line explaining why, minutes after the thing
 * that caused it. */
void DetachFromPublishedHandoff(void);

#endif /* OS9LIVES_FINDHANDOFF_H */
