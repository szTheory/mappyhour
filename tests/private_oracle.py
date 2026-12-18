# SPDX-License-Identifier: Apache-2.0
"""usage: private_oracle.py

Runs the state, renderer and frames oracles of tools/private-oracle.py on
authored stand-ins only.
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
# A gameplay shot with room after it for a late change.
TAIL_SCRIPT = SCRIPT + "hold 10\n"
# The self-starting cartridges of tests/fixture.c, filled in by main.
STAND_INS = {}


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


def run_as(command, top, status, *arguments, **environment):
    """The lines of one run, which leaves its root as it was."""
    local = os.path.join(top, "local")
    before = files(local)
    result = subprocess.run(
        [sys.executable, "-I", TOOL, command, "--root", local, *arguments],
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


def run(top, status, *arguments, **environment):
    return run_as("state", top, status, *arguments, **environment)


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
    usage = ("usage: private-oracle.py "
             "{state|notes|render|frames|tail|idle|effect} [--root DIR] "
             "[--reference NAME] [--only SHOT] [--against NAME]\n")
    for arguments in ([], ["/planted/title"], ["state", "--root"],
                      ["state", "--reference", "A/B"],
                      ["state", "--reference", ""], ["state", "--planted=/x"],
                      ["render", "--only", "other"],
                      ["render", "--only", "/planted/title"],
                      ["frames", "--only"], ["state", "--only", "title"],
                      ["effect"], ["effect", "--against", "A/B"],
                      ["effect", "--reference", "A/B", "--against", "x"],
                      ["tail", "--only", "title"],
                      ["idle", "--against", "x"]):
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


# The renderer and frames oracles. The video memory here is authored: a text
# scene whose picture is worked out below by a plane model that shares no code
# with the renderer.
CHARACTER_NAME = "epochtv.chr.s02"
GLYPH = bytes([0x80, 0xc1, 0xa2, 0x94, 0x88, 0x84, 0x82, 0x01])
CODE = 0x25
CHR = (bytes(CODE * 8) + GLYPH).ljust(1024, b"\x00")
BLANK_CHR = bytes(1024)


def scene_dump(clip=0x43, colours=0xb5, mode=0x31, fill=0x62):
    dump = bytearray(DUMP_SIZE)
    dump[0x1400:0x1404] = bytes([mode, fill, clip, colours])
    dump[0x1000 + 3 * 32 + 5] = CODE
    dump[0x1000 + 2 * 32 + 3] = 0x80 | CODE
    return bytes(dump)


def scene_numbers(dump, chr_rom=CHR):
    """The color numbers of a mode 31h scene with no sprites, as rows of a
    256 by 256 plane cropped at (24, 23)."""
    fill, clip, colours = dump[0x1401] & 15, dump[0x1402], dump[0x1403]
    plane = [[fill] * 256 for _ in range(256)]
    for row in range(clip >> 4):
        for column in range((clip & 15) * 2):
            code = dump[0x1000 + row * 32 + column] & 0x7f
            for y in range(16):
                for x in range(8):
                    lit = y < 8 and chr_rom[code * 8 + y] >> (7 - x) & 1
                    plane[row * 16 + y][column * 8 + x] = \
                        colours >> 4 if lit else colours & 15
    return [plane[23 + y][24:24 + 192] for y in range(222)]


def rgb_png(numbers, change=()):
    """A PNG of color numbers; change is (x, y, number) triples."""
    rows = [list(row) for row in numbers]
    for x, y, number in change:
        rows[y][x] = number
    palette = {number: int.from_bytes(rgb, "big")
               for rgb, number in tool.frames.colour_numbers().items()}
    return frames_test.png([[palette[n] for n in row] for row in rows])


def plant_render(top, firmware, cart, dumps, pictures, chr_rom=CHR):
    """Near files whose middle dump is each shot's dump, and each shot's
    reference image."""
    plant(top, firmware, cart, script=None,
          near={shot: b"".join([dump] * (2 * SPREAD + 1))
                for shot, dump in dumps.items()})
    local = os.path.join(top, "local")
    if chr_rom is not None:
        write(os.path.join(local, "owner", "roms", "scv", CHARACTER_NAME),
              chr_rom)
    for shot, picture in pictures.items():
        write(os.path.join(local, "reference", shot + ".png"), picture)


# A 16 by 16 sprite tile that lights one pixel per row at x = row: a diagonal,
# asymmetric under mirroring and flipping. The sprite entry puts its first
# pixel at plane (24, 32), output (0, 9), in colour 7.
SPRITE_TILE = bytes([
    0x84, 0x00, 0x00, 0x00, 0x21, 0x00, 0x00, 0x00,
    0x00, 0x84, 0x00, 0x00, 0x00, 0x21, 0x00, 0x00,
    0x00, 0x00, 0x84, 0x00, 0x00, 0x00, 0x21, 0x00,
    0x00, 0x00, 0x00, 0x84, 0x00, 0x00, 0x00, 0x21])


def sprite_dump(hidden=False, two_colour=False):
    """The text scene with one authored sprite over cell (3, 2)."""
    dump = bytearray(scene_dump())
    dump[0x0000:0x0020] = SPRITE_TILE
    slot = 32 if two_colour else 0
    colour = 0x00 if hidden else 0x07
    dump[0x1200 + slot * 4:0x1204 + slot * 4] = \
        bytes([0x1e, colour, 0x1c, 0x00])
    return bytes(dump)


def sprite_numbers(dump):
    """The text picture with the authored sprite's diagonal drawn over it."""
    numbers = scene_numbers(dump)
    for row in range(16):
        numbers[9 + row][row] = 7
    return numbers


