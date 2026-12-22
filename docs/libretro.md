# libretro adapter

`src/libretro.c` presents the machine to a libretro frontend as the core
`MappyHour`, version `0.4.0-preview`, for `.mhd`, `.bin` and `.0` content. The
[authored diagnostic](diagnostic.md) image format needs no firmware. An 8 KiB
cartridge also runs with the user's own firmware in the system directory,
reaching the title and first gameplay screen. Retail play is audible with the
behavioral sound model, and [the audio notes](audio.md) pin the mappings;
video the target does not use is refused. Real hardware has not been compared.

The adapter only presents pictures and samples and routes input. Guest
behaviour and timing stay in the machine that the native tools use. It has no
save states, cheats, memory access, core options or special content loading,
and it does not act on the controller type a frontend selects.

## Loading and running

The extension is not trusted. Content that begins `MHDG` or is exactly the size
of a `.mhd` image loads as an image, and content of 8192 bytes as a cartridge.

A cartridge needs `upd7801g.s01` (4096 bytes) in the frontend's system
directory, and `epochtv.chr.s02` (1024 bytes) for text: the title and gameplay
use it, and a text scene without it is refused as unsupported video. The core
reads both at load only. The `.info` file marks both optional because the
diagnostic needs neither.

The core logs refusals, guest stops and unsupported video at the libretro error
level, and `content loaded` and `unloaded` at the info level. The error level
keeps them when a frontend's core log level is raised. It does not turn logging
on: RetroArch 1.22.2 without `--verbose` writes no core line at any level.

So each refusal, guest stop and unsupported video mode is also sent to the
frontend as an on-screen message that carries the reason itself. It contains no
path and asks for ten seconds (600 frames through the older message call). A
frontend's notification settings can hide it.

A load is refused, with one path-free log line and message, when the content is not a
well-formed image (`content malformed`), names an unsupported format or
profile (`content unsupported`), or is neither an image nor 8192 bytes
(`cartridge wrong size`). For a cartridge it is refused when `upd7801g.s01`
cannot be found (`firmware missing`), cannot be read (`firmware unreadable`)
or has another size (`firmware wrong size`), or when `epochtv.chr.s02` is there
and cannot be read (`character ROM unreadable`) or has another size
(`character ROM wrong size`). A file cannot be read when it cannot be opened or
read, or its path is 4096 characters or more. A load is also refused if the frontend passes no
data (`content missing`) or does not accept XRGB8888 pixels
(`XRGB8888 unsupported`). A refused load leaves a running game as it was.

A system file of the right size whose CRC-32 is not the one MAME records still
loads, with a warning at the warn level and on screen: `firmware unrecognized`
or `character ROM unrecognized`. The cartridge is not hashed.

Each frame polls input once, runs one machine frame and submits one picture and
one batch of audio.

**Guest stop.** A guest fault is logged once with its reason, instruction PC,
opcode, address and cycle count. An opcode with a prefix byte shows both bytes,
as four hex digits. The message shows all but the cycle count, for example
`guest stopped: opcode pc=8005 opcode=06 address=8005`. The core does not ask
the frontend to shut down. It keeps submitting the last rendered picture, with 801 silent samples per frame.

**Unsupported video.** A video mode the machine does not render is logged once
as `video unsupported`, shown once as that message, and the last rendered
picture is submitted.

In both cases the picture is all zero (black) if no frame has rendered since
the content was loaded or reset. A picture from an earlier game is never shown.

**Reset** loads the retained image, or cartridge and system files, again. It clears the picture, returns the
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
| L / R (Xbox LB / RB) | Previous Keypad Key / Next Keypad Key | unused |
| X (Xbox Y) | Press Selected Key, while held | unused |
| L2, R2 (Xbox LT, RT) | unused | unused |
| Select, Y | unused | unused |

A pad reaches the 12 console keys through a selector. L and R step through
`1 2 3 4 5 6 7 8 9 CL 0 EN`, wrapping, once per press. The selection starts at
1 and returns to 1 on load and reset; L or R already held then does nothing
until pressed again. Each change is shown as a frontend message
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
Escape quits it, and Return, `x` and `z` act as pad buttons. These binds, and
the pad binds listed in the package's `README.txt`, are taken from RetroArch's
defaults and have not been run with this core.

The keyboard is polled once per frame, with no keyboard callback. A key pressed
and released between two polls is lost.

