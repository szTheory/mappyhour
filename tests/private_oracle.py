# SPDX-License-Identifier: Apache-2.0
"""usage: private_oracle.py

Runs the state oracle, tools/private-oracle.py, on authored stand-ins only.
The stand-in video memory that stands for MAME's comes from the machine itself
(the built play-run with raw dumps at chosen frames), so no byte of any real
file is involved. Each case is a temporary private directory; the real one is
never read.
"""

import importlib.util
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tools", "private-oracle.py")
CART_NAME = "planted-title-name.rom"
FIRMWARE_NAME = "upd7801g.s01"
DUMP_SIZE = 0x1404
SPREAD = 3

SCRIPT = """# authored
hold 30
shot title
hold 30 p1-t1
shot gameplay
"""
SHOT_FRAMES = {"title": 30, "gameplay": 60}


def load(name, path):
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


frames_test = load("private_frames_test",
                   os.path.join(ROOT, "tests", "private_frames.py"))
tool = load("private_oracle_tool", TOOL)
write = frames_test.write
files = frames_test.files


def machine_dumps(work, firmware_path, cart_path, wanted):
    """The machine's video memory after each frame of wanted, which counts
    from the first frame after reset, with the authored script's inputs held
    as the script says and released after it ends."""
    held = {}
    for event in tool.frames.timeline(SCRIPT):
        if event[0] == "hold":
            for at in range(event[1] + 1, event[1] + event[2] + 1):
                held[at] = event[3]
    steps = []
    for at in range(1, max(wanted) + 1):
        steps.append("H 1 %d\n" % held.get(at, 0))
        if at in wanted:
            steps.append("V d%d\n" % at)
    binary = os.path.join(work, "play-run")
    tool.boot.build(binary, "tools/play-run.c")
    step_file = os.path.join(work, "steps")
    with open(step_file, "w") as stream:
        stream.write("".join(steps))
    subprocess.run([binary, firmware_path, "-", cart_path, step_file, work,
                    "0"], cwd=work, check=True, stdout=subprocess.PIPE,
                   timeout=120)
    found = {}
    for at in wanted:
        with open(os.path.join(work, "d%d" % at), "rb") as stream:
            found[at] = stream.read()
        assert len(found[at]) == DUMP_SIZE
    return found


def near_files(dumps, shift=0, edit=None):
    """The near file of each shot as MAME would have written it if its frames
    were ours moved by shift; edit changes every dump of each."""
    result = {}
    for shot, frame in SHOT_FRAMES.items():
        window = []
        for offset in range(-SPREAD, SPREAD + 1):
            dump = bytearray(dumps[frame + offset + shift])
            if edit:
                edit(dump)
            window.append(bytes(dump))
        result[shot] = b"".join(window)
    return result


def plant(top, firmware, cart, near=None, script=SCRIPT, folder="reference"):
    local = os.path.join(top, "local")
    os.makedirs(local, exist_ok=True)
    if firmware is not None:
        write(os.path.join(local, "owner", "roms", "scv", FIRMWARE_NAME),
              firmware)
    if cart is not None:
        write(os.path.join(local, "owner", "cart", CART_NAME), cart)
    if script is not None:
        write(os.path.join(local, folder, "script.txt"), script.encode())
    for shot, data in (near or {}).items():
        write(os.path.join(local, folder, shot + ".near"), data)


def run(top, status, *arguments, **environment):
    """The lines of one run, which leaves its root as it was."""
    local = os.path.join(top, "local")
    before = files(local)
    result = subprocess.run(
        [sys.executable, "-I", TOOL, "state", "--root", local, *arguments],
        cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        universal_newlines=True, timeout=600,
        env=dict(os.environ, **environment))
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    assert files(local) == before, files(local)
    for planted in (top, "planted", ".rom", "upd", "local", "owner", "/"):
        assert planted not in result.stdout, (planted, result.stdout)
    return result.stdout.splitlines()


def shot(name, differing, best, **regions):
    counts = {"pattern": 0, "map": 0, "sprites": 0, "registers": 0}
    counts.update(regions)
    return ("private-oracle: shot=%s result=%s differing_bytes=%d "
            "best_offset=%d pattern=%d map=%d sprites=%d registers=%d" % (
                name, "FAIL" if differing else "PASS", differing, best,
                counts["pattern"], counts["map"], counts["sprites"],
                counts["registers"]))


def check_pass(top, dumps, firmware, cart):
    plant(top, firmware, cart, near_files(dumps))
    assert run(top, 0) == [shot("title", 0, 0), shot("gameplay", 0, 0),
                           "private-oracle: PASS"]
    # A folder of its own holds its own script and dumps.
    other = os.path.join(top, "other")
    plant(other, firmware, cart, near_files(dumps), folder="moves-up")
    assert run(other, 0, "--reference", "moves-up")[-1] == \
        "private-oracle: PASS"


