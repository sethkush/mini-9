/* os9lives -- a synthetic receive path, for exercising Open Transport without a
 * radio
 *
 * WHAT THIS IS FOR
 * ---------------
 * Almost everything written for this driver in the last few milestones has never
 * executed. The handoff ring, the deferred task, allocb/putnext, the DLPI
 * provider, the transmit hook -- all of it is host-tested logic and cross-
 * compiled code, and none of it has run on Mac OS 9 even once.
 *
 * None of that depends on a BCM43xx card. It depends on Open Transport, on the
 * two code fragments finding each other, and on the interrupt-level discipline
 * docs/07 established. All of which the EMULATOR can exercise, if only there
 * were frames.
 *
 * So this manufactures frames. It stages them into the same BcmHandoff the real
 * receive path uses, calls the same notify hook, and then gets out of the way.
 * There is no second path: the point is to drive the real one.
 *
 * WHY IT RUNS ON A TIMER AT SECONDARY INTERRUPT LEVEL
 * -------------------------------------------------
 * SetInterruptTimer takes a SecondaryInterruptHandler2 -- the same type, at the
 * same execution level, as the real bottom half in interrupt.c. That is the
 * whole reason a timer was chosen over, say, staging a few frames from
 * DriverStart at task time.
 *
 * If the frames were staged at task time, every level-related bug this design
 * exists to avoid would be invisible: OTScheduleDriverDeferredTask would be
 * called from a context where it did not need to be, the DV45 immediate-
 * execution trap could not fire, and an accidental allocb at interrupt level
 * would work fine. A test that cannot fail the way production fails is not
 * testing the thing that matters.
 *
 * Staging from DriverStart has a second, simpler problem: the Open Transport
 * module loads separately from the driver and usually later, so nothing would be
 * attached to notify yet, and the frames would sit in the ring with no one to
 * wake.
 *
 * NEVER IN A REAL BUILD
 * --------------------
 * Compiled only when EMU_SYNTH_FRAMES is defined, which only `make emu` does.
 * This is not tidiness. A manufactured frame handed to the stack above is
 * indistinguishable from a received one -- that is precisely what makes it a
 * useful test -- so on a real card it would be an invented packet presented to
 * TCP/IP as though it had come off the air. The whole file compiles to nothing
 * without the flag.
 *
 * WHAT THE FRAMES ARE, AND WHY ARP
 * -------------------------------
 * A broadcast ARP request for an address the guest is configured to own.
 *
 * ARP is chosen because it is the only cheap frame that provokes a REPLY. A
 * frame that is merely delivered proves the receive half works and leaves the
 * transmit half untested; an ARP request that produces a DL_UNITDATA_REQ back
 * down through our own transmit hook proves the entire round trip in one
 * observation:
 *
 *   - Open Transport loaded and adopted this driver at all      (still unproven)
 *   - the two fragments found each other through the Name Registry
 *   - the notify hook reached a deferred task
 *   - allocb and putnext worked at that level
 *   - TCP/IP accepted the frame as well-formed and was listening
 *   - and it answered, through DlpiWritePut into BcmHandoffTransmit
 *
 * Broadcast destination, deliberately: an ARP request goes to
 * ff:ff:ff:ff:ff:ff, so the synthetic frame needs no knowledge of what our own
 * MAC address is -- which matters, because on the emulator the SPROM decode
 * fails and the driver has no real address to use.
 */

#ifndef OS9LIVES_SYNTH_H
#define OS9LIVES_SYNTH_H

#include "../common/handoff.h"

#ifdef EMU_SYNTH_FRAMES

/* The addresses in the manufactured ARP request.
 *
 * kSynthTargetIp must be the address the GUEST is configured to own on our
 * interface, or TCP/IP will correctly ignore the request and the test will look
 * like a delivery failure when it is really a configuration mismatch. Both are
 * overridable at build time so that changing the guest's TCP/IP setup does not
 * mean editing this file:
 *
 *   make emu SYNTH='-DkSynthTargetIp=0xC0A80909 -DkSynthSenderIp=0xC0A80901'
 *
 * Host byte order here; they are written big-endian into the frame. */
#ifndef kSynthTargetIp
	#define kSynthTargetIp  0xC0A80909UL   /* 192.168.9.9 -- us */
#endif
#ifndef kSynthSenderIp
	#define kSynthSenderIp  0xC0A80901UL   /* 192.168.9.1 -- the imaginary peer */
#endif

/* The EtherType the manufactured frames carry.
 *
 * Two useful values, and they test different halves -- see synthframe.h:
 *
 *   kSynthEtherTypeArp (0x0806) -- a real ARP request. TCP/IP answers it, which
 *       exercises the TRANSMIT path too, but only once the guest's TCP/IP is
 *       configured to use our port. It is not, yet.
 *
 *   0x88B5 -- IEEE local experimental 1, the SAP src/probe binds. Proves
 *       DELIVERY to a bound client with no guest configuration at all.
 *
 * The first emulator run left this at ARP against a probe bound to 0x88B5, and
 * the SAP filter correctly declined every frame: dlpi reported no-listener=39.
 * Right behaviour, useless test. The default is now the one that works today.
 *
 *   make emu SYNTH='-DkSynthEtherType=0x0806'   once TCP/IP is configured */
