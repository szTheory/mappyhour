# Maintainer workflow

After cloning, run `git config core.hooksPath .githooks` once. Run
`tools/check.sh` locally. GitHub Actions runs the same gate from a full
source checkout. Add the implementation's checks to this entry point when
they become available.

Pull requests are gated on Linux only, through the `ci-gate` job, which includes
the package build and its RetroArch check unless only documents changed. macOS and
Windows run weekly when `main` has changed, on manual dispatch of the Platforms
workflow (use it for platform-specific changes), and before a release. The
Release workflow takes an existing tag and leaves a draft only when Linux,
macOS, Windows and the RetroArch package check all pass. Publish only such a
draft; a release made by hand skips these gates. Publishing the draft is
a separate decision.

The `main` ruleset in `.github/rulesets/main.json` requires a pull request and
the `ci-gate` check, keeps linear history, and blocks force pushes and
deletions. It sets `required_approving_review_count` to 0 and keeps
`require_code_owner_review` and `require_last_push_approval` false, so the only
maintainer is not deadlocked by a review GitHub would never count on a
self-authored pull request. It leaves bypass actors empty, so an administrator
is subject to the same ruleset. CODEOWNERS routes `.github/`, `tools/` and
`tests/` to `@szTheory` for awareness and for future reviewers, not as a merge
gate.

## Release sequence

The release notes are checked in at `docs/releases/<version>.md`; the version
in the name is the core's `display_version`. The Release workflow reads the
notes from the dispatched ref, asserts the recorded `digest:` against the
downloaded `.sha256` and `revision:` against the resolved tag SHA, and creates
a draft with `gh release create --notes-file`. It leaves a draft only and never
publishes.

1. Create the tag at the tested revision (`v0.2.0-preview` at `62a2f7c`) and
   push it.
2. Dispatch Release from the branch that carries `docs/releases/<version>.md`
   (`--ref <branch>`), not from the tag. The tag predates the checked-in notes,
   so a checkout at the tag cannot read them. The gate and package jobs check
   out the resolved tag SHA and run that tag's own scripts, so the HEAD
   packaging script is never run against an older tag.
3. The draft job re-reads the tag SHA and refuses a moved tag or an existing
   release. A failed run may leave a stale draft; delete it before a rerun. A
   rerun deletes and recreates the stale draft without deleting the tag, and a
   later run refuses a published tag.
4. Download the draft's archive and check it on the machine that holds
   `.local/owner`:

       python3 -I tools/check-private-content.py --package path/to/archive.tar.gz

   Publish only on PASS. SKIPPED means nothing was compared.
5. The draft job attests the exact archive with `actions/attest` build
   provenance and verifies it with `gh attestation verify`. An altered copy
   must fail the same command. The draft receipt artifact
   `release-receipt-draft` reports `verdict=pass`, `failure_stage=null` and
   `publish.observed=false`.
6. Review the draft and its receipt, then publish it with the manual Publish
   click in the Releases UI. Publishing is a separate decision and stays a
   manual step; do not publish from a command line.
7. Publishing starts the `post-publish.yml` run from `release: [published]`.
   That run downloads the published archive and its `.sha256`, checks the
   digest, polls until the release reports `isImmutable: true`, and runs
   `gh release verify`, `gh release verify-asset` and `gh attestation verify`
   on the downloaded bytes before launching the archive.
8. Download the `release-receipt-publish` artifact from that run and validate it
   with `python3 -I tools/check-release-receipt.py --expect-verdict pass
   release-receipt.json`. The PASS line, with `publish.observed=true` and
   `publish.immutable=true` in the receipt, is the post-publish proof.
9. Update the version's line in `docs/libretro.md` from not published to
   published with the date and the observed archive. The notes remain the
   release record.

The `0.3.0-preview` record is `docs/releases/0.3.0-preview.md`; publishing it is
a separate decision.

## Download and verify a release