def check_shifted(top, dumps, firmware, cart):
    """The same states a frame or two late are an alignment failure. The
    stand-in's picture changes only at the two edges of the press, so a shift
    that stays inside a steady stretch cannot be seen, and none is tried."""
    for shift, best in ((1, -1), (2, -2)):
        case = os.path.join(top, "shift%d" % shift)
        plant(case, firmware, cart, near_files(dumps, shift))
        lines = run(case, 1)
        assert lines[-1] == "private-oracle: FAIL reason=alignment", lines
        for line in lines[:-1]:
            assert "best_offset=%d " % best in line, (shift, line)
            assert "result=FAIL" in line and "differing_bytes=0" not in line


def check_regions(top, dumps, firmware, cart):
    """One flipped byte in one region is told by that region alone."""
    for name, at in (("pattern", 0x0123), ("map", 0x1005),
                     ("sprites", 0x1209), ("registers", 0x1401)):
        def flip(dump, at=at):
            dump[at] ^= 0xff
        case = os.path.join(top, name)
        plant(case, firmware, cart, near_files(dumps, edit=flip))
        lines = run(case, 1)
        assert lines == [shot("title", 1, 0, **{name: 1}),
                         shot("gameplay", 1, 0, **{name: 1}),
                         "private-oracle: FAIL reason=state-differs"], lines


def check_reference(top, dumps, firmware, cart):
    """Nothing passes on a reference that shows nothing."""
    near = near_files(dumps)
    cases = (
        ("none", {}, "SKIPPED reason=no-reference", 0),
        ("one", {"title": near["title"]}, "SKIPPED reason=no-reference", 0),
        ("short", {"title": near["title"][:-1], "gameplay": near["gameplay"]},
         "FAIL reason=reference-format", 1),
        ("long", {"title": near["title"] + b"\0", "gameplay": near["gameplay"]},
         "FAIL reason=reference-format", 1),
        ("zero", {name: bytes(len(data)) for name, data in near.items()},
         "FAIL reason=reference-format", 1))
    for name, files_, last, status in cases:
        case = os.path.join(top, name)
        plant(case, firmware, cart, files_)
        assert run(case, status) == ["private-oracle: " + last], name
    # Our own video memory that is all zero is no evidence either: the first
    # shot is taken before the guest has run.
    case = os.path.join(top, "ours-zero")
    plant(case, firmware, cart, near,
          script="shot title\nhold 30\nshot gameplay\n")
    lines = run(case, 1)
    assert lines[0] == ("private-oracle: shot=title result=FAIL "
                        "reason=reference-format"), lines
    assert lines[-1] == "private-oracle: FAIL reason=reference-format", lines


def check_missing(top, dumps, firmware, cart):
    """A guest that stopped before a shot never reached it."""
    plant(top, firmware, b"H\x06".ljust(8192, b"\x00"), near_files(dumps))
    assert run(top, 1) == [
        "private-oracle: shot=title result=FAIL reason=shot-missing",
        "private-oracle: shot=gameplay result=FAIL reason=shot-missing",
        "private-oracle: FAIL reason=shot-missing"]


def check_skipped(top, dumps, firmware, cart):
    os.makedirs(os.path.join(top, "empty", "local"))
    assert run(os.path.join(top, "empty"), 0) == \
        ["private-oracle: SKIPPED reason=no-files"]
    two = os.path.join(top, "two")
    plant(two, firmware, cart, near_files(dumps))
    write(os.path.join(two, "local", "owner", "cart", "second.rom"), cart)
    assert run(two, 0) == ["private-oracle: SKIPPED reason=cartridge-count"]
    bare = os.path.join(top, "bare")
    plant(bare, firmware, cart, near_files(dumps), script=None)
    assert run(bare, 0) == ["private-oracle: SKIPPED reason=no-script"]
    # A broken script is told before anything is built.
    broken = os.path.join(top, "broken")
    plant(broken, firmware, cart, near_files(dumps), script="hold x\n")
    assert run(broken, 2, CC="false") == ["private-oracle: ERROR reason=script"]
    built = os.path.join(top, "built")
    plant(built, firmware, cart, near_files(dumps))
    assert run(built, 2, CC="false") == ["private-oracle: ERROR reason=build"]


def check_usage(top, dumps, firmware, cart):
    """A usage error names no argument."""
    usage = ("usage: private-oracle.py {state|notes} [--root DIR] "
             "[--reference NAME]\n")
    for arguments in ([], ["/planted/title"], ["state", "--root"],
                      ["state", "--reference", "A/B"],
                      ["state", "--reference", ""], ["state", "--planted=/x"],
                      ["render"]):
        result = subprocess.run(
            [sys.executable, "-I", TOOL, *arguments], cwd=top,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True, timeout=600)
        assert (result.returncode, result.stdout, result.stderr) == \
            (2, "", usage), (arguments, result.returncode, result.stdout,
                             result.stderr)


