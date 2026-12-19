/* os9lives -- make Mac OS's own NVRAM saves stick on the Mac mini G4.
 *
 * The mini's NVRAM is an AMD Am29LV008BB; the Core99 NVRAM plugin Open
 * Firmware hands Mac OS erases and programs it with Sharp/Intel commands,
 * which the chip ignores. NvFixApply points the plugin's erase-bank and
 * write-bank routines at AMD ones. Used by the harness and by the
 * Mini NVRAM Fix extension. */

#ifndef OS9LIVES_NVFIX_H
#define OS9LIVES_NVFIX_H

#include <MacTypes.h>
#include <stdint.h>

/* Check the plugin and, if write, patch it. msg says what happened (also on
 * success: "patched ...", "already patched ...", "checked ..."). */
OSStatus NvFixApply(int write, char *msg, unsigned long cap);

/* The AMD routine's code, as it would be copied. */
OSStatus NvFixCode(const uint8_t **code, uint32_t *len);

#endif
