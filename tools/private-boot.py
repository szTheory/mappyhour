# SPDX-License-Identifier: Apache-2.0
"""usage: private-boot.py [--root DIR]

Boots the owner's firmware and cartridge on the MappyHour machine, headless and
bounded, and prints fixed names and integers only. DIR is the repository's
.local directory by default. Inputs are read from DIR/owner and nothing is
written under DIR.

Exit status: 0 PASS or SKIPPED, 1 FAIL, 2 ERROR or usage.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)

FIRMWARE = "upd7801g.s01"
CHARACTER_ROM = "epochtv.chr.s02"
FIRMWARE_SIZE = 4096
CHARACTER_SIZE = 1024
CART_SIZE = 8192

BUILD_BOUND = 300  # wall seconds
RUN_BOUND = 300

FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion",
         "-Werror", "-O2", "-Isrc"]


class Stop(Exception):
    """Ends the run with one status line made of fixed words."""

    def __init__(self, kind, reason):
        super().__init__(kind, reason)
        self.line = "private-boot: %s reason=%s" % (kind, reason)
        self.status = {"SKIPPED": 0, "FAIL": 1, "ERROR": 2}[kind]


def find_inputs(owner):
    """The firmware, the character ROM or "-", and the one cartridge."""
    roms = os.path.join(owner, "roms", "scv")
    carts = os.path.join(owner, "cart")
    names = []
    if os.path.isdir(carts):
        # Finder leaves dot files behind.
        names = [name for name in os.listdir(carts)
                 if not name.startswith(".")
                 and os.path.isfile(os.path.join(carts, name))]
    firmware = os.path.join(roms, FIRMWARE)
    if not names or not os.path.isfile(firmware):
        raise Stop("SKIPPED", "no-files")
    if len(names) != 1:
        raise Stop("SKIPPED", "cartridge-count")
    cart = os.path.join(carts, names[0])
    sizes = [(firmware, FIRMWARE_SIZE), (cart, CART_SIZE)]
    characters = os.path.join(roms, CHARACTER_ROM)
    if os.path.isfile(characters):
        sizes.append((characters, CHARACTER_SIZE))
    elif os.path.lexists(characters):
        raise Stop("ERROR", "character-rom")
    else:
        characters = "-"
    if any(os.path.getsize(path) != size for path, size in sizes):
        raise Stop("FAIL", "wrong-size")
    return firmware, characters, cart


def core_sources():
    """The core list of tools/sources.sh."""
    with open(os.path.join(TOOLS, "sources.sh"), encoding="utf-8") as source:
        return re.search(r"^CORE_SOURCES='([^']+)'$", source.read(),
                         re.M).group(1).split()


def build(binary, source="tools/boot-run.c"):
    command = [os.environ.get("CC", "cc"), *FLAGS, source,
               *core_sources(), "-o", binary]
    # Compiler output names paths, so it is never echoed.
    try:
        status = subprocess.run(
            command, cwd=ROOT, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            timeout=BUILD_BOUND).returncode
    except (OSError, subprocess.TimeoutExpired):
        status = None
    if status != 0:
        raise Stop("ERROR", "build")


def report(root):
    """The boot's exit status and the lines it prints."""
    inputs = find_inputs(os.path.join(root, "owner"))
    with tempfile.TemporaryDirectory(prefix="mappyhour-boot-") as work:
        binary = os.path.join(work, "boot-run")
        build(binary)
        try:
            result = subprocess.run(
                [binary, *inputs], cwd=work, stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                timeout=RUN_BOUND)
        except subprocess.TimeoutExpired:
            raise Stop("ERROR", "timeout")
    if result.returncode not in (0, 1):
        raise Stop("ERROR", "run")
    return result.returncode, result.stdout.decode("ascii")


def run(root):
    status, text = report(root)
    sys.stdout.write(text)
    return status


class Parser(argparse.ArgumentParser):
    def error(self, message):
        # The message would repeat an argument, which may be a path.
        self.exit(2, "usage: private-boot.py [--root DIR]\n")


def main():
    parser = Parser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=os.path.join(ROOT, ".local"))
    root = os.path.abspath(parser.parse_args().root)
    try:
        return run(root)
    except Stop as stop:
        print(stop.line)
        return stop.status
    except (Exception, KeyboardInterrupt):
        # A traceback would show paths.
        print(Stop("ERROR", "internal").line)
        return 2


if __name__ == "__main__":
    sys.exit(main())
