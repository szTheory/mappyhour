# Authored Epoch diagnostic

The diagnostic directly enters the Japanese NTSC Super Cassette Vision
cartridge at `0x8000`. The machine has a 4 MHz crystal and counts instruction
costs in states of two crystal periods: 2,000,000 states per second
([NEC catalog](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/nec/_dataBooks/1984_NEC_Microcomputer_Catalog.pdf),
pp. 4-11 and 4-13). Every cycle count here is a state count. A successful load
copies the 8 KiB cartridge payload, clears video RAM and the implemented CPU
registers, and resets the cycle counter. The preview runs a small uPD7801G
instruction subset. Stock firmware startup, interrupts, and addresses outside
the implemented cartridge, video, sound and port accesses remain outside this mode.

The guest loads DE with `0x2000`, loads A with `0x5a`, and stores A to the first
mapped video RAM byte. The store completes at cycle 24 and the guest then loops.
The negative program follows the same path with `0x59`. The diagnostic runner
evaluates the byte after a budget of 64 cycles. A guest fault reports its
instruction PC, opcode, address and elapsed cycles. If the opcode fetch itself
failed, the opcode field is zero. Refusals and guest stops use path-free output.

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

A player has, for each of two controllers, four directions and two triggers,
and on the console the keypad digits 0 to 9, CL, EN and pause. The library
takes them as one bit mask per frame (`MAPPY_INPUT_*` in `src/machine.h`), 25
bits in total, held for the whole frame. Unknown bits are refused without
advancing the machine. No host keys are assigned yet.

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

- Instruction encoding and cycle costs follow the [NEC μPD7801/7802 catalog](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/nec/_dataBooks/1984_NEC_Microcomputer_Catalog.pdf#page=162) and the [pinned MAME opcode table](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/devices/cpu/upd7810/upd7810_table.cpp).
- The Japanese CPU clock and the implemented video RAM window follow the [pinned MAME Epoch driver](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp) and [Takeda's hardware analysis](https://takeda-toshiya.my.coocan.jp/scv/scv.pdf).