A published release is verified from the download alone, with no checkout. Run
these from an empty directory:

    gh release download v0.4.0-preview --repo szTheory/mappyhour \
      --pattern 'mappyhour-0.4.0-preview-linux-x86_64.tar.gz*'
    sha256sum -c mappyhour-0.4.0-preview-linux-x86_64.tar.gz.sha256
    gh attestation verify mappyhour-0.4.0-preview-linux-x86_64.tar.gz \
      --repo szTheory/mappyhour \
      --signer-workflow szTheory/mappyhour/.github/workflows/release.yml \
      --deny-self-hosted-runners
    gh release verify v0.4.0-preview --repo szTheory/mappyhour
    gh release verify-asset v0.4.0-preview \
      mappyhour-0.4.0-preview-linux-x86_64.tar.gz --repo szTheory/mappyhour
    gh release view v0.4.0-preview --repo szTheory/mappyhour \
      --json isImmutable --jq .isImmutable

The digest must match the shipped `.sha256`, the attestation must name the
release workflow, `--deny-self-hosted-runners` must hold, and the release must
report `isImmutable` true. Any failure means do not install the archive.

The receipt validator is the one step that needs a source checkout, because
`tools/check-release-receipt.py` lives in the repository. Download the
`release-receipt-publish` artifact from the post-publish run and run, from a
checkout:

    python3 -I tools/check-release-receipt.py --expect-verdict pass release-receipt.json

## Release receipt

Each release run writes a schema-versioned `release-receipt.json` and uploads it
as a CI artifact, including when a stage fails, so the stage that stopped a run
is never lost. The draft run uploads `release-receipt-draft`, the post-publish
run uploads `release-receipt-publish`, and the pull request canary uploads
`release-receipt-canary`. The receipt is evidence, not a release asset, and it
names no path or private value.

Validate a downloaded receipt:

    python3 -I tools/check-release-receipt.py --expect-verdict pass release-receipt.json

| Last line | Meaning | Exit |
| --- | --- | --- |
| `release-receipt-check: PASS schema=1 scope=publish verdict=pass stage=none` | the receipt matches schema_version 1 and the asserted verdict and stage | 0 |
| `FAIL reason=words` | a top-level or nested key set differs, or a key repeats | 1 |
| `FAIL reason=schema` | `schema_version` is not 1 | 1 |
| `FAIL reason=value` | a value has the wrong shape, set or type | 1 |
| `FAIL reason=stage` | `failure_stage` disagrees with the verdict or the expected stage | 1 |
| `FAIL reason=verdict` | the verdict is not the one `--expect-verdict` asserted | 1 |
| `FAIL reason=private` | a value names a private token or begins with a slash | 1 |
| `ERROR reason=usage` | the arguments are wrong | 2 |
| `ERROR reason=receipt` | the file is absent, oversized, not UTF-8 or not JSON | 2 |
| `ERROR reason=internal error` | the check itself failed | 2 |

Every line starts with `release-receipt-check:`.

The hooks and CI reject reserved private paths in the source index and
reachable history. Hooks can be bypassed. The `main` ruleset in
`.github/rulesets/main.json` requires the `ci-gate` job; apply it with
`python3 -I tools/check-protection.py --apply`. Review staged content and package contents as
well, since a path check cannot recognize private material copied to an
ordinary source file or log. Use explicit package inputs.

Keep machine-specific assets in ignored local directories or external storage.
The source-only clone contains everything needed to run the source gate.

## Protection as code

`tools/check-protection.py` compares the committed rulesets and repository
settings with the live repository and prints one line. `--check` is the
default. `--apply` writes the committed state and then compares. `--probe`
creates a temporary `v0.0.0-probe` tag, requires the host to refuse a forced
move and a delete, and restores active enforcement. `--offline` validates only
the committed files, with no network call.

