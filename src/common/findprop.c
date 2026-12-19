/* os9lives -- see findprop.h */

#include <stddef.h>

#include <NameRegistry.h>

#include "findprop.h"

void *FindPublishedPointer(const char *property) {
	RegEntryIter iter;
	RegEntryID entry;
	Boolean done = false;
	void *found = NULL;

	if (property == NULL) return NULL;
	if (RegistryEntryIterateCreate(&iter) != noErr) return NULL;

	while (found == NULL &&
	       RegistryEntryIterate(&iter, kRegIterContinue, &entry, &done) == noErr &&
	       !done) {
		void *p = NULL;
		RegPropertyValueSize size = (RegPropertyValueSize)sizeof(p);

		/* Both conditions matter. RegistryPropertyGet succeeding says the
		 * property exists; the size comparison says it holds exactly a pointer
		 * and not something else that happens to share the name. */
		if (RegistryPropertyGet(&entry, property, &p, &size) == noErr &&
		    size == sizeof(p)) {
			found = p;
		}
	}

	RegistryEntryIterateDispose(&iter);
	return found;
}
