#!/bin/sh
# CORE_SOURCES is split into words on purpose.
# shellcheck disable=SC2086
set -eu
cd "$(git rev-parse --show-toplevel)"
. tools/sources.sh

# Per-stage timing, printed to stderr as each stage ends. The last stage name is
# kept for the EXIT trap, so a failure says where the gate stopped and how long
# that stage had been running. Names and seconds only.
gate_started=$(date +%s)
stage_started=$gate_started
stage_name=start
stage()
{
    now=$(date +%s)
    printf 'check: stage=%s elapsed=%ss\n' "$stage_name" \
        "$((now - stage_started))" >&2
    stage_name=$1
    stage_started=$now
}

tools/check-public-tree.sh --index
tools/check-public-tree.sh --history HEAD
# The reserved-path check is instant and high-signal; run it first.
python3 -I tests/public_tree.py
# The provenance denylist is the same kind of instant, high-signal check.
python3 -I tools/check-provenance.py

task_dir=$(mktemp -d "${TMPDIR:-/tmp}/mappyhour-check.XXXXXX")
# The checks that run together have their pids killed if the gate is
# interrupted before they finish.
parallel_pids=
trap 'code=$?; [ "$code" -eq 0 ] || printf "check: failed stage=%s elapsed=%ss\n" "$stage_name" "$(( $(date +%s) - stage_started ))" >&2; [ -z "$parallel_pids" ] || kill $parallel_pids 2>/dev/null || :; rm -rf -- "$task_dir"' EXIT
trap 'exit 1' HUP INT TERM
stage contracts

# The package build needs Docker, so the gate only checks the scripts' syntax
# and the time bound they rely on.
sh -n tools/package-linux.sh
sh -n tools/package-linux-build.sh
sh -n tools/check-portable.sh
# The frontend check is opt-in too; its driver is parsed without running it.
sh -n tools/retroarch-check.sh
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/retroarch-check.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/release_notes.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/package_archive.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/package_gate.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/check-receipt.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/check_receipt.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/release-receipt.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/check-release-receipt.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/release_receipt.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/check-protection.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/check_protection.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/yaml-subset.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/check-action-pins.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/check_action_pins.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tools/check-provenance.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/provenance.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/maintenance_config.py
python3 -I -c 'import ast, sys
ast.parse(open(sys.argv[1]).read(), sys.argv[1])' tests/maintenance_workflows.py
python3 -I tools/check-action-pins.py
python3 -I tests/check_action_pins.py
python3 -I tests/provenance.py
python3 -I tests/maintenance_config.py
python3 -I tests/maintenance_workflows.py
# The committed rulesets and settings validate with no network and no token.
python3 -I tools/check-protection.py --offline
# perl -c reports success on stderr too, so its output is shown only on failure.
perl_check=$(perl -c tools/deadline.pl 2>&1) ||
    { printf '%s\n' "$perl_check" >&2; exit 1; }
# The opt-in scripts end on or trust the bound's status, so a command that fails
# or is killed must stay failed, and input piped to it must arrive.
status=0
message=$(printf 'input\n' | perl tools/deadline.pl 30 sh -c 'cat; exit 7') ||
    status=$?
if [ "$status" -ne 7 ] || [ "$message" != input ]; then
    printf 'deadline: status %s, output "%s"\n' "$status" "$message" >&2
    exit 1
fi
status=0
perl tools/deadline.pl 30 sh -c 'kill -KILL $$' || status=$?
if [ "$status" -ne 137 ]; then
    printf 'deadline: expected status 137, got %s\n' "$status" >&2
    exit 1
fi
status=0
perl tools/deadline.pl 1 sleep 5 || status=$?
if [ "$status" -ne 124 ]; then
    printf 'deadline: expected status 124, got %s\n' "$status" >&2
    exit 1
