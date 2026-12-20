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
| `31h` | background mode semi-graphics, sprites on, two-colour sprites on, 64-sprite off, clip polarity normal | background fill, text inside the clip, semi-graphics outside it, and sprites |
| `39h` | the same as `31h` with bit 3 set, which MAME does not use | the same picture as `31h` |

Bits 0 and 1 are the background mode (none, semi-graphics, blocks), bit 2
limits sprites to 64, bit 4 enables them, bit 5 makes them two-colour, and
bits 6 and 7 invert the text clip. Bit 3 has no meaning in MAME's semantics.
`31h` sets bits 4 and 5 with a background mode of semi-graphics, so that byte
means semi-graphics, sprites and two-colour sprites. Its clip-polarity bits
are clear, so the clip is the normal one; an inverted clip is not implemented
because the bytes accepted here never ask for it. `39h` is `31h` with the
unused bit 3 set; the retail cartridge writes it for one frame during a
transition, so it is accepted and drawn exactly like `31h`.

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
5. Semi-graphics (`31h`, outside the clip): the map byte's eight bits light
   eight 4 by 4 blocks, bit 7 at the cell's top left, bit 6 to its right, then
   the next row down to bit 0 at the bottom right. A set bit takes the
   graphics foreground (the high nibble of `3401h`); a clear bit leaves the
   fill. A zero byte draws nothing.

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

Two-colour sprites are the entries whose index bit 5 is set when mode bit 5 is
set (indices 32 to 63 and 96 to 127). The base tile draws in its colour, then
a second tile draws at the same position in a colour from one of two lookup
tables, selected by the index bit 4:

```
table 0: 0 15 12 13 10 11 8 9 6 7 4 5 2 3 1 1
table 1: 0  1  8 11  2  3 10 9 4 5 12 13 6 7 14 15
```

The second tile is the base tile number XOR 8 when wide, XOR 1 when tall, XOR
9 for both. Because it is drawn at the same position, a wide or tall
two-colour sprite overdraws rather than adding tiles. A half sprite clears the
wide and tall bits before this step, so only its base tile draws. Entry 0 of
each table is never reached: a zero colour skips the sprite first.

## What is refused

A scene the renderer cannot draw completely is refused with
`MAPPY_RENDER_UNSUPPORTED` and the caller's buffer untouched, so a partly
drawn picture is never returned. The decision is made from the registers and
whether a character ROM is loaded, before any pixel is written.

After the target's video is complete, these are the only refusals:

| Scene | Why |
| --- | --- |
| any mode byte but `00h`, `03h`, `08h`, `31h`, `39h` | nothing is known about it; a measured need adds one |
| text needed but no character ROM | the glyphs are unknown; there is nothing to draw |
| `00h`, `03h`, `08h` with a non-empty clip | text is drawn in mode `31h` only, as built |

An active sprite is one whose colour nibble is nonzero and whose Y byte, after
its low bit, is nonzero. A sprite in a mode that has sprites disabled is not
active. A cell outside the clip in mode `31h` is semi-graphics, not a refusal.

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

## Frame comparison

At the title and gameplay frames of the reference script, our render of MAME's
video memory, our render of our own machine's video memory at the aligned
frame, and the state oracle all agree: every one of the 42,624 pixels is
compared and none differs, and the tolerated list below stays empty. The
formal frame check also passes both shots with no tolerated pixels. This is
agreement with MAME 0.289's model at the pinned driver commit on one machine's
private files. MAME's own source marks its screen parameters unverified, so it
is not evidence about the hardware on the owner's desk.

## What the checks show

On one machine's private files, at the two fixed frames of the fixed script,
our render of our own machine's video memory and MAME 0.289's own image of
those frames agree on every one of the 42,624 pixels, with no tolerated
rectangle; the state oracle finds no differing byte of video memory, and the
formal frame check passes both shots. This is agreement with MAME's model at
the pinned driver commit. Each renderer rule is also pinned by authored
hand-computed cases, a plane-model cross-check, sanitizers and mutation rows,
and video the target never uses stays UNSUPPORTED by name.

What this does not show:

- It is not evidence about a real console. The window offsets (the y offset is
  provisional), the palette, the sprite edge rules and the frame timing (guest
  cycle 0 taken as the start of blanking) are not verified against hardware,
  and MAME's own source marks its video parameters unverified. The owner's
  real-hardware comparison is OUTSTANDING.
- Silence is by construction: the retail sound path produces zero samples, so
  a check cannot contradict it and it says nothing about the guest.
- The target runs a play-like screen on its own, so a no-input control cannot
  show that no game started; the control is judged by pixels instead.

## Tolerated differences

None. A rectangle may be added only for a measured, named cause, recorded
here, and never over the controlled object.
