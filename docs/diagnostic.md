# Authored Epoch diagnostic

The diagnostic directly enters the Japanese NTSC Super Cassette Vision
cartridge at `0x8000`. The machine has a 4 MHz crystal and counts instruction
costs in states of two crystal periods: 2,000,000 states per second
([NEC catalog](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/nec/_dataBooks/1984_NEC_Microcomputer_Catalog.pdf),
pp. 4-11 and 4-13). Every cycle count here is a state count. A successful load
copies the 8 KiB cartridge payload, clears video RAM, internal RAM and the CPU
registers, and resets the cycle counter. The diagnostic uses a small subset of
the uPD7801 instruction set; [the CPU notes](cpu.md) describe the whole core,
what it assumes and why it claims no hardware accuracy. Stock firmware startup,
interrupt wiring, and addresses outside the implemented cartridge, video,
internal RAM, sound and port accesses remain outside this mode.

The guest loads DE with `0x2000`, loads A with `0x5a`, and stores A to the first
mapped video RAM byte. The store completes at cycle 24 and the guest then loops.
The negative program follows the same path with `0x59`. The diagnostic runner
evaluates the byte after a budget of 64 cycles. A guest fault reports its
instruction PC, opcode, address and elapsed cycles. A prefixed opcode shows
both bytes, or the prefix alone if the second cannot be fetched. If the opcode
fetch itself failed, or an interrupt entry could not push, the opcode field is
zero. Refusals and guest stops use path-free output.

## Interactive diagnostic

The `diag` fixture variant is a second cartridge for the same header and 8 KiB
payload. It loops over the input ports and draws each control as a colored block
in the low-resolution background map. Holding player 1 trigger 1 also writes a
tone command to `0x3600`; releasing it writes the reset command.

### Input matrix

