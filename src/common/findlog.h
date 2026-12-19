/* os9lives -- locate the driver's published log ring from another fragment
 *
 * The project is now three code fragments (driver, OT module, port scanner),
 * each with its own copy of log.c and therefore its own ring. Only the driver
 * publishes one, as the "os9lives-log" property on its device node; the other
 * two find it through here and LogAttach to it, so there is a single transcript
 * in real order rather than three partial ones nobody can interleave.
 *
 * Kept out of log.c on purpose: log.c is compiled into the host test build,
 * which has no Name Registry to walk.
 */

#ifndef OS9LIVES_FINDLOG_H
#define OS9LIVES_FINDLOG_H

#include "../ndrv/log.h"

/* Walk the Name Registry for a published ring. Returns NULL if none exists --
 * which usually means the driver did not load, and is worth logging rather
 * than treating as an error. */
LogRing *FindPublishedLog(void);

/* Attach to the published ring if there is one and we have not already. Cheap
 * enough to call at the top of every entry point, which is the point: a
 * fragment does not get to choose which of its entry points runs first. */
void AttachToPublishedLog(void);

#endif /* OS9LIVES_FINDLOG_H */