SOLID_TILE = bytes([0xff] * 32)


def overlay(numbers, box, colour):
    """Fill a drawn sprite's authored rectangle in a picture."""
    x0, y0, x1, y1 = box
    for y in range(y0, y1):
        for x in range(x0, x1):
            numbers[y][x] = colour
    return numbers


def attribute_dump(entry, tiles, slot=0):
    """The text scene with solid authored tiles and the given sprite entry."""
    dump = bytearray(scene_dump())
    for tile in tiles:
        dump[tile * 32:(tile + 1) * 32] = SOLID_TILE
    dump[0x1200 + slot * 4:0x1204 + slot * 4] = bytes(entry)
    return bytes(dump)


def pair(clip=0x43):
    """The two authored shots' dumps and their reference pictures."""
    dumps = {"title": scene_dump(clip=clip),
             "gameplay": scene_dump(clip=clip, colours=0x3c)}
    return dumps, {shot: scene_numbers(dump) for shot, dump in dumps.items()}


def draw_line(shot, result="PASS", video="ok", compared=42624, differing=0,
              sprite=0, cell=0, semi=0, other=0, bad_sprites=None, wide=0,
              tall=0, half=0, clipped=0, two=0):
    line = ("private-oracle: shot=%s result=%s video=%s compared=%d "
            "differing=%d sprite=%d cell=%d semi=%d other=%d" % (
                shot, result, video, compared, differing, sprite, cell,
                semi, other))
    if bad_sprites is not None:
        line += (" bad_sprites=%d wide=%d tall=%d half=%d clipped=%d two=%d"
                 % (bad_sprites, wide, tall, half, clipped, two))
    return line