## Evidence

There are two kinds of evidence: callbacks seen by a test host in the gate,
and scripted launches in a real RetroArch, recorded under
[Qualification](#qualification). There has been no observed play.

`tools/check.sh` builds the module and `tests/libretro_smoke.c`, which loads it
as a frontend would, and runs them once plainly and once under
AddressSanitizer and UndefinedBehaviorSanitizer. The host checks each pad and
keyboard binding against the presented pixels, the selector and its messages,
the audio and its exact sample total over 600 frames, load refusals, guest
stops, unsupported video, that both keep a picture already drawn, and reset.
With authored stand-ins for the firmware and cartridge it also checks a
cartridge boot, the refusals and the two warnings. No real firmware or
cartridge has been run.

It also loads 256 cases of random content and feeds random input from a fixed
seed. This is a bounded, repeatable run. Coverage-guided fuzzing is deferred.

## Qualification

Dated 2026-12-16. One archive of `0.1.0-preview`, built and
launched in containers. It was later published unchanged as the `v0.1.0-preview` prerelease.

This record replaces the one for revision `c7413bb`, after guest stops, load
refusals and unsupported video gained on-screen messages that carry the reason,
and the `quiet-stop` case began checking that the message is drawn. Rerun on the
revision below: the gate in the working checkout and in a fresh clone, the Linux
GCC gate, the package build with its smoke test, and all nine RetroArch cases,
reusing the two existing build and frontend images. Not rerun: the manual
mutation of the RetroArch check's expected cell.

### Artifact

- Tested revision: `b8531e6bbd4fe09346fc069ef4ab640107107bf8`
- Archive: `mappyhour-0.1.0-preview-linux-x86_64.tar.gz`
- Archive SHA-256:
  `e0a5505feccd649c05ef161da446889e5cf7f0085d599b798adb83093621e0be`
- Module SHA-256:
  `7aa7fc27e993a71c532114ca6027e16d3d2fbb4f7e0027416438f47607d78ed6`
- Build image:
  `ubuntu@sha256:b000e69a50ff940390233025e7a337fb8469b509e2334fa4d018ac30f3e18cdb`
  (22.04)
- Compiler: `gcc (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0`
- glibc-max, the minimum glibc this module needs: `GLIBC_2.14`
- Smoke test of the module extracted from the archive, in the package build:
  passed (`libretro ok inputs=25 keypad=12 keyboard=24 lifecycle=checked
  random=256`)

### Gates on the same revision

- Gate: `tools/check.sh` passed in the working checkout and, source only, in a
  fresh clone, both with Apple clang 21.0.0.
- Linux GCC gate: passed, image
  `ubuntu@sha256:2cdbdced2e493da98397988c0b9d4da21e8d4e4294a9bda51ee17d2df95e246a`
  (24.04), x86-64 (emulated), `gcc (Ubuntu 13.3.0-6ubuntu2~24.04.2) 13.3.0`,
  revision `b8531e6bbd4fe09346fc069ef4ab640107107bf8`. This was a container run,
  not CI.
- GitHub Actions act: not used. The phase changes nothing under `.github/`, the
  one CI job only checks out full history and runs `tools/check.sh`, and no
  difference appeared between the direct runs.

### RetroArch launch

- Frontend image:
  `ubuntu@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd`
  with the Ubuntu snapshot `20261214T000000Z`
- RetroArch 1.22.2 (`1.22.2+dfsg-2ubuntu1`), binary SHA-256
  `b74b401106ecac95029737f859ef784ad9ac8f5a57651c39ff9769e370312fe5`
- `ca-certificates` in that image: `20261130ubuntu0.26.04.1`
- Environment: amd64 emulated by Docker on an Apple Silicon Mac, Xvfb, `glcore`
  on llvmpipe, non-root, no network, ALSA capture to a file

| Case | What it did | Outcome |
| --- | --- | --- |
| pad | Held B through the remote pad | passed: trigger cell and sound marker lit, audio peak 9387 |
| idle | No input | passed: cells stayed grey, every sample zero |
| selector | R, then held X | passed: key 2 and last-key cells lit, frontend logged `Keypad: 2` |
| keyboard | Held keypad 5 on the X keyboard, remote pad off | passed: key 5 cell lit |
| bad-content | Truncated image | passed: refused as `content malformed` in the log and as a message, exit status 1 |
| guest-stop | Faulting image, core log level set to errors only | passed: logged the `guest opcode` core error and the `guest stopped: opcode …` message, no core info line |
| quiet-stop | Faulting image without `--verbose`, screenshots about 5 and 17 seconds after the frontend first answered | passed: the message was drawn and later gone; the guest stop was not in the log |
| no-sound | Held B on the image without sound writes | passed: trigger cell lit, every sample zero |
| input-off | Sent the B press with the remote pad off | passed: trigger cell stayed grey |

### Proves

This archive's module and fixture load in this RetroArch build, scripted input
changes the presented picture, and samples reach the ALSA device. With logging
on, a guest stop is still logged when the core log level is errors only. With
logging off, this RetroArch draws the guest-stop message; the saved screenshot
was opened and reads `guest stopped: opcode pc=8005 opcode=01 address=8005`.
That is one screenshot inspection, not play. The check itself asserts only that
something bright is drawn and then disappears.

### Steam Deck load check

Reported by a separate Deck QA pass on the archive above, not by these scripts:
the archive digest and every member checksum matched, and on a Steam Deck the
packaged core loaded `diag.mhd` in an isolated RetroArch Flatpak and unloaded
cleanly after a bounded run. The receipt is kept outside the source tree. The
Flatpak version was not reported here. This covers archive integrity and the
load and unload path only, not the picture, sound, controls, the guest-stop
message or ES-DE.

### Not verified

- ES-DE dispatch not observed.
- Deck play not observed.
- Observed or audible play.
- A physical controller.
- Native x86-64 hardware.
- Flatpak RetroArch beyond the Deck load and unload above, or Steam RetroArch.
- The launch command and `--appendconfig` isolation in the package's
  `README.txt`, as written.
- RetroArch's default keyboard binds (arrows, `z`, `x`, `s`, `q`, `w`, Return,
  `p`, Escape). The only keyboard case drove keypad 5, a core binding.
