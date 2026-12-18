# SPDX-License-Identifier: Apache-2.0
"""usage: private-oracle.py {state|notes} [--root DIR] [--reference NAME]

The state oracle: runs the owner's input script on the MappyHour machine,
headless and bounded, and compares the video memory it holds at each shot
with the video memory that MAME held at the same frame, with no renderer
involved. It prints fixed names and integers only. DIR is the repository's
.local directory by default. Inputs are read from DIR/owner and DIR/NAME,
NAME being "reference" by default, and nothing is written under DIR.

The notes command runs the boot at its three latencies and the owner's script
at the default one, and appends the bank-select value and the first unknown
sound byte of each run to DIR/NAME/notes.local, which Git must ignore. It
prints fixed words and run counts and never a value.

Exit status: 0 PASS or SKIPPED, 1 FAIL, 2 ERROR or usage.
"""

import argparse
import importlib.util
import os
import re
import subprocess
import sys
import tempfile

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


frames = load("private_frames", "private-frames.py")
boot = frames.boot
trace = load("private_trace", "private-trace.py")
NOTES = "notes.local"

# Video memory from 2000h to 3403h, as the machine holds it.
DUMP_SIZE = 0x1404
SPREAD = 3
WINDOW = 2 * SPREAD + 1
REGIONS = (("pattern", 0x0000, 0x1000), ("map", 0x1000, 0x1200),
           ("sprites", 0x1200, 0x1400), ("registers", 0x1400, 0x1404))
PRIORITY = ("shot-missing", "reference-format", "alignment", "state-differs")
NAME = re.compile("[a-z0-9-]+")
STATUS = {"SKIPPED": 0, "PASS": 0, "FAIL": 1, "ERROR": 2}


class Stop(Exception):
    """Ends the run with one status line made of fixed words."""

    def __init__(self, kind, reason):
        super().__init__(kind, reason)
        self.line = "private-oracle: %s reason=%s" % (kind, reason)
        self.status = STATUS[kind]


def translated(error):
    """The tool's own stop for one that another tool raised, or None."""
    if type(error).__name__ == "Stop" and len(error.args) == 2 and \
            error.args[0] in STATUS:
        return Stop(*error.args)
    return None


def read_near(root, reference):
    """Each shot's MAME dumps, from snapshot - SPREAD to snapshot + SPREAD."""
    near = {}
    for shot in frames.SHOTS:
        path = os.path.join(root, reference, shot + ".near")
        if not os.path.isfile(path):
            raise Stop("SKIPPED", "no-reference")
    for shot in frames.SHOTS:
        path = os.path.join(root, reference, shot + ".near")
        with open(path, "rb") as stream:
            data = stream.read(WINDOW * DUMP_SIZE + 1)
        if len(data) != WINDOW * DUMP_SIZE:
            raise Stop("FAIL", "reference-format")
        dumps = [data[at:at + DUMP_SIZE]
                 for at in range(0, len(data), DUMP_SIZE)]
        # A dump that is all zero shows that nothing was captured.
        if not any(dumps[SPREAD]):
            raise Stop("FAIL", "reference-format")
        near[shot] = dumps
    return near


def regions(ours, theirs):
    """The differing bytes of each region."""
    return {name: sum(a != b for a, b in zip(ours[low:high],
                                             theirs[low:high]))
            for name, low, high in REGIONS}


def differing(ours, theirs):
    return sum(a != b for a, b in zip(ours, theirs))


def best_offset(ours, dumps):
    """The offset from the snapshot at which the dumps match ours best, the
    smallest in size when two do equally well."""
    return min(range(-SPREAD, SPREAD + 1),
               key=lambda at: (differing(ours, dumps[at + SPREAD]), abs(at),
                               at))


def dump_steps(events):
    """The runner's steps, with a raw video dump where a shot is taken."""
    return "".join("V %s\n" % event[2] if event[0] == "shot"
                   else frames.step_text([event]) for event in events)