def check_render(top, dumps, firmware, cart):
    """The renderer oracle on authored video memory and authored pictures."""
    video, numbers = pair()
    pictures = {shot: rgb_png(rows) for shot, rows in numbers.items()}
    plant_render(top, firmware, cart, video, pictures)
    both = [draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    assert run_as("render", top, 0) == both
    assert run_as("render", top, 0, "--only", "gameplay") == both[1:]
    assert run_as("render", top, 0, "--only", "title") == [both[0], both[2]]
    # One pixel of the reference changed: in the fill, then in the text cell.
    for name, change, layer in (("fill", (100, 100, 7), "other"),
                                ("cell", (17, 25, 9), "cell")):
        case = os.path.join(top, name)
        changed = dict(pictures, title=rgb_png(numbers["title"], [change]))
        plant_render(case, firmware, cart, video, changed)
        counts = {"other": 0, "cell": 0, "sprite": 0}
        counts[layer] = 1
        assert run_as("render", case, 1) == [
            draw_line("title", "FAIL", differing=1, **counts), both[1],
            "private-oracle: FAIL reason=mismatch"], name
    # A scene the renderer refuses is told as such and compares nothing.
    for name, dump, chr_rom in (("no-chr", scene_dump(), None),):
        case = os.path.join(top, name)
        plant_render(case, firmware, cart, {"title": dump, "gameplay": dump},
                     pictures, chr_rom=chr_rom)
        refused = draw_line("title", "FAIL", "unsupported", 0)
        assert run_as("render", case, 1) == [
            refused, refused.replace("title", "gameplay"),
            "private-oracle: FAIL reason=video-unsupported"], name


def check_sprite_render(top, dumps, firmware, cart):
    """A 16 by 16 sprite over text through the renderer oracle."""
    dump = sprite_dump()
    numbers = sprite_numbers(dump)
    pictures = {"title": rgb_png(numbers), "gameplay": rgb_png(numbers)}
    plant_render(top, firmware, cart, {"title": dump, "gameplay": dump},
                 pictures)
    assert run_as("render", top, 0) == [
        draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    # One set sprite pixel changed: the difference is classed as a sprite.
    case = os.path.join(top, "sprite-mismatch")
    plant_render(case, firmware, cart, {"title": dump, "gameplay": dump},
                 dict(pictures, title=rgb_png(numbers, [(0, 9, 3)])))
    assert run_as("render", case, 1) == [
        draw_line("title", "FAIL", differing=1, sprite=1, bad_sprites=1),
        draw_line("gameplay"), "private-oracle: FAIL reason=mismatch"]
    # A sprite with no colour nibble draws nothing: the text picture is exact.
    hidden = sprite_dump(hidden=True)
    hidden_numbers = scene_numbers(hidden)
    hidden_pictures = {"title": rgb_png(hidden_numbers),
                       "gameplay": rgb_png(hidden_numbers)}
    plant_render(top, firmware, cart, {"title": hidden, "gameplay": hidden},
                 hidden_pictures)
    assert run_as("render", top, 0) == [
        draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    # A two-colour sprite draws. The authored entry has no wide or tall bit,
    # so only the base tile shows and the picture is the same diagonal.
    two = sprite_dump(two_colour=True)
    plant_render(top, firmware, cart, {"title": two, "gameplay": two},
                 pictures)
    assert run_as("render", top, 0) == [
        draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    # A wide two-colour sprite overdraws: the second tile, in the table's
    # colour, covers the same 16 by 16 box. Colour 1 maps to 15 in table 0.
    wide = attribute_dump((0x1e, 0x01, 0x1d, 0x00), (0, 8), slot=32)
    wide_numbers = overlay(scene_numbers(wide), (0, 9, 16, 25), 15)
    wide_picture = rgb_png(wide_numbers)
    plant_render(top, firmware, cart, {"title": wide, "gameplay": wide},
                 {"title": wide_picture, "gameplay": wide_picture})
    assert run_as("render", top, 0) == [
        draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    # A difference inside that sprite names both attributes.
    picture = rgb_png(wide_numbers, [(0, 9, 3)])
    case = os.path.join(top, "attr-two")
    plant_render(case, firmware, cart, {"title": wide, "gameplay": wide},
                 {"title": picture, "gameplay": picture})
    line = draw_line("title", "FAIL", differing=1, sprite=1, bad_sprites=1,
                     wide=1, two=1)
    assert run_as("render", case, 1) == [
        line, line.replace("title", "gameplay"),
        "private-oracle: FAIL reason=mismatch"]
    # A differing pixel in a wide, tall, half or clipped sprite names that
    # attribute. The drawn rectangle and the one changed pixel are authored.
    attributes = (
        ("wide", (0x1e, 0x07, 0x1d, 0x00), (0, 8), (0, 9, 32, 25), (16, 9)),
        ("tall", (0x1f, 0x07, 0x1c, 0x00), (0, 1), (0, 9, 16, 41), (0, 25)),
        ("half", (0x1e, 0x07, 0x1c, 0x80), (0,), (0, 9, 8, 25), (0, 9)),
        ("clipped", (0x1e, 0x27, 0x1c, 0x00), (0,), (0, 13, 16, 25),
         (0, 13)),
    )
    for name, entry, tiles, drawn, changed in attributes:
        dump = attribute_dump(entry, tiles)
        numbers = overlay(scene_numbers(dump), drawn, 7)
        picture = rgb_png(numbers, [(changed[0], changed[1], 3)])
        case = os.path.join(top, "attr-" + name)
        plant_render(case, firmware, cart, {"title": dump, "gameplay": dump},
                     {"title": picture, "gameplay": picture})
        counts = {"bad_sprites": 1, name: 1}
        line = draw_line("title", "FAIL", differing=1, sprite=1, **counts)
        assert run_as("render", case, 1) == [
            line, line.replace("title", "gameplay"),
            "private-oracle: FAIL reason=mismatch"], name


def check_semi_render(top, dumps, firmware, cart):
    """A semi-graphics cell outside the text clip through the oracle."""
    dump = bytearray(scene_dump())
    dump[0x1000 + 3 * 32 + 6] = 0xff
    dump = bytes(dump)
    numbers = overlay(scene_numbers(dump), (24, 25, 32, 41), 6)
    picture = rgb_png(numbers)
    plant_render(top, firmware, cart, {"title": dump, "gameplay": dump},
                 {"title": picture, "gameplay": picture})
    assert run_as("render", top, 0) == [
        draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    # One differing pixel in the semi cell is classed as semi.
    case = os.path.join(top, "semi-mismatch")
    changed = rgb_png(numbers, [(24, 25, 3)])
    plant_render(case, firmware, cart, {"title": dump, "gameplay": dump},
                 {"title": changed, "gameplay": changed})
    line = draw_line("title", "FAIL", differing=1, semi=1)
    assert run_as("render", case, 1) == [
        line, line.replace("title", "gameplay"),
        "private-oracle: FAIL reason=mismatch"]


def check_render_floors(top, dumps, firmware, cart):
    """Nothing passes on a dump or a picture that shows nothing."""
    video, numbers = pair()
    pictures = {shot: rgb_png(rows) for shot, rows in numbers.items()}
    cases = (
        ("zero", dict(video, title=bytes(DUMP_SIZE)), pictures,
         "FAIL reason=reference-format", 1),
        ("short", dict(video, title=video["title"][:-1]), pictures,
         "FAIL reason=reference-format", 1),
        ("uniform", video,
         dict(pictures, title=rgb_png([[1] * 192] * 222)),
         "FAIL reason=reference-uniform", 1),
        ("no-picture", video, {"title": pictures["title"]},
         "SKIPPED reason=no-reference", 0),
        ("no-dumps", {}, pictures, "SKIPPED reason=no-reference", 0))
    for name, dumps_, pictures_, last, status in cases:
        case = os.path.join(top, name)
        plant_render(case, firmware, cart, dumps_, pictures_)
        assert run_as("render", case, status) == ["private-oracle: " + last], \
            name
    # An image of the wrong size, and one that is not an image.
    for name, bad in (("size", frames_test.png([[1] * 100] * 100)),
                      ("garbage", b"not a png")):
        case = os.path.join(top, name)
        plant_render(case, firmware, cart, video,
                     dict(pictures, title=bad))
        lines = run_as("render", case, 1)
        assert len(lines) == 1 and lines[0].startswith(
            "private-oracle: FAIL reason=reference-"), lines
    # No owner files is a skip.
    os.makedirs(os.path.join(top, "empty", "local"))
    assert run_as("render", os.path.join(top, "empty"), 0) == \
        ["private-oracle: SKIPPED reason=no-files"]


def check_layers(top, dumps, firmware, cart):
    """Where differing pixels fall: a sprite's box first, then a cell, else
    the rest. The renderer cannot draw sprites yet, so this is the function
    alone."""
    dump = bytearray(DUMP_SIZE)
    dump[0x1200:0x1204] = bytes([0x40, 0x03, 0x60, 0x01])  # y 64, x 96
    dump[0x1000 + 6 * 32 + 20] = 1                       # cell (20, 6)
    dump[0x1402] = 0x21                                  # 2 columns, 2 rows
    ours = bytes(MAPPY_PIXELS)
    sprite_at = (96 - 4 - 24 + 3) + (64 + 2 - 23 + 3) * 192
    cell_at = (20 * 8 - 24 + 2) + (6 * 16 - 23 + 2) * 192
    clip_at = (3 * 8 - 24) + (1 * 16 - 23 + 12) * 192     # column 3, row 1
    other_at = 5 + 200 * 192
    # Column 3 is outside a two-column clip, so make that cell a text one.
    dump[0x1402] = 0x24                                  # 8 columns, 2 rows
    theirs = bytearray(ours)
    for at in (sprite_at, cell_at, clip_at, other_at):
        theirs[at] = 1
    assert tool.layers(bytes(dump), ours, bytes(theirs)) == \
        {"sprite": 1, "cell": 1, "semi": 1, "other": 1}
    # The same pixels all differ in no layer when the pictures are equal.
    assert tool.layers(bytes(dump), ours, ours) == \
        {"sprite": 0, "cell": 0, "semi": 0, "other": 0}


MAPPY_PIXELS = 192 * 222


def check_frames(top, dumps, firmware, cart):
    """The frames oracle: our own machine's video memory at each shot."""
    title, gameplay = frames_test.references()
    frames_test.plant(top, firmware, cart, title=title, gameplay=gameplay)
    assert run_as("frames", top, 0) == [
        draw_line("title"), draw_line("gameplay"), "private-oracle: PASS"]
    assert run_as("frames", top, 0, "--only", "gameplay") == [
        draw_line("gameplay"), "private-oracle: PASS"]
    # The pictures exchanged: the stand-in's block (8 by 16 pixels, in a map
    # cell outside the text clip) is the other colour in each.
    case = os.path.join(top, "exchanged")
    frames_test.plant(case, firmware, cart, title=gameplay, gameplay=title)
    assert run_as("frames", case, 1) == [
        draw_line("title", "FAIL", differing=128, semi=128),
        draw_line("gameplay", "FAIL", differing=128, semi=128),
        "private-oracle: FAIL reason=mismatch"]
    # A guest that stopped, a mode that is not drawn, and a machine that held
    # nothing at the first shot.
    stopped = os.path.join(top, "stopped")
    frames_test.plant(stopped, firmware, frames_test.ILLEGAL.ljust(8192, b"\0"),
                      title=title, gameplay=gameplay)
    assert run_as("frames", stopped, 1) == [
        "private-oracle: shot=title result=FAIL reason=shot-missing",
        "private-oracle: shot=gameplay result=FAIL reason=shot-missing",
        "private-oracle: FAIL reason=shot-missing"]
    mode = os.path.join(top, "mode")
    frames_test.plant(mode, firmware, frames_test.BAD_MODE.ljust(8192, b"\0"),
                      title=title, gameplay=gameplay)
    refused = draw_line("title", "FAIL", "unsupported", 0)
    assert run_as("frames", mode, 1) == [
        refused, refused.replace("title", "gameplay"),
        "private-oracle: FAIL reason=video-unsupported"]
    zero = os.path.join(top, "zero")
    frames_test.plant(zero, firmware, cart, title=title, gameplay=gameplay,
                      script="shot title\nhold 30\nshot gameplay\n")
    lines = run_as("frames", zero, 1)
    assert lines[0] == ("private-oracle: shot=title result=FAIL "
                        "reason=reference-format"), lines
    assert lines[-1] == "private-oracle: FAIL reason=reference-format", lines
    # No script, and no picture, are skips.
    bare = os.path.join(top, "bare")
    frames_test.plant(bare, firmware, cart, script=None, title=title,
                      gameplay=gameplay)
    assert run_as("frames", bare, 0) == ["private-oracle: SKIPPED reason=no-script"]
    blank = os.path.join(top, "blank")
    frames_test.plant(blank, firmware, cart, title=title)
    assert run_as("frames", blank, 0) == \
        ["private-oracle: SKIPPED reason=no-reference"]
    uniform = os.path.join(top, "uniform")
    frames_test.plant(uniform, firmware, cart, title=title,
                      gameplay=frames_test.png(frames_test.picture()))
    assert run_as("frames", uniform, 1) == \
        ["private-oracle: FAIL reason=reference-uniform"]


def check_tail(top, dumps, firmware, cart):
    """The registers after the last line against the gameplay shot's."""
    plant(top, firmware, cart, script=TAIL_SCRIPT)
    assert run_as("tail", top, 0) == [
        "private-oracle: scene_end=same", "private-oracle: PASS"]
    # A cartridge that changes a register between the shot and the end.
    late = os.path.join(top, "late")
    plant(late, firmware, STAND_INS["late-register"], script=TAIL_SCRIPT)
    assert run_as("tail", late, 1) == [
        "private-oracle: scene_end=changed",
        "private-oracle: FAIL reason=scene-changed"]
    # A run that stops before the end never reaches the extra dump.
    stopped = os.path.join(top, "stopped")
    plant(stopped, firmware, frames_test.ILLEGAL.ljust(8192, b"\x00"),
          script=TAIL_SCRIPT)
    assert run_as("tail", stopped, 1) == \
        ["private-oracle: FAIL reason=guest-stop"]


def check_idle(top, dumps, firmware, cart):
    """The idle run's registers at the gameplay shot. Both self-starting
    stand-ins reach the same registers with no input; one that changes a
    register only on input does not."""
    for name in ("self-start", "self-move"):
        case = os.path.join(top, name)
        plant(case, firmware, STAND_INS[name], script=SCRIPT)
        assert run_as("idle", case, 0) == [
            "private-oracle: idle_registers=same",
            "private-oracle: FINDING reason=idle-reaches-play-state"], name
    case = os.path.join(top, "input-mode")
    plant(case, firmware, STAND_INS["input-mode"], script=SCRIPT)
    assert run_as("idle", case, 0) == [
        "private-oracle: idle_registers=differ", "private-oracle: PASS"]
    stopped = os.path.join(top, "stopped")
    plant(stopped, firmware, frames_test.ILLEGAL.ljust(8192, b"\x00"),
          script=SCRIPT)
    assert run_as("idle", stopped, 1) == \
        ["private-oracle: FAIL reason=guest-stop"]


def check_effect(top, dumps, firmware, cart):
    """The pixels by which two gameplay pictures differ."""
    _, numbers = pair()
    one = rgb_png(numbers["gameplay"])
    two = rgb_png(numbers["gameplay"], [(100, 100, 3)])
    cases = (
        ("one", one, two, 0, ["private-oracle: effect=1",
                              "private-oracle: PASS"]),
        ("same", one, one, 0, ["private-oracle: effect=0",
                               "private-oracle: PASS"]),
        ("missing", one, None, 1, ["private-oracle: FAIL "
                                   "reason=reference-missing"]),
        ("uniform", one, frames_test.png(frames_test.picture()), 1,
         ["private-oracle: FAIL reason=reference-uniform"]),
        ("size", one, frames_test.png([[1] * 100] * 100), 1,
         ["private-oracle: FAIL reason=reference-size"]),
        ("garbage", one, b"not a png", 1,
         ["private-oracle: FAIL reason=reference-format"]))
    for name, first, second, status, expected in cases:
        case = os.path.join(top, name)
        write(os.path.join(case, "local", "one", "gameplay.png"), first)
        if second is not None:
            write(os.path.join(case, "local", "two", "gameplay.png"), second)
        assert run_as("effect", case, status, "--reference", "one",
                      "--against", "two") == expected, name


CHECKS = (check_notes, check_shareable, check_pass, check_shifted,
          check_regions, check_reference, check_missing, check_skipped,
          check_usage, check_render, check_sprite_render, check_semi_render,
          check_render_floors, check_layers, check_frames, check_tail,
          check_idle, check_effect)


def main():
    with tempfile.TemporaryDirectory() as work:
        firmware, cart, *more = frames_test.stand_ins(
            work, ("firmware", "cart", "self-start", "self-move",
                   "input-mode", "late-register"))
        firmware_path = os.path.join(work, "firmware")
        cart_path = os.path.join(work, "cart")
        write(firmware_path, firmware)
        write(cart_path, cart)
        wanted = {frame + offset + shift
                  for frame in SHOT_FRAMES.values()
                  for offset in range(-SPREAD, SPREAD + 1)
                  for shift in (0, 1, 2)}
        dumps = machine_dumps(work, firmware_path, cart_path, wanted)
    STAND_INS.update(zip(("self-start", "self-move", "input-mode",
                          "late-register"), more))
    for check in CHECKS:
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), dumps, firmware, cart)
    print("private oracle ok")


if __name__ == "__main__":
    main()
