# MappyHour

A new emulator project for Epoch's Super Cassette Vision.

See the [maintainer workflow](docs/maintainer-workflow.md) for the source gate.

The [authored Epoch diagnostic](docs/diagnostic.md) exercises a bounded,
firmware-independent guest path. It is interactive: its picture follows the
controllers and keypad, and holding player 1 trigger 1 plays a tone.

Run the source gate with `tools/check.sh`. It needs:

- Clang or GCC with the AddressSanitizer and UndefinedBehaviorSanitizer
  runtimes; GCC must also support `-fanalyzer`
- Python 3.9 or newer, Perl and `shasum`
- a full Git checkout, not a shallow clone

The [releases page](https://github.com/szTheory/mappyhour/releases) has the
Linux x86-64 libretro diagnostic preview.

libfuturo has no Super Cassette Vision profile yet; the
[native contract check](docs/native-contract.md) records the gap.

The Linux x86-64 libretro core is `0.5.0-preview`. The published 0.1.0 release
runs the diagnostic only; this source also starts an 8 KiB cartridge with your
own firmware, reaching the title and first gameplay screen. Retail play is audible
with an invented behavioral sound model, not a hardware-accurate one, and
[the audio notes](docs/audio.md) pin the mappings; video the target does not
use is refused. On one machine's private files the title and gameplay match
MAME pixel for pixel; real hardware has not been compared.
`tools/package-linux.sh` builds the archive and
`tools/retroarch-check.sh` launches that archive in a real RetroArch;
[the adapter notes](docs/libretro.md) record what was and was not verified.

MappyHour is licensed under [Apache-2.0](LICENSE).
