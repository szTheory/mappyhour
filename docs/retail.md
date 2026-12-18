# Retail profile

`mappy_load_retail` takes a 4 KiB firmware, an unbanked 8 KiB cartridge and,
optionally, a 1 KiB character ROM, and starts the CPU at the firmware's first
byte. This page records what the profile assumes and how to check it.

**A boot with real firmware and a real cartridge has not been observed.** The
tests use authored stand-ins that were written to agree with the assumptions
below, so a pass shows that the parts are wired together, not that real
firmware is satisfied by them.

## Grades

The words are those of [the CPU notes](cpu.md#grades): `datasheet`, `sibling`,
`emulator` and `assumed`. Here `datasheet` is the NEC data sheet linked there,
`emulator` is MAME ([board](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp),
[cartridges](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/devices/bus/scv/rom.cpp);
facts only), and a fact taken from a hobby analysis is `assumed`:

- TKD: <https://takeda-toshiya.my.coocan.jp/scv/scv.pdf>, whose author calls
  its sound section provisional.
- ENRI: <http://cmpslv3.stars.ne.jp/Scv/EnrScv.htm>.

Nothing here is hardware-verified.

## Memory map

| Addresses | Contents | Fetch and read | Write | Grade |
| --- | --- | --- | --- | --- |
| `0000` to `0FFF` | firmware, the CPU's internal ROM | yes | ignored, `firmware_writes` | place and reset at `0000`: datasheet; ignoring: assumed |
| `2000` to `3403` | video RAM and registers | yes | yes | emulator |
| `3600` | sound command | no | taken by the handshake | emulator |
| `8000` to `FF7F` | cartridge, repeating every 8 KiB | yes | ignored, `cart_writes` | repeats: emulator; ignoring: assumed |
| `FF80` to `FFFF` | internal RAM, 128 bytes | yes | yes | datasheet |

Everything else is unmapped and stops the guest, naming the access. That real
firmware and cartridges touch no other address is assumed (A7). The machine
does not look at the cartridge's first byte; that the firmware enters a
cartridge at `8001` only when `8000` holds `H` is assumed (ENRI).

## Port C

The direction of each pin follows MC (datasheet). PC0 and PC1 are inputs when
their MC bit is set, PC2 and PC7 are always inputs, and a clear MC bit gives
one of PC3 to PC6 to its control signal. An input reads the board and an output
reads its latch.

| Bit | Board use | Reads | Grade |
| --- | --- | --- | --- |
| 0 | pause, active low | 0 while pause is held | pin use: assumed (TKD) |
| 1 | not connected | 0 as an input | assumed (TKD) |
| 2 | ground | 0 | assumed (TKD); in control mode the pin is the SCS input, not modelled |
| 3 | sound reset out | the latch; 0 in control mode | latch: datasheet; control mode: emulator, and assumed for SAK |
| 4 | not connected | the latch; the timer output in control mode | datasheet |
| 5, 6 | bank select out | the latch; 0 in control mode | latch: datasheet; control mode: emulator |
| 7 | cartridge line, unused | 0 | emulator |

That the unwired and control-mode inputs read 0 is A4. The diagnostic profile
reads only the pause bit, and every other bit as 0.

## Vertical blanking

A frame has 262 lines and blanks from line 240 (emulator). Blanking drives INT2
(emulator), and the position in the frame comes from guest cycles alone, at
2,000,000 states a second and 4,772,727 / 79,648 frames a second (assumed).

Guest cycle 0 is taken to be the start of blanking (A5, assumed). MAME starts a
frame at line 0, so a comparison of early timing with it must allow for that.
Loading raises INT2 without latching a request.

INT2 requests on the edge that the ES bit of MK selects (datasheet; the bit
positions are emulator, see [the CPU notes](cpu.md)). That the firmware flips
ES so that both edges interrupt is assumed (TKD, ENRI). A real boot that counts
no vblank interrupt should check these bits first.

## Sound handshake

No sound processor is modelled and retail audio is silent. A byte written to
`3600` is taken and answered on INT1. The command rules are in `src/ack.c`,
which is the one place to change after the Phase 4 private trace says how the
real handshake goes. The level of PC3 itself is formed in `src/machine.c`: the
latch bit while MC gives the pin to the port, otherwise low.

| Rule | Grade |
| --- | --- |
| INT1 requests on its rising edge | datasheet |
| The sound processor drives INT1, and PC3 low holds it in reset | emulator |
| Every byte drops INT1, and every byte of a command but the last raises it again | assumed (TKD) |
| The commands are `00` alone, `02` and 3 bytes, `01` and 9 bytes, and `1F` up to the bytes `FE 00` | assumed (TKD) |
| A1: an acknowledge takes 85 us, 170 states | assumed, no source |
| A2: PC3 rising while no command is unfinished gives one acknowledge | assumed |
| A3: an unknown first byte is a whole command | assumed |
| PC3 falling forgets the command, cancels the pending acknowledge and drops INT1 | assumed |
| Bytes written while PC3 is low are still taken | assumed |
| A6: with MC giving PC3 to SAK, the pin reads and drives 0 | assumed |

## Counters

`MappyCounters` records what the guest did since the load. Every load clears it,
and it stays zero on the diagnostic profile.

| Counter | Counts |
| --- | --- |
| `firmware_writes`, `cart_writes` | bytes written to ROM and ignored |
| `cart_instructions` | instructions fetched at `8000` and above |
| `bank_selects` | PC5 or PC6 newly driven high; banks are not modelled |
| `bank_value` | the pins newly driven at the latest bank select, bit 0 for PC5 and bit 1 for PC6; zero until one, which `bank_selects` tells apart |
| `port_modes` | MB leaving `FF`, or PC3, 5 or 6 leaving port mode |
| `per` | PER executed, which does nothing |
| `video_register_writes` | bytes written to `3400` to `3403` |
| `vblank_irqs` | interrupts taken to `0020` |
| `sound_bytes`, `sound_unknown` | bytes written to `3600`, and those of them that start an unknown command |
| `sound_unknown_byte` | the first byte of the first unknown sound command; zero until one, which `sound_unknown` tells apart |
| `sound_acks` | acknowledges delivered on INT1 |

`bank_value` and `sound_unknown_byte` are records only: nothing reads them, and
they are never printed by the shareable tools. `private-oracle.py notes` writes
them to an ignored local file.

## Limits

- Retail video is not modelled. The registers at `3400` to `3403` are stored
  and counted only, although the renderer reads `3400` and `3401` as it does
  for the diagnostic. A real cartridge is likely to select a mode that is
  reported as unsupported.
- The character ROM is loaded and not drawn.
- Only an unbanked 8 KiB cartridge without RAM is taken.
- Audio is silent.

## Checking it

`tests/retail.c` checks the profile on the stand-ins of `tests/fixture.c`.
`tools/private-boot.py` boots your own files at 50, 170 and 1000 states of
acknowledge latency and takes its verdict from 170; see the
[maintainer workflow](maintainer-workflow.md#private-boot).
