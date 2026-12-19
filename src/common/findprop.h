/* os9lives -- find a pointer published on somebody's Name Registry node
 *
 * Three fragments now share structures this way: the log ring, and (as of the
 * frame handoff) the staging ring between the driver and the DLPI provider.
 * The mechanism is identical in both cases -- walk every registry entry looking
 * for a named property whose value is a pointer -- so it is written once here
 * rather than twice with the second copy diverging quietly.
 *
 * WHY A POINTER AND NOT THE STRUCTURE
 * ----------------------------------
 * The property value is the ADDRESS of the shared object, four bytes on 32-bit
 * PowerPC, not a copy of it. A copy would defeat the entire purpose: the two
 * fragments must see the same memory, because that is the only thing they
 * share. Publishing sizeof(the struct) instead of sizeof(a pointer) is the
 * obvious slip here, and it would produce a registry entry that looks right and
 * a consumer that reads a snapshot frozen at publication time.
 *
 * Kept out of log.c and out of handoff.c on purpose: both of those are compiled
 * into the host test build, which has no Name Registry to walk.
 */

#ifndef OS9LIVES_FINDPROP_H
#define OS9LIVES_FINDPROP_H

/* Walk the Name Registry for a property holding a single pointer. Returns NULL
 * if no entry carries one.
 *
 * The size check is not a formality. Any property can carry any bytes, and a
 * name collision with something that is not a pointer would otherwise hand the
 * caller four bytes of a longer value reinterpreted as an address -- which on a
 * system with no memory protection is the worst available outcome. A caller
 * must still validate what it finds (a magic number); this only guarantees that
 * the property was the right shape. */
void *FindPublishedPointer(const char *property);

#endif /* OS9LIVES_FINDPROP_H */
