/*
 * os9lives -- make Mac OS 9's sleep work on the Mac mini G4 (Intrepid, 7447A).
 *
 * OS 9's sleep code predates the mini and assumes a KeyLargo Mac with a
 * 7450/7455. On the mini a real sleep hangs, in several places, each found on
 * the real machine (2026-12-15) and each fixed here at run time:
 *
 *  1. The power plugin (ROM parcel via-pmu-99) turns the I/O chip off with
 *     KeyLargo's FCR bits, which on Intrepid stop the PLLs it still needs.
 *     Its TurnOffKeyLargoIO is patched to clear what Linux's
 *     intrepid_shutdown clears, and nothing else.
 *  2. (none: the CPU plugin takes the 7447A for a 7455 with an L3 cache,
 *     but sleeps and wakes fine regardless.)
 *  3. Intrepid's own USB controller (usb@1a) is the only one marked
 *     power-managed, and at sleep it gates its clock ('usb2') through the
 *     power plugin, which hangs the machine. It is made to sleep like the
 *     other two (bus suspend).
 *  4. The NEC USB 2.0 controller's OHCI functions lose their PCI
 *     configuration in a real sleep and the ROM does not restore it, so their
 *     driver's first register access at wake hangs. Their power handlers are
 *     wrapped: the config header is saved at sleep and written back at wake,
 *     before their driver runs.
 *  5. FCR5 (VIA/SCC clock sources), Intrepid-only, is not in the power
 *     plugin's save list; it is saved around the CPU sleep and written back
 *     as soon as the CPU is awake, as Linux does.
 *  6. ATI's driver leaves the Radeon's interrupt enables at 0 after wake, so
 *     the pointer stops moving; they are saved and written back.
 *  7. Keyboard wake: the NEC controllers are armed for USB remote wakeup
 *     (suspend with RWE, PME enabled, D3) as Mac OS X does.
 *  8. Wake on LAN: the GMAC's magic-packet matcher is armed after Apple's
 *     Ethernet driver has put it to sleep, as Mac OS X does.
 *  9. Bluetooth wake (on): the module is on Intrepid's own USB controller (usb@1a,
 *     "usb2u248": bus 2), whose ports wake the Mac through FCR3's
 *     KL3_IT_PORT_WAKEUP_ENABLE / RESUME_WAKE_EN bits, as Linux's
 *     core99_usb_enable sets them when the cell goes to sleep. They are set
 *     just before the CPU sleeps and FCR3 is put back as it was right after.
 * 10. ATI's display driver skips its own sleep if the panel was already
 *     turned off, and then hangs the next wake; its test is fixed, see
 *     AtiSleepFix.
 *
 * SleepFixApply runs at our card's sleep demand, the first device sleep the
 * Power Manager sends (it sleeps its list in reverse), so everything above is
 * in place before any of it is needed. Each step finds its target by
 * signature and changes nothing unless every word is what it expects; it is
 * safe to run at every sleep. Nothing here runs on another machine.
 */
#include <stdint.h>
#include <Devices.h>
#include <DriverServices.h>
#include <NameRegistry.h>
#include <PCI.h>
#include <Power.h>
#include <Gestalt.h>
#include "log.h"
#include "sleepfix.h"

typedef OSStatus (*PwrFn)(UInt32 msg, void *param, UInt32 refCon, RegEntryID *reg);
typedef OSStatus (*CpuFn)(UInt32 sel, UInt32 a1, UInt32 a2, UInt32 a3, UInt32 a4);

static UInt32 MemTop(void) { return *(volatile UInt32 *)0x108; }
static int RamPtr(UInt32 a) { return a >= 0x3000 && a < MemTop() - 4 && !(a & 3); }
static int CodePtr(UInt32 a) { return RamPtr(a) || (a >= 0xFFC00000 && !(a & 3)); }

static int Same(const void *a, const void *b, unsigned n) {
	const UInt8 *x = a, *y = b;
	while (n--) if (*x++ != *y++) return 0;
	return 1;
}

static void Flush(UInt32 a, UInt32 len) {
	UInt32 p;
	for (p = a & ~31u; p < a + len; p += 32)
		__asm__ volatile ("dcbst 0,%0\n\tsync\n\ticbi 0,%0" : : "r"(p) : "memory");
	__asm__ volatile ("sync\n\tisync");
}

/* ---- is this the machine ---------------------------------------------- */

static int IsMiniLike(void) {
	UInt32 id = 0;
	long cput = 0;
	RegEntryID e;
	RegPropertyValueSize sz = sizeof(id);
	/* Not mfpvr: it is privileged, and power handlers run in user mode.
	 * OS 9 calls the 7447A a 7455 ('cput' 0x111), the very mistake the CPU
	 * plugin fix below is about. */
	if (Gestalt(gestaltNativeCPUtype, &cput) != noErr || cput != 0x111) return 0;      /* gestaltCPUApollo, the 7455 */
	RegistryEntryIDInit(&e);
	if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:mac-io", &e) != noErr) return 0;
	if (RegistryPropertyGet(&e, "device-id", &id, &sz) != noErr) id = 0;
	RegistryEntryIDDispose(&e);
	return id == 0x3e;                                         /* Intrepid */
}

/* ---- 1. the power plugin's I/O shutdown ------------------------------- */

static const struct { UInt16 off; UInt32 was, now; } kIntrepid[] = {
	{ 0x19bc, 0x3ca010cc, 0x38a00000 },   /* FCR0 set 0x10CC0000 -> 0      */
	{ 0x19d0, 0x3fac0114, 0x3ba00070 },   /* FCR0 clear 0x01138070 -> 0x70 */
	{ 0x19d8, 0x3b601000, 0x3b600000 },   /* MBCR set 0x1000 -> 0          */
	{ 0x19e4, 0x3980346a, 0x39803400 },   /* FCR1 clear 0x2D9A346A ...     */
	{ 0x19ec, 0x3f0c2d9a, 0x3f0c009a },   /*   ... -> 0x009A3400           */
	{ 0x1a48, 0x3860346a, 0x38603400 },   /* (other model) 0x6D9A346A ...  */
	{ 0x1a4c, 0x3c636d9a, 0x3c63009a },   /*   ... -> 0x009A3400           */
	{ 0x1a5c, 0x3f800200, 0x3b800000 },   /* FCR2 set 0x02000000 -> 0      */
	{ 0x1a60, 0x3b600002, 0x3b600000 },   /* FCR2 clear 2 (IOBUS) -> 0     */
	{ 0x1aa0, 0x3920000e, 0x39200000 },   /* FCR3 set PLL shutdowns -> 0   */
	{ 0x1aa8, 0x3920001e, 0x39200000 },
	{ 0x1ac0, 0x61230080, 0x61230000 },
	{ 0x1acc, 0x61230081, 0x61230000 },
	{ 0x1ae0, 0x418a000c, 0x4800000c },   /* always the 0xFF00 path ...    */
	{ 0x1aec, 0x3920ff00, 0x3920f600 },   /*   FCR3 clear -> 0xF600        */
	{ 0x23e8, 0x4bfff4f5, 0x60000000 },   /* leave the AirPort slot's GPIOs */
};

