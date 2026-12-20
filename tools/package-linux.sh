#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# usage: tools/package-linux.sh [revision]
#
# Builds the Linux x86-64 preview archive from what is committed at the revision
# (default HEAD) into dist/. Needs Docker, and a network for a first image build.
# It is not part of tools/check.sh. Emulated builds are slow.
set -eu

[ "$#" -le 1 ] || { printf '%s\n' "usage: $0 [revision]" >&2; exit 2; }
cd "$(git rev-parse --show-toplevel)"
. tools/sources.sh
command -v xmllint >/dev/null 2>&1 ||
    { printf '%s\n' 'package: xmllint is needed to check the ES-DE system file' >&2; exit 1; }
revision=$(git rev-parse --verify --end-of-options "${1:-HEAD}^{commit}")
version=$(git show "$revision:src/mappyhour_libretro.info" |
    sed -n 's/^display_version = "\([0-9A-Za-z._-]*\)"$/\1/p')
[ -n "$version" ] || { printf '%s\n' 'package: no display_version' >&2; exit 1; }
name=mappyhour-$version-linux-x86_64
archive=$name.tar.gz

mkdir -p dist
work=$(mktemp -d "$PWD/dist/.package.XXXXXX")
container=mappyhour-pkg-build-$$
cleanup()
{
    # Only the container named above; --rm has usually removed it already.
    perl tools/deadline.pl 60 docker rm -f "$container" >/dev/null 2>&1 || true
    rm -rf -- "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

# The image is reused while the committed Dockerfile is unchanged.
image=mappyhour-pkg-build:ubuntu22.04
git show "$revision:tools/package-linux.Dockerfile" >"$work/Dockerfile"
# The codename tag is optional so a historical revision with a bare digest
# still builds.
base=$(sed -n 's/^FROM ubuntu\(:[^@ ]*\)\{0,1\}@\(sha256:[0-9a-f]\{64\}\)$/\2/p' "$work/Dockerfile")
[ -n "$base" ] || { printf '%s\n' 'package: the base is not pinned' >&2; exit 1; }
recipe=$(shasum -a 256 <"$work/Dockerfile" | cut -d ' ' -f 1)
built=$(docker image inspect \
    --format '{{ index .Config.Labels "mappyhour.recipe" }}' "$image" 2>/dev/null) ||
    built=
if [ "$built" != "$recipe" ]; then
    perl tools/deadline.pl 1800 docker build --platform linux/amd64 \
        --label "mappyhour.recipe=$recipe" -t "$image" - <"$work/Dockerfile"
fi

# The container sees only the committed files, has no network and can write only
# to the fresh output directory.
mkdir "$work/out"
git archive --format=tar -o "$work/source.tar" "$revision"
perl tools/deadline.pl 900 docker run --rm -i --init --pull never \
    --name "$container" --network none --platform linux/amd64 \
    --user "$(id -u):$(id -g)" -v "$work/out:/out" "$image" \
    sh -c 'set -eu
        mkdir /tmp/source
        tar -xf - -C /tmp/source
        exec timeout --kill-after=30 840 \
            sh /tmp/source/tools/package-linux-build.sh "$1" "$2"' \
    sh "$revision" "$base" <"$work/source.tar"

(cd "$work/out" && shasum -a 256 -c "$archive.sha256" >/dev/null)
module_digest=$(tar -xzf "$work/out/$archive" -O "$name/cores/mappyhour_libretro.so" |
    shasum -a 256 | cut -d ' ' -f 1)
# The artifact that will ship, checked against the one list the build uses:
# exact members in order, no extras or directory entries, and the .info and
# module agreeing on the version.
expected=$work/expected
for file in $PACKAGE_CONTENTS; do
    printf '%s/%s\n' "$name" "$file"
done >"$expected"
tar -tzf "$work/out/$archive" >"$work/members"
diff "$expected" "$work/members" ||
    { printf '%s\n' 'package: the archive members differ from the list' >&2; exit 1; }
python3 -I tools/check-package.py "$work/out/$archive" "$version" "$expected" ||
    { printf '%s\n' 'package: the archive check failed' >&2; exit 1; }
# The ready-to-copy ES-DE system file and the quit fragment from the new
# archive.
mkdir "$work/installed"
tar -xzf "$work/out/$archive" -C "$work/installed"
module=$work/installed/$name/cores/mappyhour_libretro.so
[ -f "$module" ] || { printf '%s\n' 'package: no extracted module' >&2; exit 1; }
systems=$work/installed/$name/es-de/es_systems.xml
[ -f "$systems" ] ||
    { printf '%s\n' 'package: no extracted ES-DE system file' >&2; exit 1; }
grep -qF -- '-L "%CORE_RETROARCH%/mappyhour_libretro.so"' "$systems" ||
    { printf '%s\n' 'package: the ES-DE system file does not name the core' >&2; exit 1; }
xmllint --noout "$systems"
quit=$work/installed/$name/cores/mappyhour-quit.cfg
[ -f "$quit" ] ||
    { printf '%s\n' 'package: no extracted quit fragment' >&2; exit 1; }
grep -qF -- 'input_enable_hotkey_btn = "6"' "$quit" ||
    { printf '%s\n' 'package: the quit fragment does not set the enable hotkey' >&2; exit 1; }
grep -qF -- 'input_exit_emulator_btn = "7"' "$quit" ||
    { printf '%s\n' 'package: the quit fragment does not set the exit hotkey' >&2; exit 1; }
grep -qF -- 'config_save_on_exit = "false"' "$quit" ||
    { printf '%s\n' 'package: the quit fragment does not disable the config save' >&2; exit 1; }
# The player instructions in the archive itself: the README's fixed words, the
# system file's fields, the quit fragment and the extension list.
python3 -I tests/package_instructions.py cores/mappyhour_libretro.so \
    content/diag.mhd "$work/installed/$name"
# Stops on a match or an error. Without .local/owner, as in CI, it skips.
python3 -I tools/check-private-content.py --package "$work/out/$archive"
mv -f "$work/out/$archive" "$work/out/$archive.sha256" dist/

printf 'revision %s\n' "$revision"
printf 'archive  %s  dist/%s\n' "$(cut -d ' ' -f 1 "dist/$archive.sha256")" "$archive"
printf 'module   %s  cores/mappyhour_libretro.so\n' "$module_digest"
