# SPDX-License-Identifier: Apache-2.0
"""usage: private_qualify.py

Runs tools/private-qualify.py on authored stand-ins and authored reference
images only, each case in a temporary private directory. It never reads the
real private directory.
"""

import importlib.util
import os
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tools", "private-qualify.py")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# The frame test's PNG writer and file helpers.
frames_test = load("private_frames_test",
                   os.path.join(ROOT, "tests", "private_frames.py"))
write, files, png, picture = (frames_test.write, frames_test.files,
                              frames_test.png, frames_test.picture)

STAGES = ("boot", "frames", "play", "replay", "ramff")
PLAY_FRAMES = 3600

SCRIPT = """# authored
hold 30
shot title
play
hold %d p1-left p1-t1
shot gameplay
""" % PLAY_FRAMES

# Color numbers as the adapter's palette shows them.
BLACK, GREEN, YELLOW, GREY = 0x000000, 0x00ff00, 0xffff00, 0xa1a09d
# The stand-in's three blocks: start (3089h), left (308Bh), counter (3105h).
START_TOP = (48, 41, 8, 8)
START_BOTTOM = (48, 49, 8, 8)
LEFT = (64, 41, 8, 16)
TOLERATE = b"# the changing cell\n16 105 8 16\n"


def word(value):
    return value.to_bytes(2, "little")


def lxi_d(address):
    return b"\x24" + word(address)


def mvix_d(value):
    return bytes((0x4a, value))


def stand_in(changing=True, trap=False):
    """A cartridge: 'H', a cleared map, a start block, then a loop that latches
    the start block on player 1 trigger 1, lights a second block while left is
    held and, if changing, copies the vblank count to a third cell. With trap
    it stops on an illegal byte if FFA0h reads FFh."""
    code = bytearray(b"H")

    def jmp_to(offset):
        return b"\x54" + word(0x8000 + offset)

    if trap:
        code += lxi_d(0xffa0) + b"\x2a"  # LDAX D
        code += b"\x77\xff"              # EQI A,FFh: skip the jump if so
        code += jmp_to(len(code) + 4) + b"\x06"
    # Clear the 512 map bytes: B and C count two passes of 256.
    code += b"\x69\x00" + lxi_d(0x3000) + b"\x6a\x01\x6b\xff"
    loop = len(code)
    code += b"\x3c"                      # STAX D+
    code += b"\x53" + jmp_to(loop)       # DCR C
    code += b"\x52" + jmp_to(loop)       # DCR B
    code += lxi_d(0xff81) + mvix_d(0x00)
    code += lxi_d(0x3089) + mvix_d(0xee)
    loop = len(code)
    code += b"\x69\xfe\x4d\xc0\x4c\xc1"  # column FEh into A
    code += lxi_d(0x3089) + b"\x47\x04" + mvix_d(0xc4)  # ONI: held
    code += lxi_d(0x308b)
    code += b"\x57\x01" + mvix_d(0x00)   # OFFI: released
    code += b"\x47\x01" + mvix_d(0xcc)   # ONI: held
    if changing:
        code += lxi_d(0xff81) + b"\x2a" + lxi_d(0x3105) + b"\x3a"
    code += jmp_to(loop)
    return bytes(code).ljust(8192, b"\x00")


def references():
    """What the stand-in shows before and while the script holds."""
    title = picture(START_TOP + (GREY,), START_BOTTOM + (GREY,))
    gameplay = picture(START_TOP + (YELLOW,), START_BOTTOM + (GREEN,),
                       LEFT + (YELLOW,))
    return png(title), png(gameplay)


def plant(top, firmware, cart, script=SCRIPT, names=("title", "gameplay")):
    title, gameplay = references()
    frames_test.plant(
        top, firmware, cart, script,
        title if "title" in names else None,
        gameplay if "gameplay" in names else None)
    for name in ("title", "gameplay"):
        write(os.path.join(top, "local", "reference", name + ".tolerate"),
              TOLERATE)


def run(top, status, **environment):
    """The lines of one run, which writes only its log under its root."""
    local = os.path.join(top, "local")
    log = os.path.join("qualify", "log.txt")
    os.makedirs(local, exist_ok=True)
    before = set(files(local)) - {log}
    result = subprocess.run(
        [sys.executable, "-I", TOOL, "--root", local],
        cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        universal_newlines=True, timeout=600,
        env=dict(os.environ, **environment))
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    assert set(files(local)) == before | {log}, files(local)
    with open(os.path.join(local, log), encoding="ascii") as stream:
        logged = stream.read()
    assert logged == result.stdout, (logged, result.stdout)
    for planted in (top, "planted", ".rom", ".png", "upd", "local", "owner",
                    "/", "pc=", "opcode=", "address="):
        assert planted not in logged, (planted, logged)
    return result.stdout.splitlines()


def stages(lines):
    """The fields of each stage line, in the fixed order."""
    assert lines[0].startswith("private-qualify: revision="), lines
    found = {}
    for line in lines[1:-1]:
        values = dict(field.split("=", 1) for field in line.split()[1:])
        found[values["stage"]] = values
    assert tuple(found) == STAGES, lines
    return found


def verdicts(found):
    return {name: (values["result"], values["reason"])
            for name, values in found.items()}


def check_pass(top, firmware):
    plant(top, firmware, stand_in())
    lines = run(top, 0)
    assert lines[-1] == "private-qualify: PASS", lines
    found = stages(lines)
    assert verdicts(found) == {name: ("PASS", "none") for name in STAGES}, \
        lines
    play = found["play"]
    assert int(play["play_frames"]) == PLAY_FRAMES, play
    assert int(play["still_max"]) < 600, play
    assert int(play["nonzero_samples"]) == 0, play
    assert int(play["video_register_writes"]) == 2, play
    assert int(play["realtime_x10"]) > 0, play


def main():
    with tempfile.TemporaryDirectory() as work:
        firmware, _ = frames_test.stand_ins(work)
    for check in (check_pass,):
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), firmware)
    print("private qualify ok")


if __name__ == "__main__":
    main()