static int FixPowerPluginIO(void) {
	static const UInt32 sig[8] = { 0x7c0802a6, 0x7d800026, 0xbf01ffe0, 0x90010008,
	                               0x91810004, 0x9421ffa0, 0x38800038, 0x90810038 };
	UInt32 a, lim = MemTop() - 0x4000, base = 0, n = 0;
	unsigned i, done = 0;
	for (a = 0x3000; a < lim; a += 4)
		if (*(UInt32 *)a == sig[0] && Same((void *)a, sig, sizeof(sig)) &&
		    (*(UInt32 *)(a + 0x20) == 0x3ca010cc || *(UInt32 *)(a + 0x20) == 0x38a00000)) {
			base = a - 0x199c; n++;
		}
	if (n != 1) return -1;
	for (i = 0; i < sizeof(kIntrepid) / sizeof(kIntrepid[0]); i++) {
		UInt32 w = *(UInt32 *)(base + kIntrepid[i].off);
		if (w != kIntrepid[i].was && w != kIntrepid[i].now) return -2;
	}
	for (i = 0; i < sizeof(kIntrepid) / sizeof(kIntrepid[0]); i++) {
		UInt32 *w = (UInt32 *)(base + kIntrepid[i].off);
		if (*w != kIntrepid[i].now) { *w = kIntrepid[i].now; done++; }
	}
	if (done) Flush(base + 0x199c, 0x23ec - 0x199c);
	return (int)done;
}

/* ---- 3 and 4. the USB controllers' power handlers --------------------- */

enum { kKeepMax = 4 };
/* The OHCI operational registers Apple's driver set up once at startup and
 * never again; the controller forgets them in a real sleep. */
static const UInt8 kOhciRegs[] = { 0x34, 0x40, 0x44, 0x18, 0x20, 0x28, 0x48, 0x4c, 0x10, 0x04 };
enum { kOhciN = sizeof(kOhciRegs) };
static struct { UInt32 entry; PwrFn orig; UInt32 cfg[16]; UInt32 ohci[kOhciN]; int saved; UInt32 pmcsr, pmcsrAtWake, ports[4]; } gKeep[kKeepMax];
static int gKeepN;
UInt32 gSleepFixUsbLost, gSleepFixUsbRestored;   /* counters, for the log */

static UInt32 RdLE(UInt32 a) {
	UInt32 v;
	__asm__ volatile ("lwbrx %0,0,%1\n\teieio" : "=r"(v) : "r"(a) : "memory");
	return v;
}
static void WrLE(UInt32 a, UInt32 v) {
	__asm__ volatile ("stwbrx %0,0,%1\n\teieio" : : "r"(v), "r"(a) : "memory");
}

static void OhciSave(int i) {
	UInt32 bar = gKeep[i].cfg[4] & ~0xfffu;
	unsigned k;
	for (k = 0; k < kOhciN; k++) gKeep[i].ohci[k] = RdLE(bar + kOhciRegs[k]);
}

/* As Linux's ohci_run after a power loss, except that the controller is left
 * suspended for Apple's driver to resume as it would after any sleep. */
static void OhciRestore(int i) {
	UInt32 bar = gKeep[i].cfg[4] & ~0xfffu, ndp, hcca = 0;
	unsigned k, n;
	for (k = 0; k < kOhciN; k++) if (kOhciRegs[k] == 0x18) hcca = gKeep[i].ohci[k];
	if (RdLE(bar + 0x18) == hcca) {                 /* it kept its state */
		/* Kept power (armed for wake): only what UsbArmWake turned off
		 * comes back, the interrupt enables. Apple's driver resumes the bus. */
		for (k = 0; k < kOhciN; k++)
			if (kOhciRegs[k] == 0x10) WrLE(bar + 0x10, gKeep[i].ohci[k] | 0x80000000u);
		return;
	}
	gSleepFixUsbLost++;
	WrLE(bar + 0x08, 1);                            /* HostControllerReset */
	for (n = 0; n < 1000 && (RdLE(bar + 0x08) & 1); n++) { }
	for (k = 0; k < kOhciN; k++) {
		UInt32 v = gKeep[i].ohci[k];
		if (kOhciRegs[k] == 0x04) v = (v & ~0xc0u) | 0xc0;   /* HCFS = Suspend */
		WrLE(bar + kOhciRegs[k], v);
	}
	WrLE(bar + 0x50, 0x10000);                      /* SetGlobalPower */
	ndp = RdLE(bar + 0x48) & 0xff;
	for (n = 0; n < ndp && n < 15; n++) WrLE(bar + 0x54 + 4 * n, 0x100);   /* SetPortPower */
	gSleepFixUsbRestored++;
}


static void SpinMs(UInt32 ms) {
	AbsoluteTime end = AddDurationToAbsolute((Duration)ms * durationMillisecond, UpTime());
	while (AbsoluteToDuration(SubAbsoluteFromAbsolute(end, UpTime())) > 0) { }
}

/* The PCI power-management capability's control/status register, or 0. */
static UInt32 PmcsrOffset(RegEntryID *reg) {
	UInt32 v = 0, ptr, n;
	if (ExpMgrConfigReadLong(reg, (LogicalAddress)0x04, &v) != noErr || !(v & 0x00100000)) return 0;
	if (ExpMgrConfigReadLong(reg, (LogicalAddress)0x34, &v) != noErr) return 0;
	for (ptr = v & 0xfc, n = 0; ptr >= 0x40 && n < 16; n++) {
		if (ExpMgrConfigReadLong(reg, (LogicalAddress)ptr, &v) != noErr) return 0;
		if ((v & 0xff) == 1) return ptr + 4;
		ptr = (v >> 8) & 0xfc;
	}
	return 0;
}

