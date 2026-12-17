#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Builds the machine and runs its tests where the full gate cannot run (Windows
# with MinGW). It covers no frontend, sanitizer or script check.
set -eu
cd "$(git rev-parse --show-toplevel)"
. tools/sources.sh

task_dir=$(mktemp -d "${TMPDIR:-/tmp}/mappyhour-portable.XXXXXX")
trap 'rm -rf -- "$task_dir"' EXIT
trap 'exit 1' HUP INT TERM

cc_strict()
{
    "${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror -Isrc \
        -isystem third_party/libretro "$@"
}

# shellcheck disable=SC2086
cc_strict tests/machine.c $CORE_SOURCES -o "$task_dir/machine-test"
"$task_dir/machine-test"
# shellcheck disable=SC2086
cc_strict tests/cpu.c $CORE_SOURCES -o "$task_dir/cpu-test"
"$task_dir/cpu-test"
cc_strict tests/fixture.c -o "$task_dir/fixture"
"$task_dir/fixture" diag >"$task_dir/diag.mhd"
"$task_dir/fixture" nosound >"$task_dir/nosound.mhd"
# shellcheck disable=SC2086
cc_strict tests/replay.c $CORE_SOURCES -o "$task_dir/replay-test"
"$task_dir/replay-test" "$task_dir/diag.mhd" "$task_dir/nosound.mhd"
"$task_dir/fixture" firmware >"$task_dir/firmware.bin"
"$task_dir/fixture" cart >"$task_dir/cart.bin"
# shellcheck disable=SC2086
cc_strict tests/retail.c $CORE_SOURCES -o "$task_dir/retail-test"
"$task_dir/retail-test" "$task_dir/firmware.bin" "$task_dir/cart.bin"
# shellcheck disable=SC2086
cc_strict -shared src/libretro.c $CORE_SOURCES -o "$task_dir/core.module"
printf '%s\n' 'portable check ok'
