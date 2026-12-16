#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Opt-in: build the probe against the pinned libfuturo revision, once from
# source and once from a moved install, and compare with expected.txt.
# Reads the checkout with git only. Needs network access for the sources that
# libfuturo fetches when it configures.
set -eu

pin=bd496b9e31b90bb733552647b91d7aaaff56123c

if [ "$#" -ne 1 ]; then
    printf '%s\n' 'usage: run.sh <libfuturo-checkout>' >&2
    exit 2
fi
checkout=$1
if ! git -C "$checkout" cat-file -e "${pin}^{commit}" 2>/dev/null; then
    printf '%s\n' 'native probe: pin unavailable' >&2
    exit 2
fi

probe_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
task_dir=$(mktemp -d "${TMPDIR:-/tmp}/mappyhour-native.XXXXXX")
trap 'rm -rf -- "$task_dir"' EXIT
trap 'exit 1' HUP INT TERM

# Build logs carry machine paths, so a failure names only its stage.
stage()
{
    name=$1
    shift
    if ! "$@" >"$task_dir/stage.log" 2>&1; then
        printf 'native probe: %s failed\n' "$name" >&2
        exit 1
    fi
}

consume()
{
    name=$1
    status=0
    "$task_dir/$name-build/mappy-native-probe" >"$task_dir/$name.txt" ||
        status=$?
    if [ "$status" -ne 0 ]; then
        cat "$task_dir/$name.txt"
        printf 'native probe: %s consumer check failed\n' "$name" >&2
        exit 1
    fi
}

stage 'archive' git -C "$checkout" archive -o "$task_dir/source.tar" "$pin"
mkdir "$task_dir/source"
stage 'extract' tar -xf "$task_dir/source.tar" -C "$task_dir/source"

stage 'source consumer configure' cmake -S "$probe_dir" \
    -B "$task_dir/source-build" -DCMAKE_BUILD_TYPE=Release \
    "-DMAPPY_PROBE_SOURCE=$task_dir/source"
stage 'source consumer build' cmake --build "$task_dir/source-build" --parallel
consume source

stage 'library configure' cmake -S "$task_dir/source" \
    -B "$task_dir/library-build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF
stage 'library build' cmake --build "$task_dir/library-build" --parallel
stage 'library install' cmake --install "$task_dir/library-build" \
    --prefix "$task_dir/prefix"
mv "$task_dir/prefix" "$task_dir/moved-prefix"

# Provenance of the fetched source, outside the compared trace.
fetched=$task_dir/source-build/_deps/nesturbator-src
stage 'fetched revision' git -C "$fetched" rev-parse HEAD
revision=$(cat "$task_dir/stage.log")
stage 'fetched license' sed -n 1p "$fetched/LICENSE"
license=$(cat "$task_dir/stage.log")
notices=absent
[ ! -f "$fetched/THIRD-PARTY-NOTICES.md" ] || notices=present
printf 'fetched nesturbator %s\nfetched license: %s\nfetched third-party notices: %s\n' \
    "$revision" "$license" "$notices" >&2

# The installed consumer must not be able to reach the source or build trees.
rm -rf -- "$task_dir/source" "$task_dir/source-build" "$task_dir/library-build"

stage 'installed consumer configure' cmake -S "$probe_dir" \
    -B "$task_dir/installed-build" -DCMAKE_BUILD_TYPE=Release \
    "-DMAPPY_PROBE_PREFIX=$task_dir/moved-prefix"
stage 'installed consumer build' cmake --build "$task_dir/installed-build" \
    --parallel
consume installed

cat "$task_dir/source.txt"
if ! cmp -s "$task_dir/source.txt" "$task_dir/installed.txt"; then
    cat "$task_dir/installed.txt"
    printf '%s\n' 'native probe: source and installed consumers differ' >&2
    exit 1
fi
if ! cmp -s "$task_dir/source.txt" "$probe_dir/expected.txt"; then
    printf '%s\n' 'native probe: output differs from expected.txt' >&2
    exit 1
fi