static UInt32 gUsbWakeArmed, gUsbResumeSeen;
/* How far to arm USB wake at sleep: 0 not at all, 1 the controller's
 * remote wakeup (root hub and HcControl), 2 also PCI PME and D3. Read at
 * every sleep; its address is in the log, for the harness to change. */
static volatile UInt32 gUsbArmLevel = 2;

/* Arm USB remote wakeup as Mac OS X does for these controllers (Apple's
 * IOUSBFamily SuspendUSBBus, IOPCIFamily for "sleep-power-state" D3cold):
 * root hub remote wakeup on, the controller suspended with RemoteWakeup
 * Enable/Connected, its interrupts off, then PME enabled and D3. A key on a
 * keyboard at these ports then raises PME#, which wakes the mini. */
static void UsbArmWake(int i, RegEntryID *reg) {
	UInt32 bar = gKeep[i].cfg[4] & ~0xfffu, pm = PmcsrOffset(reg), v = 0;
	gKeep[i].pmcsr = 0;
	if (gUsbArmLevel < 1) return;
	WrLE(bar + 0x04, RdLE(bar + 0x04) & ~0x3cu);     /* lists and periodic off */
	SpinMs(1);
	WrLE(bar + 0x50, 0x8000);                       /* SetRemoteWakeupEnable */
	WrLE(bar + 0x04, 0x6c0);                        /* Suspend, RWC, RWE */
	SpinMs(3);
	WrLE(bar + 0x14, 0x80000000);                   /* MasterInterruptEnable off */
	gUsbWakeArmed++;
	if (gUsbArmLevel < 2) return;
	gKeep[i].pmcsr = pm;
	if (pm && ExpMgrConfigReadLong(reg, (LogicalAddress)pm, &v) == noErr) {
		ExpMgrConfigWriteLong(reg, (LogicalAddress)pm, (v & 0xffff0000u) | 0x8103);   /* PME status clear, PME_En, D3 */
	}
}

static void UsbBackToD0(int i, RegEntryID *reg) {
	UInt32 pm = gKeep[i].pmcsr, v = 0, bar = gKeep[i].cfg[4] & ~0xfffu;
	if (!pm) return;
	if (ExpMgrConfigReadLong(reg, (LogicalAddress)pm, &v) == noErr) {
		gKeep[i].pmcsrAtWake = v;
		ExpMgrConfigWriteLong(reg, (LogicalAddress)pm, (v & 0xffff0000u) | 0x8000);    /* D0, PME status clear */
		SpinMs(10);
	}
	(void)bar;
}

static OSStatus UsbKeepHandler(UInt32 msg, void *param, UInt32 refCon, RegEntryID *reg) {
	UInt32 entry = (UInt32)reg - 0x14;
	OSStatus r;
	int i, o;
	for (i = 0; i < gKeepN; i++) if (gKeep[i].entry == entry) break;
	if (i == gKeepN) return kPowerMgtMessageNotHandled;
	if (msg == kSleepWakeUp && gKeep[i].saved) {
		UsbBackToD0(i, reg);
		/* No register access before this: a controller that lost power has
		 * no BAR and no memory decode, and a read would hang the machine. */
		for (o = 15; o >= 1; o--)      /* not 8 (class, read-only); command last */
			if (o != 2) ExpMgrConfigWriteLong(reg, (LogicalAddress)(o * 4), gKeep[i].cfg[o]);
		if (RdLE((gKeep[i].cfg[4] & ~0xfffu) + 0x0c) & 0x40) gUsbResumeSeen++;   /* ResumeDetected */
		for (o = 0; o < 4; o++) gKeep[i].ports[o] = RdLE((gKeep[i].cfg[4] & ~0xfffu) + 0x54 + 4 * o);
		OhciRestore(i);
		gKeep[i].saved = 0;
	}
	r = gKeep[i].orig(msg, param, refCon, reg);
	if (msg == kSleepDemand) {
		for (o = 0; o < 16; o++) ExpMgrConfigReadLong(reg, (LogicalAddress)(o * 4), &gKeep[i].cfg[o]);
		OhciSave(i);
		gKeep[i].saved = 1;
		UsbArmWake(i, reg);
	}
	return r;
}

/* Bus 2 (usb@1a, Apple's OHCI in Intrepid, the Bluetooth module's): its
 * registers at wake, before and after Apple's driver wakes it, for the
 * log. Read only when the Bluetooth wake bits are on: then the cell clock
 * was turned back on at wake (CpuSleepWrap) and the reads are safe. */
static struct { UInt32 entry; PwrFn orig; UInt32 bar; UInt32 pre[5], post[5]; int seen, armed; } gBus2;
static volatile UInt32 gBus2WakeBits = 0x000F0000u;   /* port 5, the Bluetooth module (on since 2026-12-17) */
static void Bus2Regs(UInt32 *r) {
	r[0] = RdLE(gBus2.bar + 0x04);   /* HcControl */
	r[1] = RdLE(gBus2.bar + 0x0c);   /* HcInterruptStatus */
	r[2] = RdLE(gBus2.bar + 0x10);   /* HcInterruptEnable */
	r[3] = RdLE(gBus2.bar + 0x54);   /* port 1 */
	r[4] = RdLE(gBus2.bar + 0x58);   /* port 2 */
}
static OSStatus Bus2Handler(UInt32 msg, void *param, UInt32 refCon, RegEntryID *reg) {
	OSStatus r;
	Boolean look = msg == kSleepWakeUp && gBus2.armed && gBus2.bar;
	if (look) {
		Bus2Regs(gBus2.pre); gBus2.seen = 0;
		/* As for the NEC controllers (OhciRestore): a resume seen while
		 * asleep cleared, then the interrupts back on, so the first one
		 * Apple's driver sees is not a resume it was not ready for. */
		if (gBus2.pre[1] & 0x08) WrLE(gBus2.bar + 0x0c, 0x08);   /* RD */
		WrLE(gBus2.bar + 0x10, 0x80000000u);                       /* MIE on */
		gBus2.armed = 0;
	}
	r = gBus2.orig(msg, param, refCon, reg);
	if (look) { Bus2Regs(gBus2.post); gBus2.seen = 1; }
	if (msg == kSleepDemand) {
		UInt32 b = 0;
		gBus2.armed = 0;
		if (ExpMgrConfigReadLong(reg, (LogicalAddress)0x10, &b) == noErr) gBus2.bar = b & ~0xfffu;
		/* Apple's driver leaves the bus suspended with its interrupts on and
		 * without remote wakeup (2026-12-16: control c0, enable 8000007b).
		 * With Bluetooth wake on, as UsbArmWake does for the NEC ones: remote
		 * wakeup enabled and connected, the master interrupt off, so the
		 * module's resume wakes the Mac without an interrupt on the way. */
		if (gBus2WakeBits && gBus2.bar && r == noErr) {
			WrLE(gBus2.bar + 0x04, RdLE(gBus2.bar + 0x04) | 0x600);   /* RWC, RWE */
			WrLE(gBus2.bar + 0x14, 0x80000000u);                       /* MIE off */
			gBus2.armed = 1;
		}
	}
	return r;
}

