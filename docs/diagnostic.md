# Authored Epoch diagnostic

The diagnostic directly enters the Japanese NTSC Super Cassette Vision
cartridge at `0x8000`. The emulated CPU uses a 4 MHz clock. A successful load
copies the 8 KiB cartridge payload, clears video RAM and the implemented CPU
registers, and resets the cycle counter. The preview runs a small uPD7801G
instruction subset. Stock firmware startup, interrupts, and addresses outside
the implemented cartridge and video apertures remain outside this mode.

The guest loads DE with `0x2000`, loads A with `0x5a`, and stores A to the first
mapped video RAM byte. The store completes at cycle 24 and the guest then loops.
The negative program follows the same path with `0x59`. The diagnostic runner
evaluates the byte after a budget of 64 cycles. A guest fault reports its
instruction PC, opcode, address and elapsed cycles. If the opcode fetch itself
failed, the opcode field is zero. Refusals and guest stops use path-free output.

## Fixture provenance and format

`tests/fixture.c` is the complete original generation source. It contains the
diagnostic instruction bytes and an 8 KiB payload padded with zeroes. The
generator and its output use the project's Apache-2.0 license. The generator
uses no firmware, game data, external toolchain assets, or reference source code.

The preview container uses an eight-byte header with ASCII `MHDG`, version
byte 1, profile byte 1, and two zero reserved bytes, followed by the unbanked
cartridge payload. The header identifies a MappyHour diagnostic image.

From the source root, run `tools/check.sh` to build the generator and runner in
a temporary directory and exercise both fixtures. To inspect the witness
manually, redirect the compiled fixture generator's `witness` output to an
`.mhd` file and pass that file to the compiled diagnostic runner.

## Hardware references

- Instruction encoding and cycle costs follow the [NEC μPD7801/7802 catalog](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/nec/_dataBooks/1984_NEC_Microcomputer_Catalog.pdf#page=162) and the [pinned MAME opcode table](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/devices/cpu/upd7810/upd7810_table.cpp).
- The Japanese CPU clock and the implemented video RAM window follow the [pinned MAME Epoch driver](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp) and [Takeda's hardware analysis](https://takeda-toshiya.my.coocan.jp/scv/scv.pdf).