fi
# An outer bound must reach an inner one and still let the script between them
# run its traps.
status=0
message=$(perl tools/deadline.pl 2 sh -c '
    trap "echo trapped" EXIT
    trap "exit 1" HUP INT TERM
    perl tools/deadline.pl 60 sleep 30
    :') || status=$?
if [ "$status" -ne 124 ] || [ "$message" != trapped ]; then
    printf 'nested deadline: status %s, output "%s"\n' "$status" "$message" >&2
    exit 1
fi

# Nor may a command that ignores TERM outlive the two bounds. This takes the
# inner bound's whole grace. With equal graces the two KILLs race and the
# command survives only sometimes, so the time is checked too: with a two
# second grace the inner KILL comes about five seconds in, well before the
# outer one at fifteen. The shipped callers use the default twenty seconds.
status=0
started=$(date +%s)
MAPPY_DEADLINE_GRACE=2 perl tools/deadline.pl 3 perl tools/deadline.pl 60 sh -c '
    trap "" TERM
    echo $$ >"$1"
    exec sleep 120' sh "$task_dir/stubborn.pid" || status=$?
took=$(($(date +%s) - started))
stubborn=$(cat "$task_dir/stubborn.pid")
if kill -0 "$stubborn" 2>/dev/null; then
    kill -KILL "$stubborn"
    printf 'nested deadline: a command that ignores TERM survived\n' >&2
    exit 1
fi
if [ "$status" -ne 124 ] || [ "$took" -ge 12 ]; then
    printf 'nested deadline: status %s after %s seconds\n' "$status" "$took" >&2
    exit 1
fi
stage strict

cc_strict()
{
    "${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror -Isrc \
        -isystem third_party/libretro "$@"
}

# The vendored header must be the recorded upstream file.
printf '%s  %s\n' \
    c514c89581056191046860cba32d5a2ec61d694c7d054f08041cf0720a3c55f9 \
    third_party/libretro/libretro.h | shasum -a 256 -c - >/dev/null

cc_strict tests/machine.c $CORE_SOURCES \
    -o "$task_dir/machine-test"
cc_strict tests/cpu.c $CORE_SOURCES \
    -o "$task_dir/cpu-test"
cc_strict tests/fixture.c -o "$task_dir/fixture"
cc_strict tools/diagnostic.c $CORE_SOURCES \
    -o "$task_dir/mappy-diagnostic"
cc_strict tests/replay.c $CORE_SOURCES \
    -o "$task_dir/replay-test"
cc_strict tests/retail.c $CORE_SOURCES \
    -o "$task_dir/retail-test"
cc_strict tests/video.c $CORE_SOURCES \
    -o "$task_dir/video-test"
cc_strict tests/audio.c $CORE_SOURCES \
    -o "$task_dir/audio-test"
"$task_dir/machine-test"
"$task_dir/cpu-test"
"$task_dir/video-test"
"$task_dir/audio-test"
# The privacy check and the planted CPU defects are cheap and high-signal;
# running them before the sanitized builds and the analyzer surfaces a failure
# in under a minute instead of after the slow stages.
stage privacy
# The privacy scan and the planted defects share nothing, so they run
# together; their logs are printed in this order once both have finished.
set -- private_content mutants
for test; do
    (
        status=0
        python3 -I "tests/$test.py" >"$task_dir/privacy-$test.log" 2>&1 ||
            status=$?
        echo "$status" >"$task_dir/privacy-$test.status"
    ) &
    parallel_pids="$parallel_pids $!"
done
wait
privacy_status=0
for test; do
    cat "$task_dir/privacy-$test.log"
    [ "$(cat "$task_dir/privacy-$test.status")" -eq 0 ] || privacy_status=1
done
[ "$privacy_status" -eq 0 ]
stage sanitizers

cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/machine.c $CORE_SOURCES \
    -o "$task_dir/machine-sanitized"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/cpu.c $CORE_SOURCES \
    -o "$task_dir/cpu-sanitized"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/replay.c $CORE_SOURCES \
    -o "$task_dir/replay-sanitized"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/retail.c $CORE_SOURCES \
    -o "$task_dir/retail-sanitized"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/video.c $CORE_SOURCES \
    -o "$task_dir/video-sanitized"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/audio.c $CORE_SOURCES \
    -o "$task_dir/audio-sanitized"
"$task_dir/machine-sanitized"
"$task_dir/cpu-sanitized"
"$task_dir/video-sanitized"
"$task_dir/audio-sanitized"
stage analyzer

# Every tracked C file is analyzed. The one exemption needs libfuturo, which
# the gate does not have.
analyzed="$CORE_SOURCES src/libretro.c tools/diagnostic.c tools/boot-run.c
    tools/play-run.c tools/vram-render.c
    tests/audio.c tests/cpu.c tests/machine.c tests/fixture.c tests/replay.c
    tests/retail.c tests/speed.c tests/libretro_smoke.c tests/video.c"
exempt=tools/native-probe/probe.c

# Fails, showing the difference, unless the files given and the exemption are
# the tracked C files.
check_analyzed()
{
    printf '%s\n' "$@" "$exempt" | LC_ALL=C sort >"$task_dir/listed"
    git ls-files '*.c' | LC_ALL=C sort >"$task_dir/tracked"
    diff "$task_dir/tracked" "$task_dir/listed" >&2
}

check_analyzed $analyzed
# Planted control: a list short of one file must fail and name it.
set -- $analyzed
dropped=$1
shift
status=0
message=$(check_analyzed "$@" 2>&1) || status=$?
case "$status $message" in
    "1 "*"< $dropped"*) ;;
    *)
        printf 'analyzed list: status %s without %s\n' "$status" "$dropped" >&2
        exit 1
        ;;