- The menu loading path and Core Info display. The frontend log does not show
  the `.info` being read, so only name and field consistency is claimed.
- A second controller in the frontend; the test host covers it.
- Keypad keys other than 2 by pad and 5 by keyboard in the frontend; the test
  host covers all of them.
- Refusal messages as drawn on screen. With content on the command line this
  RetroArch exits after the refusal; only the frontend's log line for the
  message was checked. Loading bad content from the menu was not tried.
- The unsupported-video message in the frontend; the test host covers it.
- The selector message as drawn on screen; only its log line was checked.
- The messages at other window sizes, on a Deck screen or with menu widgets
  off.
- A log line without `--verbose`. This RetroArch wrote no core line then.
- Turning logging on from the RetroArch menu.
- L or R held across a load or reset in the frontend; the test host covers it.
- Latency and cadence.
- Hosted CI for the package build or the RetroArch check. Hosted CI runs only
  `tools/check.sh`; it passed on `4e8ea8f`, after the archive was built.

### Stand-in cartridge, refusals and second port

Dated 2026-12-17. Added to the record above, which is unchanged and describes
its own archive. The firmware and cartridges here are authored stand-ins. No
real firmware, cartridge or device was run, and this is not the published
archive.

- Tested revision: `7bd019bd6965257765abd64b61d2868cda0e7690`
- Archive SHA-256:
  `80e5bf6101242f9632ce23a09b9c872cac20af39c020db05e3149d1be1ef5e38`
- Module SHA-256:
  `19a4f74aa7ad51339a3a41827a0f7cf8915be55f98f737d05cbb70c257228ad0`
- Built from a fresh clone in the same build image and compiler as above, and
  launched in the same frontend image and RetroArch binary, amd64 emulated on
  an Apple Silicon Mac, no network
- All 13 cases passed: the nine above and the four below

| Case | What it did | Outcome |
| --- | --- | --- |
| retail | Stand-in cartridge, stand-in firmware from the system directory, without `--verbose`, held B | passed: the block at (9,4) went from grey to yellow on a black background, clean exit, no core line in the log |
| quiet-refusal | Without `--verbose`, with `--load-menu-on-error` and the RGUI menu: no firmware, then a 1023-byte character ROM, then no content as a control | passed: each refusal drew a message that was later gone, the two differed, the control changed no bright pixel, neither reason was in the log |
| quiet-retail-stop | Stand-in cartridge that stops the guest, without `--verbose` | passed: the message was drawn and later gone; the stop was not in the log |
| port-two | Held B on the frontend's second port (index 1) | passed: the player 2 trigger 1 cell lit and the player 1 cell did not |