#ifndef kSynthEtherType
	#define kSynthEtherType  0x88B5
#endif

/* How often a frame is manufactured, and how long the run lasts.
 *
 * These are set against the PROBE'S SEQUENCE, not against a link rate. The
 * Open Transport module does not attach to the handoff until OT loads it, and OT
 * does not load it until something opens our port -- which src/probe does late,
 * in tryOpeningOurPort, after its first log dump. So frames must still be
 * flowing at that moment and for a while afterwards, or every frame is staged
 * into a ring with no consumer and the run proves only that the ring drops
 * frames when nobody is listening.
 *
 * Five minutes of frames at one per second comfortably brackets the whole probe
 * run, which on an emulated PowerPC spends a long time walking the Name Registry
 * before it ever opens the port. The run ends when the probe shuts the machine
 * down and SynthStop cancels the timer, so the limit is a backstop rather than a
 * duration. Slow enough not to compete for time, and frames staged before the OT
 * module attaches are expected to fill the 15-slot ring and then drop -- that is
 * correct behaviour, not a fault. */
#ifndef kSynthIntervalMs
	#define kSynthIntervalMs  1000
#endif

/* How many to send in total, then stop. Bounded rather than endless so that the
 * log has a definite end and the counters mean something -- and so a frame
 * still arriving during teardown cannot be mistaken for a leak. */
#ifndef kSynthFrameLimit
	#define kSynthFrameLimit  300
#endif

/* TWO MODES, AND THEY ARE MUTUALLY EXCLUSIVE ON PURPOSE
 * ----------------------------------------------------
 * Default (timer): a timer manufactures frames, proving the RECEIVE chain.
 *
 * EMU_SYNTH_LOOPBACK: no timer at all. Instead, frames the DLPI provider hands
 * DOWN to the driver for transmission are staged straight back UP as received
 * frames. A client that sends one and then receives it has exercised both
 * directions and both fragment crossings in a single observation:
 *
 *     OTSndUData -> DlpiWritePut -> DL_UNITDATA_REQ -> sendFrame
 *       -> handoff.transmit -> HandoffTransmit (driver fragment)
 *       -> staged back into the handoff -> notify -> deferred task
 *       -> DlpiDeliverFrame -> allocb + putnext -> OTRcvUData
 *
 * THE EXCLUSIVITY IS NOT A CONVENIENCE. The handoff ring is single-producer,
 * single-consumer, and that is the entire reason it needs no lock: `head` is
 * written by exactly one side. The timer produces at secondary interrupt level
 * and the loopback produces at STREAMS write level. Both running would be two
 * writers to `head` at two different levels -- precisely the race the design
 * was built to avoid, and one that would corrupt frames rather than crash.
 *
 * So EMU_SYNTH_LOOPBACK does not merely add the loopback; it suppresses the
 * timer, and SynthStart says so in the log.
 */

/* Loop one outbound frame back as a received one. Returns 1 if it was taken.
 *
 * Returns 0 in timer mode and compiles to nothing in a real build, so the
 * caller's normal refusal path is unaffected. */
int SynthLoopback(const uint8_t *eth, uint32_t length);

/* Start manufacturing frames into `handoff`. Task time only: it arms a timer
 * -- except in loopback mode, where it arms nothing and only records the
 * handoff to stage into.
 *
 * Safe to call before the Open Transport module has attached. Frames staged with
 * nothing attached are counted as unnotified and dropped when the ring fills,
 * which is itself worth seeing in the log -- it says the OT module never turned
 * up, which is a different fault from frames that were delivered and ignored. */
void SynthStart(BcmHandoff *handoff);

/* Stop, and cancel any armed timer. MUST be called from DriverStop before the
 * handoff is invalidated: a timer that fires after this fragment unloads is a
 * call into unmapped memory at interrupt level. */
void SynthStop(void);

/* Print what happened. */
void SynthLogCounters(void);

#else

/* Compiled out entirely. Empty macros rather than empty functions so that a real
 * build contains no trace of this file -- not even a symbol that a future reader
 * might wire up by accident. */
#define SynthStart(h)      ((void)(h))
#define SynthStop()        ((void)0)
#define SynthLogCounters() ((void)0)
/* Evaluates to 0 so the caller's refusal path runs exactly as it would with no
 * synthetic code present at all. */
#define SynthLoopback(e, l) (((void)(e)), ((void)(l)), 0)

#endif /* EMU_SYNTH_FRAMES */

#endif /* OS9LIVES_SYNTH_H */
