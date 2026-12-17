# Native contract check against libfuturo

libfuturo has no Super Cassette Vision profile at the revision checked here, so
MappyHour's authored diagnostic cannot run through it. This records that gap.
It is not a native qualification of MappyHour.

## Pinned revision

`bd496b9e31b90bb733552647b91d7aaaff56123c`, which is on `origin/main` of the
libfuturo repository.

## Run

| Item | Value |
| --- | --- |
| Date | 2026-12-16 |
| OS | macOS 26.6.2 |
| Architecture | arm64 |
| Compiler | Apple clang 21.0.0 (clang-2100.1.1.101) |
| CMake | 4.4.3 |
| Build type | Release |

To reproduce, from the MappyHour source root:

```sh
tools/native-probe/run.sh <libfuturo-checkout>
```

It needs a checkout that contains the pinned commit, CMake 3.25 or newer, Git,
a C compiler and network access: libfuturo fetches its pinned Nesturbator
source when it configures. The script reads the checkout with Git and builds an
archive of the pinned commit, so uncommitted changes there are not used. It is
opt-in and is not part of `tools/check.sh`.

The probe is built twice: against the archived source with `add_subdirectory`,
and against an installed package that was moved after installation, with the
source and build trees deleted, through `find_package`.

## Observed

Both consumers printed these two lines:

```text
synthetic-v1 profile=0 capability=0 supported=1 create=0 handle=set
scv-epoch-ntsc-v1 profile=1 capability=1 supported=0 create=1 handle=null
```

The numbers are the returned `lf_status` of `lf_get_profile`,
`lf_get_capability` (for `LF_CAP_LOGICAL_INPUT`) and `lf_create`. `synthetic-v1`
is the positive control: all three calls return `LF_OK`. `scv-epoch-ntsc-v1` is
a name MappyHour chose for the probe: all three return 1,
`LF_INVALID_ARGUMENT` (not `LF_UNSUPPORTED`, which is 2), with no capability and
no handle.

## Gap

There is no Super Cassette Vision profile. At the pin, the three calls above
resolve a profile id through a private static table in `src/synthetic.c`, and
the public header declares no way to register a provider. MappyHour therefore
cannot supply one from outside the library.

## Consequence

The authored route cannot run through libfuturo at this revision. No native
qualification is claimed. The libretro evidence is recorded under
[Qualification](libretro.md#qualification) in the adapter notes; it is not
native qualification.

## Fit notes: read from the header and contract document, not exercised

These come from `include/libfuturo/libfuturo.h` and `docs/contract.md` at the
pin. No MappyHour content was loaded or advanced through libfuturo.

- Content: `lf_load_request` takes a pointer and a `size_t` length, and each
  profile states its own `max_content_bytes`. An SCV profile could accept the
  8,200-byte diagnostic image.
- Input: `lf_input.buttons` is 32 bits, enough for MappyHour's 25 actions. The
  meaning of each bit is profile-defined.
- Video: `LF_VIDEO_INDEX8` bytes are raw color numbers and the library applies
  no palette. A host would need MappyHour's meaning for each number.
- Audio: interleaved native-endian signed 16-bit samples with a profile-defined
  rate and channel count can describe mono 48,000 Hz output.
- Time: `LF_TIME_FRAME` counts frame advances, and the profile's 32-bit frame
  rate fields can hold 4772727/79648.
- Diagnostics: `lf_run_result` has no guest program counter or opcode fields,
  so MappyHour's first-fault details have no place in it.

Adding an SCV provider is follow-on work that changes the libfuturo contract.

## Third-party source fetched by the probe build

At the pin, `cmake/NesturbatorProbe.cmake` fetches
<https://github.com/szTheory/nesturbator.git> at revision
`2338608ab184f040620a30d17756f5e06a42d4e3`. The run reported that revision, the
license line `MIT License` and a present `THIRD-PARTY-NOTICES.md`.

At that revision, `LICENSE` is the MIT License, "Copyright (c) 2026 nesturbator
contributors". `THIRD-PARTY-NOTICES.md` lists these items from elsewhere:

- the vendored `libretro/libretro.h`, under the permission notice of The
  RetroArch team;
- CPU test vectors from SingleStepTests 65x02, MIT;
- Holy Mapperel test ROMs, and a font table from them in the test decoder, zlib
  License;
- the nes-runner test ROM, MIT, which embeds the FamiTracker NSF music driver
  version 2.11.

The probe fetches and builds this source in a temporary directory that it
removes on exit. MappyHour neither vendors nor redistributes it.