The saved screenshots were read once. They show `firmware missing`,
`character ROM wrong size` and
`guest stopped: opcode pc=8001 opcode=06 address=8001`. The check itself
compares bright pixels; it does not read text.

With the menu up, this RetroArch's `SCREENSHOT` holds its notices but not the
menu. A one-off capture of the virtual display, on an archive with the same
module built from `6cfbee1`, showed `firmware missing` drawn over the menu. The
check does not repeat that capture.

A refusal is drawn only if the frontend stays up. That was tried with
`--load-menu-on-error`; a load chosen from the menu was not tried. A default
command-line launch exits with status 1 after a refusal (`bad-content`), so
nothing stays on screen to read. Since this record, the package's launch and
ES-DE commands pass that option. Neither command has been run as written.

The two quiet-stop cases have since been tightened: the first screenshot is
taken 6 seconds in, and each runs a control that neither stops nor draws and
must be black at both times. The table above describes the earlier form.

### 0.2.0-preview archive

Dated 2026-12-18. The `0.2.0-preview` archive, built from a clean `main` and
launched in containers. Published on 2026-12-19 as a pre-release at
`v0.2.0-preview`, after the downloaded draft's digest matched `40ff5679` and
`tools/check-private-content.py` reported PASS on it. The release notes are the
record of what was and was not observed.

#### Artifact

- Tested revision: `62a2f7c073c92ffdd505db48bec7c419922ffe4c`
- Archive: `mappyhour-0.2.0-preview-linux-x86_64.tar.gz`
- Archive SHA-256:
  `40ff5679bfe176e743172229a095f3fc4d092cad09a6bde4741a2c51a9cb53af`
- Module SHA-256:
  `372f599c72bcb6973e5321477a7a37a85bbf78ab86c9b77c12e19ac366447c05`
- Build image:
  `ubuntu@sha256:b000e69a50ff940390233025e7a337fb8469b509e2334fa4d018ac30f3e18cdb`
  (22.04)
- Compiler: `gcc (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0`
- glibc-max, the minimum glibc this module needs: `GLIBC_2.14`
- Smoke test of the module extracted from the archive: passed
  (`libretro ok inputs=25 keypad=12 keyboard=24 lifecycle=checked random=256`)

The archive was rebuilt from `62a2f7c` after the shipped README's
character-ROM guidance was corrected; the module is unchanged from `fa26cae`.

#### Gates on the same revision

- Local gate: `tools/check.sh` passed under Apple clang, 157 s.
- Hosted: the linux job passed in 4m7s with GCC on the runner; the package
  job passed in 1m54s, its module built by GCC 11.4.0 in the pinned 22.04
  image.

#### RetroArch launch

- Frontend image:
  `ubuntu@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd`
  with the Ubuntu snapshot `20261214T000000Z`
- RetroArch 1.22.2, binary SHA-256
  `b74b401106ecac95029737f859ef784ad9ac8f5a57651c39ff9769e370312fe5`
- `ca-certificates` in that image: `20261130ubuntu0.26.04.1`
- Environment: amd64 emulated by Docker on an Apple Silicon Mac, Xvfb, `glcore`
  on llvmpipe, non-root, no network, ALSA capture to a file

All 13 cases passed in three shards (5, 4 and 4), and the counts summed to 13:
`pad`, `idle`, `selector`, `keyboard`, `bad-content`, `guest-stop`,
`quiet-stop`, `no-sound`, `input-off`, `retail`, `quiet-refusal`,
`quiet-retail-stop` and `port-two`. The `retail` case used stand-in firmware and
a stand-in cartridge: the block at (9,4) went from grey to yellow on a black
background, clean exit, no core line in the log. `quiet-refusal` drew two
differing messages (976 and 1356 bright pixels, 1212 between them) and its
control changed no bright pixel. The `pad` case's audio peak was 9387.

#### Proves

The archive's module and fixture load in this RetroArch build, scripted input
changes the presented picture, refusals and guest stops are drawn with logging
off, and the second port works. The retail case proves the stand-in path, not
real content.

#### Private qualification

At the same revision, `python3 -I tools/private-qualify.py` over the owner's
private files ended `PASS`, with every stage `PASS` (the stage verdicts; the
full figures are in the local log):

