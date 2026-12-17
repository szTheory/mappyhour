#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# usage: tools/retroarch-check.sh [archive]
#
# Launches the module and fixture of a preview archive (default: the one in
# dist/, with its .sha256 beside it) in a real RetroArch inside an x86-64
# container with a virtual display and no network. Logs, screenshots and audio
# captures go to dist/retroarch-check/. The output names the revision the
# archive was built from, marked "(stale archive)" if that is not HEAD, and the
# harness revision. Needs
# Docker, and a network for a first image build. It is not part of
# tools/check.sh. Emulated runs are slow.
set -eu

[ "$#" -le 1 ] || { printf '%s\n' "usage: $0 [archive]" >&2; exit 2; }
root=$(git rev-parse --show-toplevel)
archive=${1:-$root/dist/mappyhour-0.1.0-preview-linux-x86_64.tar.gz}
[ -f "$archive" ] && [ -f "$archive.sha256" ] ||
    { printf '%s\n' 'retroarch check: the archive or its .sha256 is missing' >&2; exit 1; }
archive=$(cd "$(dirname "$archive")" && pwd)/$(basename "$archive")
cd "$root"

mkdir -p dist
work=$(mktemp -d "$PWD/dist/.retroarch.XXXXXX")
container=mappyhour-ra-check-$$
cleanup()
{
    # Only the container named above; --rm has usually removed it already.
    perl tools/deadline.pl 60 docker rm -f "$container" >/dev/null 2>&1 || true
    rm -rf -- "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

# The image is reused while the Dockerfile is unchanged.
image=mappyhour-ra-check:resolute-20261214
dockerfile=tools/retroarch-check.Dockerfile
recipe=$(shasum -a 256 <"$dockerfile" | cut -d ' ' -f 1)
built=$(docker image inspect \
    --format '{{ index .Config.Labels "mappyhour.recipe" }}' "$image" 2>/dev/null) ||
    built=
if [ "$built" != "$recipe" ]; then
    perl tools/deadline.pl 3600 docker build --platform linux/amd64 \
        --label "mappyhour.recipe=$recipe" -t "$image" - <"$dockerfile"
fi

# Images for the negative controls, from the host compiler.
mkdir "$work/controls"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -Isrc tests/fixture.c -o "$work/fixture"
"$work/fixture" nosound >"$work/controls/nosound.mhd"
"$work/fixture" fault >"$work/controls/fault.mhd"
# The controls of the quiet stops neither stop nor draw.
"$work/fixture" blank >"$work/controls/blank.mhd"
"$work/fixture" witness >"$work/witness.mhd"
dd if="$work/witness.mhd" of="$work/controls/truncated.mhd" bs=1 count=10 2>/dev/null
# Authored stand-ins for a cartridge and its firmware; the -known checksum is
# the recognized one, so no warning covers the picture.
"$work/fixture" firmware-known >"$work/controls/firmware-known.bin"
"$work/fixture" cart >"$work/controls/cart.bin"
# A character ROM one byte short, and a cartridge the stand-in firmware enters
# that stops at its second byte: 'H', opcode 06h, then zeros.
dd if=/dev/zero of="$work/controls/chr-short.bin" bs=1 count=1023 2>/dev/null
{ printf 'H\006'; dd if=/dev/zero bs=1 count=8190 2>/dev/null; } \
    >"$work/controls/stop.bin"
# Entered the same way, then a jump to itself: 'H', JMP 8001h.
{ printf 'H\124\001\200'; dd if=/dev/zero bs=1 count=8188 2>/dev/null; } \
    >"$work/controls/quiet.bin"

rm -rf -- dist/retroarch-check
mkdir dist/retroarch-check

# The harness runs from the working tree, so say when that differs from HEAD.
dirty=$(git status --porcelain -- tools tests/fixture.c src)
printf 'harness revision %s%s\n' "$(git rev-parse HEAD)" "${dirty:+ (dirty)}"
name=$(basename "$archive")
perl tools/deadline.pl 900 docker run --rm --init --pull never \
    --name "$container" --network none --platform linux/amd64 \
    --user "$(id -u):$(id -g)" -e "HARNESS_HEAD=$(git rev-parse HEAD)" \
    -v "$archive:/in/$name:ro" \
    -v "$archive.sha256:/in/$name.sha256:ro" \
    -v "$PWD/tools/retroarch-check.py:/in/driver.py:ro" \
    -v "$work/controls:/in/controls:ro" \
    -v "$PWD/dist/retroarch-check:/out" \
    "$image" timeout --kill-after=30 840 \
    python3 -I /in/driver.py "/in/$name" /in/controls /out
