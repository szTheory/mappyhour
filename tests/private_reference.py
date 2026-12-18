# SPDX-License-Identifier: Apache-2.0
"""usage: private_reference.py

Runs tools/private-reference.py on authored stand-ins only: a temporary
private directory, authored images and a stand-in emulator that records what
it was told and writes the files the generated script names. It never reads
the real private directory and never starts a real emulator.
"""

import importlib.util
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tools", "private-reference.py")
CART_NAME = "planted-title-name.rom"
DUMP_SIZE = 0x1404

SCRIPT = """# authored
hold 30
shot title
hold 30 p1-t1
shot gameplay
"""


def load(name, path):
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


frames_test = load("private_frames_test",
                   os.path.join(ROOT, "tests", "private_frames.py"))
tool = load("private_reference_tool", TOOL)
picture, png = frames_test.picture, frames_test.png
BLOCK, GREY, YELLOW = frames_test.BLOCK, frames_test.GREY, frames_test.YELLOW

# The stand-in emulator. It reads the data lines that the generated script
# carries for it, checks how it was started and writes what they name. The mode
# file next to it says what to do wrong.
STUB = """#!%(python)s -I
import os, sys, time
arguments = sys.argv[1:]
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "mode")) as stream:
    mode = stream.read().split()[0]
if "-version" in arguments:
    print("0.289 (stand-in)")
    sys.exit(0)
print("PLANTED-STDOUT upd7801g.s01 %(cart)s")
sys.stderr.write("PLANTED-STDERR $1234\\n")

def plant(directory):
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, "stub-wrote"), "w") as stream:
        stream.write("x")

cwd = os.getcwd()
assert "-noreadconfig" in arguments
plant(cwd)
plant(os.environ["HOME"])
options = [name for name in arguments
           if name.endswith("_directory") or name == "-homepath"]
assert len(options) == 8, options
for name in options:
    where = os.path.abspath(arguments[arguments.index(name) + 1])
    assert where.startswith(cwd + os.sep), where
    plant(where)
assert os.environ["HOME"].startswith(cwd + os.sep)
for name, value in (("-video", "none"), ("-sound", "none")):
    assert arguments[arguments.index(name) + 1] == value
assert "-nothrottle" in arguments
roms = os.path.join(arguments[arguments.index("-rompath") + 1], "scv")
assert os.path.isfile(os.path.join(roms, "upd7801g.s01"))
with open(arguments[arguments.index("-cart") + 1], "rb") as stream:
    assert stream.read() == b"C" * 8192
lua = arguments[arguments.index("-autoboot_script") + 1]
assert os.path.dirname(lua) == cwd
with open(lua) as stream:
    text = stream.read()
with open(os.path.join(here, "lua-%%d" %% len(os.listdir(here))), "w") as out:
    out.write(text)
data = [line.split()[1:] for line in text.splitlines()
        if line.startswith("--MH ")]
if mode == "stall":
    time.sleep(60)
if mode == "exit":
    sys.exit(3)
if mode == "badinput":
    with open("status", "w") as stream:
        stream.write("input-name")
    sys.exit(0)
snapshots = os.path.join(
    cwd, arguments[arguments.index("-snapshot_directory") + 1])
for kind, frame, name in data:
    if kind == "snap":
        source = os.path.join(here, "image-" + name)
        with open(source, "rb") as stream:
            image = stream.read()
        with open(os.path.join(snapshots, name), "wb") as stream:
            stream.write(image)
    elif kind == "dump":
        shot, index = name.split(".")[0].split("-")
        index = int(index)
        dump = bytearray((offset * 7 + (3 if shot == "title" else 5)) %% 251 + 1
                         for offset in range(%(size)d))
        if mode == "register" and index == 6:
            dump[0x1401] ^= 1
        if mode in ("map32", "map33") and index == 0:
            for cell in range(32 if mode == "map32" else 33):
                dump[0x1000 + cell] ^= 1
        if mode == "short" and index == 2:
            dump = dump[:-1]
        if mode == "missing" and index == 2:
            continue
        with open(name, "wb") as stream:
            stream.write(bytes(dump))
if mode != "nodone":
    with open("done", "w") as stream:
        stream.write("done")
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


def images():
    return (png(picture(BLOCK + (GREY,))), png(picture(BLOCK + (YELLOW,))))


def plant(top, mode="ok", script=SCRIPT, owner=True, title=None,
          gameplay=None):
    """A private directory with an owner's stand-ins, a script and a stand-in
    emulator. Returns the stand-in's directory."""
    local = os.path.join(top, "local")
    os.makedirs(local, exist_ok=True)
    if owner:
        write(os.path.join(local, "owner", "roms", "scv", "upd7801g.s01"),
              b"F" * 4096)
        write(os.path.join(local, "owner", "cart", CART_NAME), b"C" * 8192)
    if script is not None:
        write(os.path.join(local, "reference", "script.txt"), script.encode())
    stubs = os.path.join(top, "stubs")
    first, second = images()
    write(os.path.join(stubs, "image-title.png"), title or first)
    write(os.path.join(stubs, "image-gameplay.png"), gameplay or second)
    write(os.path.join(stubs, "mode"), mode.encode())
    write(os.path.join(stubs, "mame"), (STUB % {
        "python": sys.executable, "cart": CART_NAME,
        "size": DUMP_SIZE}).encode())
    os.chmod(os.path.join(stubs, "mame"), 0o755)
    return stubs