# 'H', MVI A,20h; MOV PC,A (a bank select), a store of 7Fh to 3600h (an
# unknown sound byte), then a jump to itself.
NOTES_CART = (b"H\x69\x20\x4d\xc2\x24\x00\x36\x4a\x7f\x54\x0a\x80"
              .ljust(8192, b"\x00"))


def notes_run(top, status, *arguments):
    local = os.path.join(top, "local")
    result = subprocess.run(
        [sys.executable, "-I", TOOL, "notes", "--root", local, *arguments],
        cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        universal_newlines=True, timeout=600)
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    for planted in (top, "planted", ".rom", "upd", "local", "owner", "/",
                    "127", "bank_value"):
        assert planted not in result.stdout, (planted, result.stdout)
    return result.stdout.splitlines()


def git(top, *arguments):
    subprocess.run(["git", "-C", top, *arguments], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   env={k: v for k, v in os.environ.items()
                        if not k.startswith("GIT_")})


def check_notes(top, dumps, firmware, cart):
    """The notes hold the values and the console never does."""
    plant(top, firmware, NOTES_CART)
    git(top, "init", "-q")
    # Git would offer to commit the folder: refused, nothing written.
    assert notes_run(top, 2) == ["private-oracle: ERROR reason=root-not-ignored"]
    assert not os.path.exists(os.path.join(top, "local", "reference",
                                           "notes.local"))
    with open(os.path.join(top, ".gitignore"), "w") as stream:
        stream.write("local/\n")
    assert notes_run(top, 0) == [
        "private-oracle: notes=written boot_runs=3 play_runs=1"]
    with open(os.path.join(top, "local", "reference", "notes.local")) as stream:
        lines = stream.read().splitlines()
    assert len(lines) == 4, lines
    for line in lines:
        assert " bank_selects=1 bank_value=1 sound_unknown=1 " \
               "sound_unknown_byte=127" in line, line
    assert [line.split()[0] for line in lines] == \
        ["boot", "boot", "boot", "play"]
    assert [line.split()[1] for line in lines[:3]] == \
        ["latency=50", "latency=170", "latency=1000"]
    # No files is a skip, and a link as the notes file is refused.
    empty = os.path.join(top, "empty")
    os.makedirs(os.path.join(empty, "local"))
    assert notes_run(empty, 0) == ["private-oracle: SKIPPED reason=no-files"]
    link = os.path.join(top, "link")
    plant(link, firmware, NOTES_CART)
    os.symlink("elsewhere", os.path.join(link, "local", "reference",
                                         "notes.local"))
    assert notes_run(link, 2) == ["private-oracle: ERROR reason=notes-file"]
    assert not os.path.exists(os.path.join(link, "elsewhere"))


def check_shareable(top, dumps, firmware, cart):
    """The shareable output is the same with and without the notes path."""
    plant(top, firmware, NOTES_CART)
    inputs = tool.boot.find_inputs(os.path.join(top, "local", "owner"))
    boot_binary = os.path.join(top, "boot-run")
    play_binary = os.path.join(top, "play-run")
    tool.boot.build(boot_binary)
    tool.boot.build(play_binary, "tools/play-run.c")
    steps = os.path.join(top, "steps")
    with open(steps, "w") as stream:
        stream.write("H 3 0\nS a\nH 2 0\n")
    for index, binary, tail in ((0, boot_binary, []),
                                (1, play_binary, [steps, "-", "0"])):
        outputs = []
        for extra in ([], [os.path.join(top, "n%d" % index)]):
            result = subprocess.run([binary, *inputs, *tail, *extra],
                                    cwd=top, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, timeout=300)
            outputs.append((result.returncode, result.stdout, result.stderr))
        if index == 1:
            # Elapsed time differs between runs; compare the rest.
            outputs = [(a, re.sub(rb" elapsed_us=\d+", b"", b), c)
                       for a, b, c in outputs]
        assert outputs[0] == outputs[1], index
        assert os.path.isfile(os.path.join(top, "n%d" % index))
        # Any other count is an unusable call.
        result = subprocess.run(
            [binary, *inputs, *tail, os.path.join(top, "x"), "y"], cwd=top,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=300)
        assert result.returncode == 2 and result.stdout == b"", index
        assert not os.path.exists(os.path.join(top, "x"))


CHECKS = (check_notes, check_shareable, check_pass, check_shifted, check_regions, check_reference,
          check_missing, check_skipped, check_usage)


def main():
    with tempfile.TemporaryDirectory() as work:
        firmware, cart = frames_test.stand_ins(work)
        firmware_path = os.path.join(work, "firmware")
        cart_path = os.path.join(work, "cart")
        write(firmware_path, firmware)
        write(cart_path, cart)
        wanted = {frame + offset + shift
                  for frame in SHOT_FRAMES.values()
                  for offset in range(-SPREAD, SPREAD + 1)
                  for shift in (0, 1, 2)}
        dumps = machine_dumps(work, firmware_path, cart_path, wanted)
    for check in CHECKS:
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), dumps, firmware, cart)
    print("private oracle ok")


if __name__ == "__main__":
    main()