static int FixUsb(int *wrapped) {
	UInt32 base = *(volatile UInt32 *)0x0D18, e;   /* PMgrBase */
	int fixed = 0, i;
	*wrapped = 0;
	if (!RamPtr(base)) return -1;
	for (e = *(UInt32 *)(base + 0x308), i = 0; RamPtr(e) && i < 64; e = *(UInt32 *)e, i++) {
		UInt32 proc = *(UInt32 *)(e + 4), code, toc, gp, g, vendor = 0;
		RegEntryID *reg = (RegEntryID *)(e + 0x14);
		if (!Same((void *)(e + 0x28), "usb", 4)) continue;
		if (proc == (UInt32)UsbKeepHandler || proc == (UInt32)Bus2Handler) { (*wrapped)++; continue; }
		if (!RamPtr(proc)) continue;
		code = *(UInt32 *)proc; toc = *(UInt32 *)(proc + 4);
		/* Apple's OHCI driver (in ROM): its globals hold the power-managed
		 * flag (+0x488) and the clock client's name (+0x494). */
		if (CodePtr(code) && *(UInt32 *)code == 0x7c0802a6 && *(UInt32 *)(code + 4) == 0xbf01ffe0 &&
		    RamPtr(toc - 0x78) && RamPtr(gp = *(UInt32 *)(toc - 0x78)) && RamPtr(g = *(UInt32 *)gp) &&
		    RamPtr(g + 0x494) && *(UInt32 *)(g + 0x494) == 'usb2' && *(UInt32 *)(g + 0x488) == 0x30000000) {
			*(UInt32 *)(g + 0x488) = 0x20000000;
			fixed++;
		}
		if (ExpMgrConfigReadLong(reg, (LogicalAddress)0, &vendor) == noErr &&
		    (vendor & 0xffff) == 0x1033 && gKeepN < kKeepMax) {   /* NEC */
			gKeep[gKeepN].entry = e;
			gKeep[gKeepN].orig = (PwrFn)proc;
			gKeep[gKeepN].saved = 0;
			gKeepN++;
			*(UInt32 *)(e + 4) = (UInt32)UsbKeepHandler;
			(*wrapped)++;
		} else if ((vendor & 0xffff) == 0x106b && !gBus2.entry) {   /* Apple's own: bus 2 */
			gBus2.entry = e;
			gBus2.orig = (PwrFn)proc;
			*(UInt32 *)(e + 4) = (UInt32)Bus2Handler;
			(*wrapped)++;
		}
	}
	return fixed;
}

/* ---- 5. FCR5 across the CPU sleep ------------------------------------- */

static CpuFn gOrigCpu;

/* Bus 2 (usb@1a) port 0 and 1: wake enable and resume wake enable (keylargo.h
 * KL3_IT_PORT_WAKEUP_ENABLE(p) 0x00080000 << 8p, RESUME_WAKE_EN 0x00040000 << 8p).
 * Read at every sleep; its address is in the log, for the harness to change. */
/* Bluetooth wake, Mac OS X's way (AppleKeyLargo USBKeyLargo::turnOffUSB /
 * turnOnUSB, bus 2 on Intrepid): at sleep, FCR3 port 5 and 6 wake selects
 * (disconnect, connect, resume, enable: 0x0F0F0000), then the bus's pads
 * into suspend (FCR1 USB2PadSuspend0|1); at wake, pads out of suspend, 1 ms,
 * the cell clock on (FCR1 USB2CellEnable), then the wake selects off.
 * Off by default: a Bluetooth resume that did not wake the Mac at once left
 * the next wake hung (2026-12-16, with only resume+enable and no pad
 * suspend); see src/btd SleepProc. 0x0F0F0000 to try; the address is in
 * the log, for the harness to set. */
/* gBus2WakeBits: declared above, port 5 on by default. */
static UInt32 gFcr3Sleep, gFcr3Wake, gFcr1Sleep, gFcr1Wake;
/* Packed for the harness's wake breadcrumbs (it reads this word at wake; its
 * address is in the log): bus 2 just before the CPU sleeps and FCR3 then and
 * at wake. bits 0-6 HcInterruptStatus, 7-8 HcControl HCFS, 9-11 FCR3 port 5
 * disconnect/connect/resume status at sleep, 12-14 the same at wake. To see
 * whether the Bluetooth module resumed the bus before the Mac was asleep. */
static volatile UInt32 gSleepSnap;
#define kFcr1 0x8000003CUL
#define kFcr3 0x80000044UL
#define kUsb2PadSuspend 0x30UL
#define kUsb2CellEnable 0x40UL

static void SpinTb(UInt32 ticks) {       /* the timebase, at most ~50 MHz */
	UInt32 t0, t;
	__asm__ volatile ("mftb %0" : "=r"(t0));
	do { __asm__ volatile ("mftb %0" : "=r"(t)); } while (t - t0 < ticks);
}

