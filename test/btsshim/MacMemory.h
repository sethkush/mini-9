/* Host-only shim for src/btserial/btd_side.c; see Gestalt.h here. */
#ifndef OS9LIVES_BTSSHIM_MACMEMORY_H
#define OS9LIVES_BTSSHIM_MACMEMORY_H
#include <stdlib.h>
typedef short OSErr;
typedef char *Ptr;
enum { noErr = 0 };
static inline Ptr NewPtrSysClear(long n) { return (Ptr)calloc(1, (size_t)n); }
static inline void DisposePtr(Ptr p) { free(p); }
#endif
