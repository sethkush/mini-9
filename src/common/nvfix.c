/* os9lives -- make Mac OS's own NVRAM saves stick on the Mac mini G4.
 * See nvfix.h. Proven 2026-12-12: Mac OS wrote a bank at shutdown through
 * these routines and the mini booted from it.
 *
 * The plugin is loaded from the nvram node (its container at driver-ptr). Its
 * erase-bank routine (code +0x540, r3 = bank offset 0x4000 or 0x6000, the
 * flash at offset - 0x01000000) and write-bank routine (+0x614, r3 = 8 KB
 * source, r4 = bank offset) each get their first five instructions replaced
 * by a jump to nvFlash, copied into the system heap. nvFlash refuses anything
 * but the two NVRAM banks -- never the boot code in the sector below. It runs
 * on the plugin's TOC, so it uses no globals and calls nothing. */

#include <stdio.h>
#include <string.h>

#include <MacMemory.h>
#include <NameRegistry.h>
#include <OSUtils.h>

#include "nvfix.h"

#define NVF_IN(a)     (*(volatile uint8_t *)(a))
#define NVF_OUT(a, v) do { uint32_t t0_; *(volatile uint8_t *)(a) = (v); \
	__asm__ volatile("eieio; sync"); __asm__ volatile("mftb %0" : "=r"(t0_)); \
	for (;;) { uint32_t t1_; __asm__ volatile("mftb %0" : "=r"(t1_)); if (t1_ - t0_ > 200) break; } } while (0)

__attribute__((noinline, used)) static long nvFlash(uint32_t a, uint32_t b, uint32_t mode) {
	uint32_t off = mode == 1 ? a : b, base, i, t0, t1;
	const uint8_t *src = (const uint8_t *)a;
	uint8_t x, y;
	if (off != 0x4000UL && off != 0x6000UL) return -50;
	base = off - 0x01000000UL;                   /* 0xFF004000 or 0xFF006000 */
	if (mode == 1) {
		NVF_OUT(base + 0x555, 0xAA); NVF_OUT(base + 0x2AA, 0x55);
		NVF_OUT(base + 0x555, 0x80); NVF_OUT(base + 0x555, 0xAA);
		NVF_OUT(base + 0x2AA, 0x55); NVF_OUT(base, 0x30);
		__asm__ volatile("mftb %0" : "=r"(t0));
		do {
			x = NVF_IN(base); __asm__ volatile("eieio");
			y = NVF_IN(base); __asm__ volatile("eieio");
			__asm__ volatile("mftb %0" : "=r"(t1));
		} while (x != y && t1 - t0 < 250000000UL);
		NVF_OUT(base, 0xF0);
		for (i = 0; i < 0x2000UL; i++) if (NVF_IN(base + i) != 0xFF) return -84;
		return 0;
	}
	if (mode != 2) return -50;
	for (i = 0; i < 0x2000UL; i++) {
		if (src[i] == 0xFF) continue;
		NVF_OUT(base + 0x555, 0xAA); NVF_OUT(base + 0x2AA, 0x55);
		NVF_OUT(base + 0x555, 0xA0);
		*(volatile uint8_t *)(base + i) = src[i]; __asm__ volatile("eieio; sync");
		__asm__ volatile("mftb %0" : "=r"(t0));
		do {
			x = NVF_IN(base); __asm__ volatile("eieio");
			y = NVF_IN(base); __asm__ volatile("eieio");
			__asm__ volatile("mftb %0" : "=r"(t1));
		} while (x != y && t1 - t0 < 25000000UL);
		if (x != y) break;
	}
	NVF_OUT(base, 0xF0);
	for (i = 0; i < 0x2000UL; i++) if (NVF_IN(base + i) != src[i]) return -84;
	return 0;
}
__attribute__((noinline, used)) static void nvFlashEnd(void) { __asm__ volatile("nop"); }

static const uint8_t kNvEraseOrig[20] = { 0x7c,0x08,0x02,0xa6,0xbf,0x61,0xff,0xec,0x90,0x01,0x00,0x08,0x94,0x21,0xff,0xb0,0x7c,0x7f,0x1b,0x78 };
static const uint8_t kNvWriteOrig[20] = { 0x7c,0x08,0x02,0xa6,0xbf,0x61,0xff,0xec,0x90,0x01,0x00,0x08,0x94,0x21,0xff,0xb0,0x7c,0x9d,0x23,0x78 };