| Last line | Meaning | Exit |
| --- | --- | --- |
| `PASS rulesets=2 settings=7 immutable=enabled legacy=absent` | `python3 -I tools/check-protection.py --check` finds no drift | 0 |
| `PASS applied rulesets=2 settings=7 legacy=removed` | `python3 -I tools/check-protection.py --apply` wrote the committed state and the comparison passes; `legacy=absent` on a rerun | 0 |
| `PASS probe=refused` | `python3 -I tools/check-protection.py --probe` saw the host refuse a forced move and a delete, and restored active enforcement | 0 |
| `PASS rulesets=2 settings=7` | `python3 -I tools/check-protection.py --check --offline` validated the committed files only | 0 |
| `FAIL reason=drift field=` | the live state differs from the committed state at the named field | 1 |
| `FAIL reason=owner-step field=immutable-releases` | the API refused the immutable-release write; complete the owner step below | 1 |
| `FAIL reason=probe-not-refused` | the host allowed the forced tag move or the delete | 1 |
| `ERROR reason=` | `usage`, `gh`, `api`, `json`, `not-admin`, `committed`, `bypass-unverified`, `settings-unverified`, `probe-exists`, `probe-restore` or `internal`: the check could not run to a verdict | 2 |

`--apply` and `--probe` are single-operator commands: run `one operator at a
time`, never concurrently. `--check` is read-only. Phase 13 adds
`.github/workflows/protection-drift.yml`, which runs
`python3 -I tools/check-protection.py --check` weekly and on dispatch with the
repository secret `PROTECTION_TOKEN`. When the secret is absent the scheduled
job prints exactly `protection-drift: SKIPPED reason=no-token` and exits 0; a
present but invalid token fails the job. The Release workflow runs the same
check as a preflight and, on this repository, fails with
`protection-drift: FAIL reason=no-token` when the secret is absent, so a release
cannot be cut on a drifted repository or without the check. A fork skips it.
The token's exact permissions, the form fields, the one-time setup and its
failure modes are in [the protection drift token](protection-token.md). A
read-only token may not see `bypass_actors`; a PASS from the weekly run does not
cover bypass-actor drift, and the local owner run is the authoritative bypass
check.

If `--apply` reports `FAIL reason=owner-step field=immutable-releases`, enable
release immutability in the repository UI under Settings, Releases, or run
`gh api -X PUT repos/{owner}/{repo}/immutable-releases`, then re-run
`python3 -I tools/check-protection.py --check`. The first release that proves
`immutable: true` is Phase 12's; an existing release predates the setting and
is not that proof.

## Maintenance automation

Phase 13 keeps the delivery path current without manual vigilance:

- Dependabot (`.github/dependabot.yml`) updates the `github-actions` and
  `docker` ecosystems weekly, grouped per ecosystem, with
  `cooldown: default-days: 3` so a fresh release is not adopted the same day.
  The Docker bases carry a codename tag before the digest, so an update
  refreshes the digest without moving the base to another release line.
- `tools/check-action-pins.py` fails any `uses:` that is not a full 40-hex
  commit SHA; a `./` local reference and a digest-pinned `docker://` reference
  are allowed. It runs in the gate's `contracts` stage, so a tag or branch
  reference cannot merge.
- OpenSSF Scorecard (`.github/workflows/scorecard.yml`) runs weekly and on
  dispatch with least privilege and uploads its SARIF result to code scanning.
- Every Ubuntu job runs on `ubuntu-24.04`. The actions are pinned to the
  Node-24 releases: `actions/checkout` v7.0.1, `actions/upload-artifact`
  v7.0.2, `actions/download-artifact` v8.0.2 and `actions/cache` v6.1.0.

## Before pushing or building a release candidate

- Verify by automation first. Prefer integration, end-to-end, smoke, seam
  tests and one-off probes over asking a person; hand off only a physical
  device, a subjective look or an acceptance decision. Put a check in CI only
  when it has recurring value, and start at the cheapest seam that can show
  the defect.
- Run `tools/check.sh` in a source-only checkout. Run cheap consistency
  checks first, then the applicable build, bounded tests and local
  package checks. For a release candidate, exercise the exact extracted
  package using its intended consumer and check its contents and digests.
- Use GitHub Actions `act` selectively to reproduce workflow steps that
  the direct local checks miss. Run only the relevant job with an isolated
  configuration and public test inputs. Use hosted evidence for behavior
  that depends on GitHub or its runner environment.