```
private-qualify: firmware=known chr=known
private-qualify: stage=boot result=PASS reason=none
private-qualify: stage=frames result=PASS reason=none
private-qualify: stage=play result=PASS reason=none play_frames=3940 still_max=0 nonzero_samples=0 effect=256
private-qualify: stage=replay result=PASS reason=none
private-qualify: stage=ramff result=PASS reason=none
private-qualify: PASS
```

The title and gameplay are exact against MAME in the render, frames and state
oracles; the minute of play has no stop, freeze or unsupported frame and ends
in the gameplay scene; the idle run reaches the play state by itself. The full
log is in `.local/qualify/log.txt`. [The video notes](video.md) state what the
comparison shows and what it does not.

#### Not verified

- Gameplay through the exact archive with the owner's real firmware and
  cartridge in RetroArch; only stand-ins were used.
- The title and gameplay on real hardware; the owner's comparison is
  outstanding.
- ES-DE dispatch, Deck play, audible sound, physical controllers, native
  x86-64 hardware, Flatpak or Steam RetroArch, the launch command in a real
  frontend (the gate runs the command strings with stub programs), the menu
  path, messages at other window sizes, and latency or cadence.
- The qualification tests a source build, not the archive; acceptance records
  the archive digest separately.

Still open: gameplay through a published archive, gameplay through the
`0.2.0-preview` archive with real firmware and a real cartridge, refusals and
stops with real firmware and cartridges, refusals on a default command-line
launch, ES-DE dispatch and Deck play.

### 0.4.0-preview archive

Dated 2026-12-20. The `0.4.0-preview` archive, built from a clean `main` in
the pinned container and launched in containers. Published on 2026-12-20 as a
pre-release at `v0.4.0-preview`, with build provenance and an immutable
release. The release notes are the record of what was and was not observed;
the release receipt is the machine record.

#### Artifact

- Tested revision: `ba16d85d3374042a787988aacb920d988f27d4a0`
- Archive: `mappyhour-0.4.0-preview-linux-x86_64.tar.gz`
- Archive SHA-256:
  `78c75dc767965f84f7a8f7c4d885ef9589f7e567e5f14586108d64d8cf862d9f`
- Module SHA-256:
  `5d09d93c877ea17655374f920dafe1addb0da1f597650f112101d1503aa60ac7`
- Build image:
  `ubuntu@sha256:b000e69a50ff940390233025e7a337fb8469b509e2334fa4d018ac30f3e18cdb`
  (22.04)
- Compiler: `gcc (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0`
- glibc-max, the minimum glibc this module needs: `GLIBC_2.14`
- Smoke test of the module extracted from the archive: passed
  (`libretro ok inputs=25 keypad=12 keyboard=24 lifecycle=checked random=256`)

The local pinned-container build from the tagged revision matched the Release
workflow's artifact byte for byte (archive `78c75dc7`, module `5d09d93c`). The
release record `docs/releases/0.4.0-preview.md` repeats this comparison.

#### Provenance and proof

- Build provenance: `gh attestation verify` passed on the downloaded archive,
  signed by `szTheory/mappyhour/.github/workflows/release.yml`; an altered copy
  of the archive failed verification.
- Release attestation: `gh release verify` and `gh release verify-asset`
  passed; the release reports `isImmutable: true`.
- Draft rerun: a second dispatch deleted and recreated the stale draft without
  touching the tag. A dispatch after publication refused with
  `a published release for this tag already exists`.
- Post-publish smoke: the published asset was downloaded, its digest checked,
  the attestation verified, and the archive launched through the 13 RetroArch
  cases. The publish receipt reports `verdict=pass`, `publish.observed=true`
  and `publish.immutable=true`.

### Rerunning

Both scripts need Docker, and a network for a first image build. They are not
part of `tools/check.sh`. From a committed revision:

    perl tools/deadline.pl 3300 tools/package-linux.sh
    perl tools/deadline.pl 5100 tools/retroarch-check.sh

The first writes the archive and its `.sha256` to `dist/`; the second launches
that archive and leaves logs, screenshots and captures in
`dist/retroarch-check/`. Both directories are ignored by Git. An archive built
from another revision has another digest. `--shards N` splits the cases across
N containers that run together and prints the summed count against the driver's
total, so a missed case fails; the default is one container.
