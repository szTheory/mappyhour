# SPDX-License-Identifier: Apache-2.0
"""usage: private-oracle.py {state|notes|render|frames|tail|idle|effect}
                         [--root DIR] [--reference NAME] [--only SHOT]
                         [--against NAME]

The state oracle: runs the owner's input script on the MappyHour machine,
headless and bounded, and compares the video memory it holds at each shot
with the video memory that MAME held at the same frame, with no renderer
involved. It prints fixed names and integers only. DIR is the repository's
.local directory by default. Inputs are read from DIR/owner and DIR/NAME,
NAME being "reference" by default, and nothing is written under DIR.

The render command is the renderer oracle: it draws the video memory that
MAME held at each shot (the middle dump of DIR/NAME/SHOT.near) with the owner's
character ROM and compares the picture with MAME's own image of that frame, so
a renderer defect shows apart from a timing defect. The frames command makes
the same comparison with the video memory of our own machine at the aligned
frame, which is the whole path but the comparison in private-frames.py. Both
print, per shot, the verdict of the renderer (video=ok or video=unsupported),
the number of pixels compared, the number that differ and where they fall:
sprite (inside a sprite's box, taken from the dump), cell (a map cell inside
the text clip or with a nonzero byte) or other. PASS needs video=ok and the
whole picture compared with nothing differing. --only SHOT takes one shot.
Neither command prints a path, a pixel value or a coordinate.

The notes command runs the boot at its three latencies and the owner's script
at the default one, and appends the bank-select value and the first unknown
sound byte of each run to DIR/NAME/notes.local, which Git must ignore. It
prints fixed words and run counts and never a value.

The tail command runs the script with a raw dump after its last line and says
whether the four video registers there are the gameplay shot's
(scene_end=same) or not. The idle command runs the script with every input held
at zero and one dump at the gameplay shot's frame; it reports a FINDING when
the idle registers equal the scripted run's there, because this target reaches
a play-like screen by itself, and PASS when they differ. The effect command
counts the pixels by which the gameplay pictures of two reference folders
differ.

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
DRAW_PRIORITY = ("shot-missing", "reference-format", "reference-uniform",
                 "video-unsupported", "mismatch")
PIXELS = frames.WIDTH * frames.HEIGHT
VISIBLE_X, VISIBLE_Y = 24, 23  # of the visible window in the 256 by 256 plane
USAGE = ("usage: private-oracle.py "
         "{state|notes|render|frames|tail|idle|effect} [--root DIR] "
         "[--reference NAME] [--only SHOT] [--against NAME]\n")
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


def read_near(root, reference, shots=frames.SHOTS):
    """Each shot's MAME dumps, from snapshot - SPREAD to snapshot + SPREAD."""
    near = {}
    for shot in shots:
        path = os.path.join(root, reference, shot + ".near")
        if not os.path.isfile(path):
            raise Stop("SKIPPED", "no-reference")
    for shot in shots:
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


def sprite_entries(dump):
    """A box, in output pixels, around each sprite the dump would draw, with
    its attribute bits: from 12 pixels left of its X (a half sprite sits 8
    left, the draw 4 more) and 6 above its Y, as wide as the widest sprite of
    that kind plus the same margin. Wrap-around is not followed. The
    attributes are the ones docs/video.md names: wide, tall, half and a
    nonzero clip nibble."""
    entries = []
    for at in range(0x1200, 0x1400, 4):
        top, colour, left, tile = (dump[at], dump[at + 1], dump[at + 2],
                                   dump[at + 3])
        if colour & 0x0f == 0 or top & 0xfe == 0:
            continue
        x = (left & 0xfe) - 12 - VISIBLE_X
        y = (top & 0xfe) - 6 - VISIBLE_Y
        box = (x, y, x + 8 + 16 * (1 + (left & 1)) + 4,
               y + 8 + 16 * (1 + (top & 1)) + 2)
        index = (at - 0x1200) // 4
        two = bool(dump[0x1400] & 0x20) and bool(index & 0x20)
        entries.append((box, bool(left & 1), bool(top & 1),
                        bool(tile & 0x80), (colour >> 4) != 0, two))
    return entries


def sprite_boxes(dump):
    return [box for box, *_ in sprite_entries(dump)]


