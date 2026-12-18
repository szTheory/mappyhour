# SPDX-License-Identifier: Apache-2.0
"""Negative controls of tests/cpu.c, tests/retail.c and tests/video.c.

Each mutant is one textual substitution in a temporary copy of the sources. It
must match exactly once and compile, and its test must then die on an
assertion. The unchanged copy of each test must pass first.

usage: python3 -I tests/mutants.py
"""
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile

FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion",
         "-Werror"]

# Name, file, text to replace, replacement, text the failure must print.
CPU_MUTANTS = [
    ("duplicate NOP row", "src/cpu_table.h",
     "\n};\n#undef S",
     ",\n    {0x00, 0x00, 0x00, 1, MAPPY_OP_NOP, MAPPY_ARG_NONE, 1, 4, S, D}"
     "\n};\n#undef S",
     "untested row"),
    ("half carry ignores the carry in", "src/cpu.c",
     "(a & 15u) + (b & 15u) + carry > 15u",
     "(a & 15u) + (b & 15u) > 15u",
     "Assertion"),
    ("skip length off by one", "src/cpu.c",
     "next->pc = (uint16_t)(next->pc + step->length);",
     "next->pc = (uint16_t)(next->pc + step->length - skipped);",
     "Assertion"),
    ("string chain not cleared by another instruction", "src/cpu.c",
     "return 0; /* every other instruction ends both strings */",
     "return MAPPY_PSW_L1 | MAPPY_PSW_L0;",
     "Assertion"),
    ("interrupt priority reversed", "src/cpu.c",
     "{0, 1, 2, 3, 4};", "{4, 3, 2, 1, 0};", "Assertion"),
    ("EI takes effect without delay", "src/cpu.c",
     "cpu->ei_delay = 1;", "cpu->ei_delay = 0;", "Assertion"),
    ("pending skip lost on interrupt entry", "src/cpu.c",
     "push_state(cpu, writes, cpu->psw);\n    cpu->iff = 0;",
     "push_state(cpu, writes, (uint8_t)(cpu->psw & ~MAPPY_PSW_SK));\n"
     "    cpu->iff = 0;",
     "Assertion"),
    ("pending skip lost on RETI", "src/cpu.c",
     "MAPPY_PSW_Z | MAPPY_PSW_SK | MAPPY_PSW_HC |",
     "MAPPY_PSW_Z | MAPPY_PSW_HC |",
     "Assertion"),
]

RETAIL_MUTANTS = [
    ("vblank never driven", "src/machine.c",
     "                       mappy_vblank(machine->cycles));",
     "                       1);",
     "Assertion"),
    ("acknowledge after the last byte too", "src/ack.c",
     "if (mappy_ack_unfinished(ack))\n        schedule(ack, completion);",
     "schedule(ack, completion);",
     "Assertion"),
    ("ROM write applied", "src/machine.c",
     "++*ignored;\n",
     "++*ignored;\n"
     "        if (address >= MAPPY_CART_BASE)\n"
     "            bus->machine->cart[address & (MAPPY_CART_SIZE - 1)] = value;\n",
     "Assertion"),
    ("retail port C outputs read as 0", "src/machine.c",
     "(latch & ~inputs & ~control));",
     "(latch & 0u & ~inputs & ~control));",
     "Assertion"),
    ("refused retail load clears the machine", "src/machine.c",
     "return MAPPY_LOAD_FIRMWARE_MISSING;",
     "return (memset(machine, 0, sizeof(*machine)),\n"
     "                MAPPY_LOAD_FIRMWARE_MISSING);",
     "Assertion"),
]


