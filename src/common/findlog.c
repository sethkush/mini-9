/* os9lives -- see findlog.h */

#include <stddef.h>

#include "findlog.h"
#include "findprop.h"

LogRing *FindPublishedLog(void) {
	/* The registry walk itself is shared with the frame handoff; see
	 * findprop.h. What stays here is the only part that is about the log:
	 * which property name to look for, and the type it comes back as. */
	return (LogRing *)FindPublishedPointer(kLogProperty);
}

void AttachToPublishedLog(void) {
	static int attached;
	LogRing *ring;

	if (attached) return;

	ring = FindPublishedLog();
	if (ring != NULL) {
		/* LogAttach validates the pointer itself and falls back to our own ring
		 * if it is not a real one, so a stale property cannot hurt us here. */
		LogAttach(ring);
		attached = 1;
	}
}
