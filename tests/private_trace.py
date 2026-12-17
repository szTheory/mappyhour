# SPDX-License-Identifier: Apache-2.0
"""usage: private_trace.py

Runs tools/private-trace.py on authored stand-ins only: a temporary private
directory, a stub mame and a hand-written trace of an invented program. It never
reads the real private directory and never starts a real emulator.
"""

import os
import subprocess
import sys
import tempfile

TOOL = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    "tools", "private-trace.py")
FIRMWARE = {"upd7801g.s01": 4096, "epochtv.chr.s02": 1024,
            "upd1771c-017.s03": 1024}
CART_NAME = "planted-title-name.rom"

FULL = """\
0000: JMP     $0040
0040: MVI     A,$F8
0042: MOV     $3400,A
MH-W34 F8
0044: MOV     $3600,A
MH-W36
0048: EI
0049: MOV     MK,A
004B: ANI     MK,$FB
004E: ONI     MK,$04
0051: MOV     PA,A
0053: MOV     A,S
0055: SIO
0056: ZZPLANT PLANTED-OPERAND,$1234
0057: DI
0058: SKIT    F1
005A: SKNIT   F1
005C: SKIT    F0
005E: CALT    ($0080)
0004: RET
0008: NOP
0010: RETI
0020: RETI
   (interrupted at 1234, IRQ 1)

0010: RETI
MH-W34 00
"""

# With no acknowledge the invented program stays in its flag loop.
BLANK = """\
0000: JMP     $0040
0040: MVI     A,$F8
0042: MOV     $3400,A
MH-W34 F8
0058: SKIT    F1
005A: JR      $0058
0058: SKIT    F1
005A: JR      $0058
0058: SKIT    F1
005A: JR      $0058
"""

STUB = """#!%(python)s -I
import os, sys
arguments = sys.argv[1:]
print("PLANTED-STDOUT upd7801g.s01 %(cart)s")
sys.stderr.write("PLANTED-STDERR $1234\\n")

def plant(directory):
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, "stub-wrote"), "w") as stream:
        stream.write("x")

assert "-noreadconfig" in arguments
plant(os.getcwd())
plant(os.environ["HOME"])
options = [name for name in arguments
           if name.endswith("_directory") or name == "-homepath"]
assert len(options) == 8, options
for name in options:
    plant(arguments[arguments.index(name) + 1])
if "-verifyroms" in arguments:
    print("romset scv is best available")
    sys.exit(0)
roms = os.path.join(arguments[arguments.index("-rompath") + 1], "scv")
with open(os.path.join(roms, "upd1771c-017.s03"), "rb") as stream:
    blank = stream.read() == bytes(1024)
with open(os.path.join(roms, "upd7801g.s01"), "rb") as stream:
    assert stream.read() == b"F" * 4096
with open(arguments[arguments.index("-cart") + 1], "rb") as stream:
    assert stream.read() == b"C" * 8192
with open(arguments[arguments.index("-debugscript") + 1]) as stream:
    first = stream.readline().split()
assert first[0] == "trace"
with open(first[1].split(",")[0], "w") as stream:
    stream.write(%(blank)r if blank else %(full)r)
"""

EXPECTED = """\
private-trace: OK firmware=best-available cartridge=size-only observed=mame
scope=title-only inputs=none
counts=traced-instructions skipped-included
full.mnemonic.ANI=1
full.mnemonic.CALT=1
full.mnemonic.DI=1
full.mnemonic.EI=1
full.mnemonic.JMP=1
full.mnemonic.MOV=5
full.mnemonic.MVI=1
full.mnemonic.NOP=1
full.mnemonic.ONI=1
full.mnemonic.RET=1
full.mnemonic.RETI=3
full.mnemonic.SIO=1
full.mnemonic.SKIT=2
full.mnemonic.SKNIT=1
full.mnemonic.other=1
full.port.MK=3
full.port.PA=1
full.port.S=1
full.skit-f1=1
full.sknit-f1=1
full.exec.0004h=1
full.exec.0008h=1
full.exec.0010h=2
full.exec.0020h=1
full.writes.3600h=1
full.ei=1
full.di=1
full.mk-writes=2
full.video.3400h=00:1,F8:1
full.distinct-pc=21
blank.skit-f1=3
blank.sknit-f1=0
blank.exec.0004h=0
blank.exec.0008h=0
blank.exec.0010h=0
blank.exec.0020h=0
blank.writes.3600h=0
blank.ei=0
blank.di=0
blank.mk-writes=0
blank.video.3400h=F8:1
blank.distinct-pc=5
sound-wait=hard-wait observed=mame
"""


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as stream:
        stream.write(content)