# Each row of the renderer is one rule of docs/video.md; every rule has one.
# The order of the rows follows the drawing: mode, window, clip, glyph, colours
# and the guards that refuse a scene before a pixel is written.
VIDEO_MUTANTS = [
    ("whitelist weakened to a bit test", "src/video.c",
     "if (!mode_supported(mode))",
     "if (!mode_supported(mode) && (mode & 0x02) == 0)",
     "Assertion"),
    ("window x offset off by one", "src/video.c",
     "VISIBLE_X = 24,", "VISIBLE_X = 25,", "Assertion"),
    ("window y offset off by one", "src/video.c",
     "VISIBLE_Y = 23", "VISIBLE_Y = 24", "Assertion"),
    ("clip column limit off by one", "src/video.c",
     "(size_t)(machine->video[CLIP_OFFSET] & 0x0f) * 2;",
     "(size_t)(machine->video[CLIP_OFFSET] & 0x0f) * 2 + 1;", "Assertion"),
    ("clip row limit off by one", "src/video.c",
     "size_t rows = (size_t)(machine->video[CLIP_OFFSET] >> 4);",
     "size_t rows = (size_t)(machine->video[CLIP_OFFSET] >> 4) + 1;",
     "Assertion"),
    ("glyph bit order reversed", "src/video.c",
     "((unsigned)glyph >> (7u - column))", "((unsigned)glyph >> column)",
     "Assertion"),
    ("glyph row order reversed", "src/video.c",
     "size_t row = plane_y % CELL_HEIGHT;",
     "size_t row = CELL_HEIGHT - 1 - plane_y % CELL_HEIGHT;", "Assertion"),
    ("lower eight rows of a text cell left unfilled", "src/video.c",
     "if (row >= GLYPH_ROWS)\n        return colours->background;",
     "if (row >= GLYPH_ROWS)\n        return colours->fill;", "Assertion"),
    ("text foreground and background exchanged", "src/video.c",
     "colours.foreground = (uint8_t)(machine->video[TEXT_COLOR_OFFSET] >> 4);\n"
     "    colours.background = machine->video[TEXT_COLOR_OFFSET] & 0x0f;",
     "colours.foreground = machine->video[TEXT_COLOR_OFFSET] & 0x0f;\n"
     "    colours.background = (uint8_t)"
     "(machine->video[TEXT_COLOR_OFFSET] >> 4);",
     "Assertion"),
    ("text background taken from the fill register", "src/video.c",
     "colours.background = machine->video[TEXT_COLOR_OFFSET] & 0x0f;",
     "colours.background = machine->video[BACKGROUND_OFFSET] & 0x0f;",
     "Assertion"),
    ("fill taken from the high nibble", "src/video.c",
     "colours.fill = machine->video[BACKGROUND_OFFSET] & 0x0f;",
     "colours.fill = (uint8_t)(machine->video[BACKGROUND_OFFSET] >> 4);",
     "Assertion"),
    ("sprite guard removed", "src/video.c",
     "if (sprites_active(machine))",
     "if (sprites_active(machine) && 0)", "Assertion"),
    ("semi guard removed", "src/video.c",
     "if (semi_cells_present(machine, columns, rows))",
     "if (semi_cells_present(machine, columns, rows) && 0)", "Assertion"),
    ("text drawn without a character ROM", "src/video.c",
     "if (text_needed && !machine->chr_present)",
     "if (text_needed && !machine->chr_present && 0)", "Assertion"),
    ("UNSUPPORTED returned after pixels were written", "src/video.c",
     "    if (verdict != MAPPY_RENDER_OK)\n        return verdict;",
     "    if (verdict != MAPPY_RENDER_OK)\n"
     "        return (memset(pixels, 0, MAPPY_SCREEN_PIXELS), verdict);",
     "Assertion"),
]


class Failure(Exception):
    pass


def require(condition, message):
    if not condition:
        raise Failure(message)


def compile_in(tree, arguments, what):
    built = subprocess.run(
        [os.environ.get("CC", "cc"), *FLAGS, "-Isrc", *arguments],
        cwd=tree, capture_output=True, text=True, timeout=120)
    require(built.returncode == 0,
            "%s: does not compile\n%s" % (what, built.stderr))


def core_sources(root):
    """The core list of tools/sources.sh."""
    path = os.path.join(root, "tools", "sources.sh")
    with open(path, encoding="utf-8") as source:
        found = re.search(r"^CORE_SOURCES='([^']+)'$", source.read(), re.M)
    require(found, "no core list in tools/sources.sh")
    return found.group(1).split()


def stand_ins(root, work):
    """Write the retail images of the unmutated fixture; return their paths."""
    fixture = os.path.join(work, "fixture")
    compile_in(root, ["tests/fixture.c", "-o", fixture], "fixture")
    paths = []
    for variant in ("firmware", "cart"):
        paths.append(os.path.join(work, variant + ".bin"))
        with open(paths[-1], "wb") as image:
            subprocess.run([fixture, variant], stdout=image, check=True,
                           timeout=60)
    return paths


def build_and_run(root, work, test, files, sources, arguments, change):
    """Return the finished test process of a copy with one change applied."""
    tree = tempfile.mkdtemp(dir=work)
    shutil.copytree(os.path.join(root, "src"), os.path.join(tree, "src"))
    os.mkdir(os.path.join(tree, "tests"))
    for name in files:
        shutil.copy(os.path.join(root, "tests", name),
                    os.path.join(tree, "tests"))
    if change:
        name, path, old, new = change
        with open(os.path.join(tree, path), encoding="utf-8") as source:
            text = source.read()
        require(text.count(old) == 1,
                "%s: the text to replace matches %d times, not once"
                % (name, text.count(old)))
        with open(os.path.join(tree, path), "w", encoding="utf-8") as source:
            source.write(text.replace(old, new))
    compile_in(tree, ["tests/" + test, *sources, "-o", "mutant-test"],
               change[0] if change else "unchanged " + test)
    return subprocess.run([os.path.join(tree, "mutant-test"), *arguments],
                          cwd=tree, capture_output=True, text=True,
                          timeout=60)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    try:
        with tempfile.TemporaryDirectory(prefix="mappyhour-mutants-") as work:
            targets = [
                ("cpu.c", ["cpu.c"], ["src/cpu.c"], [], CPU_MUTANTS),
                ("retail.c", ["retail.c", "checkpoint.h", "fixture.c"],
                 core_sources(root), stand_ins(root, work), RETAIL_MUTANTS),
                ("video.c", ["video.c"], core_sources(root), [],
                 VIDEO_MUTANTS),
            ]
            killed = 0
            for test, files, sources, arguments, mutants in targets:
                build = (root, work, test, files, sources, arguments)
                control = build_and_run(*build, None)
                require(control.returncode == 0,
                        "the unchanged copy of %s fails" % test)
                for name, path, old, new, expected in mutants:
                    run = build_and_run(*build, (name, path, old, new))
                    require(run.returncode == -signal.SIGABRT,
                            "%s: survived with status %d"
                            % (name, run.returncode))
                    require(expected in run.stderr,
                            "%s: failed without \"%s\"" % (name, expected))
                    killed += 1
    except Failure as failure:
        print("mutants: %s" % failure, file=sys.stderr)
        return 1
    print("mutants ok killed=%d" % killed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
