#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-action-pins.py [--root DIR]

Scans .github/workflows/*.yml for every uses: and classifies its value. A
value is allowed when it is a local ./ reference, a docker:// reference pinned
with @sha256: plus 64 lowercase hex, or owner/repo[/path]@ a full 40 lowercase
hex commit SHA. Anything else, including a tag, a branch, a short SHA or an
uppercase SHA, fails. Prints one fixed line and never a path or exception
text. Exit status 0: PASS; 1: FAIL; 2: the check could not run.
"""

import argparse
import os
import re
import sys

# The fixed prefix and words of the one-line output.
PREFIX = "action-pins: "
PASS = "PASS"
FAIL = "FAIL"
ERROR = "ERROR"

# Every reason an ERROR line can give.
USAGE = "usage"
WORKFLOWS = "workflows"
INTERNAL = "internal"

# Every reason a FAIL line can give.
UNPINNED = "unpinned"

# Bound on each workflow read.
LIMIT = 64 * 1024

# A uses: mapping key at any indentation, with an optional step marker, an
# optional space before the colon and an optionally quoted key.
USES = re.compile(
    r'^(?P<indent>\s*)(?:-\s+)?["\']?uses["\']?\s*:\s*(?P<value>\S.*)$')

# A uses: key at any indentation, with an optional step marker or explicit
# key marker, an optional space before the colon and an optionally quoted key.
# Its value may be absent, a block indicator, or a scalar.
USES_KEY = re.compile(
    r'^(?P<indent>\s*)(?:-\s+|\?\s+)?["\']?uses["\']?\s*:')

# The YAML explicit-key spelling: "? uses" on its own line, with the value on
# the next. An action reference is never valid here, so it fails closed.
EXPLICIT = re.compile(
    r'^(?P<indent>\s*)(?:-\s+)?\?\s*["\']?uses["\']?\s*(?:#.*)?$')

# A block scalar header: a mapping key (optionally after a step marker) whose
# value is | or >, with an optional chomping or indentation indicator and a
# trailing comment. The pattern deliberately accepts a leading comment marker,
# so the comment guard in outside_blocks is what keeps a commented header from
# opening a block.
BLOCK = re.compile(
    r'^(?P<indent>\s*)(?:-\s+)?(?:#\s*)?[^:\s][^:]*:\s*[|>][+-]?\d?\s*(?:#.*)?$')

# owner/repo[/path]@<40 lowercase hex>.
PINNED = re.compile(r"^[^@\s]+@[0-9a-f]{40}$")

# docker://<reference>@sha256:<64 lowercase hex>.
DOCKER = re.compile(r"^docker://[^@\s]+@sha256:[0-9a-f]{64}$")


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


def checkout():
    """The checkout that holds this script, whose .github/ is read."""
    return os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def read(path):
    """The bounded UTF-8 text of a workflow file."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(LIMIT + 1)
    except OSError:
        raise Stop(WORKFLOWS)
    if len(data) > LIMIT:
        raise Stop(WORKFLOWS)
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Stop(WORKFLOWS)


def workflows(root):
    """Every workflow file under .github/workflows/, sorted by name."""
    directory = os.path.join(root, ".github", "workflows")
    try:
        names = sorted(name for name in os.listdir(directory)
                       if name.endswith((".yml", ".yaml")))
    except OSError:
        raise Stop(WORKFLOWS)
    if not names:
        raise Stop(WORKFLOWS)
    return [(name, os.path.join(directory, name)) for name in names]


def outside_blocks(text):
    """The lines that are neither a block scalar header nor inside its body."""
    block = None
    for line in text.splitlines():
        if block is not None:
            if not line.strip():
                continue
            if len(line) - len(line.lstrip()) > block:
                continue
            block = None
        if line.lstrip().startswith("#"):
            continue
        # A uses: key is always yielded, even when its value is a block
        # indicator or absent: an action reference cannot be a block scalar,
        # so the classifier must see and refuse it.
        if USES_KEY.match(line):
            yield line
            continue
        header = BLOCK.match(line)
        if header:
            block = len(header.group("indent"))
            continue
        yield line


def value(line):
    """The classified uses value on a line, or None when the line is not one."""
    match = USES.match(line)
    if not match:
        return None
    text = match.group("value").split(" #", 1)[0].rstrip()
    if len(text) >= 2 and text[0] in ("'", '"') and text[-1] == text[0]:
        text = text[1:-1]
    return text


def check(root):
    """The one-line result and exit status for every uses: under root."""
    names = workflows(root)
    uses = pinned = local = 0
    for name, path in names:
        for line in outside_blocks(read(path)):
            if EXPLICIT.match(line):
                return 1, "FAIL reason=%s workflow=%s uses=%s" % (
                    UNPINNED, name, "explicit")
            if not USES_KEY.match(line):
                continue
            item = value(line)
            if not item:
                return 1, "FAIL reason=%s workflow=%s uses=%s" % (
                    UNPINNED, name, "empty")
            uses += 1
            if item.startswith("./"):
                local += 1
            elif item.startswith("docker://"):
                if not DOCKER.match(item):
                    return 1, "FAIL reason=%s workflow=%s uses=%s" % (
                        UNPINNED, name, item)
                pinned += 1
            elif PINNED.match(item):
                pinned += 1
            else:
                return 1, "FAIL reason=%s workflow=%s uses=%s" % (
                    UNPINNED, name, item)
    return 0, "PASS workflows=%d uses=%d pinned=%d local=%d" % (
        len(names), uses, pinned, local)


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
