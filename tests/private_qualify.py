# SPDX-License-Identifier: Apache-2.0
"""usage: private_qualify.py

Runs tools/private-qualify.py on authored stand-ins and authored reference
images only, each case in a temporary private directory. It never reads the
real private directory.
"""

import concurrent.futures
import importlib.util
import os
import shutil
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
# The stand-ins whose checksums are the recognized ones, filled in by main.
KNOWN = {}
# The self-starting cartridges of tests/fixture.c, filled in by main.
STAND_INS = {}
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
    assert lines[1].startswith("private-qualify: firmware="), lines
    found = {}
    for line in lines[2:-1]:
        values = dict(field.split("=", 1) for field in line.split()[1:])
        found[values["stage"]] = values
    assert tuple(found) == STAGES, lines
    return found


def verdicts(found):
    return {name: (values["result"], values["reason"])
            for name, values in found.items()}


def characters(top):
    """Where a planted character ROM goes."""
    return os.path.join(top, "local", "owner", "roms", "scv",
                        "epochtv.chr.s02")


def check_pass(top, firmware):
    plant(top, KNOWN["firmware-known"], stand_in())
    write(characters(top), KNOWN["chr-known"])
    lines = run(top, 0)
    assert lines[-1] == "private-qualify: PASS", lines
    assert lines[1] == "private-qualify: firmware=known chr=known", lines
    found = stages(lines)
    assert verdicts(found) == {name: ("PASS", "none") for name in STAGES}, \
        lines
    play = found["play"]
    assert int(play["play_frames"]) == PLAY_FRAMES, play
    assert int(play["still_max"]) < 600, play
    assert int(play["nonzero_samples"]) == 0, play
    assert int(play["video_register_writes"]) == 2, play
    assert int(play["effect"]) == 128, play
    assert int(play["realtime_x10"]) > 0, play


def a_run(**changes):
    """A run result that passes every check."""
    run = dict(stop="none", video="ok", unsupported_frames=0,
               play_frames=PLAY_FRAMES, still_max=0, nonzero_samples=0,
               cart_writes=0, elapsed_us=1, digest="0" * 16)
    run.update(changes)
    return run


def check_verdicts(tool):
    """The verdict functions alone, on fabricated results."""
    matching = {"title": ("none", 0), "gameplay": ("none", 0)}
    moved = {"title": ("none", 0), "gameplay": ("mismatch", 200)}
    half = {"title": ("none", 0), "gameplay": ("mismatch", 100)}
    under = {"title": ("none", 0), "gameplay": ("mismatch", 99)}

    def judged(idle_shots=moved, effect=200, **changed):
        runs = {name: a_run() for name in ("full", "replay", "idle", "ramff")}
        runs["nodir"] = a_run(digest="1" * 16)
        for name, changes in changed.items():
            runs[name].update(changes)
        shots = {"full": matching, "ramff": matching, "idle": idle_shots}
        return tool.judge(runs, shots, effect=effect)

    passing = {name: ("PASS", "none") for name in STAGES[1:]}
    assert judged() == passing
    # The time a run took is no difference.
    assert judged(replay={"elapsed_us": 2}) == passing
    for change in ({"digest": "2" * 16}, {"cart_writes": 1}):
        assert judged(replay=change)["replay"] == ("FAIL", "replay-differs")
    assert judged(full={"still_max": 599},
                  replay={"still_max": 599}) == passing
    for change, reason in (
            ({"still_max": 600}, "freeze"),
            ({"play_frames": PLAY_FRAMES - 1}, "play-too-short"),
            ({"nonzero_samples": 1}, "not-silent"),
            ({"stop": "opcode", "play_frames": 0}, "guest-stop"),
            ({"video": "unsupported"}, "video-unsupported"),
            ({"unsupported_frames": 1}, "video-unsupported")):
        found = judged(full=change, replay=change)
        assert found["play"] == ("FAIL", reason), (change, found)
        assert judged(ramff=change)["ramff"] == ("FAIL", reason), change
    for name in ("idle", "nodir"):
        assert judged(**{name: {"stop": "opcode"}})["play"] == \
            ("FAIL", "guest-stop"), name
    # The control is a pixel margin: the idle picture must differ from the
    # moved reference by at least half the movement's effect. The unmoved
    # game is exactly that far from it, and passes.
    assert judged(idle_shots=moved)["play"] == ("PASS", "none")
    assert judged(idle_shots=half)["play"] == ("PASS", "none")
    assert judged(idle_shots=under)["play"] == ("FAIL", "control-moved")
    assert judged(idle_shots=matching)["play"] == ("FAIL", "control-moved")
    # No movement at all is its own failure, and the digest agrees.
    assert judged(idle_shots=moved, effect=0)["play"] == \
        ("FAIL", "directions-no-effect")
    assert judged(nodir={"digest": "0" * 16})["play"] == \
        ("FAIL", "directions-no-effect")

    # A script of the wrong shape passes neither play nor ramff.
    runs = {name: a_run() for name in ("full", "replay", "idle", "ramff")}
    runs["nodir"] = a_run(digest="1" * 16)
    shots = {"full": matching, "ramff": matching, "idle": moved}
    for seen in (shots, None):
        found = tool.judge(runs, seen, ("FAIL", "reference-missing"),
                           shaped=False, effect=200)
        for name in ("play", "ramff"):
            assert found[name] == ("FAIL", "play-shape"), (name, found)

    # Without references nothing that needs one passes.
    runs = {name: a_run() for name in ("full", "replay", "ramff")}
    runs["nodir"] = a_run(digest="1" * 16)
    found = tool.judge(runs, None, ("FAIL", "reference-missing"))
    assert found == {
        "frames": ("FAIL", "reference-missing"),
        "play": ("SKIPPED", "no-reference"), "replay": ("PASS", "none"),
        "ramff": ("SKIPPED", "no-reference")}, found

    for results, expected in (
            (("PASS",), "PASS"), (("PASS", "SKIPPED"), "SKIPPED"),
            (("SKIPPED", "ERROR", "PASS"), "ERROR"),
            (("ERROR", "FAIL", "SKIPPED"), "FAIL")):
        assert tool.overall(results) == expected, results