def sprite_attributes(ours, theirs, dump):
    """The sprites whose box holds a differing pixel, counted by attribute."""
    differing = [at for at, (a, b) in enumerate(zip(ours, theirs)) if a != b]
    found = {"bad_sprites": 0, "wide": 0, "tall": 0, "half": 0, "clipped": 0,
             "two": 0}
    for box, wide, tall, half, clipped, two in sprite_entries(dump):
        x0, y0, x1, y1 = box
        if any(x0 <= at % frames.WIDTH < x1 and
               y0 <= at // frames.WIDTH < y1 for at in differing):
            found["bad_sprites"] += 1
            found["wide"] += wide
            found["tall"] += tall
            found["half"] += half
            found["clipped"] += clipped
            found["two"] += two
    return found


def layers(dump, ours, theirs):
    """The differing pixels by layer: sprite, text cell, semi cell or other."""
    boxes = sprite_boxes(dump)
    columns, rows = (dump[0x1402] & 15) * 2, dump[0x1402] >> 4
    found = {"sprite": 0, "cell": 0, "semi": 0, "other": 0}
    for at, (a, b) in enumerate(zip(ours, theirs)):
        if a == b:
            continue
        y, x = divmod(at, frames.WIDTH)
        if any(x0 <= x < x1 and y0 <= y < y1 for x0, y0, x1, y1 in boxes):
            found["sprite"] += 1
            continue
        column, row = (x + VISIBLE_X) // 8, (y + VISIBLE_Y) // 16
        if column < columns and row < rows:
            found["cell"] += 1
        elif dump[0x1000 + row * 32 + column]:
            found["semi"] += 1
        else:
            found["other"] += 1
    return found


def draw(binary, work, dump, characters):
    """The renderer's verdict on a dump and its color numbers, or None."""
    path, picture = os.path.join(work, "dump"), os.path.join(work, "pixels")
    with open(path, "wb") as stream:
        stream.write(dump)
    if os.path.exists(picture):
        os.remove(picture)
    try:
        result = subprocess.run(
            [binary, path, characters, picture], cwd=work,
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, timeout=boot.RUN_BOUND)
    except subprocess.TimeoutExpired:
        raise Stop("ERROR", "timeout")
    if result.returncode != 0:
        raise Stop("ERROR", "run")
    if result.stdout == b"video=unsupported\n":
        return "unsupported", None
    if result.stdout != b"video=ok\n" or not os.path.isfile(picture) or \
            os.path.getsize(picture) != PIXELS:
        raise Stop("ERROR", "run")
    with open(picture, "rb") as stream:
        return "ok", stream.read()


def comparison(root, reference, only, ours_run):
    """The renderer oracle (dumps from MAME) or, with ours_run, the frames
    oracle (dumps from our machine)."""
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    shots = (only,) if only else frames.SHOTS
    events = frames.read_timeline(root, reference) if ours_run else None
    for shot in shots:
        if not os.path.isfile(os.path.join(root, reference, shot + ".png")):
            raise Stop("SKIPPED", "no-reference")
    dumps = {}
    if not ours_run:
        near = read_near(root, reference, shots)
        dumps = {shot: near[shot][SPREAD] for shot in shots}
    numbers = frames.colour_numbers()
    references = {}
    for shot in shots:
        picture = frames.read_reference(
            os.path.join(root, reference, shot + ".png"), numbers)
        if frames.uniform(picture, frozenset()):
            raise Stop("FAIL", "reference-uniform")
        references[shot] = picture
    with tempfile.TemporaryDirectory(prefix="mappyhour-oracle-") as work:
        binary = os.path.join(work, "vram-render")
        boot.build(binary, "tools/vram-render.c")
        if ours_run:
            runner = os.path.join(work, "play-run")
            boot.build(runner, "tools/play-run.c")
            _, dumps = frames.run_steps(runner, inputs, dump_steps(events),
                                        work)
        reasons = []
        for shot in shots:
            line = "private-oracle: shot=%s " % shot
            dump = dumps.get(shot)
            if dump is None:
                print(line + "result=FAIL reason=shot-missing")
                reasons.append("shot-missing")
                continue
            # A machine that holds nothing at the shot proves nothing.
            if len(dump) != DUMP_SIZE or not any(dump):
                print(line + "result=FAIL reason=reference-format")
                reasons.append("reference-format")
                continue
            video, pixels = draw(binary, work, dump, inputs[1])
            if pixels is None:
                print(line + "result=FAIL video=%s compared=0 differing=0 "
                      "sprite=0 cell=0 semi=0 other=0" % video)
                reasons.append("video-unsupported")
                continue
            found = layers(dump, pixels, references[shot])
            differing = sum(found.values())
            if differing:
                reasons.append("mismatch")
            fields = ("result=%s video=%s compared=%d differing=%d "
                      "sprite=%d cell=%d semi=%d other=%d" % (
                          "FAIL" if differing else "PASS", video,
                          len(pixels), differing, found["sprite"],
                          found["cell"], found["semi"], found["other"]))
            if found["sprite"]:
                attributes = sprite_attributes(pixels, references[shot], dump)
                fields += (" bad_sprites=%d wide=%d tall=%d half=%d "
                           "clipped=%d two=%d" % (
                               attributes["bad_sprites"], attributes["wide"],
                               attributes["tall"], attributes["half"],
                               attributes["clipped"], attributes["two"]))
            print(line + fields)
    failure = next((reason for reason in DRAW_PRIORITY if reason in reasons),
                   None)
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


def no_input(steps):
    """The step lines with every input mask zero."""
    return re.sub(r"^(H [0-9]+ )[0-9]+$", r"\g<1>0", steps, flags=re.M)


def read_dump(work, name):
    """A raw dump a run wrote, or None when it did not reach it."""
    path = os.path.join(work, name)
    if not os.path.isfile(path):
        return None
    with open(path, "rb") as stream:
        return stream.read()


def tail(root, reference):
    """Whether the video registers after the script's last line are the
    gameplay shot's."""
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    events = frames.read_timeline(root, reference)
    steps = dump_steps(events) + "V tail\n"
    with tempfile.TemporaryDirectory(prefix="mappyhour-oracle-") as work:
        binary = os.path.join(work, "play-run")
        boot.build(binary, "tools/play-run.c")
        run, dumps = frames.run_steps(binary, inputs, steps, work)
        end = read_dump(work, "tail")
    if run["stop"] != "none" or "gameplay" not in dumps or end is None or \
            len(end) != DUMP_SIZE or len(dumps["gameplay"]) != DUMP_SIZE:
        raise Stop("FAIL", "guest-stop")
    same = end[-4:] == dumps["gameplay"][-4:]
    print("private-oracle: scene_end=%s" % ("same" if same else "changed"))
    if not same:
        raise Stop("FAIL", "scene-changed")
    print("private-oracle: PASS")
    return 0


def idle(root, reference):
    """Whether an idle run holds the same video registers at the gameplay
    shot as the scripted run: this target reaches a play-like screen by
    itself, so that is a finding about the guest, not a failure."""
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    events = frames.read_timeline(root, reference)
    steps = dump_steps(events)
    with tempfile.TemporaryDirectory(prefix="mappyhour-oracle-") as work:
        binary = os.path.join(work, "play-run")
        boot.build(binary, "tools/play-run.c")
        run, dumps = frames.run_steps(binary, inputs, steps, work)
        quiet_run, quiet = frames.run_steps(
            binary, inputs, no_input(steps), work)
    if run["stop"] != "none" or quiet_run["stop"] != "none" or \
            "gameplay" not in dumps or "gameplay" not in quiet or \
            len(dumps["gameplay"]) != DUMP_SIZE or \
            len(quiet["gameplay"]) != DUMP_SIZE:
        raise Stop("FAIL", "guest-stop")
    same = dumps["gameplay"][-4:] == quiet["gameplay"][-4:]
    print("private-oracle: idle_registers=%s" % ("same" if same else "differ"))
    if same:
        print("private-oracle: FINDING reason=idle-reaches-play-state")
        return 0
    print("private-oracle: PASS")
    return 0


def effect(root, reference, against):
    """The pixels by which the gameplay pictures of two reference folders
    differ."""
    numbers = frames.colour_numbers()
    pictures = {}
    for name in (reference, against):
        path = os.path.join(root, name, "gameplay.png")
        if not os.path.isfile(path):
            raise Stop("FAIL", "reference-missing")
        picture = frames.read_reference(path, numbers)
        if frames.uniform(picture, frozenset()):
            raise Stop("FAIL", "reference-uniform")
        pictures[name] = picture
    print("private-oracle: effect=%d" % sum(
        a != b for a, b in zip(pictures[reference], pictures[against])))
    print("private-oracle: PASS")
    return 0


class Parser(argparse.ArgumentParser):
    def error(self, message):
        # The message would repeat an argument, which may be a path.
        self.exit(2, USAGE)


def main():
    parser = Parser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True,
                                     parser_class=Parser)
    for name in ("state", "notes", "render", "frames", "tail", "idle"):
        sub = commands.add_parser(name)
        sub.add_argument("--root", default=os.path.join(ROOT, ".local"))
        sub.add_argument("--reference", default="reference")
        if name in ("render", "frames"):
            sub.add_argument("--only", choices=frames.SHOTS)
    sub = commands.add_parser("effect")
    sub.add_argument("--root", default=os.path.join(ROOT, ".local"))
    sub.add_argument("--reference", default="reference")
    sub.add_argument("--against", required=True)
    arguments = parser.parse_args()
    if not NAME.fullmatch(arguments.reference):
        parser.error("")
    if arguments.command == "effect" and \
            not NAME.fullmatch(arguments.against):
        parser.error("")
    root = os.path.abspath(arguments.root)
    try:
        if arguments.command == "notes":
            return notes(root, arguments.reference)
        if arguments.command in ("render", "frames"):
            return comparison(root, arguments.reference, arguments.only,
                              arguments.command == "frames")
        if arguments.command == "tail":
            return tail(root, arguments.reference)
        if arguments.command == "idle":
            return idle(root, arguments.reference)
        if arguments.command == "effect":
            return effect(root, arguments.reference, arguments.against)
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