def run(top, *arguments, path="/usr/bin:/bin", **environment):
    for name in ("home", "cwd", "tmp"):
        os.makedirs(os.path.join(top, name), exist_ok=True)
    return subprocess.run(
        [sys.executable, "-I", "-B", TOOL, "--root",
         os.path.join(top, "local"), *arguments],
        cwd=os.path.join(top, "cwd"), stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, universal_newlines=True, timeout=300,
        env=dict({"PATH": path, "HOME": os.path.join(top, "home"),
                  "TMPDIR": os.path.join(top, "tmp")}, **environment))


def expect(top, status, last, *arguments, stub=True, unchanged=True,
           **environment):
    """One run that ends on the line last, leaves the private directory as it
    was unless told otherwise and prints nothing else but fixed words."""
    before = files(os.path.join(top, "local"))
    if stub:
        arguments += ("--mame", os.path.join(top, "stubs", "mame"))
    result = run(top, *arguments, **environment)
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    lines = result.stdout.splitlines()
    assert lines[-1] == "private-reference: " + last, result.stdout
    for planted in ("PLANTED", "planted", "1234", "upd", ".rom", ".png",
                    "local", "owner", top, "/"):
        assert planted not in result.stdout, (planted, result.stdout)
    if unchanged:
        assert files(os.path.join(top, "local")) == before, \
            sorted(files(os.path.join(top, "local")) ^ before)
    return lines[:-1]


STABLE = ["private-reference: shot=title reg_changes=0 map_changes=0",
          "private-reference: shot=gameplay reg_changes=0 map_changes=0"]
KEPT = {"capture.local", "title.png", "title.vram", "title.near",
        "gameplay.png", "gameplay.vram", "gameplay.near"}


def check_schedule():
    """The arithmetic that lines script frames up with MAME frames, pinned by
    hand."""
    frames = tool.frames
    assert frames.MAME_LEAD == 1
    events = frames.timeline(SCRIPT)
    changes, snaps = frames.mame_schedule(events)
    # Pressed after 30 frames is set at frame 31, released 30 frames later at
    # frame 61; a shot after 30 frames is the snapshot at 31, after 60 at 61.
    assert changes == [(31, 16), (61, 0)], changes
    assert snaps == [("title", 31), ("gameplay", 61)], snaps
    text, last = tool.lua_text(changes, snaps, {4})
    # The press is held to the end of the script, whose last frame needs the
    # window around the last snapshot.
    assert last == 64, last
    for line in ("--MH set 31 16", "--MH snap 31 title.png",
                 "--MH snap 61 gameplay.png", "--MH dump 28 title-0.vram",
                 "--MH dump 34 title-6.vram", "--MH dump 58 gameplay-0.vram",
                 "--MH dump 64 gameplay-6.vram"):
        assert line in text.splitlines(), line
    assert text.count("--MH dump") == 14
    # Two holds in a row change at the start of each, and an ending press is
    # released one hold later.
    changes, _ = frames.mame_schedule(frames.timeline(
        "hold 10 p1-t1\nhold 5 p1-t2\nhold 5\nshot title\nshot gameplay\n"))
    assert changes == [(1, 16), (11, 32), (16, 0)], changes
    # The runner's steps are those of the same timeline.
    assert frames.parse_script(SCRIPT) == \
        "H 30 0\nS title\nH 30 16\nS gameplay\n"


