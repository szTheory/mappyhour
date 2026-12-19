# SPDX-License-Identifier: Apache-2.0
"""usage: package_gate.py

Plants ES-DE entry defects against tests/package_instructions.py: a broken
command, malformed XML, a wrong extension set, a changed quit-fragment key and
a missing README fixed word. It shows these planted cases are refused, not that
every way an entry can be wrong would be.
"""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
INSTRUCTIONS = os.path.join(ROOT, "tests", "package_instructions.py")

# The shipped files the stand-in package root carries.
SOURCES = (
    ("README.txt", "packaging/README.txt"),
    ("info/mappyhour_libretro.info", "src/mappyhour_libretro.info"),
    ("es-de/es_systems.xml", "packaging/es_systems.xml"),
    ("cores/mappyhour-quit.cfg", "packaging/mappyhour-quit.cfg"),
)
# Empty stand-ins for the package's remaining payload entries.
EMPTY = ("LICENSE", "THIRD-PARTY-NOTICES.txt", "content/diag.mhd",
         "cores/mappyhour_libretro.so")

# One exact replacement per case, and the token the gate must name.
DEFECTS = (
    ("broken command", "es-de/es_systems.xml",
     '-L "%CORE_RETROARCH%/mappyhour_libretro.so"',
     '-L "%CORE_RETROARCH%/wrong.so"', "wrong.so"),
    ("malformed XML", "es-de/es_systems.xml", "</systemList>",
     "</systemLists>", "ParseError"),
    ("wrong extension set", "es-de/es_systems.xml",
     "<extension>.mhd .bin .0</extension>", "<extension>.mhd</extension>",
     "extension"),
    ("changed quit key", "cores/mappyhour-quit.cfg",
     'input_exit_emulator_btn = "7"', 'input_exit_emulator_btn = "8"',
     "fragment"),
    ("missing README word", "README.txt", "View+Menu", "View + Menu",
     "README does not say"),
)


def run(root, work):
    """Run the instructions gate on a package root and capture its output."""
    module = os.path.join(work, "mappyhour_libretro.so")
    fixture = os.path.join(work, "diag.mhd")
    for path in (module, fixture):
        if not os.path.exists(path):
            with open(path, "wb"):
                pass
    return subprocess.run(
        [sys.executable, "-I", INSTRUCTIONS, module, fixture, root],
        cwd=ROOT, timeout=30, stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def package_root(work):
    """A stand-in extracted package, built from the shipped files."""
    root = os.path.join(work, "package")
    for name, source in SOURCES:
        target = os.path.join(root, name)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copy(os.path.join(ROOT, source), target)
    for name in EMPTY:
        target = os.path.join(root, name)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(target, "wb"):
            pass
    return root


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-gate-") as temporary:
        work = os.path.realpath(temporary)
        root = package_root(work)

        # The unchanged package passes first, so a broken gate cannot count.
        control = run(root, work)
        assert control.returncode == 0, "the unchanged package fails"
        assert b"package archive ok" in control.stdout, (
            "the unchanged package did not reach its end")
        cases = 1

        for name, path, old, new, token in DEFECTS:
            tree = os.path.join(work, name.replace(" ", "-"))
            shutil.copytree(root, tree)
            target = os.path.join(tree, path)
            with open(target, encoding="utf-8") as stream:
                text = stream.read()
            assert text.count(old) == 1, "%s: the planted text is not there" % name
            with open(target, "w", encoding="utf-8") as stream:
                stream.write(text.replace(old, new))
            done = run(tree, work)
            assert done.returncode != 0, "%s: the gate passed" % name
            assert token.encode() in done.stderr, (
                "%s: the gate did not name its reason" % name)
            cases += 1

        print("package gate ok cases=%d" % cases)


if __name__ == "__main__":
    main()