static OSStatus CpuSleepWrap(UInt32 a, UInt32 b, UInt32 c, UInt32 d, UInt32 e) {
	volatile UInt32 *fcr5 = (volatile UInt32 *)0x8000004C;
	UInt32 saved, saved3, saved1 = 0, pads = 0, bits = gBus2WakeBits;
	OSStatus r;
	if (a != 12 || b != 3) return gOrigCpu(a, b, c, d, e);
	saved = *fcr5;
	/* FCR1 and FCR3 are little-endian, like Linux's MACIO_BIS: a plain
	 * store would swap 0x0C0C0000 into 0x00000C0C, Intrepid's PLL1/PLL2
	 * shutdown bits (2026-12-16: read back 4e040000, and the Mac hung). */
	saved3 = RdLE(kFcr3);
	gSleepSnap = 0;
	if (bits && gBus2.bar)
		gSleepSnap = (RdLE(gBus2.bar + 0x0c) & 0x7f) | (((RdLE(gBus2.bar + 0x04) >> 6) & 3) << 7);
	/* Only the pads of the ports whose wake is enabled: port 5 (the
	 * Bluetooth module, 0x000F0000) pad 0, port 6 (nothing there) pad 1.
	 * At wake the pads go back exactly as they were: port 6's pad is
	 * suspended from startup, and clearing it there, with port 6's wake
	 * enabled too, left the Mac open to wakes from an empty port; an
	 * early wake with no port 5 resume latched froze in the display's
	 * wake (2026-12-16 21:36). */
	if (bits & 0x000F0000) pads |= 0x10;
	if (bits & 0x0F000000) pads |= 0x20;
	if (bits) {
		saved1 = RdLE(kFcr1);
		WrLE(kFcr3, saved3 | bits);
		SpinTb(100);
		WrLE(kFcr1, saved1 | pads);
		SpinTb(100);
	}
	/* Read at every sleep, bits on or off: a resume the Bluetooth module
	 * signalled with only its remote wakeup on shows here. */
	gFcr3Sleep = RdLE(kFcr3);
	gFcr1Sleep = RdLE(kFcr1);
	gSleepSnap |= ((gFcr3Sleep >> 20) & 7) << 9;
	r = gOrigCpu(a, b, c, d, e);
	*fcr5 = saved;
	__asm__ volatile ("eieio");
	(void)*fcr5;
	gFcr3Wake = RdLE(kFcr3);
	gFcr1Wake = RdLE(kFcr1);
	gSleepSnap |= ((gFcr3Wake >> 20) & 7) << 12;
	if (gFcr3Wake & 0x70000000) gSleepSnap |= 0x8000;   /* port 6 status at wake */
	if (bits) {
		WrLE(kFcr1, (RdLE(kFcr1) & ~kUsb2PadSuspend) | (saved1 & kUsb2PadSuspend));
		SpinTb(100000);                  /* >= 1 ms, as turnOnUSB waits */
		WrLE(kFcr1, RdLE(kFcr1) | kUsb2CellEnable);
		WrLE(kFcr3, saved3 & ~bits);
		(void)RdLE(kFcr3);
	}
	return r;
}

static int FixFcr5(void) {
	static const char anchor[] = "via-pmu-99\0thermal-info\0\n.i2c-uni-n";
	UInt32 a, lim = MemTop() - 0x4000, data, *slot;
	for (a = 0x3000; a < lim; a++) {      /* the anchor is at an odd offset */
		if (*(char *)a != 'v' || !Same((void *)a, anchor, sizeof(anchor) - 1)) continue;
		data = a - 0x9d3;
		if (data & 3) continue;
		slot = (UInt32 *)(data + 0x124);   /* its MPCpuPlugin import */
		if (*slot == (UInt32)CpuSleepWrap) return 0;
		if (!RamPtr(*slot)) continue;
		gOrigCpu = (CpuFn)*slot;
		*slot = (UInt32)CpuSleepWrap;
		return 1;
	}
	/* The packed copy is unaligned and skipped; the live data is aligned. */
	return -1;
}

/* ---- 6. the Radeon's interrupts ----------------------------------------
 * ATI's OS 9 driver brings the Radeon 9200 back from a power-off well enough
 * to show the screen, but leaves GEN_INT_CNTL (MMIO +0x40) at its reset value
 * 0: no vertical-retrace interrupt, so the pointer task, which runs from it,
 * never runs, and the pointer stays put while clicks still work. Our sleep runs
 * before the display's and our wake after it, so the live value is saved here
 * and written back at our wake. */
static UInt32 gRadeonRegs, gRadeonIntCntl;

static UInt32 RadeonRegs(void) {
	RegEntryID e;
	UInt32 a[3] = { 0, 0, 0 };
	RegPropertyValueSize sz = sizeof(a);
	UInt32 r = 0;
	RegistryEntryIDInit(&e);
	if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:ATY,RockHopper2Parent:ATY,RockHopper2_A",
	                            &e) == noErr &&
	    RegistryPropertyGet(&e, "AAPL,address", a, &sz) == noErr && sz >= 12)
		r = a[2];   /* framebuffer, ROM, registers */
	RegistryEntryIDDispose(&e);
	return r;
}

static void RadeonSave(void) {
	if (!gRadeonRegs) gRadeonRegs = RadeonRegs();
	if (gRadeonRegs) {
		/* Only interrupt enables the driver uses (the CRTC vblank bits and
		 * the like, all below bit 26). A value with high bits set was read
		 * while the chip was busy, and is not kept. */
		UInt32 v = RdLE(gRadeonRegs + 0x40);
		if (v && !(v & 0xfc000000u)) gRadeonIntCntl = v;
	}
}

static void RadeonRestore(void) {
	UInt32 now;
	if (!gRadeonRegs || !gRadeonIntCntl) return;
	now = RdLE(gRadeonRegs + 0x40);
	if (now == gRadeonIntCntl) return;
	WrLE(gRadeonRegs + 0x44, RdLE(gRadeonRegs + 0x44));   /* ack what is pending */
	WrLE(gRadeonRegs + 0x40, gRadeonIntCntl);
	LogPrintf("sleepfix: Radeon interrupts were %08lx at wake; set back to %08lx\n",
	          (unsigned long)now, (unsigned long)gRadeonIntCntl);
}

/* ---- 8. wake on LAN (magic packet) over the built-in Ethernet ----------
 * As Mac OS X's AppleGMACEthernet putToSleep with WOL on (stopPHY): DMA and
 * the MACs stopped, PHY polling off, the receive MAC left on with the hash
 * filter, the station address in the magic-packet matcher, the matcher armed;
 * the PHY, its link and the GMAC clock (Uni-N CLOCK_CNTL bit 1) left alone.
 * Apple's OS 9 driver sleeps its card after us, so its handler is wrapped and
 * the arming done after it. At wake the matcher is disarmed before it runs. */
static struct { UInt32 entry; PwrFn orig; UInt32 bar, clk, clkAtWake, csr; int armed, magic; } gWol;
static volatile UInt32 gWolOn = 1;

