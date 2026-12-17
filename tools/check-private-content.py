#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-private-content.py --history OID... [--private DIR]

Looks for content of the private files (default: .local/owner of this
checkout) in everything reachable from the given objects. Prints one fixed
line and never a private name, private bytes or a path. Exit status 0: no
match, or nothing to compare (SKIPPED); 1: a match; 2: the check could not run.
"""

import argparse
import os
import stat
import subprocess
import sys
import tempfile

# A copy is found when it holds WINDOW verbatim bytes of a private file, or all
# of a private file of at least SHORTEST bytes.
WINDOW = 32
SHORTEST = 16
LIMIT = 64 * 1024 * 1024

# Every reason an ERROR line can give.
USAGE = "usage"
GIT = "git failed"
SHALLOW = "shallow repository"
OBJECT = "bad object id"
UNREADABLE = "private input unreadable"
TOO_LARGE = "private input too large"
INTERNAL = "internal error"


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


def informative(window):
    """False for fills and ramps, which authored fixtures also hold."""
    if len(set(window)) < 8:
        return False
    return len({(b - a) & 0xFF for a, b in zip(window, window[1:])}) >= 4


class Private:
    """What to look for. Files are known by number only."""

    def __init__(self):
        self.windows = {}
        self.short = {}
        self.files = 0
        self.unchecked = 0

    def add(self, data, number):
        """Index data of file number; false when none of it can be checked."""
        found = False
        if SHORTEST <= len(data) < WINDOW:
            if informative(data):
                self.short.setdefault(data, number)
                found = True
        for offset in range(len(data) - WINDOW + 1):
            window = data[offset:offset + WINDOW]
            if informative(window):
                self.windows.setdefault(window, number)
                found = True
        return found

    def count(self):
        return len(self.windows) + len(self.short)

    def find(self, data):
        """The first (offset, file number) held in data, or None."""
        best = None
        if self.windows:
            lookup = self.windows.get
            for offset in range(len(data) - WINDOW + 1):
                number = lookup(data[offset:offset + WINDOW])
                if number is not None:
                    best = (offset, number)
                    break
        for content, number in self.short.items():
            offset = data.find(content)
            if offset >= 0 and (best is None or offset < best[0]):
                best = (offset, number)
        return best


def private_paths(top):
    """Every file under top, following links."""
    def fail(error):
        raise Stop(UNREADABLE)

    try:
        if not stat.S_ISDIR(os.stat(top).st_mode):
            raise Stop(UNREADABLE)
    except FileNotFoundError:
        if os.path.islink(top):
            raise Stop(UNREADABLE)
        return []
    except OSError:
        raise Stop(UNREADABLE)

    paths = []
    seen = set()
    for directory, names, files in os.walk(top, onerror=fail,
                                           followlinks=True):
        real = os.path.realpath(directory)
        if real in seen:
            names[:] = []
            continue
        seen.add(real)
        names.sort()
        paths.extend(os.path.join(directory, name)
                     for name in files if name != ".DS_Store")
    return sorted(paths)


def read_private(top):
    private = Private()
    total = 0
    for path in private_paths(top):
        try:
            # A pipe or device could block or never end.
            if not stat.S_ISREG(os.stat(path).st_mode):
                raise Stop(UNREADABLE)
            with open(path, "rb") as stream:
                data = stream.read(LIMIT - total + 1)
        except OSError:
            raise Stop(UNREADABLE)
        total += len(data)
        if total > LIMIT:
            raise Stop(TOO_LARGE)
        private.files += 1
        if not private.add(data, private.files):
            private.unchecked += 1
    return private


def git_environment():
    return dict(os.environ, GIT_NO_REPLACE_OBJECTS="1")


def git(*arguments, reason=GIT):
    try:
        done = subprocess.run(["git", *arguments], env=git_environment(),
                              stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL)
    except OSError:
        raise Stop(GIT)
    if done.returncode != 0:
        raise Stop(reason)
    return done.stdout


def history_objects(revisions):
    """(object id, content) of everything reachable from the revisions."""
    if git("rev-parse", "--is-shallow-repository").strip() != b"false":
        raise Stop(SHALLOW)
    tips = [git("rev-parse", "--verify", "--quiet", "--end-of-options",
                revision + "^{object}", reason=OBJECT).strip().decode()
            for revision in revisions]
    listed = git("rev-list", "--objects", *tips, "--")
    wanted = [line.split(b" ", 1)[0] for line in listed.splitlines()]
    with tempfile.TemporaryFile() as request:
        request.write(b"".join(name + b"\n" for name in wanted))
        request.seek(0)
        try:
            child = subprocess.Popen(["git", "cat-file", "--batch"],
                                     env=git_environment(), stdin=request,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL)
        except OSError:
            raise Stop(GIT)
        with child:
            for name in wanted:
                header = child.stdout.readline().split()
                if len(header) != 3 or header[0] != name:
                    child.kill()
                    raise Stop(GIT)
                size = int(header[2])
                data = child.stdout.read(size)
                if len(data) != size or child.stdout.read(1) != b"\n":
                    child.kill()
                    raise Stop(GIT)
                yield name.decode(), data
        if child.returncode != 0:
            raise Stop(GIT)


def check_history(revisions, private):
    objects = 0
    for name, data in history_objects(revisions):
        objects += 1
        found = private.find(data)
        if found:
            return 1, "FAIL object=%s offset=%d private-file=#%d" % (
                name, found[0], found[1])
    return 0, "PASS objects=%d windows=%d files=%d unchecked=%d" % (
        objects, private.count(), private.files, private.unchecked)


def private_directory():
    top = git("rev-parse", "--show-toplevel")
    return os.path.join(os.fsdecode(top.rstrip(b"\n")), ".local", "owner")


def check(argv):
    parser = Arguments(add_help=False, allow_abbrev=False)
    parser.add_argument("--history", nargs="+", required=True)
    parser.add_argument("--private")
    arguments = parser.parse_args(argv)
    top = arguments.private
    private = read_private(private_directory() if top is None else top)
    if private.files == 0:
        return 0, "SKIPPED (no private files)"
    if private.count() == 0:
        return 0, "SKIPPED (nothing checkable) files=%d" % private.files
    return check_history(arguments.history, private)


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = check(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR %s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR %s" % INTERNAL
    print("private-content: " + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