def check_window(tool):
    """The script shape that the minute of play needs."""
    def steps(*lines):
        return tool.frames_tool.parse_script("\n".join(lines))

    title, play, gameplay = "shot title", "play", "shot gameplay"
    held, idle = "hold 3600 p2-down", "hold 3600 p1-t1"
    # Where the gameplay shot and the end fall does not matter, so long as one
    # play line and a minute of directions follow it. The last three of these
    # were rejected while the window had to end in the gameplay shot.
    for lines in (
            (title, play, held, gameplay),
            (title, "hold 9 p1-left", play, "hold 1800 p1-up", idle,
             "hold 1800 p2-right", gameplay),
            (play, title, held, gameplay),
            (title, gameplay, play, held),
            (title, play, held, gameplay, "hold 1"),
            (play, held, gameplay, title)):
        before, window = tool.play_window(steps(*lines))
        assert before + window == steps(*lines), lines
        assert before.endswith("P\n") and before.count("P\n") == 1, lines
    for lines in (
            (title, held, gameplay),
            (title, play, play, held, gameplay),
            (title, play, idle, gameplay),
            (title, play, "hold 3599 p1-left", idle, gameplay),
            (title, "hold 3600 p1-left", play, idle, gameplay),
            (title, play, idle, gameplay, "hold 30 p1-left")):
        assert tool.play_window(steps(*lines)) is None, lines


def check_idle_minute(top, firmware):
    """A minute of play that holds nothing, with input only after it."""
    plant(top, firmware, stand_in(), script="""play
hold 3600
shot title
hold 30 p1-left p1-t1
shot gameplay
""")
    lines = run(top, 1)
    assert lines[-1] == "private-qualify: FAIL", lines
    found = verdicts(stages(lines))
    assert found["play"] == ("FAIL", "play-shape"), lines
    assert found["ramff"] == ("FAIL", "play-shape"), lines
    assert found["frames"] == ("PASS", "none"), lines


def check_freeze(top, firmware):
    plant(top, firmware, stand_in(changing=False))
    write(characters(top), bytes(1024))
    lines = run(top, 1)
    assert lines[1] == "private-qualify: firmware=unknown chr=unknown", lines
    assert lines[-1] == "private-qualify: FAIL", lines
    found = stages(lines)
    assert verdicts(found)["play"] == ("FAIL", "freeze"), lines
    assert int(found["play"]["still_max"]) >= 600, lines


def check_filled_ram(top, firmware):
    plant(top, firmware, stand_in(trap=True))
    lines = run(top, 1)
    expected = {name: ("PASS", "none") for name in STAGES}
    expected["ramff"] = ("FAIL", "guest-stop")
    assert verdicts(stages(lines)) == expected, lines


def check_post_shot_directions(top, firmware):
    """Directions that all come after the gameplay shot leave it unmoved."""
    plant(top, firmware, stand_in(), script="""hold 30
shot title
play
hold 3600
shot gameplay
hold 3600 p1-left
""")
    lines = run(top, 1)
    assert lines[-1] == "private-qualify: FAIL", lines
    found = verdicts(stages(lines))
    assert found["play"] == ("FAIL", "directions-no-effect"), lines
    assert found["frames"] == ("FAIL", "mismatch"), lines


def check_self_start(top, firmware):
    """A cartridge that starts by itself: the idle run shows the unmoved game,
    which is as far from the reference as the directions move it."""
    plant(top, firmware, STAND_INS["self-start"], script="""hold 30
shot title
play
hold 3600 p1-right
shot gameplay
""")
    write(characters(top), KNOWN["chr-known"])
    lines = run(top, 0)
    assert lines[-1] == "private-qualify: PASS", lines
    found = stages(lines)
    assert verdicts(found)["play"] == ("PASS", "none"), lines
    assert int(found["play"]["effect"]) == 256, lines


