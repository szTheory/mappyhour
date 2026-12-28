#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-action-pins.py [--root DIR]

Scans .github/workflows/*.yml for every uses: and classifies its value. Each
workflow is read through the vendored fail-closed reader beside this script, so
a construct it cannot model is refused with ERROR reason=flow, anchor, alias,
tag, duplicate, documents or input rather than half-parsed. A value is allowed
when it is a local ./ reference, a docker:// reference pinned with @sha256: plus
64 lowercase hex, or owner/repo[/path]@ a full 40 lowercase hex commit SHA.
Anything else, including a tag, a branch, a short SHA or an uppercase SHA,
fails. Prints one fixed line and never a path or exception text. Exit status 0:
PASS; 1: FAIL; 2: the check could not run.
"""

import argparse
import importlib.util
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

# The vendored reader's refusals, each mapped to the same ERROR reason word.
FLOW = "flow"
ANCHOR = "anchor"
ALIAS = "alias"
TAG = "tag"
DUPLICATE = "duplicate"
DOCUMENTS = "documents"
INPUT = "input"
REFUSALS = (FLOW, ANCHOR, ALIAS, TAG, DUPLICATE, DOCUMENTS, INPUT)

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


READER = None


def reader():
    """The vendored YAML-subset reader beside this script.

    A plain import cannot work: python3 -I removes the script directory from
    sys.path and the hyphenated name is not importable.
    """
    global READER
    if READER is None:
        path = os.path.join(os.path.dirname(os.path.realpath(__file__)),
                            "yaml-subset.py")
        spec = importlib.util.spec_from_file_location("yaml_subset", path)
        if spec is None or spec.loader is None:
            raise Stop(INTERNAL)
        module = importlib.util.module_from_spec(spec)
        try:
            spec.loader.exec_module(module)
        except BaseException:
            raise Stop(INTERNAL)
        READER = module
    return READER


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
    module = reader()
    uses = pinned = local = 0
    for name, path in names:
        try:
            modelled = module.lines(read(path))
        except module.Refused as refused:
            word = refused.args[0]
            if word not in REFUSALS:
                raise Stop(INTERNAL)
            return 2, "ERROR reason=%s" % word
        for line in modelled:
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
