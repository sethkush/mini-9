/* Minimal host-only shim so src/ndrv/log.c can be compiled and exercised
 * natively. Layouts here are NOT ABI-accurate and must never be used for
 * anything but running the logic tests in test/test_log.c. */
#ifndef OS9LIVES_HOSTSHIM_NAMEREGISTRY_H
#define OS9LIVES_HOSTSHIM_NAMEREGISTRY_H
typedef struct RegEntryID { unsigned long contents[4]; } RegEntryID;
typedef unsigned long RegPropertyValueSize;
extern int gShimPropertyCreated;
extern void *gShimPropertyValue;
static inline int RegistryPropertyCreate(RegEntryID *e, const char *n,
                                         const void *v, RegPropertyValueSize s) {
	(void)e; (void)n; (void)s;
	gShimPropertyCreated++;
	gShimPropertyValue = *(void **)v;
	return 0;
}
#endif
