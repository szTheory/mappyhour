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
FRAME_BOUND = 36000  # ten minutes of guest time
TEXT_BOUND = 64 * 1024  # a script or a tolerate list
REFERENCE_BOUND = 4 * 1024 * 1024
TOLERATE_BOUND = WIDTH * HEIGHT // 16
# In the order of the MAPPY_INPUT bits of src/machine.h.
BUTTONS = (
    "p1-left", "p1-up", "p1-down", "p1-right", "p1-t1", "p1-t2",
    "p2-left", "p2-up", "p2-down", "p2-right", "p2-t1", "p2-t2",
    "key0", "key1", "key2", "key3", "key4", "key5", "key6", "key7", "key8",
    "key9", "cl", "en", "pause")


def read_bounded(path, bound, reason):
    """The text of a file of at most bound bytes."""
    with open(path, "rb") as stream:
        data = stream.read(bound + 1)
    if len(data) > bound:
        raise Stop("ERROR", reason)
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Stop("ERROR", reason)


def fields(line):
    return line.split("#", 1)[0].split()


def parse_script(text):
    """The runner's step lines for a script, which takes both shots once."""
    refused = Stop("ERROR", "script")
    steps, shots, total = [], [], 0
    for line in text.splitlines():
        words = fields(line)
        if not words:
            continue
        if words[0] == "play":  # where qualification starts to measure
            steps.append("P\n")
        elif words[0] == "hold" and len(words) >= 2 and \
                re.fullmatch("[0-9]{1,5}", words[1]) and \
                set(words[2:]) <= set(BUTTONS):
            frames = int(words[1])
            total += frames
            mask = sum(1 << BUTTONS.index(button)
                       for button in set(words[2:]))
            steps.append("H %d %d\n" % (frames, mask))
        elif words[0] == "shot" and len(words) == 2 and words[1] in SHOTS:
            shots.append(words[1])
            steps.append("S %s\n" % words[1])
        else:
            raise refused
    if sorted(shots) != sorted(SHOTS) or total > FRAME_BOUND:
        raise refused
    return "".join(steps)


def read_tolerate(path):
    """The pixel positions that the rectangles of a tolerate list cover."""
    covered = set()
    if not os.path.exists(path):
        return covered
    refused = Stop("ERROR", "tolerate")
    for line in read_bounded(path, TEXT_BOUND, "tolerate").splitlines():
        words = fields(line)
        if not words:
            continue
        if len(words) != 4 or \
                not all(re.fullmatch("[0-9]{1,3}", word) for word in words):
            raise refused
        x, y, width, height = map(int, words)
        if not width or not height or x + width > WIDTH or \
                y + height > HEIGHT:
            raise refused
        for row in range(y, y + height):
            covered.update(range(row * WIDTH + x, row * WIDTH + x + width))
        if len(covered) > TOLERATE_BOUND:
            raise refused
    return covered


def colour_numbers():
    """The color number of each RGB triple, from the adapter's palette."""
    with open(os.path.join(ROOT, "src", "libretro.c"),
              encoding="utf-8") as source:
        table = re.search(r"palette\[16\] = \{([^}]*)\}",
                          source.read()).group(1)
    return {bytes.fromhex(value): number for number, value in
            enumerate(re.findall(r"0x([0-9a-f]{6})", table))}


def read_reference(path, numbers):
    """A reference image as color numbers, row by row."""
    if not os.path.isfile(path):
        raise Stop("FAIL", "reference-missing")
    if os.path.getsize(path) > REFERENCE_BOUND:
        raise Stop("FAIL", "reference-format")
    try:
        _, _, rows = harness.read_png(path, (WIDTH, HEIGHT))
    except harness.WrongSize:
        raise Stop("FAIL", "reference-size")
    except Exception:
        raise Stop("FAIL", "reference-format")
    try:
        return bytes(numbers[row[x:x + 3]]
                     for row in rows for x in range(0, len(row), 3))
    except KeyError:
        raise Stop("FAIL", "reference-colour")


