# Debug harness: getting information off a machine with no memory protection

## The constraint

Mac OS 9 has no memory protection and no fault isolation for drivers. A bad
pointer in this driver does not produce a diagnostic — it corrupts something
unrelated and the machine stops, usually with no clue as to where. Crashes
typically need a physical power cycle.

That has a specific consequence for logging: **a log line only counts once it
has left the machine, or at least left the driver.** Anything sitting in a
buffer that dies with the crash is worthless precisely when it matters most.

## The design

Three pieces, split so that the risky part carries the fewest dependencies.

```
  driver (src/ndrv/log.c)          userland relay (src/probe)        host
  ┌────────────────────┐           ┌──────────────────────┐    ┌──────────────┐
  │ ring buffer in BSS │◄──────────│ finds buffer via     │───►│ UDP listener │
  │ own printf, no     │  raw ptr  │ Name Registry prop,  │ UDP│ timestamps + │
  │ libc, no OT        │           │ forwards over OT     │    │ appends file │
  └────────────────────┘           └──────────────────────┘    └──────────────┘
```

**1. Ring buffer in the driver's own BSS.** No allocation, no C library, no Open
Transport. `log.c` carries its own small `printf` subset for exactly this
reason: a driver that calls into the C library has taken on a dependency it
cannot count on during early boot, and Open Transport is worse — calling into
the network stack from driver context to report on the network driver you are
bringing up is a good way to deadlock.

Single producer, so no locking. `writeSeq` is bumped only after a byte is
stored, so a reader can detect overrun (`writeSeq - readSeq > size`) and say so
rather than silently printing garbage.

**2. Address published as a Name Registry property.** `LogInit` calls
`RegistryPropertyCreate` to publish the buffer pointer as `os9lives-log` on the
driver's own device node. Because OS 9 is a single address space, the userland
relay reads the buffer through that raw pointer — no shared-memory mechanism
needed. The `magic` field lets the relay sanity-check that the pointer is
really the buffer before it starts dereferencing it.

**3. Userland relay forwards over UDP.** Deliberately *not* in the driver.
Opening a UDP socket via Open Transport is straightforward from an application
and awkward-to-dangerous from driver context, so the split puts the OT
dependency where it is safe. Host side is `host/udp-log-listener.sh`.

Raw UDP, not AFP or file sharing: fewer moving parts between "driver code
executed" and "the line is on the other machine's disk".

## Which link

The Mini's built-in 10/100 ethernet is a completely separate subsystem from the
AirPort card, so it stays working while the wifi driver misbehaves. That is the
primary channel.

The FireWire link is the recovery path, not a log channel: when a hang takes the
ethernet stack down with it, boot the Mini into target disk mode (hold T), mount
its drive over FireWire from the Linux box via SBP-2, and recover whatever
reached disk. It is also the sane way to move firmware blobs and new driver
builds onto the machine when the network stack is not trustworthy.

## Status and honest gaps

All three pieces are written and build. What that does and does not mean:

- **Ring buffer, formatter, property publication** (`src/ndrv/log.c`): compiled
  into the NDRV, and **tested** — `make test` runs 15 host-native logic tests
  covering every conversion the formatter supports, the `'O9LG'` magic, property
  publication, and the wrap behaviour the relay depends on for overrun
  detection. This is portable C, so the tests are real tests, not smoke tests.
- **Ring reader** (`src/common/ringread.c`): the drain loop, overrun accounting,
  line splitting, and restart resync, factored out of the relay specifically so
  they could be executed off-target. **Tested** — 29 assertions in
  `test/test_ringread.c` covering the failure paths that otherwise only run when
  something has already gone wrong: overrun (including that the reported byte
  count matches the accounting), driver restart mid-stream, a partial line
  carried across drains, flush idempotence, CRLF handling, over-long line
  splitting, and rejection of a driver/relay size mismatch.
- **Relay** (`src/relay/relay.c`): now only the parts that genuinely need Mac OS
  — finding the buffer in the Name Registry, the Open Transport endpoint, and the
  poll loop. These compile and link; **none of them have been executed.**
- **Host listener** (`host/udp-log-listener.sh`): never run against a real
  sender.

### One Open Transport detail worth recording

The public OT entry points (`InitOpenTransport`, `OTOpenEndpoint`,
`CloseOpenTransport`) do not exist in `OpenTransportLib` at all — it exports only
`...Priv` forms. Under Carbon the public names are macros onto `...InContext`
calls, but this is a classic non-Carbon build, where they come from a **static
glue library** instead:

- `-lOpenTransportAppPPC` for applications (what the relay uses)
- `-lOpenTransportExtnPPC` for extensions and drivers

The glue must be listed *before* the import libraries. This will matter again at
milestone 4: a driver that talks to OT needs the `Extn` flavour, not `App`.

### The local-file fallback is weaker than it looks

The relay `fflush`es after every line, but on a hard hang the File Manager may
never commit its buffer to disk. `os9lives-relay.log` is a convenience, not a
crash record — UDP is the primary channel and target disk mode is the recovery
path, precisely because of this.

## Worth adding early

A network-controlled smart plug on the Mini's power. The
build → transfer → reboot → read-log loop is the tightest iteration cycle this
project has, and every crash otherwise costs a walk to the machine. This is
cheap to add and pays back immediately once the driver starts touching the
radio.