static void WolArm(void) {
	UInt32 bar = gWol.bar, xif;
	volatile UInt32 *clk = (volatile UInt32 *)0xf8000020;
	gWol.armed = 0;
	gWol.csr = 0;
	gWol.magic = 0;
	if (!gWolOn || !bar) return;
	gWol.clk = *clk;
	if (!(gWol.clk & 2)) return;                 /* its clock is off: nothing can listen */
	WrLE(bar + 0x2004, RdLE(bar + 0x2004) & ~1u);   /* Tx DMA off */
	WrLE(bar + 0x4000, RdLE(bar + 0x4000) & ~1u);   /* Rx DMA off */
	SpinMs(1);
	WrLE(bar + 0x6030, RdLE(bar + 0x6030) & ~1u);   /* Tx MAC off */
	WrLE(bar + 0x6034, RdLE(bar + 0x6034) & ~1u);   /* Rx MAC off */
	SpinMs(4);
	xif = RdLE(bar + 0x603c);
	WrLE(bar + 0x6210, RdLE(bar + 0x6210) & ~2u);   /* MIF polling off */
	WrLE(bar + 0x6034, 0x25);                       /* Rx MAC on: hash filter, strip FCS */
	WrLE(bar + 0x3000, RdLE(bar + 0x6080));         /* station address, as MAC_ADDR0..2 */
	WrLE(bar + 0x3004, RdLE(bar + 0x6084));
	WrLE(bar + 0x3008, RdLE(bar + 0x6088));
	WrLE(bar + 0x300c, 0x10);                       /* N = 16 */
	gWol.csr = 1 | ((xif & 8) ? 0 : 2);             /* magic wakeup, MII mode */
	WrLE(bar + 0x3010, gWol.csr);
	WrLE(bar + 0x6030, 0);
	WrLE(bar + 0x603c, 0);
	WrLE(bar + 0x2004, RdLE(bar + 0x2004) & ~1u);
	WrLE(bar + 0x4000, RdLE(bar + 0x4000) & ~1u);
	gWol.armed = 1;
}

/* At a wake by magic packet, the GMAC comes back holding what it received
 * while asleep (the receive MAC stayed on for the matcher), with the matcher
 * still armed, and Apple's driver wakes it as if from a plain sleep. Linux's
 * sungem resets the chip at resume. Here: its clock on for a moment, and if
 * the matcher saw a packet, a software reset (GEM SWRST, 0x1010) before
 * Apple's driver runs; the clock then as it was. A wake by anything else
 * only has the status read. 0 turns it off (the address is in the log). */
static volatile UInt32 gWolResetAtWake = 1;
static UInt32 gWolResetDone;
static void WolResetBeforeWake(void) {
	volatile UInt32 *clk = (volatile UInt32 *)0xf8000020;
	UInt32 was = *clk, n;
	gWolResetDone = 0;
	if (!gWolResetAtWake || !gWol.armed || !gWol.bar) return;
	if (!(was & 2)) { *clk = was | 2; __asm__ volatile ("eieio"); (void)*clk; SpinMs(1); }
	if (RdLE(gWol.bar + 0x3010) & 4) {
		gWol.magic = 1;
		WrLE(gWol.bar + 0x3010, 0);                  /* matcher off */
		WrLE(gWol.bar + 0x1010, 3);                  /* SWRST: transmit and receive */
		for (n = 0; n < 1000 && (RdLE(gWol.bar + 0x1010) & 3); n++) SpinMs(1);
		gWolResetDone = n + 1;
	}
	if (!(was & 2)) { *clk = was; __asm__ volatile ("eieio"); (void)*clk; }
}

static OSStatus GmacKeepHandler(UInt32 msg, void *param, UInt32 refCon, RegEntryID *reg) {
	OSStatus r;
	if (msg == kSleepWakeUp) {
		gWol.clkAtWake = *(volatile UInt32 *)0xf8000020;
		WolResetBeforeWake();
	}
	r = gWol.orig(msg, param, refCon, reg);
	/* Not before Apple's driver has woken the GMAC: until then its clock
	 * may be off, and any register access faults. */
	if (msg == kSleepWakeUp && gWol.armed && gWol.bar && (*(volatile UInt32 *)0xf8000020 & 2)) {
		if (RdLE(gWol.bar + 0x3010) & 4) gWol.magic = 1;    /* magic packet seen */
		WrLE(gWol.bar + 0x3010, 0);
		gWol.armed = 0;
	}
	if (msg == kSleepDemand) {
		UInt32 b = 0;
		if (ExpMgrConfigReadLong(reg, (LogicalAddress)0x10, &b) == noErr) gWol.bar = b & ~0xfffu;
		WolArm();
	}
	return r;
}

static int FixWol(void) {
	UInt32 base = *(volatile UInt32 *)0x0D18, e;   /* PMgrBase */
	int i;
	if (gWol.entry) return 1;
	if (!RamPtr(base)) return -1;
	for (e = *(UInt32 *)(base + 0x308), i = 0; RamPtr(e) && i < 64; e = *(UInt32 *)e, i++) {
		UInt32 proc = *(UInt32 *)(e + 4), id = 0;
		RegEntryID *reg = (RegEntryID *)(e + 0x14);
		if (!Same((void *)(e + 0x28), "network", 8) || !RamPtr(proc)) continue;
		if (ExpMgrConfigReadLong(reg, (LogicalAddress)0, &id) != noErr || (id & 0xffff) != 0x106b) continue;
		gWol.entry = e;
		gWol.orig = (PwrFn)proc;
		*(UInt32 *)(e + 4) = (UInt32)GmacKeepHandler;
		return 1;
	}
	return -1;
}