def check_pass(top):
    stubs = plant(top)
    before = files(top)
    arguments = ("--mame", os.path.join(stubs, "mame"))
    result = run(top, *arguments)
    assert result.returncode == 0, (result.returncode, result.stdout,
                                    result.stderr)
    assert result.stdout.splitlines() == STABLE + ["private-reference: PASS"]
    assert result.stderr == ""
    added = {name for name in files(top) - before
             if not name.startswith("stubs" + os.sep)}
    inside = os.path.join("local", "reference") + os.sep
    assert {os.path.relpath(name, os.path.join("local", "reference"))
            for name in added} == KEPT, sorted(added)
    assert all(name.startswith(inside) for name in added), sorted(added)
    for planted in ("PLANTED", "planted", "1234", "upd", top):
        assert planted not in result.stdout + result.stderr, planted
    folder = os.path.join(top, "local", "reference")
    with open(os.path.join(folder, "title.png"), "rb") as stream:
        assert stream.read() == images()[0]
    for shot in ("title", "gameplay"):
        with open(os.path.join(folder, shot + ".near"), "rb") as stream:
            near = stream.read()
        with open(os.path.join(folder, shot + ".vram"), "rb") as stream:
            assert stream.read() == near[3 * DUMP_SIZE:4 * DUMP_SIZE]
        assert len(near) == 7 * DUMP_SIZE
    with open(os.path.join(folder, "capture.local")) as stream:
        text = stream.read()
    blob = subprocess.run(
        ["git", "hash-object", os.path.join(ROOT, "src", "video.c")],
        stdout=subprocess.PIPE, universal_newlines=True, check=True,
        timeout=60).stdout.strip()
    assert "video_c_blob=" + blob + "\n" in text, text
    assert "mame=0.289 (stand-in)\n" in text, text
    # What the stand-in was told, apart from what it checked itself.
    recorded = sorted(name for name in os.listdir(stubs)
                      if name.startswith("lua-"))
    assert recorded
    with open(os.path.join(stubs, recorded[-1])) as stream:
        lua = stream.read()
    for line in lua.splitlines():
        if line.startswith("--MH "):
            name = line.split()[-1]
            assert not os.path.isabs(name) and ".." not in name, name
    assert "--MH set 31 16" in lua and "--MH set 61 0" in lua, lua
    assert "--MH snap 31 title.png" in lua
    assert "--MH snap 61 gameplay.png" in lua


def check_refusals(top):
    """What stops a capture before or after MAME, with nothing left behind."""
    plant(top)
    folder = os.path.join(top, "local", "reference")
    # An existing capture is refused, and --replace overwrites it.
    result = run(top, "--mame", os.path.join(top, "stubs", "mame"))
    assert result.returncode == 0, result.stdout
    expect(top, 2, "ERROR reason=reference-exists")
    os.remove(os.path.join(folder, "title.near"))
    expect(top, 2, "ERROR reason=reference-exists")
    assert expect(top, 0, "PASS", "--replace", unchanged=False) == STABLE
    assert files(folder) == KEPT | {"script.txt"}, files(folder)
    # The reference name is a short, plain word.
    for name in ("", "UP", "a/b", "../x", "a b"):
        result = run(top, "--reference", name)
        assert (result.returncode, result.stdout) == (2, ""), name
        assert result.stderr.startswith("usage: private-reference.py"), name
        assert top not in result.stderr


def check_variant(top):
    plant(top)
    other = os.path.join(top, "local", "moves-left")
    write(os.path.join(other, "script.txt"), SCRIPT.encode())
    expect(top, 0, "PASS", "--reference", "moves-left", unchanged=False)
    assert files(other) == KEPT | {"script.txt"}, files(other)
    # The main folder holds only its own script.
    assert not os.path.exists(os.path.join(top, "local", "reference",
                                           "title.png"))


def check_skipped(top):
    os.makedirs(os.path.join(top, "local"))
    plant(top, owner=False)
    expect(top, 0, "SKIPPED reason=no-files")
    plant(top)
    write(os.path.join(top, "local", "owner", "cart", "second.rom"),
          b"C" * 8192)
    expect(top, 0, "SKIPPED reason=cartridge-count")
    os.remove(os.path.join(top, "local", "owner", "cart", "second.rom"))
    os.remove(os.path.join(top, "local", "reference", "script.txt"))
    expect(top, 0, "SKIPPED reason=no-script")
    plant(top)
    expect(top, 0, "SKIPPED reason=no-emulator", stub=False)
    expect(top, 0, "SKIPPED reason=no-emulator", "--mame",
           os.path.join(top, "nowhere"), stub=False)