esac

case $("${CC:-cc}" --version) in
    *clang*)
        # Without analyzer-werror, clang reports findings and still exits 0.
        cc_strict --analyze -Xanalyzer -analyzer-werror \
            -Xanalyzer -analyzer-output=text $analyzed
        ;;
    *)
        for source in $analyzed; do
            # Two sources share a base name, so the object keeps the folder.
            object=$(printf '%s' "${source%.c}" | tr / -)
            cc_strict -fanalyzer -c "$source" -o "$task_dir/$object.o"
        done
        ;;
esac
stage machine

check_diagnostic()
{
    expected_status=$1
    expected_message=$2
    image=$3
    status=0
    message=$("$task_dir/mappy-diagnostic" "$image" 2>&1) || status=$?
    if [ "$status" -ne "$expected_status" ] || [ "$message" != "$expected_message" ]; then
        printf 'diagnostic %s: expected status %s and "%s", got status %s and "%s"\n' \
            "${image##*/}" "$expected_status" "$expected_message" "$status" "$message" >&2
        exit 1
    fi
}

for variant in witness miss unsupported fault diag nosound badmode \
    latefault latemode; do
    "$task_dir/fixture" "$variant" > "$task_dir/$variant.mhd"
done
"$task_dir/replay-test" "$task_dir/diag.mhd" "$task_dir/nosound.mhd"
"$task_dir/replay-sanitized" "$task_dir/diag.mhd" "$task_dir/nosound.mhd"

# The retail profile on authored stand-in firmware and cartridge.
"$task_dir/fixture" firmware > "$task_dir/firmware.bin"
"$task_dir/fixture" cart > "$task_dir/cart.bin"
"$task_dir/retail-test" "$task_dir/firmware.bin" "$task_dir/cart.bin"
"$task_dir/retail-sanitized" "$task_dir/firmware.bin" "$task_dir/cart.bin"
stage speed

# A tripwire for large slowdowns of frame run plus render, optimized and
# unsanitized. The impossible floor shows that it can fail.
cc_strict -O2 tests/speed.c $CORE_SOURCES -o "$task_dir/speed"
"$task_dir/speed" "$task_dir/diag.mhd"
status=0
"$task_dir/speed" "$task_dir/diag.mhd" 1000000000 || status=$?
if [ "$status" -ne 1 ]; then
    printf 'speed: expected status 1 from an impossible floor, got %s\n' \
        "$status" >&2
    exit 1