/* ---- 10. ATI's driver skips its sleep when the display is already off ----
 *
 * The display's driver (the ROM's ATY,RockHopper2 ndrv) keeps one field,
 * G+0x160, for two things: the panel's power as set by cscSetPowerState 0..3
 * (the dispatcher at 0x618 stores it after turning the panel off or dimming
 * it), and its own sleep state, which its power routine (0xc6fc) sets to 0
 * at the system sleep (0x80) after telling ATI Resource Manager and the
 * accelerators to sleep and lowering its "heads on" count (my_count). That
 * routine starts with "nothing to do if the state is already the one asked
 * for", so after kAVPowerOff the system sleep does nothing. The wake (0x81)
 * still runs: the count goes to 2, which it takes for "the chip is already
 * set up", so it skips the initialisation and tells the accelerators to
 * resume, whose first register read of the powered-down engine hangs the Mac
 * (2026-12-17, found with breadcrumbs on the real machine).
 *
 * The driver has a flag that tells the two apart: G+4 bit 0x1000 is set when
 * the chip is set up (0x4c54, and at the end of every wake, 0xca70) and
 * cleared only by its sleep (0xc754); turning the panel off leaves it. The
 * fix is in the routine's test: a request for 0 when the state is already 0
 * is "nothing to do" only if that flag is clear. It fits in the words the
 * test already takes (the old dispatch on the state, which reread the request
 * and compared it three times, is one compare):
 *
 *   c724  lwz r0,0x160(r31)        unchanged
 *   c728  cmplw r0,r5              unchanged
 *   c72c  bne c744                 was beq ca78 (same state: return)
 *   c730  cmpwi r5,0
 *   c734  bne ca78                 same state, not 0: nothing to do
 *   c738  lwz r0,4(r31)
 *   c73c  andi. r0,r0,0x1000
 *   c740  beq ca78                 same 0, chip already asleep: nothing to do
 *   c744  stw r5,0x160(r31)        what c730 did
 *   c748  cmpwi r5,0
 *   c74c  bne c860                 not 0: the wake path, as before; 0: c750, the sleep
 *
 * Tested by running the driver's own code, original and patched, in an
 * emulator (scripts/ati-power-emu.py): the two differ in exactly that one
 * case, and "panel off, sleep, wake" then runs the same as a plain sleep and
 * wake. The words are only written if all eleven are what the ROM has; if not
 * (another ROM), the state is put back to 3 before the sleep instead, as was
 * done before this fix, so the sleep still runs. */
static const struct { UInt16 off; UInt32 was, now; } kAtiTest[] = {
	{ 0xc724, 0x801f0160, 0x801f0160 },
	{ 0xc728, 0x7c002840, 0x7c002840 },
	{ 0xc72c, 0x4182034c, 0x40820018 },
	{ 0xc730, 0x90bf0160, 0x2c050000 },
	{ 0xc734, 0x80030000, 0x40820344 },
	{ 0xc738, 0x2c000003, 0x801f0004 },
	{ 0xc73c, 0x41820124, 0x70001000 },
	{ 0xc740, 0x40800120, 0x41820338 },
	{ 0xc744, 0x2c000000, 0x90bf0160 },
	{ 0xc748, 0x41820008, 0x2c050000 },
	{ 0xc74c, 0x48000114, 0x40820114 },
};
#define kAtiTestN (sizeof(kAtiTest) / sizeof(kAtiTest[0]))

static UInt32 gAtiG, gAtiCode, gAtiFixed;
static int gAtiLooked;
static UInt32 AtiGlobals(void) {
	short n = *(volatile short *)0x01D2, u;   /* UnitNtryCnt */
	static const UInt32 kHead[4] = { 0x7c0802a6, 0xbf61ffec, 0x90010008, 0x9421ffa0 };
	if (gAtiLooked) return gAtiG;
	gAtiLooked = 1;
	for (u = 0; u < n && u < 512; u++) {
		UnitNumber un; DriverFlags fl; DriverOpenCount cnt; Str255 name; RegEntryID dev;
		CFragSystem7Locator loc; CFragConnectionID conn; DriverEntryPointPtr main = NULL; DriverDescription desc;
		UInt32 tv, code, toc, g;
		if (GetDriverInformation((DriverRefNum)~u, &un, &fl, &cnt, name, &dev, &loc, &conn, &main, &desc) != noErr) continue;
		if (name[0] != 17 || !Same(name + 1, ".Display_DualHead", 17)) continue;
		tv = (UInt32)main;
		if (!RamPtr(tv)) continue;
		code = *(UInt32 *)tv - 0xBEAC; toc = *(UInt32 *)(tv + 4);
		if (!CodePtr(code) || !Same((void *)code, kHead, 16) || !RamPtr(toc + 0x19F0)) continue;
		g = *(UInt32 *)(toc + 0x19F0);
		if (!RamPtr(g) || !RamPtr(g + 0x1D0)) continue;
		gAtiG = g;
		gAtiCode = code;
		break;
	}
	return gAtiG;
}

/* 1: the test is (now) fixed; 0: the words are not the ones expected. */
static int AtiFixTest(void) {
	UInt32 c = gAtiCode, i, was = 0, now = 0;
	if (!c || !RamPtr(c + 0xc724) || !RamPtr(c + 0xc750)) return 0;   /* in RAM only, never the ROM */
	for (i = 0; i < kAtiTestN; i++) {
		UInt32 w = *(volatile UInt32 *)(c + kAtiTest[i].off);
		was += w == kAtiTest[i].was;
		now += w == kAtiTest[i].now;
	}
	if (now == kAtiTestN) return 1;
	if (was != kAtiTestN) return 0;
	for (i = 0; i < kAtiTestN; i++) *(volatile UInt32 *)(c + kAtiTest[i].off) = kAtiTest[i].now;
	Flush(c + 0xc724, 0xc750 - 0xc724);
	LogPrintf("sleepfix: ATI display driver's sleep test fixed at %08lx\n", (unsigned long)(c + 0xc724));
	return 1;
}

static void AtiSleepFix(void) {
	UInt32 g = AtiGlobals(), st;
	if (!g) { LogPrintf("sleepfix: ATI display driver not found\n"); return; }
	st = *(volatile UInt32 *)(g + 0x160);
	if (AtiFixTest()) {
		LogPrintf("sleepfix: ATI display power state at sleep %lu, chip %s; its sleep test is fixed\n", (unsigned long)st,
		          (*(volatile UInt32 *)(g + 4) & 0x1000) ? "awake" : "asleep");
		return;
	}
	if (st == 0) { *(volatile UInt32 *)(g + 0x160) = 3; gAtiFixed++; }
	LogPrintf("sleepfix: ATI driver not as expected, test not fixed; power state at sleep %lu%s (put back %lu times)\n",
	          (unsigned long)st, st == 0 ? ", put back to 3 so its sleep runs" : "", (unsigned long)gAtiFixed);
}

/* What a cord pull clears and a restart does not: the NEC USB controllers
 * and the GMAC run on standby power, so a wake signal left latched by a
 * freeze (PME status or enable, a D-state, the GMAC's magic-packet matcher)
 * outlives the restart. After a freeze on a device wake, the next sleep froze
 * even on the alarm (2026-12-16, 18:37). Found once at startup, logged and
 * cleared, as a cord pull would. */
