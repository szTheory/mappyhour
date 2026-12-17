# SPDX-License-Identifier: Apache-2.0
"""Negative controls of tests/cpu.c.

Each mutant is one textual substitution in a temporary copy of the sources. It
must match exactly once and compile, and the test must then die on an
assertion. The unchanged copy must pass first.

usage: python3 -I tests/mutants.py
"""
import os
import shutil
import signal
import subprocess
import sys
import tempfile

FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion",
         "-Werror"]

# Name, file, text to replace, replacement, text the failure must print.
MUTANTS = [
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


class Failure(Exception):
    pass


def require(condition, message):
    if not condition:
        raise Failure(message)


def build_and_run(root, work, change):
    """Return the finished test process of a copy with one change applied."""
    tree = tempfile.mkdtemp(dir=work)
    shutil.copytree(os.path.join(root, "src"), os.path.join(tree, "src"))
    os.mkdir(os.path.join(tree, "tests"))
    shutil.copy(os.path.join(root, "tests", "cpu.c"),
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
    built = subprocess.run(
        [os.environ.get("CC", "cc"), *FLAGS, "-Isrc", "tests/cpu.c",
         "src/cpu.c", "-o", "cpu-test"],
        cwd=tree, capture_output=True, text=True, timeout=120)
    require(built.returncode == 0,
            "%s: does not compile\n%s"
            % (change[0] if change else "unchanged copy", built.stderr))
    return subprocess.run([os.path.join(tree, "cpu-test")], cwd=tree,
                          capture_output=True, text=True, timeout=60)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    try:
        with tempfile.TemporaryDirectory(prefix="mappyhour-mutants-") as work:
            control = build_and_run(root, work, None)
            require(control.returncode == 0, "the unchanged copy fails")
            for name, path, old, new, expected in MUTANTS:
                run = build_and_run(root, work, (name, path, old, new))
                require(run.returncode == -signal.SIGABRT,
                        "%s: survived with status %d" % (name, run.returncode))
                require(expected in run.stderr,
                        "%s: failed without \"%s\"" % (name, expected))
    except Failure as failure:
        print("mutants: %s" % failure, file=sys.stderr)
        return 1
    print("mutants ok killed=%d" % len(MUTANTS))
    return 0


if __name__ == "__main__":
    sys.exit(main())
