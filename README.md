# MappyHour

A new emulator project for Epoch's Super Cassette Vision.

See the [maintainer workflow](docs/maintainer-workflow.md) for the source gate.

The [authored Epoch diagnostic](docs/diagnostic.md) exercises a bounded,
firmware-independent guest path. Run `tools/check.sh` with Clang or GCC
and the AddressSanitizer and UndefinedBehaviorSanitizer runtimes.

libfuturo has no Super Cassette Vision profile yet; the
[native contract check](docs/native-contract.md) records the gap.

The Linux x86-64 libretro core is an unpublished `0.1.0-preview` of the
diagnostic only. `tools/package-linux.sh` builds its archive and
`tools/retroarch-check.sh` launches that archive in a real RetroArch;
[the adapter notes](docs/libretro.md) record what was and was not verified.

MappyHour is licensed under [Apache-2.0](LICENSE).
