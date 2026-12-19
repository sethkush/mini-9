# The frame handoff: what Open Transport actually permits

The driver receives frames, converts them to Ethernet, and drops them. The
remaining step is handing them to Open Transport. The obvious implementation —
call `allocb` and `putnext` from the bottom half — is **illegal**, and this
document is the evidence for that plus the design it forces.

Two questions had to be answered before writing any code:

1. What execution level is our bottom half, as far as Open Transport is
   concerned?
2. What may be called there?

## 1. Our bottom half is hardware interrupt level

This is the finding that decides everything else.

`src/ndrv/interrupt.c` queues its work with `QueueSecondaryInterruptHandler`,
and its header comment says the secondary handler "runs later, at secondary
interrupt level, with hardware interrupts enabled. That is where real work
belongs: draining rings, handing frames to Open Transport." The first half is
right; **the last clause is wrong**, and it was wrong from the moment it was
written:

> PCI device drivers must treat secondary interrupt level as hardware interrupt
> level, applying the same restrictions as hardware interrupt time.
>
> — *Networking With Open Transport*, "Interrupt Levels and Open Transport
> Processing"

So every restriction that applies at hardware interrupt time applies in
`BcmSecondaryHandler`. Secondary interrupt level buys the *Device Manager*
freedoms — it is a fine place to touch registers and drain rings, which is what
that code does — but it buys nothing at all from Open Transport.

The failure mode for getting this wrong is documented and is not a crash you
could easily attribute:

> If you try to call an Open Transport function that is not permitted at
> interrupt time … you will either get the `OTBadSyncErr` result code or crash
> your system.

An `allocb` that returns NULL under load looks exactly like memory pressure.

## 2. What is permitted, and by what evidence

| Call | Verdict | Source |
|---|---|---|
| `allocb`, `putnext` | **Not** at interrupt level | Consequence of §1 |
| `OTScheduleDeferredTask` | Permitted at hardware interrupt time, after `OTEnterInterrupt` | *Networking With Open Transport*, ibid. |
| `OTScheduleDriverDeferredTask` | Exists **precisely** for this | `OpenTransportKernel.h` |
| `OTAllocMem` / `OTFreeMem` / `OTReallocMem` | Interrupt-safe | `OpenTransportKernel.h` |
| queue to the read-side **service routine** | The canonical STREAMS pattern | *Digital UNIX STREAMS*; SVR4 STREAMS generally |

The header comment on `OTScheduleDriverDeferredTask` is worth quoting exactly,
because it describes our situation in one sentence:

> This routine is used by a driver at interrupt time to schedule a deferred task
> to run their interrupt processing code.

And `OpenTransportKernel.h` marks the memory routines with an unusual
enthusiasm — "Routines to allocate and free memory in your modules (these are
interrupt-time safe!)" — which is a real capability but **not** a licence to
build an `mblk_t`: an mblk needs `allocb`, which is not on that list.

The STREAMS side agrees with all of it:

> Device drivers can have one or more interrupt routines. Interrupt routines
> should queue data on the read side service routine for later processing.

That is the mechanism the existing skeleton already anticipated without saying
so: `otmodule.c` declares `wlReadService` and it is currently a stub that logs
`"ot: rsrv"`. It is the correct home for the `putnext`.

## 3. One trap that would have cost a boot cycle

Scheduling a deferred task *from* a secondary interrupt handler is legal, but
its timing is not what a reader would assume:

> On some systems, the deferred task executes **immediately** (before `DTInstall`
> returns); on others, it gets **queued** for later execution.
>
> — *Technical Q&A DV45*, "Coordinating Deferred Tasks and Secondary Interrupts"

Immediate execution means the "deferred" work runs *inside* the secondary
interrupt handler, i.e. still at interrupt level, i.e. the `allocb` is illegal
after all — on some machines and not others. DV45's fix is to raise the
interrupt mask to 7 around the scheduling call, which forces queuing
consistently.

This matters here because the whole point of the deferred task is to escape
interrupt level. A design that assumed deferral and got immediate execution
would work on the development machine and fail on somebody else's.

DV45 also settles two smaller things: deferred tasks and secondary interrupts
are independent levels, so one may be pending while the other runs; and
`CallSecondaryInterruptHandler2` must never be called from a deferred task
(`QueueSecondaryInterruptHandler` is the legal direction).

## 4. The design this forces

There is a second constraint that has nothing to do with interrupt levels:
**`dlpi.c` and `otmodule.c` are a separate code fragment** from the NDRV — a
`'shlb'`, established by experiment in `src/otmod/otmod.r`. The NDRV links
`-lDriverServicesLib`; it does not link `-lOpenTptModuleLib` and has no `allocb`,
no `putnext`, and no queue pointer. So the handoff cannot be a function call in
either direction, and the NDRV cannot schedule an OT deferred task itself.

Both constraints point the same way, which is reassuring:

```
  NDRV, secondary interrupt level  (== hardware interrupt level, per §1)
    BcmRxHarvest
    BcmRxToEthernet                     -> a plain Ethernet frame
    copy into a shared staging ring     -> pure memory; no OS call at all
    BcmRxRecycle                        -> the DMA slot goes back immediately
    call the registered notify hook     -> lives in the OT fragment
        |
  OT fragment, still at interrupt level
    OTEnterInterrupt
    OTScheduleDriverDeferredTask        -> sanctioned for exactly this (§2)
    OTLeaveInterrupt
        |
  OT fragment, deferred task level
    drain the staging ring
    allocb + putnext, per frame         -> legal here, and only here
```