## Private files

Put firmware and cartridge files in `.local/owner/`. Traces and screenshots go
in `.local/trace/`, outside the scanned media. `tools/private-trace.py` refuses
a `--root` inside a Git work tree unless Git ignores its `trace/`.

`tools/check-private-content.py` compares 32-byte stretches of those files
(a whole file of 16 to 31 bytes) with everything a push would send and with a
release archive's members. The pre-push hook runs it on the history of every
pushed object, and `tools/package-linux.sh` runs it before the archive reaches
`dist/`. The source gate only tests it on planted stand-ins.

It prints one line. PASS, or SKIPPED when there is nothing to compare, exits 0;
a match (FAIL) exits 1; a check that could not run (ERROR) exits 2. A match
names the object or member by number; `git log --find-object=<id>` locates an
object. A linked worktree with no private files of its own is compared against
the main worktree's `.local/owner`.

Hex text is read as it is, without the offset columns of common dumps, and
without quote markers, `//`, `;` and one-line `/* */` comments, byte
directives, `$` prefixes, `h` suffixes and colons.

Its limits:

- It does not catch disassembly listings, re-encoded screenshots, base64,
  copies shorter than 32 bytes, altered bytes, or compression formats other
  than gzip, zip, bz2, xz and tar (7z, rar and zstd are refused, not read).
- It does not decode byte-swapped word dumps (the default output of `od -x`,
  `xxd -e` and `hexdump` on a little-endian host) or decimal byte lists.
- Other markup around hex is not removed: comments spanning lines or started by
  `#` or `--`, labels and other directives before bytes, `-` or other
  separators, and a text column that no `|` or double space sets off.
- Text in UTF-16 or other wide encodings is not decoded.
- An archive or compressed stream is recognized only when it starts the object,
  file or member, so one with leading bytes is neither expanded nor refused. Raw
  zlib and deflate streams are not recognized.
- Fills and ramps in private files are not compared.
- Compressed and archive objects in history are refused by type. Adding one to
  the repository needs this rule revisited.
- Hooks can be bypassed.

## Private boot

`python3 -I tools/private-boot.py` builds a headless host and boots the files in
`.local/owner/` for 600 frames: `roms/scv/upd7801g.s01`, optionally
`roms/scv/epochtv.chr.s02`, and exactly one file in `cart/`. Anything but a file at the character ROM's name is
`ERROR reason=character-rom`, here and in the two tools below. `--root` names
another directory than `.local`. It prints fixed names and integers only and
writes nothing under the root. What it assumes is in
[the retail profile](retail.md).

| Last line | Meaning | Exit |
| --- | --- | --- |
| `PASS` | the cartridge was entered, vblank interrupts kept arriving, no sound command was left unfinished without new bytes and no unanswered poll of INT1 was seen waiting (see below) | 0 |
| `SKIPPED reason=` | `no-files` or `cartridge-count`: nothing was run | 0 |
| `FAIL reason=` | `wrong-size`, `guest-stop`, `not-entered`, `no-vblank`, `vblank-stopped`, `sound-stalled` or `sound-wait` | 1 |
| `ERROR reason=` | `character-rom`, `build`, `run`, `timeout` or `internal`: the check did not run to a verdict | 2 |

SKIPPED is not a pass. A PASS says that the guest kept running, not that the
picture or the sound is right, and not that it is free of every wait for sound.

The last 60 frames are watched for `SKIT F1` and `SKNIT F1` finding no request
(`polls_last`). With no acknowledge pending at the end, the run is `sound-wait`
if there was such a poll and no acknowledge arrived in those frames, or if 256
or more of them in a row ended the run. So a guest that only looks at INT1 now
and then while no sound plays also fails. A wait on a flag that an INT1
interrupt handler sets, or in HLT for that interrupt, is **not detected**, and
neither is a wait that begins too late to reach 256 polls after acknowledges in
the same frames.

## Private frames