The guest drives one port A bit low to select a column and reads port B. A held
control reads 0. Selecting several columns reads the AND of them, and an
unselected port B reads `FF`. The wiring follows the I/O table in
[Takeda's hardware analysis](https://takeda-toshiya.my.coocan.jp/scv/scv.pdf),
which does not state polarity. Active-low reads and column ANDing follow the
[pinned MAME Epoch driver](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp).
Loading resets the port A latch to `FF`; this is a MappyHour choice.

| Port A | PB0 | PB1 | PB2 | PB3 | PB4 | PB5 | PB6 | PB7 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `FE` | P1 left | P1 up | P1 trigger 1 | P2 left | P2 up | P2 trigger 1 | | |
| `FD` | P1 down | P1 right | P1 trigger 2 | P2 down | P2 right | P2 trigger 2 | | |
| `FB` | | | | | | | 0 | 1 |
| `F7` | | | | | | | 2 | 3 |
| `EF` | | | | | | | 4 | 5 |
| `DF` | | | | | | | 6 | 7 |
| `BF` | | | | | | | 8 | 9 |
| `7F` | | | | | | | CL | EN |

Pause is port C bit 0, active low. The other port C bits read 0.

### Screen layout

Cells are (column, row) in the background map; the guest address is
`3000h + row * 32 + column`. A cell covers output pixels from
`x = 8 * column - 24` for 8 pixels and `y = 16 * row - 23` for 16 lines of the
192 by 222 image. An unlit control holds `EE`.

| Controls | Cells | Held byte |
| --- | --- | --- |
| P1 left, up, down, right, trigger 1, trigger 2 | (5,4) (6,3) (6,5) (7,4) (9,4) (11,4) | `CC` |
| P2 left, up, down, right, trigger 1, trigger 2 | (5,8) (6,7) (6,9) (7,8) (9,8) (11,8) | `CC` |
| Keypad 1, 2, 3 | (16,3) (18,3) (20,3) | `66` |
| Keypad 4, 5, 6 | (16,5) (18,5) (20,5) | `66` |
| Keypad 7, 8, 9 | (16,7) (18,7) (20,7) | `66` |
| Keypad CL, 0, EN | (16,9) (18,9) (20,9) | `66` |
| Pause | (23,3) | `88` |
| Sound marker | (23,5) | `44` |
| Last keypad key | (18,12) | see below |

The last-key cell keeps its value after release: `(n + 2) * 11h`, where `n` is
0 to 9 for keys 0 to 9, 10 for CL and 11 for EN. It is `00` until a key is
pressed. While more than one keypad key is held, the cell holds one of them,
depending on where in the guest's scan the frame ends.

### Controls

Each of the two controllers has four directions and two triggers. The console
has the keypad digits 0 to 9, CL, EN and pause. The library takes them as one
bit mask per frame (`MAPPY_INPUT_*` in `src/machine.h`), 25 bits in total,
held for the whole frame. Unknown bits are refused without
advancing the machine. The [libretro adapter](libretro.md#controls) assigns
pad buttons and keyboard keys to them.

## Instructions

These are the instructions the diagnostic is built from. The core runs the
rest of the uPD7801 set too, including HLT and the interrupt and timer
instructions; see [the CPU notes](cpu.md). An illegal encoding, `06`, `40`, `50` or an unused second byte
after a prefix, is a guest fault. IN and OUT (`4C 00` to
`4C BF`, `4D 00` to `4D BF`) reach the external bus, and SIO, MOV A,S, MOV S,A,
PEN and PEX the serial interface and port E. None of these is implemented: they
stop the guest with the reason `peripheral` and change nothing.

MOV stores PA, PB, PC, MK, MB, MC, TM0 and TM1. MOV A reads PA, PB, PC or MK
back: the port A latch, the keyboard rows, the pause bit or the mask. TM1:TM0 is
the timer period, and with MC bit 4 clear, port C bit 4 reads the timer output.
MB has no effect, and PER does nothing, which is assumed.

| Bytes | Instruction | States | Effect |
| --- | --- | --- | --- |
| `00` | NOP | 4 | none |
| `24 lo hi` | LXI D,word | 10 | DE takes the word |
| `2A` | LDAX D | 7 | A takes the byte at DE, cartridge or video RAM |
| `3A` | STAX D | 7 | store A at DE |
| `47 nn` | ONI A,nn | 7 | skip the next instruction if `A & nn` is nonzero |
| `4A nn` | MVIX D,nn | 10 | store `nn` at DE; A is unchanged |
| `4C C1` | MOV A,PB | 10 | A takes port B |
| `4C C2` | MOV A,PC | 10 | A takes port C |
| `4D C0` | MOV PA,A | 10 | port A takes A |
| `54 lo hi` | JMP word | 10 | jump |
| `57 nn` | OFFI A,nn | 7 | skip the next instruction if `A & nn` is zero |
| `69 nn` | MVI A,nn | 7 | A takes `nn`; ignored directly after another MVI A |
| `77 nn` | EQI A,nn | 7 | skip the next instruction if `A == nn` |

A skipped instruction is read whole, has no effect and costs its fetch only: 4
states for each opcode byte and 3 for each operand byte. That cost is assumed,
not verified on hardware. No encoding was checked on hardware; the sources of
each are graded in [the CPU notes](cpu.md#grades).
Stores go to video RAM (`2000h` to `3403h`), internal RAM (`FF80h` to `FFFFh`)
or the sound address `3600h`; a store anywhere else is a guest fault. Instruction
fetches and data reads take the cartridge (`8000h` to `9FFFh`), video RAM or
internal RAM; the sound address is write-only.

## Frame timing

A frame lasts `79648 / 4772727` of a second (about 59.9227 frames per second),
from 456 dots by 262 lines at 14,318,181 / 2 Hz in the pinned MAME driver, which
marks only the clock as verified. That is about 33,376.31 states. The machine
carries the fraction from frame to frame, runs only whole instructions that fit
and yields 801 or 802 samples per frame. No wall time is read.

The CPU models its interrupts and timer, but the machine drives no interrupt
pin: no vertical blanking source is wired. No firmware is mapped at
the interrupt vectors, so a guest that takes an interrupt stops with `fetch` at
its vector. The guest runs freely, and
the picture is a snapshot of video memory at the end of the frame, not a raster.

## Video

The diagnostic uses two values of the mode register at `3400h`: `00`, which
fills the picture with the background colour from `3401h`, and `03`, which
draws the low-resolution block map. A map byte colours the upper 8 by 8 block
with its high nibble and the lower block with its low nibble; nibble 0 shows
the background. Any other mode value reports unsupported. The retail modes,
with text, semi-graphics and sprites, are in [the video notes](video.md).

The output is a 192 by 222 window of the 256 by 256 plane, starting at x 24,
y 23. The y offset is provisional.

Pixels are colour indices 0 to 15, not RGB; conversion is left to hosts. Names
follow the pinned MAME palette: 1 black, 4 green, 6 cyan, 8 red, 12 yellow,
14 grey and 15 white. The diagnostic uses 1 for the background, 14 for unlit
controls, and 12, 6, 8 and 4 for controllers, keypad, pause and the sound
marker. The last-key cell also shows other indices, and nothing draws 15.

## Sound

This is a behavioral tone model, not a sound chip emulation. It accepts two
commands at `3600h`: `00` silences the output, and `02`, timbre, period, volume
starts a square wave. Any other first byte is a guest fault. A command takes
effect when the instruction writing its last byte completes, at sample
`states * 3 / 125` of 48,000 Hz mono signed 16-bit audio.

The mapping from command to sound is invented for this diagnostic: the half
period is `period + 1` samples, the amplitude is `(volume & 31) * 512`, and the
timbre is ignored. A change of period or volume restarts the wave; repeating the
sounding tone does not. The diagnostic's one cue, `02 00 17 10`, is 1,000 Hz at
amplitude 8192 and lasts while player 1 trigger 1 is held.

The command shapes follow Takeda's analysis, which calls its own sound data
provisional. Omitted: the uPD1771C firmware, the INT1 handshake and command
latency, the reset through port C bit 3, the timbres, detune, noise, 1-bit PCM
and output filtering.

## Evidence

The evidence for the machine is replay evidence: `tools/check.sh` feeds input
masks to it and inspects guest state, pixels and samples. The
[libretro adapter](libretro.md#evidence) is checked by a test host in the same
gate. No observed play or physical hardware is claimed. The one scripted
frontend launch is recorded in the [adapter notes](libretro.md#qualification).

The gate replays the cue against the `nosound` fixture variant, in which the
five writes to `3600h` are replaced by NOPs: the screen still responds and every
sample is zero. It also checks that replays repeat exactly, that splitting the
state budget changes nothing and that random cartridges and inputs stay within
the frame's bounds.

## Fixture provenance and format

`tests/fixture.c` is the complete original generation source. It contains the
diagnostic instruction bytes and an 8 KiB payload padded with zeroes. The
generator and its output use the project's Apache-2.0 license. The generator
uses no firmware, game data, external toolchain assets, or reference source code.

The preview container uses an eight-byte header with ASCII `MHDG`, version
byte 1, profile byte 1, and two zero reserved bytes, followed by the unbanked
cartridge payload. The header identifies a MappyHour diagnostic image.

From the source root, run `tools/check.sh` to build the generator and runner in
a temporary directory and exercise the fixtures and replays. To inspect the witness
manually, redirect the compiled fixture generator's `witness` output to an
`.mhd` file and pass that file to the compiled diagnostic runner.

## Hardware references

- Instruction lengths and cycle costs follow the [NEC μPD7801/7802 catalog](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/nec/_dataBooks/1984_NEC_Microcomputer_Catalog.pdf#page=162); encodings come from the [pinned MAME opcode table](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/devices/cpu/upd7810/upd7810_table.cpp). MAME is a behavioural reference only; none of its code is copied.
- The Japanese CPU clock and the implemented video RAM window follow the [pinned MAME Epoch driver](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp) and [Takeda's hardware analysis](https://takeda-toshiya.my.coocan.jp/scv/scv.pdf).