def uniform(reference, tolerated):
    """Whether the pixels that count hold fewer than two colors."""
    return len({colour for at, colour in enumerate(reference)
                if at not in tolerated}) < 2


def compare(frame, reference, tolerated=frozenset()):
    """Reason, differing pixels and differing pixels that were tolerated."""
    if uniform(reference, tolerated):
        return "reference-uniform", 0, 0
    if len(frame) != len(reference):
        return "mismatch", len(reference), 0
    different = [at for at, (a, b) in enumerate(zip(frame, reference))
                 if a != b]
    excused = sum(at in tolerated for at in different)
    differing = len(different) - excused
    return ("mismatch" if differing else "none"), differing, excused


REPORT = re.compile(
    rb"stop=(?P<stop>[a-z-]+) video=(?P<video>[a-z]+)"
    rb"(?P<figures>(?: [a-z_]+=[0-9]+)+) digest=(?P<digest>[0-9a-f]{16})\n")


def run_steps(binary, inputs, steps, work, shots=True, fill=0):
    """One run of a built play-run: its report and, with shots, the color
    numbers of each shot it reached, taken from work."""
    step_file = os.path.join(work, "steps")
    with open(step_file, "w", encoding="ascii") as stream:
        stream.write(steps)
    try:
        result = subprocess.run(
            [binary, *inputs, step_file, work if shots else "-", str(fill)],
            cwd=work, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, timeout=boot.RUN_BOUND)
    except subprocess.TimeoutExpired:
        raise Stop("ERROR", "timeout")
    found = REPORT.fullmatch(result.stdout)
    if result.returncode != 0 or not found:
        raise Stop("ERROR", "run")
    values = {name.decode(): int(value) for name, value in
              (field.split(b"=") for field in found["figures"].split())}
    values.update({name: found[name].decode()
                   for name in ("stop", "video", "digest")})
    frames = {}
    for name in SHOTS:
        path = os.path.join(work, name)
        if shots and os.path.isfile(path):
            with open(path, "rb") as stream:
                frames[name] = stream.read()
    return values, frames


def play(inputs, steps):
    """The color numbers of each shot."""
    with tempfile.TemporaryDirectory(prefix="mappyhour-frames-") as work:
        binary = os.path.join(work, "play-run")
        boot.build(binary, "tools/play-run.c")
        values, frames = run_steps(binary, inputs, steps, work)
        if values["stop"] != "none":
            raise Stop("FAIL", "guest-stop")
        if values["video"] != "ok":
            raise Stop("FAIL", "video-unsupported")
    return frames


def read_script(root):
    """The step lines of the root's script."""
    script = os.path.join(root, "reference", "script.txt")
    if not os.path.isfile(script):
        raise Stop("SKIPPED", "no-script")
    return parse_script(read_bounded(script, TEXT_BOUND, "script"))


def read_references(root):
    """Each shot's reference and tolerated pixels."""
    folder = os.path.join(root, "reference")
    numbers = colour_numbers()
    references = {}
    for name in SHOTS:
        stem = os.path.join(folder, name)
        reference = read_reference(stem + ".png", numbers)
        tolerated = read_tolerate(stem + ".tolerate")
        if uniform(reference, tolerated):
            raise Stop("FAIL", "reference-uniform")
        references[name] = reference, tolerated
    # One picture under both names would let one screen pass for both.
    (title, title_tolerated), (gameplay, gameplay_tolerated) = \
        (references[name] for name in SHOTS)
    tolerated = title_tolerated | gameplay_tolerated
    if all(a == b or at in tolerated
           for at, (a, b) in enumerate(zip(title, gameplay))):
        raise Stop("FAIL", "reference-same")
    return references


def run(root):
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    steps = read_script(root)
    # Every reference is taken and checked before we draw anything.
    references = read_references(root)
    frames = play(inputs, steps)
    failure = None
    for name in SHOTS:
        reason, differing, tolerated = compare(frames[name], *references[name])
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