`python3 -I tools/private-frames.py` runs a scripted input on the files of
`.local/owner/` (as for the private boot) and compares two frames with
reference images of your own. `--root` names another directory than `.local`.
It writes nothing under the root and prints fixed names and integers only.

The references are screenshots rather than inputs, so they sit beside `owner/`,
in `.local/reference/`:

- `script.txt`
- `title.png` and `gameplay.png`
- optionally `title.tolerate` and `gameplay.tolerate`

A script line is `hold N [button ...]`, which holds those buttons for N frames;
`shot title` or `shot gameplay`, each exactly once; or `play`, which starts the
window that qualification measures and changes nothing here. `#` starts a comment. The buttons are `p1-` and
`p2-` with `left`, `up`, `down`, `right`, `t1` or `t2`, and `key0` to `key9`,
`cl`, `en` and `pause`. A script holds at most 36,000 frames and 64 KiB.

Capture a reference before looking at our picture of the same scene: the tool
draws nothing until every reference is present and valid. It is an 8-bit RGB or
RGBA, non-interlaced PNG of the 192 by 222 native pixels in the adapter's
sixteen colours, under 4 MiB, with at least two colours outside its tolerated
pixels. The two must also differ outside the pixels that either list
tolerates. A tolerate line is `x y w h` in pixels, and one list may cover at
most 2664 pixels, a sixteenth of the screen. MAME shares our geometry and
palette, so also compare one photograph or footage of real hardware by eye.

Each shot has a line with `differing`, the pixels that do not match, and
`tolerated`, those excused by the list.

| Last line | Meaning | Exit |
| --- | --- | --- |
| `PASS` | both shots match their references outside tolerated pixels | 0 |
| `SKIPPED reason=` | `no-files`, `cartridge-count` or `no-script`: nothing was run | 0 |
| `FAIL reason=` | `wrong-size`, `reference-missing`, `reference-format`, `reference-size`, `reference-colour`, `reference-uniform`, `reference-same`, `guest-stop`, `video-unsupported` or `mismatch` | 1 |
| `ERROR reason=` | `character-rom`, `script`, `tolerate`, `build`, `run`, `timeout` or `internal`: the check did not run to a verdict | 2 |

SKIPPED is not a pass. References were captured on one machine under MAME
0.289, and the state oracle below shows how a script frame lines up with a MAME
frame; guest cycle 0 is taken as the start of blanking (A5 in
[the retail profile](retail.md)). On this machine's private files both shots
match with no tolerated pixels, and the render, state and frames oracles agree.
MAME shares our geometry and palette, so the owner's comparison with real
hardware remains open (see below).

## Reference capture

`python3 -I tools/private-reference.py` runs the script of
`.local/reference/script.txt` under MAME, headless (`-video none -sound none
-nothrottle`) and bounded by `tools/deadline.pl`, and keeps the two snapshots
for `private-frames.py`. The options are `--root DIR` (not `.local`),
`--reference NAME` (the folder under the root, default `reference`; lowercase
letters, digits and hyphens, each with its own `script.txt`), `--mame PATH`
(default the `mame` on the path) and `--replace`. It needs the files of
`.local/owner/` as the private boot does. Every directory that MAME writes to
and its home path are inside a work directory under the folder, MAME's output
is never printed, and the work directory is removed at the end.

