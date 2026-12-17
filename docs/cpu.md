# CPU core

`src/cpu.c` runs the uPD7801 instruction set, its interrupts, timer and halt
over the callbacks of a bus. It knows no memory map; `src/machine.c` supplies
one.

## What is claimed

The claim is **datasheet-conformant**: where the NEC data sheet states a
behaviour, a length or a state count, the core follows it and the tests check
it. Nothing here is hardware-verified. No chip, console, NEC user's manual or
third-party test vectors were available, and passing tests show agreement with
the sources below, not with silicon.

## Grades

Each row of `src/cpu_table.h` carries one grade for its encoding and one for its
timing.

| Grade | Source |
| --- | --- |
| `datasheet` | [NEC 1984 Microcomputer Catalog](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/nec/_dataBooks/1984_NEC_Microcomputer_Catalog.pdf), uPD7801/7802, pages 4-11 to 4-28 |
| `sibling` | [NEC uPD78C06 product description](https://frank.yueksel.org/other/sos/NEC_uPD78C06_uPD78C06A_1984.pdf), which prints binary opcodes for the common subset |
| `emulator` | [MAME's uPD7801 tables](https://github.com/mamedev/mame/tree/40330130d65a374f25aaec692e4d4ef878616c20/src/devices/cpu/upd7810), BSD-3-Clause |
| `assumed` | none of these |

The catalog prints no opcode bytes, so no encoding is graded `datasheet`. Of the
118 rows, 76 have `sibling` encodings and 42 `emulator` encodings; all have
`datasheet` timing. The encodings were cross-checked against facts in MAME's
tables. No MAME code was copied. The choices below, which no source settles or
where sources disagree, are outside the row grades.

## Assumed and emulator-derived choices

| Choice | Constant or place | Basis |
| --- | --- | --- |
| A skipped instruction costs its fetch only: 4 states per opcode byte and 3 per operand byte | `MAPPY_SKIP_OPCODE_STATES`, `MAPPY_SKIP_OPERAND_STATES` | assumed, modelled on MAME's cost tables for the sibling uPD7810 family. MAME's uPD7801 table charges the full cost instead |
| Interrupt entry costs 19 states, as SOFTI does | `MAPPY_IRQ_STATES` | assumed |
| One timer count is 8 states | `MAPPY_TIMER_PRESCALE_STATES` | data sheet: one count each 4 us |
| The timer period is (TM1:TM0 + 1) counts, STM restarts the prescaler and STM's own states are not counted | `advance_timer`, `start_timer` | assumed; MAME's period is one count shorter |
| The timer output is set by STM and stays reset from the first borrow to the next STM | `advance_timer` | assumed reading of the data sheet. If the chip outputs a square wave, port C bit 4 is wrong after one period |
| A halted CPU advances in steps of 4 states | `MAPPY_HALT_IDLE_STATES` | assumed |
| Reset sets MK to `FF`, which also selects the rising INT2 edge; MB and MC are `FF` and the timer counter `FFF` | `mappy_cpu_reset` | MB, MC and the counter are data sheet; MK is from the sibling and MAME |
| Reset clears the registers, SP, V, the port B and C latches and the pin levels, and sets the port A latch to `FF` | `mappy_cpu_reset` | assumed; `FF` on port A is a MappyHour choice |
| HC is the true binary half carry or borrow, carry-in included | `add`, `subtract` | assumed; MAME's ADC and SBB formula differs |
| DAA's conditions are MAME's, except that a half carry also adjusts a low digit of 3 | `decimal_adjust` | emulator, corrected for 9 + 9 + 1 |
| SOFTI is never skipped, pushes a pending skip, clears SK, L1 and L0, and leaves IFF alone. The SIRQ flag is not modelled | `instruction`, `run` | assumed |
| BLOCK can be interrupted between bytes | `block` | assumed |
| BLOCK leaves CY alone | `block` | data sheet, against MAME |
| PER (`48 3C`) does nothing | `MAPPY_OP_PER` | assumed harmless: the console uses the external bus |
| `48 2C` is PEN | row table | by elimination; MAME names it PER |
| INT2 and INTS use mask bits `08` and `10`, and bit `20` selects the INT2 edge | `MAPPY_IRQ_INT2`, `MAPPY_IRQ_INTS`, `MAPPY_MK_ES` | emulator |
| INTS requests on a rising edge | `mappy_cpu_set_line` | assumed |
| Priority is INT0, INTT, INT1, INT2, INTS | `pending` | data sheet; MAME takes the lowest first |
| JRE takes 13 states | row table | data sheet; MAME has 17 |
| CALB is one byte | row table | data sheet; MAME has 2 |
| RETI restores only the six defined PSW bits | `interrupt_return` | assumed |
| With interrupts disabled, a request releases HLT and execution goes on | `mappy_cpu_decode` | sibling and MAME |
| A skipped instruction still ends a string of MVI A, MVI L or LXI H unless it is part of that string | `string_flags_kept` | emulator |

A wrong state count shifts the timing of anything paced by the CPU. A wrong
mask bit or edge would keep an interrupt from firing.

## Stops

A guest stop is permanent until the next load. It reports the instruction's PC,
opcode, address and the elapsed states, and no path. A prefixed opcode shows
both bytes. The opcode is zero if the first byte could not be fetched or an
interrupt entry could not push.

| Name | Meaning |
| --- | --- |
| `opcode` | illegal encoding: `06`, `40`, `50` or an unused second byte after a prefix |
| `fetch` | an instruction byte is in unmapped memory |
| `read` | a data read is from unmapped memory |
| `write` | a store is to memory that takes none |
| `sound` | the sound model refused a command byte |
| `peripheral` | IN, OUT, SIO, MOV A,S, MOV S,A, PEN or PEX: not implemented |
| `clock-limit` | the state counter would overflow |

A stopping instruction changes nothing. `budget` is the normal end of a run, and
`unloaded` and `refused` reject a call without running the guest. A halted guest
that nothing wakes is not a stop: it uses up its budget.

For a guest that runs without stopping but does not get where it should,
`tests/checkpoint.h` runs an ordered list of conditions on the machine state and
names the last one reached.

## Memory map of the MHDG profile

The diagnostic profile enters the cartridge at `8000`. No firmware is mapped.

| Addresses | Contents | Fetch and read | Write |
| --- | --- | --- | --- |
| `2000` to `3403` | video RAM | yes | yes |
| `3600` | sound command | no | yes |
| `8000` to `9FFF` | cartridge | yes | no |
| `FF80` to `FFFF` | internal RAM, 128 bytes | yes | yes |

Everything else is unmapped, the interrupt vectors, the CALT table at `0080` and
the CALF area at `0800` included.

## Interrupts driven

The core takes all five sources, and the timer (INTT) and SOFTI work within it.
The MHDG profile drives none of the pins INT0, INT1, INT2 and INTS. The retail
profile drives INT2 from vertical blanking and INT1 from the sound handshake;
[the retail profile](retail.md) records both, its memory map and port C.

## Omissions

Port E and the serial interface are not implemented. MB is stored and has no
effect. On the MHDG profile only bit 4 of MC (the timer output) has one. The
WAIT and HOLD signals and bus timing within an instruction are not modelled.
