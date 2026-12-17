#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-private-content.py (--history OID... | --package ARCHIVE)
                                [--private DIR]

Looks for content of the private files (default: .local/owner of this
checkout) in everything reachable from the given objects, or in a release
archive and its members. Prints one fixed line and never a private name,
private bytes or a path. An offset counts bytes of the object or member, or of
the bytes decoded from hex text in it. Exit status 0: no match, or nothing to
compare (SKIPPED); 1: a match; 2: the check could not run.
"""

import argparse
import bz2
import io
import lzma
import os
import re
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile
import zlib

# A copy is found when it holds WINDOW verbatim bytes of a private file, or all
# of a private file of at least SHORTEST bytes.
WINDOW = 32
SHORTEST = 16
# Bytes read and expanded, and layers of containers, per side.
LIMIT = 64 * 1024 * 1024
DEPTH = 3

# Every reason an ERROR line can give.
USAGE = "usage"
GIT = "git failed"
SHALLOW = "shallow repository"
OBJECT = "bad object id"
UNREADABLE = "private input unreadable"
TOO_LARGE = "private input too large"
UNSUPPORTED = "private input unsupported"
PACKAGE = "package unreadable"
PACKAGE_LARGE = "package too deep or large"
INTERNAL = "internal error"


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


CORRUPT, FOREIGN, LARGE = "corrupt", "foreign", "large"
PRIVATE_REASONS = {CORRUPT: UNREADABLE, FOREIGN: UNSUPPORTED,
                   LARGE: TOO_LARGE}
PACKAGE_REASONS = {CORRUPT: PACKAGE, FOREIGN: PACKAGE, LARGE: PACKAGE_LARGE}


class Refused(Exception):
    """A container that cannot be expanded in full."""


def container(data):
    """The compression or archive format data starts as, or None."""
    if data.startswith(b"\x1f\x8b\x08"):
        return "gzip"
    if data.startswith((b"PK\x03\x04", b"PK\x05\x06", b"PK\x07\x08")):
        return "zip"
    if (data.startswith(b"BZh") and
            data[4:10] in (b"1AY&SY", b"\x17rE8P\x90")):
        return "bz2"
    if data.startswith(b"\xfd7zXZ\x00"):
        return "xz"
    if len(data) >= 512 and data[257:263] in (b"ustar\x00", b"ustar "):
        return "tar"
    if data.startswith((b"7z\xbc\xaf\x27\x1c", b"Rar!\x1a\x07",
                        b"\x28\xb5\x2f\xfd")):
        return "foreign"
    return None


DECOMPRESSORS = {
    "gzip": lambda: zlib.decompressobj(31),
    "bz2": bz2.BZ2Decompressor,
    "xz": lambda: lzma.LZMADecompressor(lzma.FORMAT_XZ, memlimit=4 * LIMIT),
}


class Budget:
    def __init__(self):
        self.left = LIMIT

    def spend(self, length):
        if length > self.left:
            raise Refused(LARGE)
        self.left -= length


def inflate(data, form, budget):
    parts = []
    while data:
        stream = DECOMPRESSORS[form]()
        part = stream.decompress(data, budget.left + 1)
        budget.spend(len(part))
        if not stream.eof:
            raise Refused(CORRUPT)
        parts.append(part)
        data = stream.unused_data.lstrip(b"\x00")
    return b"".join(parts)


def unpack(data, form, budget):
    """(content, is a named member) for one layer, without writing files."""
    if form in DECOMPRESSORS:
        return [(inflate(data, form, budget), False)]
    found = []
    if form == "zip":
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            for entry in archive.infolist():
                if entry.flag_bits & 1:
                    raise Refused(FOREIGN)
                with archive.open(entry) as stream:
                    content = stream.read(budget.left + 1)
                budget.spend(len(content))
                found.append((content, True))
        return found
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as archive:
        for entry in archive:
            if not entry.isreg():
                continue
            content = archive.extractfile(entry).read(budget.left + 1)
            budget.spend(len(content))
            if len(content) != entry.size:
                raise Refused(CORRUPT)
            found.append((content, True))
        # tarfile stops silently at a damaged header.
        if data[archive.offset:].strip(b"\x00"):
            raise Refused(CORRUPT)
    return found


def expand(data, budget, members, depth=0, number=0):
    """(content, member number) for data and all it holds, innermost first.
    members counts the named members met so far."""
    form = container(data)
    if form is None:
        yield data, number
        return
    if form == "foreign":
        raise Refused(FOREIGN)
    if depth == DEPTH:
        raise Refused(LARGE)
    try:
        inner = unpack(data, form, budget)
    except (Refused, MemoryError):
        raise
    except Exception:
        # The libraries raise many types on damaged input.
        raise Refused(CORRUPT)
    for content, named in inner:
        if named:
            members[0] += 1
        yield from expand(content, budget, members, depth + 1,
                          members[0] if named else number)
    yield data, number


# A dump's offset column: with a colon, or as hexdump writes it.
COLON_OFFSET = re.compile(rb"\s*(?:0[xX])?[0-9A-Fa-f]{4,16}:")
# No dump groups its data in six or seven digits; eight it may, so an
# eight-digit column counts only before two spaces or at the end of a line.
BARE_OFFSET = re.compile(
    rb"\s*(?:[0-9A-Fa-f]{6,7}(?=\s|$)|[0-9A-Fa-f]{8}(?=  |\r?$))")
SPACED_PAIRS = re.compile(rb"\s*[0-9A-Fa-f]{2}(?:\s+[0-9A-Fa-f]{2})*\s*")
PREFIXED = re.compile(rb"(?:0|\\)[xX]([0-9A-Fa-f]+)")
HEX_RUN = re.compile(rb"[0-9A-Fa-f]{32,}")
# What notes and source files put around bytes.
QUOTE = re.compile(rb"\s*(?:>\s*)+")
COMMENT = re.compile(rb"/\*.*?(?:\*/|$)|//.*|;.*")
DIRECTIVE = re.compile(rb"\s*(?:\.?byte|\.?db|defb|dc\.b)(?=\s)", re.IGNORECASE)
# $0A, 0Ah and 0AAh.
ASSEMBLER = re.compile(rb"\$([0-9A-Fa-f]{1,2})(?![0-9A-Za-z])|"
                       rb"(?<![0-9A-Za-z])0?([0-9A-Fa-f]{1,2})[hH](?![0-9A-Za-z])")
# An offset column of any usual width: a byte follows it.
FIRST_COLUMN = re.compile(
    rb"\s*(?:0[xX])?[0-9A-Fa-f]{4,8}[ \t]+"
    rb"(?=(?:0[xX])?[0-9A-Fa-f]{2}(?![0-9A-Fa-f]))")


def bare_hex(line):
    match = COLON_OFFSET.match(line)
    if match:
        line = line[match.end():].lstrip()
        head, gap, tail = line.partition(b"  ")
        # xxd puts its text column after two spaces.
        if gap and not SPACED_PAIRS.fullmatch(tail):
            line = head
        return line
    match = BARE_OFFSET.match(line)
    if match:
        return line[match.end():].partition(b"|")[0]
    return line


def plain_hex(line):
    """bare_hex, on a line without its markup."""
    quote = QUOTE.match(line)
    if quote:
        line = line[quote.end():]
    line = COMMENT.sub(b" ", line)
    directive = DIRECTIVE.match(line)
    if directive:
        line = line[directive.end():]
    offset = FIRST_COLUMN.match(line)
    if offset:
        line = line[offset.end():].partition(b"|")[0]
    else:
        line = bare_hex(line)
    line = ASSEMBLER.sub(lambda m: (m[1] or m[2]).rjust(2, b"0"), line)
    # The space keeps a 0x literal at the end apart from the next line's.
    return line.replace(b":", b"") + b" "


def decoded(data):
    """The bytes of each long hex run in text, at both digit alignments."""
    lines = data.split(b"\n")
    seen = set()
    # Stripping offsets and markup is guesswork, so the text is also read
    # without it: a wrong guess only adds candidates.
    for strip in (bare_hex, None, plain_hex):
        text = b"".join(map(strip, lines) if strip else lines)
        text = PREFIXED.sub(
            lambda m: m[1] if len(m[1]) > 1 else b"0" + m[1], text)
        text = text.translate(None, b",\"'\\ \t\r\n\v\f")
        if text in seen:
            continue
        seen.add(text)
        for run in HEX_RUN.finditer(text):
            for start in (0, 1):
                digits = run[0][start:]
                yield bytes.fromhex(digits[:len(digits) & ~1].decode())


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

    def find_in_text(self, data):
        """find, on data as it is and then on the hex it spells."""
        found = self.find(data)
        if found:
            return found
        for content in decoded(data):
            found = self.find(content)
            if found:
                return found
        return None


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
    budget = Budget()
    for path in private_paths(top):
        try:
            # A pipe or device could block or never end.
            if not stat.S_ISREG(os.stat(path).st_mode):
                raise Stop(UNREADABLE)
            with open(path, "rb") as stream:
                data = stream.read(budget.left + 1)
        except OSError:
            raise Stop(UNREADABLE)
        private.files += 1
        checkable = False
        try:
            budget.spend(len(data))
            for content, _ in expand(data, budget, [0]):
                # A tar stream's headers are not private; its members are.
                if content is data or container(content) != "tar":
                    checkable |= private.add(content, private.files)
        except Refused as refused:
            raise Stop(PRIVATE_REASONS[refused.args[0]])
        if not checkable:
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
        # Archives are refused by type, not read.
        if container(data) or any(map(container, decoded(data))):
            return 1, "FAIL object=%s reason=archive" % name
        found = private.find_in_text(data)
        if found:
            return 1, "FAIL object=%s offset=%d private-file=#%d" % (
                name, found[0], found[1])
    return 0, "PASS objects=%d windows=%d files=%d unchecked=%d" % (
        objects, private.count(), private.files, private.unchecked)


def read_package(path):
    """All (content, member number) of the archive at path."""
    budget = Budget()
    try:
        if not stat.S_ISREG(os.stat(path).st_mode):
            raise Stop(PACKAGE)
        with open(path, "rb") as stream:
            data = stream.read(budget.left + 1)
    except OSError:
        raise Stop(PACKAGE)
    if container(data) is None:
        raise Stop(PACKAGE)
    members = [0]
    try:
        budget.spend(len(data))
        return list(expand(data, budget, members)), members[0]
    except Refused as refused:
        raise Stop(PACKAGE_REASONS[refused.args[0]])


def check_package(contents, members, private):
    for content, number in contents:
        found = private.find_in_text(content)
        if found:
            return 1, "FAIL member=#%d offset=%d private-file=#%d" % (
                number, found[0], found[1])
    return 0, "PASS members=%d windows=%d files=%d unchecked=%d" % (
        members, private.count(), private.files, private.unchecked)


def private_directory(package):
    """.local/owner of the checkout being pushed, or, for a package, of the
    checkout that holds this script. A linked worktree without private files
    of its own uses the main worktree's."""
    if package:
        top = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    else:
        top = os.fsdecode(git("rev-parse", "--show-toplevel").rstrip(b"\n"))
    own = os.path.join(top, ".local", "owner")
    # Without .git here, git would answer for some enclosing repository.
    if private_paths(own) or not os.path.exists(os.path.join(top, ".git")):
        return own
    common = os.fsdecode(
        git("-C", top, "rev-parse", "--git-common-dir").rstrip(b"\n"))
    main = os.path.dirname(os.path.realpath(os.path.join(top, common)))
    return os.path.join(main, ".local", "owner")


def check(argv):
    parser = Arguments(add_help=False, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--history", nargs="+")
    mode.add_argument("--package")
    parser.add_argument("--private")
    arguments = parser.parse_args(argv)
    top = arguments.private
    if top is None:
        top = private_directory(arguments.package is not None)
    private = read_private(top)
    # A package that cannot be read is an error even with nothing to compare.
    if arguments.package is not None:
        contents, members = read_package(arguments.package)
    if private.files == 0:
        return 0, "SKIPPED (no private files)"
    if private.count() == 0:
        return 0, "SKIPPED (nothing checkable) files=%d" % private.files
    if arguments.package is not None:
        return check_package(contents, members, private)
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