The folder ends up with `title.png` and `gameplay.png`, `title.vram` and
`gameplay.vram` (video memory from 2000h to 3403h at the snapshot's frame),
`title.near` and `gameplay.near` (that memory at the seven frames from three
before to three after), and `capture.local` (the MAME version, the source
revision and the Git blob hash of `src/video.c` at capture time, which shows
whether a capture preceded any change to the renderer). All of it is
firmware-derived and stays in ignored storage; inside a Git work tree the
folder must be ignored.

Alignment: our frame N is MAME's snapshot N+1. One function in
`tools/private-frames.py` turns the script into both the runner's steps and the
MAME schedule, with the single constant `MAME_LEAD = 1` for inputs and
snapshots alike: a hold that starts after E frames is set at MAME frame E+1,
and a shot taken after T frames is the snapshot at frame T+1. The input phase is
part of the alignment, so the constant may not be changed for one of them.

Stability: across the seven dumps of a shot the four video registers may not
change and at most 32 map cells (an assumed limit, `MAP_CHANGE_MAX`) may. A
shot next to a scene change fails with `shot-unstable`, and the shot moves. Keep
a shot at least four frames away from the next press and from any scene change.
Each shot line has `reg_changes` and `map_changes`.

| Last line | Meaning | Exit |
| --- | --- | --- |
| `PASS` | both shots were captured, valid and stable, and kept | 0 |
| `SKIPPED reason=` | `no-files`, `cartridge-count`, `no-script` or `no-emulator`: nothing was run | 0 |
| `FAIL reason=` | `reference-missing`, `reference-format`, `reference-size`, `reference-colour`, `reference-uniform`, `reference-same` or `shot-unstable`; nothing is kept | 1 |
| `ERROR reason=` | `script`, `timeout`, `emulator`, `capture`, `input-name`, `root-not-ignored`, `work-directory`, `reference-exists`, `character-rom` or `internal` | 2 |

An existing capture is refused with `reference-exists` unless `--replace` is
given, so a reference cannot be replaced by accident after our picture exists.

`python3 -I tools/private-oracle.py state [--root DIR] [--reference NAME]` is
the state oracle. It runs the same script on our machine and compares our video
memory at each shot with MAME's, with no renderer involved. Each shot line has
`differing_bytes` at the snapshot's own frame, `best_offset` (the frame offset
from -3 to 3 whose dump is closest, the smallest offset when two tie) and the
differing bytes of the pattern, map, sprite and register regions. `PASS` needs
no difference at both shots. `FAIL reason=` is `alignment` (another offset
matches better), `state-differs`, `shot-missing` (the run stopped before a
shot) or `reference-format` (a near file of the wrong size or all zero, or video
memory of ours that is all zero, which proves nothing); `SKIPPED reason=` is
`no-files`, `cartridge-count`, `no-script` or `no-reference`.

Three more commands use the same script. `tail` runs it with one extra raw dump
after its last line and prints `scene_end=same` and `PASS` when the four video
registers there are the gameplay shot's, or `scene_end=changed` and `FAIL`
with `scene-changed`; a run that stops first fails with `guest-stop`. `idle`
runs the script with every input held at zero and prints
`FINDING reason=idle-reaches-play-state` (exit 0) when the idle registers at
the gameplay shot equal the scripted run's, and `PASS` when they differ: this
target reaches a play-like screen by itself. `effect --reference NAME
--against NAME` prints `effect=N`, the pixels by which the two gameplay
pictures differ, and `PASS`; a missing or invalid picture is a `reference-*`
failure and a uniform picture never passes.

## Qualification

`python3 -I tools/private-qualify.py` runs everything the two tools above need
and more, on the same files: `.local/owner/`, `.local/reference/` and
`--root` as for them. It prints a line naming the source revision and whether
the tree had changes, a line naming the system files, a line for each stage and
an overall last line. The second line reads
`firmware=known|unknown chr=known|unknown|absent`, where `known` means the
CRC-32 that the core expects. It changes no verdict: read it before counting a
`PASS`.

| Stage | What it passes on |
| --- | --- |
| `boot` | the private boot, with its figures at the default latency |
| `frames` | both shots match their references |
| `play` | no guest stop, at least 3600 frames after `play`, no 600 unchanged pictures in a row there (an assumed freeze threshold), silence, a run with no input whose gameplay frame differs from the moved reference by at least half the movement's effect (an assumed share), and a run without directions that draws something else |
| `replay` | a second run of the script gives the same frames and counts |
| `ramff` | the play checks and both references again, with the CPU's RAM and the video RAM filled 0xFF after loading |

