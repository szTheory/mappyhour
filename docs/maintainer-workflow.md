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
The runner has no private files, so before publishing, download the draft's
archive and check it on the machine that holds `.local/owner`:

    python3 -I tools/check-private-content.py --package path/to/archive.tar.gz

Publish only on PASS. SKIPPED means nothing was compared.

The hooks and CI reject reserved private paths in the source index and
reachable history. Hooks can be bypassed. Require the Actions job when
configuring branch protection. Review staged content and package contents as
well, since a path check cannot recognize private material copied to an
ordinary source file or log. Use explicit package inputs.

Keep machine-specific assets in ignored local directories or external storage.
The source-only clone contains everything needed to run the source gate.

## Before pushing or building a release candidate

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

SKIPPED is not a pass. So far no reference has been captured and no real run has
been made. How MAME's frame count lines up with a script frame is not yet known:
guest cycle 0 is taken as the start of blanking (A5 in
[the retail profile](retail.md)).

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
| `play` | no guest stop, at least 3600 frames after `play`, no 600 unchanged pictures in a row there (an assumed freeze threshold), silence, a run with no input that does not show the gameplay reference, and a run without directions that draws something else |
| `replay` | a second run of the script gives the same frames and counts |
| `ramff` | the play checks and both references again, with the CPU's RAM and the video RAM filled 0xFF after loading |

A script for it has this shape, or `play` and `ramff` fail with `play-shape`:

    hold 300              # anything may come before play
    shot title
    play                  # exactly once
    hold 1800 p1-right    # at least 3600 frames after play must hold a
    hold 600              # direction of either player; others may be mixed in
    hold 1800 p1-left p1-t1
    shot gameplay         # the last line

The run without directions takes them out of the lines after `play` only.

| Result | Reasons | Exit |
| --- | --- | --- |
| `PASS` | `none` | 0 |
| `SKIPPED` | `no-files`, `cartridge-count`, `no-script`, or `no-reference` for a stage that needs a reference that was refused | 0 |
| `FAIL` | those of the boot and frames tools, `video-unsupported` (any frame, not only a shot), `play-too-short`, `freeze`, `not-silent`, `play-shape`, `control-started`, `directions-no-effect`, `replay-differs` | 1 |
| `ERROR` | `character-rom`, `script`, `tolerate`, `build`, `run`, `timeout`, `internal` or `log` | 2 |

The last line is the worst of the stages in the order `FAIL`, `ERROR`,
`SKIPPED`, `PASS`, so a stage that did not run never gives `PASS`.

`play` also reports `play_frames`, `still_max` (the longest run of unchanged
pictures in the window), counts of what the guest did that is not modelled, and
`realtime_x10`, the guest time over the wall time of the run in tenths. That
time includes drawing and digesting every frame, and nothing is required of it.

The same lines are written to `.local/qualify/log.txt`, replacing the last
run's. It holds fixed names, integers and the source revision, with no path,
address, opcode or digest. Only this log is meant to be shared.

Its limits:

- It tests a build of the source tree, not the release archive, so acceptance
  (QUAL-03) records the archive's digest separately.
- The directions check shows that directions change the picture, not that an
  object moves as commanded. The owner has to watch that.
- MAME shares our geometry and palette.
- No real run has been made.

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
