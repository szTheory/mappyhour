# SPDX-License-Identifier: Apache-2.0
"""usage: private_frames.py

Runs tools/private-frames.py on authored stand-ins and authored reference
images only, each case in a temporary private directory. It never reads the
real private directory.
"""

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


def stand_ins(work):
    """The firmware and cartridge that tests/fixture.c writes."""
    fixture = os.path.join(work, "fixture")
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-Isrc", "tests/fixture.c",
         "-o", fixture], cwd=ROOT, check=True, timeout=120)
    return [subprocess.run([fixture, variant], stdout=subprocess.PIPE,
                           check=True, timeout=60).stdout
            for variant in ("firmware", "cart")]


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


CHECKS = (check_pass, check_exchanged)


def main():
    with tempfile.TemporaryDirectory() as work:
        firmware, cart = stand_ins(work)
    for check in CHECKS:
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), firmware, cart)
    print("private frames ok")


if __name__ == "__main__":
    main()