A script for it needs exactly one `play` line and at least 3600 frames after it
that hold a direction of either player, or `play` and `ramff` fail with
`play-shape`. The gameplay shot and the end of the script may fall anywhere
after that:

    hold 300              # anything may come before play
    shot title
    play                  # exactly once
    hold 1800 p1-right    # at least 3600 frames after play must hold a
    hold 600              # direction of either player; others may be mixed in
    hold 1800 p1-left p1-t1
    shot gameplay
    hold 600 p1-up        # the minute may continue after the shot

The run without directions takes them out of the lines after `play` only, and
its gameplay frame is compared with the full run's. The `play` line reports
`effect`, the pixels by which the gameplay shot differs when the directions are
taken out. An effect of 0 fails with `directions-no-effect`.

The no-input control is judged by pixels, because this target reaches a
play-like screen by itself: there is no start signal that separates an idle run
from a started game. The control passes only if its gameplay frame differs from
the moved reference by at least half the effect; otherwise the stage fails with
`control-moved`. The local `idle` oracle reports the self-run as a finding.

| Result | Reasons | Exit |
| --- | --- | --- |
| `PASS` | `none` | 0 |
| `SKIPPED` | `no-files`, `cartridge-count`, `no-script`, or `no-reference` for a stage that needs a reference that was refused | 0 |
| `FAIL` | those of the boot and frames tools, `video-unsupported` (any frame, not only a shot), `play-too-short`, `freeze`, `not-silent`, `play-shape`, `control-moved`, `directions-no-effect`, `replay-differs` | 1 |
| `ERROR` | `character-rom`, `script`, `tolerate`, `build`, `run`, `timeout`, `internal` or `log` | 2 |

The last line is the worst of the stages in the order `FAIL`, `ERROR`,
`SKIPPED`, `PASS`, so a stage that did not run never gives `PASS`.

`play` also reports `play_frames`, `still_max` (the longest run of unchanged
pictures in the window), counts of what the guest did that is not modelled,
`effect`, and `realtime_x10`, the guest time over the wall time of the run in
tenths. That time includes drawing and digesting every frame, and nothing is
required of it.

The same lines are written to `.local/qualify/log.txt`, replacing the last
run's. It holds fixed names, integers and the source revision, with no path,
address, opcode or digest. Only this log is meant to be shared.

Its limits:

- It tests a build of the source tree, not the release archive, so acceptance
  (QUAL-03) records the archive's digest separately.
- The directions check shows that directions change the picture and by how many
  pixels. `private-oracle.py frames --reference moves-NAME --only gameplay` and
  `private-oracle.py effect --reference moves-NAME --against moves-none` show,
  for each captured direction, whether it moved the object in MAME's own run
  and that our machine drew that frame exactly. They do not show a human
  player moving it, nor a direction MAME did not move.
- MAME shares our geometry and palette.
- The owner's real-hardware comparison is OUTSTANDING; see below.

## Real-hardware comparison (owner)

MAME shares our geometry and palette, so it cannot show that the visible area,
the vertical offset or the colours match the machine on the owner's desk. The
owner supplies one photograph or a short recording of a real console running
the same cartridge, at the title and at the first gameplay screen. Compare it
by eye with the local reference snapshots (`title.png` and `gameplay.png` under
`.local/reference/`): the area shown and what the edges crop, the vertical
offset, the colours, and where the text and sprites sit.

The photograph or recording stays outside the repository and outside planning
evidence. Record the outcome as one line in `.planning/STATE.md`:

    owner hardware comparison: title=match|differs gameplay=match|differs date

Until that line exists the comparison is OUTSTANDING, and VID-01 and PLAY-03
are not complete on MAME-equal evidence alone.

## Deck receipt (owner)

Observe in this order. First, on a machine with RetroArch, install the exact
`0.5.0-preview` archive named in `docs/releases/0.5.0-preview.md` and follow
the package's launch steps. Put `upd7801g.s01` (4096 bytes) and
`epochtv.chr.s02` (1024 bytes) in RetroArch's system directory and start the
8192-byte cartridge; the title and first gameplay screen are the prerequisite.
Then, on the Deck, install and launch that same exact `0.5.0-preview` archive,
with ES-DE listing the cartridge under the `mappyhour` system. Step the keypad
with LB/RB, press the selected key with Y, pause with Menu/Start, quit with
View+Menu, and relaunch.