fi
stage libretro

# The libretro module, loaded by a host as a frontend would load it.
cc_strict -fPIC -shared -fvisibility=hidden \
    src/libretro.c $CORE_SOURCES \
    -o "$task_dir/mappyhour_libretro.so"
cc_strict tests/libretro_smoke.c -o "$task_dir/libretro-smoke" -ldl
mkdir "$task_dir/smoke-work"
cp "$task_dir/firmware.bin" "$task_dir/cart.bin" "$task_dir/smoke-work/"
"$task_dir/fixture" firmware-known >"$task_dir/smoke-work/firmware-known.bin"
"$task_dir/fixture" chr-known >"$task_dir/smoke-work/chr-known.bin"
"$task_dir/libretro-smoke" "$task_dir/mappyhour_libretro.so" \
    "$task_dir/diag.mhd" "$task_dir/nosound.mhd" \
    src/mappyhour_libretro.info "$task_dir/fault.mhd" "$task_dir/badmode.mhd" \
    "$task_dir/latefault.mhd" "$task_dir/latemode.mhd" "$task_dir/smoke-work"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    -fPIC -shared -fvisibility=hidden \
    src/libretro.c $CORE_SOURCES \
    -o "$task_dir/mappyhour_libretro-sanitized.so"
cc_strict -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    tests/libretro_smoke.c -o "$task_dir/libretro-smoke-sanitized" -ldl
"$task_dir/libretro-smoke-sanitized" \
    "$task_dir/mappyhour_libretro-sanitized.so" \
    "$task_dir/diag.mhd" "$task_dir/nosound.mhd" \
    src/mappyhour_libretro.info "$task_dir/fault.mhd" "$task_dir/badmode.mhd" \
    "$task_dir/latefault.mhd" "$task_dir/latemode.mhd" "$task_dir/smoke-work"
stage package-instructions
# The shipped launch and ES-DE commands, run as written on a stand-in package.
python3 -I tests/package_instructions.py \
    "$task_dir/mappyhour_libretro.so" "$task_dir/diag.mhd"
python3 -I tests/release_notes.py
python3 -I tests/package_archive.py
python3 -I tests/check_receipt.py
python3 -I tests/release_receipt.py
python3 -I tests/package_gate.py
python3 -I tests/check_protection.py
stage private-tools
# The private trace, boot, frames, reference capture, state oracle and
# qualification tests each build their own stand-ins and use their own
# temporary directories, so they run together; each writes its log and status
# beside them and the logs are printed in this order once all have finished.
set -- trace boot frames reference oracle qualify census
for test; do
    (
        status=0
        python3 -I "tests/private_$test.py" \
            >"$task_dir/private-$test.log" 2>&1 || status=$?
        echo "$status" >"$task_dir/private-$test.status"
    ) &
    parallel_pids="$parallel_pids $!"
done
wait
private_status=0
for test; do
    cat "$task_dir/private-$test.log"
    [ "$(cat "$task_dir/private-$test.status")" -eq 0 ] || private_status=1
done
[ "$private_status" -eq 0 ]
stage diagnostics
dd if="$task_dir/witness.mhd" of="$task_dir/truncated.mhd" bs=1 count=10 2>/dev/null

check_diagnostic 0 'guest witness cycles=64 video[2000]=5a' "$task_dir/witness.mhd"
check_diagnostic 3 'guest budget pc=8006 cycles=64 video[2000]=59' "$task_dir/miss.mhd"
check_diagnostic 2 'content malformed' "$task_dir/truncated.mhd"
check_diagnostic 2 'content unsupported' "$task_dir/unsupported.mhd"
check_diagnostic 3 'guest opcode pc=8005 opcode=06 address=8005 cycles=17' "$task_dir/fault.mhd"
stage done
printf 'check: total=%ss\n' "$(( $(date +%s) - gate_started ))" >&2
