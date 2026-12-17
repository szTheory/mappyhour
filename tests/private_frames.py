# SPDX-License-Identifier: Apache-2.0
"""usage: private_frames.py

Runs tools/private-frames.py on authored stand-ins and authored reference
images only, each case in a temporary private directory. It never reads the
real private directory.
"""

import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tools", "private-frames.py")
CART_NAME = "planted-title-name.rom"
FIRMWARE_NAME = "upd7801g.s01"

WIDTH, HEIGHT = 192, 222
BLACK = 0x000000
GREY = 0xa1a09d
YELLOW = 0xffff00
# The stand-in's block at map cell 3089h.
BLOCK = (48, 41, 8, 16)

# 'H', then an encoding no instruction has.
ILLEGAL = b"H\x06"
# 'H', LXI D,3400h, a video mode that is not rendered, then a jump to itself.
BAD_MODE = b"H\x24\x00\x34\x4a\x05\x54\x06\x80"

SCRIPT = """# authored
hold 30
shot title
hold 30 p1-t1
shot gameplay
"""


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as stream:
        stream.write(content)


def files(top):
    return sorted(os.path.relpath(os.path.join(directory, name), top)
                  for directory, _, names in os.walk(top) for name in names)


def stand_ins(work, variants=("firmware", "cart")):
    """The stand-ins that tests/fixture.c writes, by default the firmware and
    the cartridge."""
    fixture = os.path.join(work, "fixture")
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-Isrc", "tests/fixture.c",
         "-o", fixture], cwd=ROOT, check=True, timeout=120)
    return [subprocess.run([fixture, variant], stdout=subprocess.PIPE,
                           check=True, timeout=60).stdout
            for variant in variants]


def picture(*blocks, width=WIDTH, height=HEIGHT, background=BLACK):
    """Rows of RGB numbers: a background with (x, y, w, h, colour) blocks."""
    rows = [[background] * width for _ in range(height)]
    for x, y, w, h, colour in blocks:
        for row in rows[y:y + h]:
            row[x:x + w] = [colour] * w
    return rows