The candidate is the exact `v0.5.0-preview` archive whose digest, module and
revision are recorded in `docs/releases/0.5.0-preview.md`; copy the `revision`
value from that note into the receipt. Confirm the candidate's audio is heard:
the title and first gameplay screen play with audible sound, and record
`audio=heard`.

Then run the silent control on the same Deck and frontend. Install the exact
published `v0.4.0-preview` archive, launch the same cartridge, and confirm the
title or gameplay video progresses while the audio is exactly zero; record
`silent_control=silent`. The control is what the candidate's audio is measured
against.

The receipt records the Deck ES-DE session; the direct RetroArch session is a
prerequisite. The `launcher` line carries the ES-DE version, the `frontend`
line carries the RetroArch version, and the fixed words `revision`, `audio` and
`silent_control` record the candidate's triple and the two ear-check answers.

The tracked template is `docs/deck-receipt-template.md`. Copy it to
`.local/receipt/deck-receipt.md` and fill one value per fixed word as you
observe. The filled copy stays outside the source tree and is never committed.
It lives outside `.local/owner/`, the private-file scan root, because its
public labels and digests are not private content.

Check the record on the machine that holds it:

    python3 -I tools/check-receipt.py .local/receipt/deck-receipt.md

Add `--archive path/to/mappyhour-0.5.0-preview-linux-x86_64.tar.gz` to derive
the `.info` member's digest and require it to equal `info_sha256`.

| Last line | Meaning | Exit |
| --- | --- | --- |
| `PASS` | every fixed word is present once, the values are allowed, the digests match and the not-observed list is complete | 0 |
| `FAIL reason=` | `words`, `value`, `digest`, `private` or `not-observed`: the record is incomplete or names something it must not | 1 |
| `ERROR reason=` | `usage`, `receipt` or `archive`: the check did not run to a verdict | 2 |

The validator checks the record's shape, not the truth of the observation.
`not-observed` is an allowed value for any screen and never counts as a pass.
A session that stops on an unsupported video mode is `not-observed` for that
screen. There is no original hardware, so the real-hardware comparison is
unavailable and must appear in the `not observed:` list.

Until the filled receipt exists and the validator prints `PASS`, HOST-02 is
OUTSTANDING.

## GCC gate

CI builds with GCC, which finds things Apple clang accepts. On a Mac, run the
gate under GCC before opening a pull request, on a fresh clone so that no
private file enters the container:

    dir=$(mktemp -d) && git clone -q --no-hardlinks . "$dir/w"
    perl tools/deadline.pl 1800 docker run --rm --pull never --network none \
        --name mappyhour-gcc-check -v "$dir/w:/w" -w /w \
        catthehacker/ubuntu:act-24.04 sh -c \
        'git config --global --add safe.directory /w && cc --version && tools/check.sh'
    rm -rf -- "$dir"

`cc --version` must name GCC, or the run proves nothing. `--pull never` needs
the image to be present already.

## During and after every CI or release run

- Review available queue, job and step timings and failure logs while the run
  is active and at completion. Identify the slowest path to useful feedback.
  Look for duplicate setup and assertions, cheap checks that can fail sooner,
  and avoidable reruns. Compare timings after a change and preserve unique
  coverage and actionable diagnostics before removing or narrowing a check.
- Make low-risk improvements within the approved scope. Record larger
  opportunities with the measured delay, the proposed change and the
  coverage it must preserve.

## Clean up task resources

Use a per-task temp directory. Give task-owned containers, images, volumes
and networks a `mappyhour-<task>-` name prefix or labels where names are
assigned by tooling. On completion or pause, stop and verify the exit of
task-owned builds, test servers and fuzzers, close connections, and remove
obsolete scratch files and task-owned Docker resources by name or label.
Keep required evidence, shared caches and resources owned by other work.
