# libretro adapter

`src/libretro.c` presents the machine to a libretro frontend as the core
`MappyHour`, version `0.1.0-preview`, for `.mhd` content. It runs the
[authored diagnostic](diagnostic.md) image format and no firmware or retail
cartridges.

The adapter only presents pictures and samples and routes input. Guest
behaviour and timing stay in the machine that the native tools use. It has no
save states, cheats, memory access, core options or special content loading,
and it does not act on the controller type a frontend selects.

## Loading and running

A load is refused, with one path-free log line, when the content is not a
well-formed image (`content malformed`) or names an unsupported format or
profile (`content unsupported`). A load is also refused if the frontend passes
no data or does not accept XRGB8888 pixels.

Each frame polls input once, runs one machine frame and submits one picture and
one batch of audio.

**Guest stop.** A guest fault is logged once with its reason, instruction PC,
opcode, address and cycle count, and the frontend is asked to show
`guest stopped (see log)`. The core does not ask the frontend to shut down. It
keeps submitting the last rendered picture, with 801 silent samples per frame.

**Unsupported video.** A video mode the machine does not render is logged once
as `video unsupported`, and the last rendered picture is submitted.

In both cases the picture is all zero (black) if no frame has rendered since
the content was loaded or reset. A picture from an earlier game is never shown.

**Reset** loads the retained image again. It clears the picture, returns the
keypad selection to 1 and lets a stop or unsupported video be reported again.

## Picture, sound and timing

The picture is 192 by 222 pixels, shown at 4:3. The 4:3 aspect is a
presentation choice; the hardware pixel aspect is not established. The frame
rate is 4772727 / 79648 (about 59.9227) frames per second. Audio is 48,000 Hz;
the machine's mono samples, 801 or 802 per frame, are copied to both channels.

The 16 colour numbers become XRGB8888 values taken from the palette in the MAME
file
[`src/mame/epoch/scv.cpp`](https://github.com/mamedev/mame/blob/75e10139652651946200cd5e70379c8772803dea/src/mame/epoch/scv.cpp)
at commit `75e10139652651946200cd5e70379c8772803dea`, identified there as
BSD-3-Clause. Only the colour values are used; no code is copied.

## Controls

### Pad

| RetroPad | Port 1 of the frontend | Port 2 of the frontend |
| --- | --- | --- |
| D-pad | Player 1 directions | Player 2 directions |
| B / A | Player 1 trigger 1 / 2 | Player 2 trigger 1 / 2 |
| Start | Console pause while held | unused |
| L / R | Previous / next keypad key | unused |
| X | Hold the selected keypad key | unused |
| Select, Y | unused | unused |

A pad reaches the 12 console keys through a selector. L and R step through
`1 2 3 4 5 6 7 8 9 CL 0 EN`, wrapping, once per press. The selection starts at
1 and returns to 1 on load and reset. Each change is shown as a frontend message
such as `Keypad: 5`; it changes neither the guest's picture nor its sound.
Holding X holds the selected key. L and R do nothing while X is held, and
pressing both in the same frame changes nothing.

### Keyboard

| Console key | Host keys |
| --- | --- |
| 0 to 9 | number row 0 to 9, keypad 0 to 9 |
| CL | Backspace, keypad period |
| EN | keypad Enter, `=` |

There are no keyboard keys for directions, triggers or pause in the core; the
frontend's own keyboard-to-pad binds provide them. The keypad keys avoid
RetroArch's default hotkeys and pad binds: for example `p` pauses the frontend,
Escape quits it, and Return, `x` and `z` act as pad buttons.

The keyboard is polled once per frame, with no keyboard callback. A key pressed
and released between two polls is lost.

## Evidence

The evidence so far is callback evidence from a test host: there has been no
frontend launch and no observed play.

`tools/check.sh` builds the module and `tests/libretro_smoke.c`, which loads it
as a frontend would, and runs them once plainly and once under
AddressSanitizer and UndefinedBehaviorSanitizer. The host checks each pad and
keyboard binding against the presented pixels, the selector and its messages,
the audio, load refusals, guest stops, unsupported video and reset.

It also loads 256 cases of random content and feeds random input from a fixed
seed. This is a bounded, repeatable run. Coverage-guided fuzzing is deferred.