def files(top):
    """Every file and link below top, links not followed."""
    found = set()
    for directory, directories, names in os.walk(top):
        links = [name for name in directories
                 if os.path.islink(os.path.join(directory, name))]
        for name in names + links:
            found.add(os.path.relpath(os.path.join(directory, name), top))
    return found


def run(top, path):
    for name in ("home", "cwd", "tmp"):
        os.makedirs(os.path.join(top, name), exist_ok=True)
    return subprocess.run(
        [sys.executable, "-I", "-B", TOOL, "--root",
         os.path.join(top, "local")],
        cwd=os.path.join(top, "cwd"), stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, universal_newlines=True, timeout=120,
        env={"PATH": path, "HOME": os.path.join(top, "home"),
             "TMPDIR": os.path.join(top, "tmp")})


def check_no_files(top):
    result = run(top, "/usr/bin:/bin")
    assert result.returncode == 3, result.returncode
    assert result.stdout == "private-trace: OUTSTANDING reason=no-files\n", \
        result.stdout
    assert result.stderr == "", result.stderr


def plant_stand_in(top):
    owner = os.path.join(top, "local", "owner")
    for name, size in FIRMWARE.items():
        write(os.path.join(owner, "roms", "scv", name), b"F" * size)
    write(os.path.join(owner, "cart", CART_NAME), b"C" * 8192)
    stubs = os.path.join(top, "stubs")
    write(os.path.join(stubs, "mame"), (STUB % {
        "python": sys.executable, "cart": CART_NAME,
        "full": FULL, "blank": BLANK}).encode())
    os.chmod(os.path.join(stubs, "mame"), 0o755)
    return stubs


def check_stand_in(top):
    stubs = plant_stand_in(top)
    before = files(top)
    # Twice: the second run has to cope with the first one's work files.
    for _ in range(2):
        result = run(top, stubs + ":/usr/bin:/bin")
        assert result.returncode == 0, (result.returncode, result.stdout,
                                        result.stderr)
        assert result.stdout == EXPECTED, result.stdout
        assert result.stderr == "", result.stderr
    added = files(top) - before
    inside = os.path.join("local", "trace") + os.sep
    assert added, "the stub wrote nothing"
    assert all(name.startswith(inside) for name in added), \
        sorted(name for name in added if not name.startswith(inside))
    for planted in ("PLANTED", "planted", "ZZPLANT", "1234", "0058", "upd",
                    "epochtv", top):
        assert planted not in result.stdout + result.stderr, planted


def check_tracked_root(top):
    """Traces are never written where Git would offer to commit them."""
    check_git = ["git", "init", "-q", top]
    subprocess.run(check_git, check=True, timeout=60)
    stubs = plant_stand_in(top)
    before = files(top)
    result = run(top, stubs + ":/usr/bin:/bin")
    assert result.returncode == 1, (result.returncode, result.stdout)
    assert result.stdout == \
        "private-trace: ERROR reason=root-not-ignored\n", result.stdout
    assert result.stderr == "", result.stderr
    assert files(top) == before, sorted(files(top) - before)
    write(os.path.join(top, ".gitignore"), b"/local/\n")
    result = run(top, stubs + ":/usr/bin:/bin")
    assert result.returncode == 0, (result.returncode, result.stdout)


def main():
    for check in (check_no_files, check_stand_in, check_tracked_root):
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top))
    print("private trace ok")


if __name__ == "__main__":
    main()
