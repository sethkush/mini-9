# src/bwn: the radio, from FreeBSD

The G PHY and BCM2050 code is FreeBSD's `bwn` driver, taken from
`sys/dev/bwn` at commit `6b677718fba317b60572ad46645303f88405a542`.

| File | What it is |
|---|---|
| `if_bwnreg.h`, `if_bwn_phy_g.h` | verbatim |
| `if_bwn_phy_g.c` | FreeBSD's, with the changes below |
| `bwn_phyvar.h` | the parts of `if_bwnvar.h` the PHY code uses |
| `bwn_os9.h` | stands in for the kernel headers |
| `bwn_glue.c` | the functions the PHY code calls, adapted from `if_bwn.c` |
| `radio.h` | the interface the rest of the driver uses; ours |

## Changes to `if_bwn_phy_g.c`

1. The block of kernel includes is replaced by `bwn_os9.h` and `if_bwn_phy_g.h`.
2. The NRSSI table update subtracts 0xffff in 16 bits. In the original the
   result is a large negative `int`, so all 64 entries are clamped to -32.
   Marked `os9lives:` in the source.
3. Two left shifts of a possibly negative number are written as `* 64`. Same
   result, but defined.

## Licence

BSD, two clauses plus a condition on binaries: anyone distributing a built
driver has to include the NO WARRANTY disclaimer from the top of those files.
The notices must stay in the source.