def check_script(top):
    both = "shot title\nshot gameplay\n"
    for name, script in (
            ("button", "hold 1 p3-t1\n" + both),
            ("command", "wait 1\n" + both),
            ("early", "hold 2\nshot title\nhold 30\nshot gameplay\n"),
            ("close", "hold 30\nshot title\nshot gameplay\n"),
            ("missing", "hold 1\nshot title\n")):
        case = os.path.join(top, name)
        plant(case, script=script)
        expect(case, 2, "ERROR reason=script")


def check_tracked_root(top):
    """References are never written where Git would offer to commit them."""
    subprocess.run(["git", "init", "-q", top], check=True, timeout=60)
    plant(top)
    before = files(top)
    result = run(top, "--mame", os.path.join(top, "stubs", "mame"))
    assert (result.returncode, result.stdout) == \
        (2, "private-reference: ERROR reason=root-not-ignored\n"), result
    assert result.stderr == ""
    assert files(top) == before, sorted(files(top) ^ before)
    write(os.path.join(top, ".gitignore"), b"/local/\n")
    assert expect(top, 0, "PASS", unchanged=False) == STABLE


def check_pictures(top):
    """A snapshot that is not the right one is refused and nothing is kept."""
    first, second = images()
    small = png(picture(BLOCK + (GREY,), width=191))
    off_palette = png(picture(BLOCK + (0x123456,)))
    for name, title, gameplay, reason in (
            ("size", small, second, "reference-size"),
            ("text", b"not a PNG", second, "reference-format"),
            ("colour", first, off_palette, "reference-colour"),
            ("uniform", png(picture()), second, "reference-uniform"),
            ("same", first, first, "reference-same")):
        case = os.path.join(top, name)
        plant(case, title=title, gameplay=gameplay)
        expect(case, 1, "FAIL reason=" + reason)


def check_stability(top):
    """Video memory that moves around a shot makes the shot unusable."""
    for name, mode, lines, last in (
            ("register", "register",
             ["private-reference: shot=title reg_changes=1 map_changes=0",
              "private-reference: shot=gameplay reg_changes=1 map_changes=0"],
             "FAIL reason=shot-unstable"),
            ("map33", "map33",
             ["private-reference: shot=title reg_changes=0 map_changes=33",
              "private-reference: shot=gameplay reg_changes=0 "
              "map_changes=33"],
             "FAIL reason=shot-unstable"),
            ("short", "short", [], "FAIL reason=reference-format")):
        case = os.path.join(top, name)
        plant(case, mode)
        assert expect(case, 1, last) == lines, name
    # The assumed limit itself is allowed.
    case = os.path.join(top, "map32")
    plant(case, "map32")
    assert expect(case, 0, "PASS", unchanged=False) == [
        "private-reference: shot=title reg_changes=0 map_changes=32",
        "private-reference: shot=gameplay reg_changes=0 map_changes=32"]


def check_emulator(top):
    for name, mode, last, extra in (
            ("exit", "exit", "ERROR reason=emulator", {}),
            ("badinput", "badinput", "ERROR reason=input-name", {}),
            ("nodone", "nodone", "ERROR reason=capture", {}),
            ("missing", "missing", "ERROR reason=capture", {}),
            ("stall", "stall", "ERROR reason=timeout",
             {"MAPPYHOUR_REFERENCE_BOUND": "1"})):
        case = os.path.join(top, name)
        plant(case, mode)
        expect(case, 2, last, **extra)


def check_usage(top):
    """A usage error names no argument."""
    usage = ("usage: private-reference.py [--root DIR] [--reference NAME] "
             "[--mame PATH] [--replace]\n")
    for arguments in (["/planted/title"], ["--root"], ["--planted=/title"]):
        result = subprocess.run(
            [sys.executable, "-I", TOOL, *arguments], cwd=top,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True, timeout=300)
        assert (result.returncode, result.stdout, result.stderr) == \
            (2, "", usage), (result.returncode, result.stdout, result.stderr)


CHECKS = (check_pass, check_refusals, check_variant, check_skipped,
          check_script, check_tracked_root, check_pictures, check_stability,
          check_emulator, check_usage)


def main():
    check_schedule()
    for check in CHECKS:
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top))
    print("private reference ok")


if __name__ == "__main__":
    main()
