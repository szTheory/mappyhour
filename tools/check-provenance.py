#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-provenance.py [--root DIR]

Scans the files git tracks under DIR for the shapes of known ROM-derived sound
tables. It is a structural denylist, not a value match: it embeds no table value
and no digest, so the check cannot become part of the problem it guards against.
It refuses a C initializer with eight rows of exactly 32 numeric values (the
shape of MAME's removed high-level wavetables), eight rows of exactly 256
numeric values (the shape of eSCV's timbre table), and an array definition named
WAVEFORMS, noise_tbl or timbre_table. Comments and string literals are stripped
before the rules run.

A Markdown file is scanned only inside its fenced code blocks, so a prose
mention of a table name is ignored; a table inside a fenced block is refused,
so a copied table cannot hide behind a code fence. Each tracked file is read up
to a fixed bound; a longer file is scanned up to the bound.

Prints one fixed line and never a path, a table value or exception text. The
file number in a FAIL line is an index into the sorted file list, not a path.
Exit status 0: PASS; 1: FAIL; 2: the check could not run.
"""

import argparse
import os
import re
import subprocess
import sys

# The fixed prefix and words of the one-line output.
PREFIX = "provenance: "
PASS = "PASS"
FAIL = "FAIL"
ERROR = "ERROR"

# Every reason an ERROR line can give.
USAGE = "usage"
INTERNAL = "internal"

# Every reason a FAIL line can give.
WAVETABLE = "wavetable-shape"
TIMBRE = "timbre-table-shape"
TABLE_NAME = "table-name"

# The known denied shapes and the known denied definition names.
ROWS = 8
WIDE = 32
WIDER = 256
NAMES = re.compile(
    r"\b(?:WAVEFORMS|noise_tbl|timbre_table)\s*(?:\[[^\]]*\]\s*)+=")

# A single numeric initializer element: decimal or hexadecimal, with an
# optional integer suffix. It matches no table value; it only recognizes that a
# token is a number.
NUMBER = re.compile(r"\A(?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*\Z")

# Bound on each file read.
LIMIT = 64 * 1024

# The extensions scanned as C and as Markdown.
C_SUFFIXES = (".c", ".h")
MD_SUFFIXES = (".md", ".markdown")


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


def checkout():
    """The checkout that holds this script, whose tracked files are read."""
    return os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def environment():
    """The environment git runs in, with any overriding variables removed."""
    env = dict(os.environ)
    for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE",
                 "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR"):
        env.pop(name, None)
    env["GIT_CONFIG_NOSYSTEM"] = "1"
    env["GIT_CONFIG_GLOBAL"] = os.devnull
    return env


def tracked(root):
    """Every file git tracks under root, in git's sorted order."""
    try:
        done = subprocess.run(["git", "-C", root, "ls-files", "-z"],
                              cwd=root, env=environment(), timeout=60,
                              stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError):
        raise Stop(INTERNAL)
    if done.returncode != 0:
        raise Stop(INTERNAL)
    names = [name for name in done.stdout.decode("utf-8", "ignore").split("\0")
             if name]
    return sorted(names)


def read(path):
    """The bounded UTF-8 text of a tracked file."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(LIMIT)
    except OSError:
        raise Stop(INTERNAL)
    return data.decode("utf-8", "ignore")


def strip(text):
    """The C text with comments and string literals blanked."""
    out = []
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == "/" and index + 1 < length and text[index + 1] == "/":
            while index < length and text[index] != "\n":
                index += 1
        elif char == "/" and index + 1 < length and text[index + 1] == "*":
            index += 2
            while index + 1 < length and not (
                    text[index] == "*" and text[index + 1] == "/"):
                index += 1
            index += 2
        elif char in ("'", '"'):
            quote = char
            index += 1
            while index < length:
                if text[index] == "\\":
                    index += 2
                    continue
                if text[index] == quote:
                    index += 1
                    break
                index += 1
            out.append(" ")
        else:
            out.append(char)
            index += 1
    return "".join(out)


def fenced(text):
    """The text inside Markdown fenced code blocks, joined."""
    blocks = []
    inside = False
    marker = None
    for line in text.splitlines():
        stripped = line.lstrip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            if not inside:
                inside = True
                marker = stripped[:3]
                blocks.append([])
            elif stripped.startswith(marker):
                inside = False
            continue
        if inside and blocks:
            blocks[-1].append(line)
    return "\n".join("\n".join(block) for block in blocks)


def groups(text):
    """Every brace group body in the text, innermost first."""
    stack = []
    for index, char in enumerate(text):
        if char == "{":
            stack.append(index)
        elif char == "}" and stack:
            start = stack.pop()
            yield text[start + 1:index]


def elements(body):
    """The top-level comma-separated elements of a brace body."""
    items = []
    depth = 0
    current = []
    for char in body:
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
        if char == "," and depth == 0:
            items.append("".join(current).strip())
            current = []
            continue
        current.append(char)
    tail = "".join(current).strip()
    if tail:
        items.append(tail)
    return items


def count(row):
    """The number of numeric values in a brace row, or -1 when it is not one."""
    row = row.strip()
    if not (row.startswith("{") and row.endswith("}")):
        return -1
    values = [value.strip() for value in row[1:-1].split(",")]
    values = [value for value in values if value]
    if not values or any(not NUMBER.match(value) for value in values):
        return -1
    return len(values)


def shape(body):
    """The denied shape of a brace body, or None when it is not denied."""
    rows = elements(body)
    if len(rows) != ROWS:
        return None
    counts = [count(row) for row in rows]
    if all(width == WIDE for width in counts):
        return WAVETABLE
    if all(width == WIDER for width in counts):
        return TIMBRE
    return None


def refused(text):
    """The first denied reason in stripped C text, or None."""
    if NAMES.search(text):
        return TABLE_NAME
    for body in groups(text):
        denied = shape(body)
        if denied:
            return denied
    return None


def check(root):
    """The one-line result and exit status for the tracked files under root."""
    names = tracked(root)
    for index, name in enumerate(names, 1):
        suffix = os.path.splitext(name)[1].lower()
        if suffix in C_SUFFIXES:
            text = strip(read(os.path.join(root, name)))
        elif suffix in MD_SUFFIXES:
            text = strip(fenced(read(os.path.join(root, name))))
        else:
            continue
        denied = refused(text)
        if denied:
            return 1, "FAIL reason=%s file=#%d" % (denied, index)
    return 0, "PASS files=%d" % len(names)


def run(arguments):
    parser = Arguments(add_help=False, allow_abbrev=False)
    parser.add_argument("--root")
    parsed = parser.parse_args(arguments)
    root = os.path.abspath(parsed.root) if parsed.root else checkout()
    return check(root)


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = run(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR reason=%s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR reason=%s" % INTERNAL
    print(PREFIX + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
