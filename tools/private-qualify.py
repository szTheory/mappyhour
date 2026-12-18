# SPDX-License-Identifier: Apache-2.0
"""usage: private-qualify.py [--root DIR]

Qualifies a build of this source tree on the owner's firmware and cartridge:
the boot, the reference frames, the scripted play run with its no-input control
and the effect of the directions, a matching replay and a run with RAM filled
0xFF. It prints fixed names and integers only and writes the same lines to
DIR/qualify/log.txt. DIR is the repository's .local directory by default.
Inputs are read from DIR/owner and DIR/reference.

Exit status: 0 PASS or SKIPPED, 1 FAIL, 2 ERROR or usage.
"""

import argparse
import importlib.util
import os
import re
import subprocess
import sys
import tempfile
import zlib

# The tools loaded below must leave no cache beside them.
sys.dont_write_bytecode = True

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)


def load(name, filename):
    spec = importlib.util.spec_from_file_location(
        name, os.path.join(TOOLS, filename))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# The other tools, which main loads once an earlier log is gone.
frames_tool = boot = Stop = None


def load_tools():
    global frames_tool, boot, Stop
    frames_tool = load("private_frames", "private-frames.py")
    boot = frames_tool.boot
    Stop = boot.Stop


STAGES = ("boot", "frames", "play", "replay", "ramff")
BOOT_REASONS = ("none", "guest-stop", "not-entered", "no-vblank",
                "vblank-stopped", "sound-stalled", "sound-wait")
BOOT_FIGURES = (
    "cycles", "firmware_writes", "cart_writes", "cart_instructions",
    "bank_selects", "port_modes", "per", "video_register_writes",
    "vblank_irqs", "sound_bytes", "sound_unknown", "sound_acks", "acks_last",
    "polls_last", "distinct_last")
PLAY_FIGURES = (
    "play_frames", "still_max", "nonzero_samples", "firmware_writes",
    "cart_writes", "bank_selects", "port_modes", "per",
    "video_register_writes", "sound_bytes", "sound_unknown")
DIRECTIONS = 0x3cf  # both players' left, up, down and right
STATE_HZ = 2000000  # MAPPY_STATE_HZ of src/machine.h
PLAY_FRAMES_MIN = 3600  # a minute of play
# Assumed: about ten seconds of one unchanged picture is a hung game.
FREEZE_FRAMES = 600
# Assumed: the idle picture must differ from the moved reference by at least
# this share of the movement's effect. Idle differing pixels times the
# denominator must reach the effect times the numerator.
CONTROL_SHARE = (1, 2)


def with_inputs(steps, change):
    """The step lines with change applied to every input mask."""
    return re.sub(
        r"^(H [0-9]+ )([0-9]+)$",
        lambda found: found[1] + str(change(int(found[2]))), steps,
        flags=re.M)


def play_window(steps):
    """The steps up to the one "P" and from there, or None unless exactly one
    play line is there and at least a minute of direction frames follows it,
    wherever the gameplay shot and the end of the script fall."""
    before, mark, window = steps.partition("P\n")
    if not mark or "P\n" in window:
        return None
    held = sum(
        int(frames) for frames, mask in
        re.findall(r"^H ([0-9]+) ([0-9]+)$", window, re.M)
        if int(mask) & DIRECTIONS)
    return (before + mark, window) if held >= PLAY_FRAMES_MIN else None