def png(rows):
    """An 8-bit RGB PNG of the rows."""
    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body +
                struct.pack(">I", zlib.crc32(kind + body)))

    raw = b"".join(
        b"\x00" + b"".join(colour.to_bytes(3, "big") for colour in row)
        for row in rows)
    header = struct.pack(">IIBBBBB", len(rows[0]), len(rows), 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def references():
    """What the stand-in shows without and with player 1 trigger 1."""
    return (png(picture(BLOCK + (GREY,))), png(picture(BLOCK + (YELLOW,))))


def plant(top, firmware=None, cart=None, script=SCRIPT, title=None,
          gameplay=None):
    local = os.path.join(top, "local")
    os.makedirs(local, exist_ok=True)
    owner = os.path.join(local, "owner")
    reference = os.path.join(local, "reference")
    if firmware is not None:
        write(os.path.join(owner, "roms", "scv", FIRMWARE_NAME), firmware)
    if cart is not None:
        write(os.path.join(owner, "cart", CART_NAME), cart)
    if script is not None:
        write(os.path.join(reference, "script.txt"), script.encode())
    for name, content in (("title", title), ("gameplay", gameplay)):
        if content is not None:
            write(os.path.join(reference, name + ".png"), content)


def run(top, status, **environment):
    """The lines of one run, which leaves its root as it was."""
    local = os.path.join(top, "local")
    before = files(local)
    result = subprocess.run(
        [sys.executable, "-I", TOOL, "--root", local],
        cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        universal_newlines=True, timeout=600,
        env=dict(os.environ, **environment))
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    assert files(local) == before, files(local)
    output = result.stdout
    for planted in (top, "planted", ".rom", ".png", "upd", "local", "owner",
                    "/"):
        assert planted not in output, (planted, output)
    return output.splitlines()


def shot(name, result, reason, differing, tolerated=0):
    return ("private-frames: shot=%s result=%s reason=%s differing=%d "
            "tolerated=%d" % (name, result, reason, differing, tolerated))


def check_pass(top, firmware, cart):
    title, gameplay = references()
    plant(top, firmware, cart, title=title, gameplay=gameplay)
    assert run(top, 0) == [shot("title", "PASS", "none", 0),
                           shot("gameplay", "PASS", "none", 0),
                           "private-frames: PASS"]


def check_exchanged(top, firmware, cart):
    title, gameplay = references()
    plant(top, firmware, cart, title=gameplay, gameplay=title)
    pixels = BLOCK[2] * BLOCK[3]
    assert run(top, 1) == [shot("title", "FAIL", "mismatch", pixels),
                           shot("gameplay", "FAIL", "mismatch", pixels),
                           "private-frames: FAIL reason=mismatch"]


def load_tool():
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location("private_frames_tool", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def numbers(*blocks, background=1):
    """A screen of color numbers."""
    return bytes(colour for row in picture(*blocks, background=background)
                 for colour in row)


def check_compare():
    """The comparison itself, on authored color-number images."""
    compare = load_tool().compare
    shape = numbers((60, 70, 4, 4, 9))
    assert compare(shape, shape) == ("none", 0, 0)
    assert compare(numbers((61, 70, 4, 4, 9)), shape) == ("mismatch", 8, 0)
    two = numbers((48, 40, 8, 8, 12), (48, 48, 8, 8, 2))
    swapped = numbers((48, 40, 8, 8, 2), (48, 48, 8, 8, 12))
    assert compare(swapped, two) == ("mismatch", 128, 0)
    # A frame of another length never matches.
    assert compare(b"", shape)[0] == "mismatch"
    assert compare(shape[:-1], shape)[0] == "mismatch"
    blank = numbers()
    assert compare(blank, blank) == ("reference-uniform", 0, 0)
    # What is left after the tolerated pixels is what has to vary.
    everything = {70 * WIDTH + x for x in range(60, 64)}
    line = numbers((60, 70, 4, 1, 9))
    assert compare(line, line, everything) == ("reference-uniform", 0, 0)


def refused(top, status, line, **environment):
    assert run(top, status, **environment) == ["private-frames: " + line]


def check_references(top, firmware, cart):
    """A bad reference is told before anything is built."""
    title, gameplay = references()
    small = png(picture(BLOCK + (GREY,), width=WIDTH - 1))
    off_palette = png(picture(BLOCK + (0x123456,)))
    # The right size and a sound header, but an interlaced layout.
    interlaced = bytearray(title)
    interlaced[28] = 1
    cases = (
        ("no-title", None, gameplay, "reference-missing"),
        ("no-gameplay", title, None, "reference-missing"),
        ("uniform", png(picture()), gameplay, "reference-uniform"),
        ("size", title, small, "reference-size"),
        ("text", b"not a PNG", gameplay, "reference-format"),
        ("short", title[:40], gameplay, "reference-format"),
        ("layout", bytes(interlaced), gameplay, "reference-format"),
        ("huge", title + bytes(4 << 20), gameplay, "reference-format"),
        ("colour", title, off_palette, "reference-colour"))
    for name, first, second, reason in cases:
        case = os.path.join(top, name)
        plant(case, firmware, cart, title=first, gameplay=second)
        # A compiler that fails shows that nothing was built or run.
        refused(case, 1, "FAIL reason=" + reason, CC="false")
    good = os.path.join(top, "good")
    plant(good, firmware, cart, title=title, gameplay=gameplay)
    refused(good, 2, "ERROR reason=build", CC="false")


def check_same(top, firmware, cart):
    """Nothing passes unless the two screens are shown to differ."""
    title, gameplay = references()
    both = os.path.join(top, "one-image")
    # One image under both names, and both shots on the title screen.
    plant(both, firmware, cart, "hold 30\nshot title\nshot gameplay\n",
          title, title)
    refused(both, 1, "FAIL reason=reference-same", CC="false")
    # Apart only where a list tolerates it.
    covered = os.path.join(top, "covered")
    plant(covered, firmware, cart, title=title,
          gameplay=png(picture(BLOCK + (GREY,), (100, 100, 4, 4, YELLOW))))
    write(os.path.join(covered, "local", "reference", "title.tolerate"),
          b"100 100 4 4\n")
    refused(covered, 1, "FAIL reason=reference-same", CC="false")
    # Proper references and one screen shot twice.
    once = os.path.join(top, "one-screen")
    plant(once, firmware, cart, "hold 30\nshot title\nshot gameplay\n",
          title, gameplay)
    assert run(once, 1)[-1] == "private-frames: FAIL reason=mismatch"


def check_tolerate(top, firmware, cart):
    """The reference holds one 4 by 4 block that the frame does not."""
    planted = png(picture(BLOCK + (GREY,), (100, 100, 4, 4, YELLOW)))
    gameplay = references()[1]

    def case(name, tolerate):
        directory = os.path.join(top, name)
        plant(directory, firmware, cart, title=planted, gameplay=gameplay)
        write(os.path.join(directory, "local", "reference",
                           "title.tolerate"), tolerate.encode())
        return directory

    assert run(case("exact", "# the block\n100 100 4 4\n"), 0) == [
        shot("title", "PASS", "none", 0, 16),
        shot("gameplay", "PASS", "none", 0), "private-frames: PASS"]
    assert run(case("part", "100 100 4 3\n"), 1)[0] == \
        shot("title", "FAIL", "mismatch", 4, 12)
    # One sixteenth of the screen is the limit, overlaps counted once.
    most = "0 150 192 13\n0 163 168 1\n"
    assert 192 * 13 + 168 == 2664
    assert run(case("limit", "100 100 4 4\n" * 2), 0)[-1] == \
        "private-frames: PASS"
    assert run(case("cap", most), 1)[0] == \
        shot("title", "FAIL", "mismatch", 16)
    for name, tolerate in (
            ("over", most + "0 0 1 1\n"), ("right", "189 0 4 4\n"),
            ("below", "0 219 4 4\n"), ("negative", "-1 0 4 4\n"),
            ("empty", "0 0 0 4\n"), ("words", "0 0 4\n"),
            ("letters", "a b c d\n"), ("long", "#" * 65537)):
        refused(case(name, tolerate), 2, "ERROR reason=tolerate", CC="false")


def check_skipped(top, firmware, cart):
    title, gameplay = references()
    os.makedirs(os.path.join(top, "empty", "local"))
    refused(os.path.join(top, "empty"), 0, "SKIPPED reason=no-files")
    two = os.path.join(top, "two")
    plant(two, firmware, cart, title=title, gameplay=gameplay)
    write(os.path.join(two, "local", "owner", "cart", "second.rom"), cart)
    refused(two, 0, "SKIPPED reason=cartridge-count")
    bare = os.path.join(top, "bare")
    plant(bare, firmware, cart, script=None)
    refused(bare, 0, "SKIPPED reason=no-script")
    loose = os.path.join(top, "loose")
    plant(loose, cart=cart, title=title, gameplay=gameplay)
    refused(loose, 0, "SKIPPED reason=no-files")


def check_script(top, firmware, cart):
    title, gameplay = references()
    both = "shot title\nshot gameplay\n"
    cases = (
        ("button", "hold 1 p3-t1\n" + both),
        ("shot", both + "shot ending\n"),
        ("missing", "hold 1\nshot title\n"),
        ("repeated", both + "shot title\n"),
        ("command", "wait 1\n" + both),
        ("count", "hold -1\n" + both),
        ("frames", "hold 36000\nhold 1\n" + both),
        ("size", both + "#" * 65536))
    for name, script in cases:
        case = os.path.join(top, name)
        plant(case, firmware, cart, script, title, gameplay)
        refused(case, 2, "ERROR reason=script", CC="false")
    # Every button name, a play line and a comment are taken.
    buttons = " ".join(load_tool().BUTTONS)
    accepted = os.path.join(top, "accepted")
    plant(accepted, firmware, cart,
          "hold 30 # settle\nshot title\nplay 600\nhold 30 %s\n"
          "shot gameplay\n" % buttons, title, gameplay)
    assert run(accepted, 0)[-1] == "private-frames: PASS"


def check_guest(top, firmware, cart):
    title, gameplay = references()
    for name, patched, reason in (
            ("illegal", ILLEGAL, "guest-stop"),
            ("mode", BAD_MODE, "video-unsupported")):
        case = os.path.join(top, name)
        plant(case, firmware, patched.ljust(8192, b"\x00"), title=title,
              gameplay=gameplay)
        refused(case, 1, "FAIL reason=" + reason)


def check_usage(top, firmware, cart):
    """A usage error names no argument."""
    usage = "usage: private-frames.py [--root DIR]\n"
    for arguments in (["/planted/title"], ["--root"], ["--planted=/title"]):
        result = subprocess.run(
            [sys.executable, "-I", TOOL, *arguments], cwd=top,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True, timeout=600)
        assert (result.returncode, result.stdout, result.stderr) == \
            (2, "", usage), (result.returncode, result.stdout, result.stderr)


CHECKS = (check_pass, check_exchanged, check_references, check_tolerate,
          check_skipped, check_script, check_guest, check_usage, check_same)


def main():
    with tempfile.TemporaryDirectory() as work:
        firmware, cart = stand_ins(work)
    check_compare()
    for check in CHECKS:
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), firmware, cart)
    print("private frames ok")


if __name__ == "__main__":
    main()