def check_self_move(top, firmware):
    """A cartridge that moves its block by itself: the idle picture is the
    moved reference, so the control cannot show that no input started it."""
    plant(top, firmware, STAND_INS["self-move"], script="""hold 30
shot title
play
hold 3600 p1-right p1-t1
shot gameplay
""")
    lines = run(top, 1)
    assert lines[-1] == "private-qualify: FAIL", lines
    found = verdicts(stages(lines))
    assert found["play"] == ("FAIL", "control-moved"), lines
    assert found["frames"] == ("PASS", "none"), lines


def check_no_files(top, firmware):
    lines = run(top, 0)
    assert lines[1:] == ["private-qualify: SKIPPED reason=no-files"], lines


def check_no_script(top, firmware):
    plant(top, firmware, stand_in(), script=None)
    lines = run(top, 0)
    assert lines[-1] == "private-qualify: SKIPPED", lines
    expected = {name: ("SKIPPED", "no-script") for name in STAGES[1:]}
    expected["boot"] = ("PASS", "none")
    assert verdicts(stages(lines)) == expected, lines


def check_no_reference(top, firmware):
    """Nothing is drawn: every play-run is told to write no frame."""
    plant(top, firmware, stand_in(), names=("title",))
    outputs = os.path.join(top, "outputs")
    compiler = os.path.join(top, "cc")
    # The compiler's output, wrapped to record each run's fifth argument.
    write(compiler, """#!/bin/sh
for argument; do
    [ "${previous-}" = -o ] && out=$argument
    previous=$argument
done
"$REAL_CC" "$@" || exit 1
mv "$out" "$out.real"
printf '#!/bin/sh\\necho "$5" >>"$OUTPUTS"\\nexec "$0.real" "$@"\\n' >"$out"
chmod +x "$out"
""".encode())
    os.chmod(compiler, 0o755)
    lines = run(top, 1, CC=compiler, OUTPUTS=outputs,
                REAL_CC=os.environ.get("CC", "cc"))
    assert lines[-1] == "private-qualify: FAIL", lines
    assert lines[1] == "private-qualify: firmware=unknown chr=absent", lines
    assert verdicts(stages(lines)) == {
        "boot": ("PASS", "none"),
        "frames": ("FAIL", "reference-missing"),
        "play": ("SKIPPED", "no-reference"), "replay": ("PASS", "none"),
        "ramff": ("SKIPPED", "no-reference")}, lines
    with open(outputs, encoding="ascii") as stream:
        # The boot, then four play runs: there is no idle control.
        assert stream.read().splitlines() == ["", "-", "-", "-", "-"]


def check_no_build(top, firmware):
    plant(top, firmware, stand_in())
    lines = run(top, 2, CC="false")
    assert lines[-1] == "private-qualify: ERROR", lines
    assert verdicts(stages(lines)) == \
        {name: ("ERROR", "build") for name in STAGES}, lines


def check_broken_tool(top, firmware):
    """An earlier PASS must not outlive a tool that does not load."""
    log = os.path.join(top, "local", "qualify", "log.txt")
    for broken in ("private-frames.py", "private-boot.py",
                   "retroarch-check.py"):
        tools = os.path.join(top, broken, "tools")
        shutil.copytree(os.path.dirname(TOOL), tools)
        write(os.path.join(tools, broken), b"def (:\n")
        write(log, b"private-qualify: PASS\n")
        result = subprocess.run(
            [sys.executable, "-I",
             os.path.join(tools, os.path.basename(TOOL)),
             "--root", os.path.join(top, "local")],
            cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True, timeout=600)
        assert (result.returncode, result.stderr) == (2, ""), \
            (broken, result.returncode, result.stdout, result.stderr)
        lines = result.stdout.splitlines()
        assert lines[-1] == "private-qualify: ERROR reason=internal", lines
        with open(log, encoding="ascii") as stream:
            assert stream.read() == result.stdout, broken


def check_character_rom_not_a_file(top, firmware):
    """Something else at its name is an error, not an absent file."""
    for name, place in (
            ("directory", os.mkdir),
            ("link", lambda path: os.symlink("nowhere", path))):
        case = os.path.join(top, name)
        plant(case, firmware, stand_in())
        place(characters(case))
        assert run(case, 2, CC="false")[1:] == \
            ["private-qualify: ERROR reason=character-rom"], name


CHECKS = (check_pass, check_freeze, check_filled_ram, check_no_files,
          check_no_script, check_no_reference, check_no_build,
          check_idle_minute, check_post_shot_directions, check_self_start,
          check_self_move, check_broken_tool,
          check_character_rom_not_a_file)


def main():
    tool = load("private_qualify_tool", TOOL)
    tool.load_tools()
    check_verdicts(tool)
    check_window(tool)
    with tempfile.TemporaryDirectory() as work:
        variants = ("firmware", "firmware-known", "chr-known", "self-start",
                    "self-move")
        built = dict(zip(variants, frames_test.stand_ins(work, variants)))
    firmware = built.pop("firmware")
    KNOWN.update({name: built.pop(name)
                  for name in ("firmware-known", "chr-known")})
    STAND_INS.update(built)

    def alone(check):
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), firmware)

    # Each case has its own root, and its time goes to other processes.
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(alone, CHECKS))
    print("private qualify ok")


if __name__ == "__main__":
    main()
