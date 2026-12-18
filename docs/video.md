# Video

The renderer turns video memory and the character ROM into colour numbers, one
per pixel, over `mappy_render`. It is a pure function of the machine's state:
no wall time, no host, no buffers of its own. This page records what it draws,
what it refuses, and how far each statement is from the hardware.

**Grades.** The words are those of [the CPU notes](cpu.md#grades). Here
`emulator` is the pinned MAME driver
([`scv.cpp`](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp),
facts only, no copied code). Nothing here is hardware-verified: MAME's own
source marks its screen parameters as unverified, so a picture equal to MAME's
shows agreement with MAME's model, not with the machine on the owner's desk.

## Registers

All offsets are from the video base `2000h`.

| Address | Use | Grade |
| --- | --- | --- |
| `3000h` to `31FFh` | 32 by 16 map of 8 by 16 cells | emulator |
| `3200h` to `33FFh` | 128 sprites, 4 bytes each | emulator |
| `3400h` | mode | emulator |
| `3401h` | high nibble graphics foreground, low nibble background fill | emulator |
| `3402h` | text clip: low nibble times two is the column limit, high nibble the row limit | emulator |
| `3403h` | high nibble text foreground, low nibble text background | emulator |

### The mode byte

The byte is compared whole; no bit is examined on its own, because a byte the
target never writes can otherwise draw something plausible. These are MAME's
mode semantics and the exact bytes the renderer accepts:

| Mode byte | MAME's semantics of the bits | Drawn here |
| --- | --- | --- |
| `00h` | background mode none, sprites off | background fill |
| `08h` | background mode none, an unused bit set, sprites off | background fill |
| `03h` | background mode blocks, sprites off | the low-resolution block map |
| `31h` | background mode semi-graphics, sprites on, two-colour sprites off, 64-sprite off, clip polarity normal | background fill and text |

Bits 0 and 1 are the background mode (none, semi-graphics, blocks), bit 2
limits sprites to 64, bit 4 enables them, bit 5 makes them two-colour, and
bits 6 and 7 invert the text clip. `31h` sets bits 4 and 5 with a background
mode of semi-graphics, so that byte means semi-graphics, sprites and
two-colour sprites. Its clip-polarity bits are clear, so the clip is the
normal one; an inverted clip is not implemented because the bytes accepted
here never ask for it.

Which byte a given cartridge writes is not stated here and does not belong
here; the renderer accepts the bytes above and refuses every other value.

## Geometry

The visible window is 192 by 222 pixels of the 256 by 256 plane, starting at
plane position (24, 23). The y offset is provisional. Pixels are colour
numbers 0 to 15; the palette is the host's, and the adapter's table already
matches MAME's.

## The picture

1. The whole window starts as the background fill: the low nibble of `3401h`.
   The high nibble of `3401h` never enters the fill.
2. A map cell inside the clip shows text. The clip covers columns below the
   low nibble of `3402h` times two and rows below its high nibble; the cells
   before both limits are text and every other cell is not.
3. Text: the low seven bits of the cell's map byte select a glyph, eight rows
   of eight pixels taken from the character ROM at eight bytes per glyph. The
   leftmost pixel of a row is the most significant bit. A set bit takes the
   text foreground (the high nibble of `3403h`) and a clear bit the text
   background (its low nibble). The cell's lower eight rows are text
   background.
4. Block graphics (`03h`): the map byte's high nibble colours the upper 8 by 8
   block and its low nibble the lower one, and nibble 0 is the fill. This is
   the diagnostic profile's map, kept as it was.

## Sprites

The sprite table is 128 entries of four bytes at `3200h`: Y (bit 0 selects a
32-tall sprite), the clip nibble and colour nibble, X (bit 0 selects a 32-wide
sprite), and the tile (bit 7 selects a half sprite, bits 6 to 0 the tile). A
tile is 32 bytes of pattern RAM at `2000h` plus tile times 32. Each four-byte
group is two rows: the high nibbles the even row, the low nibbles the odd one,
four pixels each, the leftmost pixel bit 3.

- A sprite's pixels land at plane (X - 4 + bit, Y + 2 + row); a part whose X is
  below 4 is not drawn. Coordinates are 8-bit and wrap, so a tall sprite's
  second tile at Y + 16 can reappear at the top.
- A zero colour nibble or a Y with no bit above the tall bit skips the entry.
- A wide sprite draws a second tile at X + 16, a tall sprite a second tile at
  Y + 16. A half sprite keeps one quadrant: it drops the right half unless the
  wide bit is set (which also shifts X by 8), and drops the bottom half unless
  tile bit 6 and the tall bit select the bottom (which also shifts Y by 8).
- The clip nibble skips two pixel rows per step from the top. The lower half of
  a tall sprite uses the clip's low three bits when bit 3 is set, otherwise no
  clip.
- Earlier entries draw first, so a later entry covers an earlier one. Clear
  tile bits leave whatever lies beneath.

Two-colour sprites (mode bit 5 and sprite index bit 5) use the two lookup
tables and a second tile with a mapped colour. They are not built and are
refused, as the table below says.

## What is refused

A scene the renderer cannot draw completely is refused with
`MAPPY_RENDER_UNSUPPORTED` and the caller's buffer untouched, so a partly
drawn picture is never returned. The decision is made from the registers, the
map, the sprite table and whether a character ROM is loaded, before any pixel
is written.

| Scene | Why | Retired by |
| --- | --- | --- |
| any mode byte but `00h`, `03h`, `08h`, `31h` | nothing is known about it | plan 06-06, by a measured need |
| text needed but no character ROM | the glyphs are unknown | never: there is nothing to draw |
| `31h` with an active two-colour sprite (mode bit 5 and index bit 5) | the two-colour lookup tables are not built | plan 06-06 |
| `31h` with a visible map byte outside the clip | those cells are semi-graphics, not built | plan 06-06 |
| `00h`, `03h`, `08h` with a non-empty clip | nothing verifies text in those modes | plan 06-06, or never if the target does not need it |

An active sprite is one whose colour nibble is nonzero and whose Y byte, after
its low bit, is nonzero. A sprite in a mode that has sprites disabled is not
active.

## Oracle

Two private commands compare a picture with MAME's, at different seams, so a
disagreement names its layer. Both print fixed words and integers, and neither
prints a path, a pixel value or a coordinate.

- `python3 -I tools/private-oracle.py render` draws the video memory MAME held
  at each shot with the owner's character ROM and compares it with MAME's own
  image of that frame. A difference here is a renderer defect.
- `python3 -I tools/private-oracle.py frames` makes the same comparison with
  our own machine's video memory at the aligned frame. A difference here is
  anything but a renderer defect.

Each shot prints `video=` (the renderer's verdict), `compared=` (pixels
compared), `differing=` and where the differing pixels fall: `sprite` inside a
sprite's box, `cell` in a map cell inside the clip or holding a nonzero byte,
`other` elsewhere. `PASS` needs `video=ok`, every pixel of the picture compared
and nothing differing. A dump that is zero or the wrong size, a reference that
is uniform, and a shot the run never reached each fail; none passes.

## Title comparison

At the title frame of the reference script, our render of MAME's video memory,
our render of our own machine's video memory at the aligned frame, and the
state oracle all agree: every one of the 42,624 pixels is compared and none
differs, and the tolerated list below stays empty. This is agreement with MAME
0.289's model at the pinned driver commit on one machine's private files.
MAME's own source marks its screen parameters unverified, so it is not evidence
about the hardware on the owner's desk.

## Tolerated differences

None. A rectangle may be added only for a measured, named cause, recorded
here, and never over the controlled object.