static void nvJump(uint8_t *at, uint32_t to, uint32_t mode) {
	uint32_t w[5];
	w[0] = 0x3D800000UL | (to >> 16);            /* lis r12,hi */
	w[1] = 0x618C0000UL | (to & 0xFFFF);         /* ori r12,r12,lo */
	w[2] = 0x7D8903A6UL;                         /* mtctr r12 */
	w[3] = 0x38A00000UL | mode;                  /* li r5,mode */
	w[4] = 0x4E800420UL;                         /* bctr */
	BlockMoveData(w, at, sizeof(w));
	MakeDataExecutable(at, sizeof(w));
}


static uint32_t get32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Our own jump, as nvJump writes it, to mode 1 (erase). */
static int isOurJump(const uint8_t *at, uint32_t *to) {
	uint32_t w0 = get32(at), w1 = get32(at + 4);
	if ((w0 & 0xFFFF0000UL) != 0x3D800000UL || (w1 & 0xFFFF0000UL) != 0x618C0000UL ||
	    get32(at + 8) != 0x7D8903A6UL || get32(at + 12) != 0x38A00001UL ||
	    get32(at + 16) != 0x4E800420UL) return 0;
	*to = (w0 << 16) | (w1 & 0xFFFF);
	return 1;
}

OSStatus NvFixCode(const uint8_t **code, uint32_t *len) {
	const uint8_t *from = *(const uint8_t **)(void *)nvFlash;   /* via the TVectors */
	const uint8_t *to   = *(const uint8_t **)(void *)nvFlashEnd;
	if (to <= from || to - from > 4096) return paramErr;
	*code = from;
	*len = (uint32_t)(to - from);
	return noErr;
}

OSStatus NvFixApply(int write, char *msg, unsigned long cap) {
	RegEntryID e;
	uint32_t ptr = 0, to, len;
	RegPropertyValueSize size = 4;
	const uint8_t *from;
	uint8_t *code, *copy;
	OSStatus err;

	err = RegistryCStrEntryLookup(NULL, "Devices:device-tree:nvram", &e);
	if (err == noErr) { err = RegistryPropertyGet(&e, "driver-ptr", &ptr, &size); RegistryEntryIDDispose(&e); }
	if (err != noErr || ptr == 0) { snprintf(msg, cap, "no driver-ptr on the nvram node"); return err ? err : paramErr; }
	if (memcmp((void *)ptr, "Joy!peffpwpc", 12) != 0 || get32((uint8_t *)ptr + 16) != 0xB99AEFC2UL) {
		snprintf(msg, cap, "the NVRAM plugin at %08lx is not the mini's Core99 plugin; left alone", (unsigned long)ptr);
		return paramErr;
	}
	code = (uint8_t *)ptr + 0x80;
	if (isOurJump(code + 0x540, &to)) {
		snprintf(msg, cap, "already patched; the AMD routine is at %08lx", (unsigned long)to);
		return noErr;
	}
	if (memcmp(code + 0x540, kNvEraseOrig, 20) != 0 || memcmp(code + 0x614, kNvWriteOrig, 20) != 0) {
		snprintf(msg, cap, "the plugin's flash routines are not the ones expected; left alone");
		return paramErr;
	}
	err = NvFixCode(&from, &len);
	if (err != noErr) { snprintf(msg, cap, "cannot measure the AMD routine"); return err; }
	if (!write) {
		snprintf(msg, cap, "plugin at %08lx checked; the AMD routine is %lu bytes", (unsigned long)ptr, (unsigned long)len);
		return noErr;
	}
	copy = (uint8_t *)NewPtrSys((Size)len);
	if (!copy) { snprintf(msg, cap, "no room in the system heap"); return MemError(); }
	BlockMoveData(from, copy, len);
	MakeDataExecutable(copy, len);
	nvJump(code + 0x540, (uint32_t)copy, 1);
	nvJump(code + 0x614, (uint32_t)copy, 2);
	snprintf(msg, cap, "patched: NVRAM erase and write go to the AMD routine at %08lx", (unsigned long)copy);
	return noErr;
}