def run(root, reference):
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    events = frames.read_timeline(root, reference)
    near = read_near(root, reference)
    steps = dump_steps(events)
    with tempfile.TemporaryDirectory(prefix="mappyhour-oracle-") as work:
        binary = os.path.join(work, "play-run")
        boot.build(binary, "tools/play-run.c")
        _, ours = frames.run_steps(binary, inputs, steps, work)
    reasons = []
    for shot in frames.SHOTS:
        if shot not in ours:
            print("private-oracle: shot=%s result=FAIL reason=shot-missing"
                  % shot)
            reasons.append("shot-missing")
            continue
        # A machine that holds nothing at the shot proves nothing.
        if len(ours[shot]) != DUMP_SIZE or not any(ours[shot]):
            print("private-oracle: shot=%s result=FAIL "
                  "reason=reference-format" % shot)
            reasons.append("reference-format")
            continue
        dumps = near[shot]
        total = differing(ours[shot], dumps[SPREAD])
        best = best_offset(ours[shot], dumps)
        by_region = regions(ours[shot], dumps[SPREAD])
        if total:
            reasons.append("alignment" if best != 0 else "state-differs")
        print("private-oracle: shot=%s result=%s differing_bytes=%d "
              "best_offset=%d %s" % (
                  shot, "FAIL" if total else "PASS", total, best,
                  " ".join("%s=%d" % item for item in by_region.items())))
    # What was not measured outranks what was found.
    failure = next((reason for reason in PRIORITY if reason in reasons), None)
    if failure:
        print("private-oracle: FAIL reason=%s" % failure)
        return 1
    print("private-oracle: PASS")
    return 0


def notes(root, reference):
    """Appends each run's two values to the notes file; prints counts only."""
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    events = frames.read_timeline(root, reference)
    folder = os.path.join(root, reference)
    path = os.path.join(folder, NOTES)
    trace.check_ignored(folder)
    # A link would carry the writes somewhere else.
    if os.path.islink(path) or (os.path.exists(path)
                                and not os.path.isfile(path)):
        raise Stop("ERROR", "notes-file")
    with open(path, "w", encoding="ascii"):
        pass
    steps = frames.step_text(events)
    with tempfile.TemporaryDirectory(prefix="mappyhour-notes-") as work:
        boot_binary = os.path.join(work, "boot-run")
        play_binary = os.path.join(work, "play-run")
        boot.build(boot_binary)
        boot.build(play_binary, "tools/play-run.c")
        step_file = os.path.join(work, "steps")
        with open(step_file, "w", encoding="ascii") as stream:
            stream.write(steps)
        commands = ([boot_binary, *inputs, path],
                    [play_binary, *inputs, step_file, "-", "0", path])
        for command in commands:
            try:
                result = subprocess.run(
                    command, cwd=work, stdin=subprocess.DEVNULL,
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    timeout=boot.RUN_BOUND)
            except subprocess.TimeoutExpired:
                raise Stop("ERROR", "timeout")
            if result.returncode not in (0, 1):
                raise Stop("ERROR", "run")
    with open(path, encoding="ascii") as stream:
        lines = stream.read().splitlines()
    boots = sum(line.startswith("boot ") for line in lines)
    plays = sum(line.startswith("play ") for line in lines)
    if boots != 3 or plays != 1:
        raise Stop("ERROR", "notes-count")
    print("private-oracle: notes=written boot_runs=%d play_runs=%d"
          % (boots, plays))
    return 0


class Parser(argparse.ArgumentParser):
    def error(self, message):
        # The message would repeat an argument, which may be a path.
        self.exit(2, "usage: private-oracle.py {state|notes} [--root DIR] "
                  "[--reference NAME]\n")


def main():
    parser = Parser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True,
                                     parser_class=Parser)
    for name in ("state", "notes"):
        sub = commands.add_parser(name)
        sub.add_argument("--root", default=os.path.join(ROOT, ".local"))
        sub.add_argument("--reference", default="reference")
    arguments = parser.parse_args()
    if not NAME.fullmatch(arguments.reference):
        parser.error("")
    root = os.path.abspath(arguments.root)
    try:
        if arguments.command == "notes":
            return notes(root, arguments.reference)
        return run(root, arguments.reference)
    except (Exception, KeyboardInterrupt) as error:
        stop = error if isinstance(error, Stop) else translated(error)
        if stop is None:
            # A traceback would show paths.
            stop = Stop("ERROR", "internal")
        print(stop.line)
        return stop.status


if __name__ == "__main__":
    sys.exit(main())