def revision():
    """The line that says which source was built."""
    def git(*arguments):
        result = subprocess.run(
            ["git", "-C", ROOT, *arguments], stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
        if result.returncode != 0:
            raise ValueError
        return result.stdout.decode("utf-8", "replace").rstrip("\n")

    found, dirty = "unknown", 1
    try:
        # An unpacked source tree may sit inside another checkout.
        if os.path.samefile(git("rev-parse", "--show-toplevel"), ROOT):
            head = git("rev-parse", "HEAD")
            if re.fullmatch("[0-9a-f]{40}", head):
                dirty = int(bool(git("status", "--porcelain")))
                found = head
    except (OSError, ValueError, subprocess.TimeoutExpired):
        pass
    return "private-qualify: revision=%s dirty=%d" % (found, dirty)


def system_line(firmware, characters):
    """Which system files a run uses, in fixed words, by the CRC-32 values that
    the adapter expects."""
    with open(os.path.join(ROOT, "src", "libretro.c"),
              encoding="utf-8") as source:
        adapter = source.read()

    def word(path, name):
        if path == "-":
            return "absent"
        known = re.search(r"crc32_of\(game\.%s,.*!= 0x([0-9a-f]{8})u" % name,
                          adapter)[1]
        with open(path, "rb") as stream:
            found = zlib.crc32(stream.read())
        return "known" if found == int(known, 16) else "unknown"

    return "private-qualify: firmware=%s chr=%s" % (
        word(firmware, "firmware"), word(characters, "chr"))


def stage(name, result, reason, figures=()):
    return "private-qualify: stage=%s result=%s reason=%s%s" % (
        name, result, reason,
        "".join(" %s=%d" % figure for figure in figures))


def boot_stage(root):
    try:
        status, text = boot.report(root)
        found = re.search(
            r"^private-boot: latency=170 result=(?:PASS|FAIL) "
            r"reason=([a-z-]+)((?: [a-z_0-9]+=[0-9]+)+)$", text, re.M)
        values = dict(field.split("=") for field in found[2].split())
        reason = BOOT_REASONS[BOOT_REASONS.index(found[1])]
        if (status == 0) != (reason == "none"):
            raise Stop("ERROR", "run")
    except Stop as stop:
        return ("boot", *stop.args, ())
    return ("boot", "PASS" if status == 0 else "FAIL", reason,
            [(name, int(values[name])) for name in BOOT_FIGURES])


def run_stops(run):
    """The first way a run ended badly, or None."""
    if run["stop"] != "none":
        return "guest-stop"
    if run["video"] != "ok" or run["unsupported_frames"]:
        return "video-unsupported"
    return None


def same_run(first, second):
    """Whether two runs differ only in the time they took."""
    return all(first[name] == second[name]
               for name in first if name != "elapsed_us")


def play_fails(run):
    """The first play check that a run fails, or None."""
    reason = run_stops(run)
    if reason:
        return reason
    if run["play_frames"] < PLAY_FRAMES_MIN:
        return "play-too-short"
    if run["still_max"] >= FREEZE_FRAMES:
        return "freeze"
    # The machine takes every sound byte silently, so this holds by
    # construction today and is no evidence about the guest. It is a guard for
    # when sound is modelled.
    return "not-silent" if run["nonzero_samples"] else None


def judge(runs, shots, refused=None, shaped=True, effect=None):
    """The result and reason of the frames, play, replay and ramff stages.
    runs holds the full, replay, nodir and ramff runs; shots the comparison
    reason and differing pixels of each shot of the full, idle and ramff runs.
    Without usable references shots is None, refused is the result and reason
    of the frames stage and there is no idle run. effect is the number of
    pixels by which the gameplay shot differs when the directions are taken
    out, or None when there is no picture to measure it in. shaped is whether
    play_window took the script: without that neither play check can pass."""
    def verdict(reason):
        return ("PASS", "none") if reason is None else ("FAIL", reason)

    def compared(name):
        return next((reason for reason, _ in shots[name].values()
                     if reason != "none"), None)

    full, ramff = runs["full"], runs["ramff"]
    controls = [runs[name] for name in ("idle", "nodir") if name in runs]
    play = play_fails(full) or next(
        (reason for reason in map(run_stops, controls) if reason), None)
    # The control can show only that no input draws something else: its picture
    # must differ from the moved reference by an assumed share of the effect.
    # There is no start signal to claim more.
    if not play and shots:
        idle = shots["idle"]["gameplay"][1]
        if idle * CONTROL_SHARE[1] < effect * CONTROL_SHARE[0]:
            play = "control-moved"
    if not play and ((effect is not None and effect == 0) or
                     runs["nodir"]["digest"] == full["digest"]):
        play = "directions-no-effect"
    verdicts = {
        "frames": refused,
        "play": verdict(play),
        "replay": verdict(None if same_run(full, runs["replay"])
                          else "replay-differs"),
        "ramff": verdict(play_fails(ramff)),
    }
    if not shaped:
        verdicts["play"] = verdicts["ramff"] = verdict("play-shape")
    if shots:
        verdicts["frames"] = verdict(run_stops(full) or compared("full"))
        if shaped and not play_fails(ramff):
            verdicts["ramff"] = verdict(compared("ramff"))
    else:
        for name in ("play", "ramff"):
            if verdicts[name][0] == "PASS":
                verdicts[name] = "SKIPPED", "no-reference"
    return verdicts


def overall(results):
    """The one result of the stages': a skipped one never gives PASS."""
    return next(kind for kind in ("FAIL", "ERROR", "SKIPPED", "PASS")
                if kind in results)


def play_figures(run, effect):
    figures = [(name, run[name]) for name in PLAY_FIGURES]
    if effect is not None:
        figures.append(("effect", effect))
    # Guest time over wall time, in tenths.
    figures.append(("realtime_x10", run["cycles"] * 10 * 1000000 //
                    (STATE_HZ * max(run["elapsed_us"], 1))))
    return figures


def compare_shots(frames, references):
    """The reason and differing pixels of each shot; a shot the run did not
    reach is a mismatch over the whole picture."""
    return {name: frames_tool.compare(frames[name], *references[name])[:2]
            if name in frames else ("mismatch", len(references[name][0]))
            for name in frames_tool.SHOTS}


def movement_effect(frames, references):
    """The pixels outside the tolerated ones by which the gameplay shot differs
    when the directions are taken out, or None when there is no picture to
    measure it in."""
    if not references or "gameplay" not in frames.get("full", {}) or \
            "gameplay" not in frames.get("nodir", {}):
        return None
    tolerated = references["gameplay"][1]
    return sum(a != b and at not in tolerated for at, (a, b) in enumerate(
        zip(frames["full"]["gameplay"], frames["nodir"]["gameplay"])))


def script_stages(inputs, root):
    refused = references = None
    try:
        steps = frames_tool.read_script(root)
        # Every reference is taken and checked before we draw anything.
        try:
            references = frames_tool.read_references(root)
        except Stop as stop:
            refused = stop.args
        window = play_window(steps)
        # Directions are taken from the minute of play alone.
        nodir = steps if window is None else window[0] + with_inputs(
            window[1], lambda mask: mask & ~DIRECTIONS)
        # Each run's steps, whether it writes frames and its RAM fill. The run
        # without directions draws too, so its gameplay frame can be compared
        # with the full run's.
        plans = {
            "full": (steps, references is not None, 0),
            "replay": (steps, False, 0),
            "nodir": (nodir, references is not None, 0),
            "ramff": (steps, references is not None, 255),
        }
        if references:
            plans["idle"] = with_inputs(steps, lambda mask: 0), True, 0
        runs, shots, frames = {}, {}, {}
        with tempfile.TemporaryDirectory(
                prefix="mappyhour-qualify-") as work:
            binary = os.path.join(work, "play-run")
            boot.build(binary, "tools/play-run.c")
            for name, (lines, drawn, fill) in plans.items():
                folder = os.path.join(work, name)
                os.mkdir(folder)
                runs[name], frames[name] = frames_tool.run_steps(
                    binary, inputs, lines, folder, drawn, fill)
                if drawn:
                    shots[name] = compare_shots(frames[name], references)
    except Stop as stop:
        return [(name, *stop.args, ()) for name in STAGES[1:]]
    effect = movement_effect(frames, references)
    verdicts = judge(runs, shots or None, refused, window is not None, effect)
    return [(name, *verdicts[name],
             play_figures(runs["full"], effect) if name == "play" else ())
            for name in STAGES[1:]]


def qualify(root, emit):
    """Emit the stage lines and return the overall result."""
    try:
        inputs = boot.find_inputs(os.path.join(root, "owner"))
    except Stop as stop:
        kind, reason = stop.args
        emit("private-qualify: %s reason=%s" % (kind, reason))
        return kind
    emit(system_line(*inputs[:2]))
    results = [boot_stage(root)]
    results.extend(script_stages(inputs, root))
    for result in results:
        emit(stage(*result))
    verdict = overall([result[1] for result in results])
    emit("private-qualify: %s" % verdict)
    return verdict


class Parser(argparse.ArgumentParser):
    def error(self, message):
        # The message would repeat an argument, which may be a path.
        self.exit(2, "usage: private-qualify.py [--root DIR]\n")


def main():
    parser = Parser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=os.path.join(ROOT, ".local"))
    root = os.path.abspath(parser.parse_args().root)
    log = os.path.join(root, "qualify", "log.txt")
    lines = []

    def emit(line):
        print(line)
        lines.append(line + "\n")

    try:
        # An earlier run's verdict must not outlive a run that dies.
        if os.path.lexists(log):
            os.remove(log)
        emit(revision())
        load_tools()
        verdict = qualify(root, emit)
    except (Exception, KeyboardInterrupt):
        # A traceback would show paths.
        emit("private-qualify: ERROR reason=internal")
        verdict = "ERROR"
    try:
        os.makedirs(os.path.dirname(log), exist_ok=True)
        with open(log, "w", encoding="ascii") as stream:
            stream.write("".join(lines))
    except OSError:
        print("private-qualify: ERROR reason=log")
        return 2
    return {"PASS": 0, "SKIPPED": 0, "FAIL": 1, "ERROR": 2}[verdict]


if __name__ == "__main__":
    sys.exit(main())
