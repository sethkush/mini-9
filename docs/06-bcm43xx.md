# Milestone 3 groundwork: chip knowledge without a chip

The Mac mini is not available, and everything below is written against a card
nobody here has yet seen. That constrains what this code is allowed to claim.

## The rule this follows

**Anything derived from the reverse-engineering wiki is unverified, and is
written so that being wrong is cheap to fix.** Concretely:

- Offsets and layouts live in *one table per subsystem*, never scattered through
  the code, so a contradiction from real hardware is a one-line change.
- Every decoder has a raw dump alongside it. The dump is the thing that lets the
  table be corrected from outside; without it a wrong offset just produces
  confident nonsense.
- Where the documentation is ambiguous, the code does not pick a winner
  silently. It computes both readings and reports which one matched.
- Host tests verify the *decoder*, never the *layout*. A green test run here
  means "we parse what we said we parse", not "Broadcom agrees".

The last point deserves emphasis, because 86 passing assertions is exactly the
kind of thing that reads as more assurance than it is.

## Source, and a caution about how it was read

The reference is [bcm-v4.sipsolutions.net](http://bcm-v4.sipsolutions.net),
which the project brief names, and which is the product of the community's
reverse engineering rather than any Broadcom document. Per the brief, this is a
clean-room implementation against that specification: the GPL drivers (`b43`,
`bwn`, `bwi`) inform expectations about behaviour and are not copied.

The pages were read through a fetching tool that summarises, and **two readings
of the same SPROM page disagreed about the rev 1-3 MAC address offset** (0x48 vs
0x4C). That is a property of the retrieval, not the wiki, but it is a fair
warning about the confidence level of everything taken this way. Where the two
readings conflicted, both are recorded in the code comments.

## SPROM

`src/bcm/sprom.c` decodes the per-board EEPROM: MAC address, board revision and
flags, country code. It is pure logic over an array of 16-bit words, with no
Mac OS or hardware dependency, so it runs under `make test` on the build host.

What is known with reasonable confidence:

- The SPROM is 16-bit addressed; all access is in 16-bit transactions.
- It is reached through the backplane registers at offset 0x1000 (ChipCommon
  revision < 31) or 0x0800 above that.
- Revisions 1-3 are 128 bytes; 4, 5 and 8 are 440; nothing exceeds 512.
- Unprogrammed content reads as 0xFFFF, which is worth distinguishing from
  corruption — one means "no data", the other means "we are reading it wrong".
- The CRC is a CRC8 over the first 127 bytes, initial value 0xFF, final XOR
  0xFF, polynomial x⁸+x⁷+x⁶+x⁴+x²+1.

What is *not* known, and is handled rather than guessed:

| unknown | how the code handles it |
|---|---|
| whether the CRC is bit-reflected (0xAB) or MSB-first (0xD5) | computes both, reports which matched, never rejects the image over it |
| the rev 1-3 MAC offset (0x48 vs 0x4C) | one table, per revision, flagged in a comment as the first thing to check |
| byte order within each MAC word | dump prints both readings side by side |
| the rev 4+ CRC position (the page's 0x1B6 "bits 15-8" and 0x1B7 conflict) | the more literal reading, commented; not the target card's revision |

### One bug the host tests did catch

The CRC byte is at *byte* 0x7F — the high half of the word at 0x7E, sharing that
word with the revision byte below it — not at 0x7E. Getting that wrong CRCs 126
bytes instead of the documented 127, and no image ever validates. That is a
worthwhile catch: on hardware it would have looked like "the SPROM is corrupt"
rather than "our reader is off by one", and the difference between those two
diagnoses is a wasted afternoon with a soldering-iron-shaped ending.

## The 802.11 core

`src/bcm/core80211.c` is the core that matters — backplane core type `0x812`.
It covers finding the core, the six-step reset, MAC enable/suspend, and the
three indirect-access windows (shared memory, PHY registers, radio registers).

One fact from `/802.11/Attach` is worth recording: **`4318` is on the wiki's
list of supported chip IDs**, alongside 4311, 4312, 4319, 4320, 4321 and
others. That is the first independent confirmation that the target card is
within the scope of the specification this project is written against.

### The one check here that isn't circular

Nearly every test in this tree compares the code against the same table the
code reads — deliberately, since the table is the thing under suspicion. There
is one exception, and it is the most informative assertion in the file:

The backplane's core-specific flag field is `0x3FFC0000` (from `/Backplane`).
Every 802.11 core flag — G Mode Enable, band width, PLL reference select, MAC
PHY clock control, PHY Reset, PHY Clock Enable — comes from a *different* page
(`/802.11/CoreFlags`). They all land inside that mask, and `PHY Clock Enable`
(`0x00040000`) sits exactly on its low edge. Two independently transcribed
pages agreeing on a boundary is real evidence; the rest of this file has none.

### A contradiction the code resolves by reasoning, not by guessing

`/802.11/MAC` says to suspend the MAC by clearing `MAC Enabled` and then
polling "until the MAC Suspended bit is unset". **The code waits for that bit
to be set — the opposite.**

The reason is the enable path on the same page, which says to write *only* the
MAC Suspended bit to the interrupt **status** register. Writing a bit to a
status register is how a latch gets acknowledged. So enable clears the latch,
and suspend must therefore wait for the hardware to raise it. Under the literal
reading, both paths wait on a bit that is already clear and `MacSuspend` would
return success instantly and always — which is the worst possible failure,
because the caller then touches the FIFOs of a MAC that is still running.

That is an argument, not an observation. The polarity is one line, it is
flagged in the source, and it is the first thing to invert if bring-up shows
suspend succeeding while the MAC is plainly still going.

### Other judgement calls, recorded

| decision | why |
|---|---|
| `BcmBus` grew separate 16-bit accessors | the IHR region and all PHY/radio registers are 16-bit, and on MMIO one 32-bit read is not two 16-bit reads — read side effects and write-only halves both punish the shortcut |
| radio reads do not touch the high data register | speculatively reading a register we have not established the behaviour of, during bring-up, on a machine with no way back from a bus hang |
| MAC suspend polls 3500 × 10µs and *returns failure* | 35ms is the documented worst case for a max-MTU frame to drain; a bounded wait that reports the truth beats an unbounded one that cannot |
| the dead-bus (`0xFFFFFFFF`) check happens *before* the write | otherwise a vanished card costs a 35ms stall, which on this OS is visible |
| step 1 of core reset quiesces DMA, but only if the core is up | resetting a core with DMA still live leaves the engine writing into host pages about to be reused, and Mac OS 9 has neither an IOMMU nor memory protection to catch it; a core still in backplane reset has no clock, so its DMA registers cannot answer |

## The DMA engine

`src/bcm/dma.c` implements the 32-bit engine used by 802.11 cores below
revision 11 — descriptor rings, slot arithmetic, engine programming, and
stopping. The 64-bit engine (revision 11+) is **not** implemented: the target
BCM4318's core is below 11, and writing the wider engine blind would double the
unverified surface for hardware this project cannot reach. `BcmDmaSupported()`
says so rather than misbehaving quietly.

This closes the sharpest edge flagged in the 802.11 section above: step 1 of
the core reset now actually quiesces the engines, and only when the core is up
(a core held in backplane reset has no clock, so its DMA registers cannot
answer).

### Two things the wiki does not state, and how they were settled

**Byte order — inferred, no supporting evidence.** Descriptors are read by the
card, not the CPU. This CPU is big-endian; PCI is little-endian. The wiki gives
every descriptor field as a bit mask and never says which end those bits live
at, because the drivers it was written from all run little-endian hosts where
the question does not come up. The code writes descriptors little-endian, on
the grounds that the card is a PCI device.

That is a guess with a reason attached, and it is **the single most likely
thing in `src/bcm` to be wrong**. It is confined to `BcmDmaPutLe32` and
`BcmDmaGetLe32` so that being wrong is a two-line fix. If hardware rejects
descriptors — protocol errors, or byte counts coming back absurd — flip those
two functions *first*. The second thing to try is the Big Endian Mode bit in
MAC Control (`0x00010000`), which exists precisely because this question has a
configurable answer.

**Index registers hold byte offsets, not slot numbers — inferred, but forced.**
The wiki says to write "the offset where processing should cease" and leaves
"offset" ambiguous. It cannot be a slot number: the *current descriptor
pointer* field is `0x00000FFF`, and a ring is at most one 4K page. Twelve bits
addresses every byte of a 4K page exactly; 4096 slots of 8 bytes would need
fifteen. The 64-bit engine agrees independently — `0x1FFF` against its 8K
maximum. Two field widths landing exactly on two page sizes is not chance.

### Checks here that are not circular

Like the core-flags check above, a few assertions compare *independently
transcribed numbers* rather than the code against its own table:

| check | what agreeing proves |
|---|---|
| eight engines × `0x20` from `0x200` ends at `0x300` | the engine stride and the PIO block's start were transcribed separately and meet exactly |
| twelve-bit descriptor pointer vs. 4K ring maximum | the index registers must be byte offsets |
| routing value `1` shifted to bit 30 gives `0x40000000` | the routing code and the documented "1GB window" are the same fact stated twice |

### Judgement calls, recorded

| decision | why |
|---|---|
| a ring whose bus address is not 4K-aligned is **refused**, not fixed up | the card would walk descriptors from somewhere else; with no memory protection the first symptom is unrelated corruption |
| a buffer address overlapping the routing bits is refused | those bits would be reinterpreted as a routing mode, silently pointing the card at different memory |
| callers may not set End Of Table themselves | it belongs to the ring's geometry; on a middle slot it truncates the ring silently |
| the descriptor's address word is stored **before** its control word | the control word is what makes a descriptor look valid to a card already walking the ring |
| one slot is always held back | a full ring and an empty one are otherwise indistinguishable, and the card is the other party to that ambiguity |
| an engine reading all-ones counts as *stopped*, not *stuck* | only five of eight are physically attached; the alternative fails every reset on every card |
| `BcmDmaStopAllEngines` continues past a wedged engine | an early return would leave the remaining engines running |
| core reset ignores the stop's return value | the backplane reset is the bigger hammer and takes the engine down anyway; stopping first makes it orderly, not possible |

## A real bus: the layers finally meet

Until now everything in `src/bcm` talked to a `BcmBus` of function pointers and
only ever met a mock. `src/bcm/pcibus.c` is the thing that makes those
sequences callable, and `src/ndrv/bcmmmio.c` is the Mac OS half that cannot be
tested here.

The split is deliberate. **All the decisions live on the testable side.**
`pcibus.c` owns the window logic and stays free of Mac OS headers; `bcmmmio.c`
is four accessors, a barrier and a delay, kept as dull as possible precisely
because nothing can check it but hardware.

### The window is the whole problem

The backplane is a 32-bit address space, but only **one 4K core window is
visible through PCI at a time**, selected by a register in PCI *config* space
(`0x80`). So a register read can require a config-space write first, and that
code runs on every single access in the driver. Get it subtly wrong and every
sequence built on top reads plausible values from the wrong core — a failure
that never announces itself. Hence 43 assertions on the window alone: ordering
(the window is programmed strictly *before* the access it governs), the bounded
read-back retry, cache invalidation, and what happens on failure.

**A failed window selection returns `0xFFFFFFFF`, not zero.** Zero is a
plausible register value — a disabled core, a cleared status word — that
callers would act on. The floating-bus pattern is one every caller in this tree
already distrusts: `BcmDecodeCoreId` yields vendor `0xFFFF`, which enumeration
skips, and both `Bcm80211IsResponding` and the DMA stop path check for it
explicitly. Failing into a value the callers already reject beats failing into
one they believe. Writes are dropped entirely — a write to the *wrong* core is
worse than no write at all.

### MMIO byte order is self-checking, unlike the descriptors

`bcmmmio.c` byte-swaps because PowerPC is big-endian and PCI is little-endian.
That looks like the same unverifiable guess as the DMA descriptors — but it
isn't, because **the chip identifies its own byte order**. Broadcom's backplane
vendor ID is `0x4243`, which is `"BC"` in ASCII, and ASCII read backwards is
unmistakable. `BcmPciCheckByteOrder` reads any core's ID High and returns
correct / swapped / unknown; the driver runs it at startup, logs the verdict,
and **refuses to go further unless it is correct**.

An absent device reads all-ones, whose vendor field is `0xFFFF` either way
round — reported as *unknown*, never as a byte-order fault, because the latter
would send someone flipping accessors to fix a card that isn't plugged in.

`SynchronizeIO()` after every MMIO write is not decoration. PowerPC stores to
device memory are posted; without the barrier, every ordered sequence in
`src/bcm` can be correct and still reach the hardware out of order.

### What actually ran on Mac OS 9

The bring-up path executed under the emulator, against the stand-in RTL8139:

```
bcm: EMULATOR BUILD -- BAR0 absent, using BAR1
pci: memory space ENABLED; bus mastering was already ON, not enabled by us
bcm: MMIO byte order unknown -- chip not answering
bcm: refusing to go further -- see bcmmmio.c
```

That is the config-space path, the MMIO accessors, the window write and
read-back, and the refusal — all executed on a real Mac OS 9 machine without
hanging it. It proves the plumbing runs; it proves nothing about Broadcom,
since there is no Broadcom part behind it. The `EMU_ANY_BAR` fallback exists
only because the RTL8139 keeps its registers in I/O space, so BAR0 is never
mapped and the driver would otherwise stop before any of this executed. It must
never be defined for a real build.

Bus mastering is **not** enabled — register and SPROM access do not need it,
and it is what lets the chip write into host memory on an OS with no IOMMU. It
is also not *cleared*, and the emulator shows it already on; the log reports
what it observes rather than what was intended.

## The frame path

`src/bcm/frame.c` covers what goes in front of a frame and what comes back:
the TX header, the PLCP header, the RX header, and transmit status. Pure
encode/decode over byte buffers, so it all runs under `make test`.

```
TX: [ TX header 0x64/0x68 ][ PLCP 6 ][ 802.11 frame ]
RX: [ RX header 30 ][ 2 pad? ][ PLCP 6 ][ 802.11 frame ][ FCS 4 ]
```

### The TX header depends on the microcode, not the chip

Two layouts are documented, keyed by **microcode** revision: 351, and 410 and
later. They differ in size (`0x64` vs `0x68`) and every field above `0x3E`
moves. So the frame path cannot be finalised until the firmware question is
settled — which firmware, reporting which revision.

That is a dependency, not a blocker: both layouts sit in one table and the
revision selects between them. Microcode **below 351 is not documented**, and
`BcmTxHeaderLayoutFor` returns NULL for it rather than handing back the nearest
one. A wrong header layout is not a wrong value in a field — it is the card
reading from offsets that mean something else entirely.

### Tests that are not circular, for once

Most of this tree can only check that the code does what the table says. The
PLCP header is the exception: it is defined by **IEEE 802.11, a published
standard**, and the wiki does not document it at all. So these are genuine
known-answer tests with constants from outside the project:

- **CRC-16/CCITT of `"123456789"` is `0x29B1`** — the standard check value.
- **Airtime is arithmetic anyone can redo.** 100 bytes is 800 bits: 800 µs at
  1 Mbit/s, 400 at 2, `ceil(800/5.5) = 146`, `ceil(800/11) = 73`.
- **The 11 Mbit/s length-extension bit.** 73 µs carries 803 bits for an
  800-bit payload — 3 bits of slack, so no extension. A 102-byte payload needs
  75 µs, carrying 825 bits for 816 — nine bits, a whole byte, so the bit is
  set. Both directions are tested.

Two structural checks are also non-circular. The **RX header is 30 bytes**, and
the DMA page independently says the first receive engine's frame offset "should
be 30" — different pages, same number. And each TX layout's last field (a
16-byte RTS frame) must fit inside that layout's own stated size, with at most
two bytes of slack; both rows pass, which would be unlikely if either the
offset or the size had been mistranscribed.

### Traps recorded

| trap | why it matters |
|---|---|
| CCK's PLCP LENGTH is **microseconds**; OFDM's is a **byte count** | the same field name means different things at different rates, and carrying one across is quiet and wrong |
| OFDM rate codes are not rates | `0xB` is 6 Mbit/s, `0xC` is 54 — the codes are chosen for Hamming distance, so the sequence looks scrambled and "obvious" ordering is wrong |
| short preamble lives in SERVICE bit 3, not SIGNAL | and is meaningless at 1 Mbit/s, since the short preamble is itself sent at 1 Mbit/s |
| the two pad bytes exist for IP alignment | an 802.11 frame starting at offset 2 mod 4 puts the IP header on a 4-byte boundary; a test asserts the arithmetic rather than trusting the comment |
| error flags never reject a frame | during bring-up a frame with a bad FCS is still evidence the receiver works |

### One thing left unresolved

The 802.11b PLCP header ends with a CRC-16, and **it is not established whether
this hardware expects the driver to supply it or computes it itself**.
`BcmBuildPlcp` computes it, because a CRC the hardware overwrites is harmless
while a missing one is not — the wrong way round of that choice is the safe way
round. The symptom if it is wrong would separate cleanly: OFDM has no PLCP CRC,
so failures confined to 1, 2, 5.5 and 11 Mbit/s point straight here.

Bytes 20–29 of the RX header are inside the 30-byte header but absent from the
wiki's field table, which stops at index 9. They are left alone rather than
invented.

## The firmware question, resolved

This gated two things — core init, and the TX header layout — and it was
research rather than hardware. The answers:

| question | answer | source |
|---|---|---|
| BCM4318's 802.11 core revision | **9** | users' `b43` boot logs |
| Does OpenFWWF support it? | **Yes** — supports BCM4306, BCM4311/1, BCM4318, BCM4320; "tested on 4306 and 4318"; requires core revision **≥ 5** | [openfwwf](https://github.com/fullstory/openfwwf), [Debian #513974](https://bugs.debian.org/513974) |
| Which TX header format? | **410** — OpenFWWF is "compliant with header format 410" | [b43-dev thread](https://b43-dev.infradead.narkive.com/OkUCcP5Q/opensource-firmware-now-accept-version-410-frames) |
| How does the driver learn the revision? | SHM `0x0000` (high 16) and `0x0002` (low 16) | `/802.11/ObjectMemory` |

Core revision 9 is a useful consistency check on two earlier decisions: it is
**below 11**, so the 32-bit DMA engine in `dma.c` is the right one and the
64-bit engine really is unnecessary; and it is **at or above 5**, which is
OpenFWWF's floor and also the floor for the documented microcode instruction
format.

So `src/bcm/frame.c` should be built against the **410 layout** (`0x68` bytes).
Both layouts stay in the table — the revision is read at runtime and selects —
but 410 is now the expected answer rather than an open question.

### The microcode revision is split across two words, high first

`BcmDecodeUcodeInfo` recombines SHM `0x0000` and `0x0002`. That ordering is a
trap worth naming: a driver reading a single word at `0x0000` gets the **high**
half, which is zero for every revision anyone has documented. The symptom would
be "no documented header layout" — `BcmTxHeaderLayoutFor(0)` correctly refuses
— which points nowhere near the actual mistake. There is a test for the
reversed case, which reports *implausible* rather than believing that the
microcode is revision 26 million.

`plausible` also separates two failures that look alike: an all-zero SHM means
no microcode has been loaded, and all-ones means the bus is not answering.
Neither is "an unexpected revision", and sending someone to investigate the
wrong one costs an afternoon.

### Two consequences worth knowing now

**OpenFWWF does not implement hardware cryptography**, and does not implement
the RTS/CTS handshake. RTS/CTS is no loss for a first driver. Hardware crypto
is a real constraint on milestone 6: encryption will have to be done in
software, or on different firmware. Better to know that before designing the
crypto path than after.

**The card in the mini is not yet confirmed to be a 4318.** Apple shipped
AirPort Extreme cards based on more than one Broadcom part, and while OpenFWWF
lists several of them, the core-revision floor of 5 is not guaranteed to be met
by all. This is the single most valuable thing `src/probe` will answer, and it
now has a specific question to answer rather than a general one: *what is the
802.11 core revision?* The driver already logs it.

## Microcode upload: less of a gap than it looked

The CoreInit page marks its individual steps "(to be detailed)", which reads at
first like the upload procedure being undocumented. It is not. **The step list
itself names the register and the exact bits**, and those bits are all in the
MAC Control table transcribed earlier:

| step | what the wiki says | what that is |
|---|---|---|
| 4 | "Reset PSM via MAC control register with *IHR Region Enabled* \| *PSM Jump 0*" | a bare write of `0x00000404` |
| 5 | "Load Microcode and PCM microcode" | stream into object memory selector 0, "Microcode Memory" |
| 6 | "start PSM using *Infra Mode* \| *IHR Region Enabled* \| *PSM Run*" | a bare write of `0x00020406` |
| 7 | "wait (up to one second) until MAC suspended is set in the MAC interrupt register" | the bounded wait |

Steps 4 and 6 are **bare writes, not read-modify-writes**. The specification
gives an exact value for each, and a PSM reset that preserved the previous
contents of MAC Control would leave the MAC enabled across it — which is not a
reset.

**One genuine gap remains: where the PCM microcode goes.** Step 5 names it and
nothing says which object or offset it uses. `Bcm80211LoadPcm` takes both
explicitly, so the unknown is the caller's to supply rather than this file's to
invent.

### The write-1-to-clear assumption is load-bearing in two places

`Bcm80211StartPsm` acknowledges the stale suspended latch and then waits for
it. If the interrupt status register set bits on write instead of clearing
them, that acknowledgement would immediately satisfy its own wait and the
function would report success with no microcode running — silent, and the worst
failure available here.

A mock modelling that register as plain storage produced exactly that false
success during development. The test mock now models write-1-to-clear
explicitly, which is also the semantics the MAC-suspend polarity argument rests
on. Two independent pieces of this driver depend on it; it deserves to be
stated rather than implied.

## Core init: eleven of twenty-six, and an inventory of the rest

`src/bcm/coreinit.c` runs the CoreInit steps whose offsets are documented. The
more useful half of the file is that it **reports the ones it skipped, and
why**.

A partial init that silently does eleven of twenty-six steps is worse than no
init: the card half-works, and every later failure has fifteen possible
explanations. So each step gets an outcome, and the driver logs the lot. When
something does not work on the mini, "what did we not do?" has a printed
answer.

Four outcomes, and the distinctions carry weight:

| outcome | meaning |
|---|---|
| `done` | performed |
| `SKIPPED, not documented` | the wiki does not say enough to write it |
| `SKIPPED, caller supplied nothing` | the write is documented; the value is missing |
| `not applicable` | this core revision or this driver's configuration |
| `done elsewhere` | the driver owns it (DMA rings, which need host memory) |

"We chose not to" is not "nobody knows how", and collapsing them would lose the
only information the report exists to carry. Six steps are marked
undocumented — PHY calibration, backplane timeout fixup, initial values, FIFO
sizes, MAC address/BSSID, crypto clear — and a test asserts each stays that
way. **If one ever flips to `done` without a wiki page behind it, something was
invented.**

### Ordering that the tests pin down

- **Interrupts are masked first.** Everything after puts the core through
  states where an interrupt would be meaningless, and on this OS an unexpected
  one during bring-up lands in a handler that is not ready.
- **The MAC is enabled last**, after the final shared-memory write. Enabling
  first would have it act on half-written state. Asserted by comparing
  positions in the write log, not by reading the code back.
- **Step 17 is a read-modify-write**, unlike the bare PSM control writes: the
  other TmStateLow bits were set by the core reset and must survive.

### Two judgement calls

**Step 14 writes both candidate offsets.** The SHM table lists `0x00A8` "last
broadcast/multicast frame ID" and `0x0108` "last posted Frame ID to the BCMC
FIFO", and does not say which the microcode reads. `0xFFFF` means "no valid
frame" in either, so the worst case of writing both is one redundant write —
while choosing wrongly leaves a stale frame ID the microcode may act on.

**Zero cannot double as "unset".** A zero antenna-swap threshold is a real
setting, so a caller who supplies nothing gets the step skipped and recorded,
not silently given a zero. Same for slot timing and the core revision.

### Half a step, admitted

Step 20 is recorded as `done` when only the **fallback** retry limits are
written. `0x0044` and `0x0046` are documented; the plain short and long retry
limits are named by the step but have no offsets in the SHM table. That is a
small lie in the report and it is flagged in the source rather than left for
someone to discover.

## Deliberately not done yet

`SpromDecode` takes words somebody else read; the reading itself is a
driver-side concern belonging with the backplane access code.

Core *initialisation* (`/802.11/CoreInit`) is also not written. Its 26 steps
are mostly microcode upload and SHM layout, and neither can be done honestly
before the firmware question is settled — OpenFWWF for core rev 5, per the
brief. Writing 26 blind steps would produce far more unverified code than the
existing three subsystems put together, with no way to run any of it.