static UInt32 gBootPmcsr[kKeepMax], gBootWol = 0xffffffffu;
static int gBootChecked;
static void ClearLatchedWake(void) {
	int i;
	if (gBootChecked || gKeepN == 0) return;
	gBootChecked = 1;
	for (i = 0; i < gKeepN; i++) {
		RegEntryID *reg = (RegEntryID *)(gKeep[i].entry + 0x14);
		UInt32 pm = PmcsrOffset(reg), v = 0;
		if (!pm || ExpMgrConfigReadLong(reg, (LogicalAddress)pm, &v) != noErr) continue;
		gBootPmcsr[i] = v | 0x80000000u;          /* top bit: read */
		if (v & 0x8103)                           /* PME status, PME enable, D-state */
			ExpMgrConfigWriteLong(reg, (LogicalAddress)pm, (v & 0xffff0000u) | 0x8000);
	}
	if (gWol.entry) {
		RegEntryID *reg = (RegEntryID *)(gWol.entry + 0x14);
		UInt32 b = 0;
		if ((*(volatile UInt32 *)0xf8000020 & 2) &&
		    ExpMgrConfigReadLong(reg, (LogicalAddress)0x10, &b) == noErr && (b & ~0xfffu)) {
			gBootWol = RdLE((b & ~0xfffu) + 0x3010);
			if (gBootWol) WrLE((b & ~0xfffu) + 0x3010, 0);
		}
	}
	for (i = 0; i < gKeepN; i++) {
		UInt32 bar = 0, ctl = 0, p[4] = {0, 0, 0, 0}, k;
		RegEntryID *reg = (RegEntryID *)(gKeep[i].entry + 0x14);
		if (ExpMgrConfigReadLong(reg, (LogicalAddress)0x10, &bar) == noErr && (bar &= ~0xfffu) != 0) {
			ctl = RdLE(bar + 0x04);
			for (k = 0; k < 4; k++) p[k] = RdLE(bar + 0x54 + 4 * k);
		}
		LogPrintf("sleepfix: at startup, USB controller %d PMCSR %04lx%s; control %lx, ports %lx %lx %lx %lx\n", i,
		          (unsigned long)(gBootPmcsr[i] & 0xffff),
		          (gBootPmcsr[i] & 0x8103) ? " (a wake state left over, cleared)" : "",
		          (unsigned long)ctl, (unsigned long)p[0], (unsigned long)p[1],
		          (unsigned long)p[2], (unsigned long)p[3]);
	}
	if (gBootWol != 0xffffffffu)
		LogPrintf("sleepfix: at startup, Ethernet wake matcher %lx%s\n", (unsigned long)gBootWol,
		          gBootWol ? ": left armed, cleared" : "");
}

/* At driver start: the same scans, then the startup check above. */
void SleepFixBootCheck(void) {
	int keep = 0;
	if (!IsMiniLike()) return;
	(void)FixUsb(&keep);
	(void)FixWol();
	ClearLatchedWake();
}

void SleepFixApply(void) {
	/* The RAM scans run until they succeed once: what they patch stays
	 * patched until restart. */
	static int notMini, io = -9, fcr5 = -9;
	int usb, keep = 0;
	if (notMini) return;
	if (!IsMiniLike()) { notMini = 1; return; }
	if (io < 0) io = FixPowerPluginIO();
	usb = FixUsb(&keep);
	(void)FixWol();
	ClearLatchedWake();
	if (fcr5 < 0) fcr5 = FixFcr5();
	RadeonSave();
	AtiSleepFix();
	LogPrintf("sleepfix: power plugin I/O %d, USB clock %d, USB PCI kept %d, FCR5 %d;"
	          " USB lost state %lu, restored %lu\n",
	          io, usb, keep, fcr5, (unsigned long)gSleepFixUsbLost, (unsigned long)gSleepFixUsbRestored);
}

void SleepFixReport(void) {
	int i;
	RadeonRestore();
	if (gWol.entry)
		LogPrintf("sleepfix: wake on LAN %s (Uni-N clocks %08lx, at wake %08lx, WOL %lx)%s\n",
		          gWol.csr ? "armed" : "not armed", (unsigned long)gWol.clk, (unsigned long)gWol.clkAtWake,
		          (unsigned long)gWol.csr, gWol.magic ? "; woken by a magic packet" : "");
	if (gWol.entry)
		LogPrintf("sleepfix: Ethernet reset before Apple's wake %s (switch %lu at %08lx)\n",
		          gWolResetDone ? "done" : "not needed", (unsigned long)gWolResetAtWake,
		          (unsigned long)&gWolResetAtWake);
	if (gBus2.seen)
		LogPrintf("sleepfix: bus 2 at wake: control %lx status %lx enable %lx ports %lx %lx;"
		          " after Apple's driver: control %lx status %lx enable %lx ports %lx %lx\n",
		          (unsigned long)gBus2.pre[0], (unsigned long)gBus2.pre[1], (unsigned long)gBus2.pre[2],
		          (unsigned long)gBus2.pre[3], (unsigned long)gBus2.pre[4],
		          (unsigned long)gBus2.post[0], (unsigned long)gBus2.post[1], (unsigned long)gBus2.post[2],
		          (unsigned long)gBus2.post[3], (unsigned long)gBus2.post[4]);
	LogPrintf("sleepfix: FCR1 at sleep %08lx, at wake %08lx\n", (unsigned long)gFcr1Sleep, (unsigned long)gFcr1Wake);
	LogPrintf("sleepfix: Bluetooth bus wake bits %08lx (at %08lx): FCR3 at sleep %08lx, at wake %08lx;"
		          " sleep snapshot %lx (at %08lx)\n",
		          (unsigned long)gBus2WakeBits, (unsigned long)&gBus2WakeBits,
		          (unsigned long)gFcr3Sleep, (unsigned long)gFcr3Wake,
		          (unsigned long)gSleepSnap, (unsigned long)&gSleepSnap);
	for (i = 0; i < gKeepN; i++)
		if (gKeep[i].pmcsrAtWake & 0x8000)
			LogPrintf("sleepfix: woken by USB (controller %d)\n", i);
	if (gKeepN)
		LogPrintf("sleepfix: at wake, USB controllers that lost their state %lu, restored %lu;"
		          " armed for wake %lu, saw a USB resume %lu\n",
		          (unsigned long)gSleepFixUsbLost, (unsigned long)gSleepFixUsbRestored,
		          (unsigned long)gUsbWakeArmed, (unsigned long)gUsbResumeSeen);
}
