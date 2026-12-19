/* os9lives -- building the synthetic ARP request
 *
 * Split out of src/ndrv/synth.c for one reason: it is the only part of the
 * synthetic path that can be executed on the build host, and it is the part
 * where a mistake is most expensive to diagnose.
 *
 * WHY THIS DESERVES A TEST OF ITS OWN
 * ---------------------------------
 * If a field lands at the wrong offset, TCP/IP does exactly what it should with
 * a malformed ARP request: it ignores it, silently. The observable outcome is
 * "frames staged, nothing came back" -- which is indistinguishable from the OT
 * module never attaching, the deferred task never running, or the DLPI provider
 * never being bound. Somebody would then go hunting through three layers of
 * interrupt-level code for a bug that is in the test fixture.
 *
 * So the offsets are asserted against values computed by hand from RFC 826,
 * which makes the test's claim independent of this implementation.
 *
 * No OS dependency at all -- no DriverServices, no Open Transport, no logging.
 */

#ifndef OS9LIVES_SYNTHFRAME_H
#define OS9LIVES_SYNTHFRAME_H

#include <stdint.h>

/* Ethernet header (14) plus ARP-over-Ethernet payload (28). */
#define kSynthEtherHdrLen  14
#define kSynthArpLen       28
#define kSynthArpFrameLen  (kSynthEtherHdrLen + kSynthArpLen)

#define kSynthEtherTypeArp 0x0806

/* Build a broadcast ARP request asking who owns `targetIp`.
 *
 * `out` must have room for kSynthArpFrameLen bytes. `senderMac` is the imaginary
 * peer's hardware address; the Ethernet destination is always broadcast, which
 * is what lets the caller build this without knowing our own MAC address.
 *
 * IP addresses are HOST byte order in and big-endian on the wire. Returns the
 * frame length, or 0 if refused.
 *
 * `etherType` is normally kSynthEtherTypeArp, and a frame built with anything
 * else is NOT a valid ARP request -- it is an ARP body under a different type,
 * which no IP stack will answer. That is deliberately allowed, because the two
 * things worth testing want different values:
 *
 *   0x0806 (ARP)  -- what TCP/IP answers, once it is bound to our port. Proves
 *                    the transmit half by provoking a reply.
 *   0x88B5        -- IEEE local experimental 1, which is the SAP src/probe
 *                    binds. Proves DELIVERY to a bound client without needing
 *                    any TCP/IP configuration in the guest at all.
 *
 * The first emulator run used ARP against a probe bound to 0x88B5 and the SAP
 * filter correctly declined all 39 frames -- right behaviour, useless test. */
uint32_t SynthBuildArpRequest(uint8_t *out, uint32_t outCap,
                              const uint8_t *senderMac,
                              uint32_t senderIp, uint32_t targetIp,
                              uint16_t etherType);

#endif /* OS9LIVES_SYNTHFRAME_H */
