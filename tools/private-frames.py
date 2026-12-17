# SPDX-License-Identifier: Apache-2.0
"""usage: private-frames.py [--root DIR]

Runs the owner's input script on the MappyHour machine, headless and bounded,
and compares the frames it names with the owner's reference images. It prints
fixed names and integers only. DIR is the repository's .local directory by
default. Inputs are read from DIR/owner and DIR/reference and nothing is
written under DIR.

Exit status: 0 PASS or SKIPPED, 1 FAIL, 2 ERROR or usage.
"""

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


boot = load("private_boot", "private-boot.py")
harness = load("retroarch_check", "retroarch-check.py")
Stop = boot.Stop

WIDTH, HEIGHT = 192, 222
SHOTS = ("title", "gameplay")
# In the order of the MAPPY_INPUT bits of src/machine.h.
BUTTONS = (
    "p1-left", "p1-up", "p1-down", "p1-right", "p1-t1", "p1-t2",
    "p2-left", "p2-up", "p2-down", "p2-right", "p2-t1", "p2-t2",
    "key0", "key1", "key2", "key3", "key4", "key5", "key6", "key7", "key8",
    "key9", "cl", "en", "pause")


def parse_script(text):
    """The runner's step lines for a script."""
    steps = []
    for line in text.splitlines():
        words = line.split("#", 1)[0].split()
        if not words:
            continue
        if words[0] == "hold":
            mask = 0
            for button in words[2:]:
                mask |= 1 << BUTTONS.index(button)
            steps.append("H %d %d\n" % (int(words[1]), mask))
        elif words[0] == "shot":
            steps.append("S %s\n" % words[1])
    return "".join(steps)


def colour_numbers():
    """The color number of each RGB triple, from the adapter's palette."""
    with open(os.path.join(ROOT, "src", "libretro.c"),
              encoding="utf-8") as source:
        table = re.search(r"palette\[16\] = \{([^}]*)\}",
                          source.read()).group(1)
    return {bytes.fromhex(value): number for number, value in
            enumerate(re.findall(r"0x([0-9a-f]{6})", table))}


def read_reference(path):
    """A reference image as color numbers, row by row."""
    _, _, rows = harness.read_png(path, (WIDTH, HEIGHT))
    numbers = colour_numbers()
    return bytes(numbers[row[x:x + 3]]
                 for row in rows for x in range(0, len(row), 3))


def compare(frame, reference):
    """Reason, differing pixels and tolerated pixels."""
    differing = sum(a != b for a, b in zip(frame, reference))
    return ("mismatch" if differing else "none"), differing, 0


def play(inputs, steps):
    """The color numbers of each shot."""
    with tempfile.TemporaryDirectory(prefix="mappyhour-frames-") as work:
        binary = os.path.join(work, "play-run")
        boot.build(binary, "tools/play-run.c")
        step_file = os.path.join(work, "steps")
        with open(step_file, "w", encoding="ascii") as stream:
            stream.write(steps)
        try:
            result = subprocess.run(
                [binary, *inputs, step_file, work], cwd=work,
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL, timeout=boot.RUN_BOUND)
        except subprocess.TimeoutExpired:
            raise Stop("ERROR", "timeout")
        if result.returncode != 0:
            raise Stop("ERROR", "run")
        frames = {}
        for name in SHOTS:
            with open(os.path.join(work, name), "rb") as stream:
                frames[name] = stream.read()
    return frames


def run(root):
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    folder = os.path.join(root, "reference")
    with open(os.path.join(folder, "script.txt"), encoding="utf-8") as script:
        steps = parse_script(script.read())
    references = {name: read_reference(os.path.join(folder, name + ".png"))
                  for name in SHOTS}
    frames = play(inputs, steps)
    failure = None
    for name in SHOTS:
        reason, differing, tolerated = compare(frames[name], references[name])
        if reason != "none":
            failure = failure or reason
        print("private-frames: shot=%s result=%s reason=%s differing=%d "
              "tolerated=%d" % (name, "PASS" if reason == "none" else "FAIL",
                                reason, differing, tolerated))
    if failure:
        print("private-frames: FAIL reason=%s" % failure)
        return 1
    print("private-frames: PASS")
    return 0


class Parser(boot.Parser):
    def error(self, message):
        # The message would repeat an argument, which may be a path.
        self.exit(2, "usage: private-frames.py [--root DIR]\n")


def main():
    parser = Parser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=os.path.join(ROOT, ".local"))
    root = os.path.abspath(parser.parse_args().root)
    try:
        return run(root)
    except Stop as stop:
        kind, reason = stop.args
        print("private-frames: %s reason=%s" % (kind, reason))
        return stop.status
    except (Exception, KeyboardInterrupt):
        # A traceback would show paths.
        print("private-frames: ERROR reason=internal")
        return 2


if __name__ == "__main__":
    sys.exit(main())