Four properties of this that are deliberate:

**The DMA slot is recycled before the frame reaches Open Transport.** The
staging copy is what makes that possible, and it is worth the memcpy: holding a
ring slot until a deferred task runs would let a slow stack stall the receive
ring, and the ring is 32 slots deep.

**The notify hook lives on the OT side, not the NDRV side.** It is called at
interrupt level, so it must be interrupt-safe — but it needs `OTEnterInterrupt`
and `OTScheduleDriverDeferredTask`, which only the OT fragment links. Putting
the boundary here means each fragment calls only what it can.

**The staging ring is single-producer, single-consumer** — one interrupt-level
writer, one deferred-task reader — so it needs no lock, only careful index
ordering. That is the one place in this design where a subtle bug is available,
so it gets its own tests.

**A full staging ring drops frames and counts them.** It does not block; there
is nothing at interrupt level that may block. A drop counter that is non-zero
under load is a tuning signal, not a bug.

## 5. The headers say these routines do not exist. They do.

Every routine this design depends on carries the same annotation in Universal
Interfaces 3.4:

```
 *  OTScheduleDriverDeferredTask()
 *  Availability:
 *    Non-Carbon CFM:   not available
```

Taken at face value that would sink the whole approach. It is boilerplate, not
information — `mi_timer_valid` and most of the other kernel-only routines in
`OpenTransportKernel.h` carry it too, because whatever generated these headers
had no import-library data for kernel entry points and emitted "not available"
rather than nothing.

The link libraries settle it, and they are the authority that matters:

```
$ nm libOpenTptModuleLib.a | grep -i deferred
00000058 T .OTCreateDeferredTask
000003f0 T .OTScheduleDriverDeferredTask
00000068 T .OTDestroyDeferredTask
```

All present in `OpenTptModuleLib`, which the OT module already links.
`OTScheduleDriverDeferredTask` appears **only** there and not in
`OpenTptKernelUtilLib`, which corroborates the header comment's claim that it is
the driver-specific variant rather than an alias for `OTScheduleDeferredTask`
(the two are at different addresses in the same library).

`build/bcmwlot.so` now links all five — `OTCreateDeferredTask`,
`OTScheduleDriverDeferredTask`, `OTDestroyDeferredTask`, `OTEnterInterrupt`,
`OTLeaveInterrupt`, plus `OTIsAtInterruptLevel` — and they resolve as CFM
imports. The general lesson: in these headers, "not available" on a kernel-only
routine means nothing at all. Check `nm` on the library.

## 6. The DV45 trap is measured, not defended against

§3 describes a deferred task that may run immediately, at interrupt level, on
some machines. The obvious response is DV45's fix — raise the interrupt mask to
7 around the scheduling call — and it is deliberately **not** applied.

DV45 is about the Deferred Task Manager's `DTInstall`. What this code calls is
OT's own driver-specific scheduler, which Apple's header documents for exactly
this use, and there is no evidence either way about whether it inherits the
behaviour. Rather than defend against a trap that may not apply, the deferred
task's first act is to ask `OTIsAtInterruptLevel()`. If it is, it counts
`gDeferredAtInterrupt` and returns without doing the STREAMS work.

That makes the failure visible instead of intermittent: frames stay staged, the
counter climbs, and `TerminateStreamModule` prints a line naming DV45. The
alternative — an `allocb` that is illegal on some machines — produces corruption
that would never be traced back here.

## 7. What is still unverified

`qenable` would be the more idiomatic STREAMS signal than a deferred task —
it schedules the read-side service routine directly, which is precisely the
pattern §2 quotes. It is not used because **no source consulted here states
that `qenable` is safe at interrupt level.** SVR4 STREAMS generally treats
`putq`/`qenable` as interrupt-callable, and OT's Mentat STREAMS probably does
too, but "probably" is not the standard this project has been holding: the
deferred-task route has an explicit sentence in Apple's own header authorising
it, and that is worth more than an idiom. If a future reader finds the Open
Transport Module Developer Note — which was not locatable online — and it says
`qenable` is interrupt-safe, this becomes one call instead of three.

The synchronisation level is also worth revisiting. `otmodule.c` uses
`SQLVL_MODULE`, the most conservative option, chosen "while nothing is proven".
`OpenTransportProtocol.h` shows Apple's own Ethernet driver using
`MI_AHENET_SQLVL = SQLVL_QUEUE` and the generic Ethernet driver using
`MI_DRVE_SQLVL = SQLVL_QUEUEPAIR`, so there is room to loosen it once frames
move — but not before.

## Sources

- [*Networking With Open Transport*, "Interrupt Levels and Open Transport Processing"](https://dev.os9.ca/techpubs/mac/NetworkingOT/NetworkingWOT-31.html)
- [*Technical Q&A DV45*, "Coordinating Deferred Tasks and Secondary Interrupts"](https://developer.apple.com/library/archive/qa/dv/dv45.html)
- `OpenTransportKernel.h` and `OpenTransport.h`, Universal Interfaces 3.4
  (in `toolchain/UI34-staging/Interfaces/CIncludes`)
- [*Digital UNIX STREAMS* — the read-side service routine pattern](https://www.cs.auckland.ac.nz/references/unix/digital/APS2WDTE/DOCU_011.HTM)

A note on reading these headers: they are classic Mac text with CR line endings
and embedded NUL bytes, so `grep` reports them as binary and prints nothing.
`LC_ALL=C tr '\r' '\n' < file | tr -d '\000'` first, or use `grep -a`. This has
now cost time twice.
