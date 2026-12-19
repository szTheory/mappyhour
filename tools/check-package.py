#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-package.py ARCHIVE VERSION MEMBERS_FILE

Checks that ARCHIVE holds exactly the members listed in MEMBERS_FILE, in order,
with no directory entries, that its .info display_version equals VERSION and
that the module carries the VERSION literal. Prints one fixed line and never a
path or exception text. Exit status 0: PASS; 1: FAIL; 2: the check could not
run.
"""

import sys
import tarfile

# Every reason a FAIL or ERROR line can give.
USAGE = "usage"
PACKAGE = "package"
MEMBERS = "members"
VERSION = "version"
MODULE = "module"
INTERNAL = "internal error"

# Bounds on the two members read, so a crafted archive cannot spend the check's
# memory. A bigger .info or module is refused as unreadable input.
INFO_LIMIT = 64 * 1024
MODULE_LIMIT = 4 * 1024 * 1024
INFO_NAME = "info/mappyhour_libretro.info"
MODULE_NAME = "cores/mappyhour_libretro.so"


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


def read_members(path):
    """The expected member names, in order, from a UTF-8 list file."""
    try:
        with open(path, encoding="utf-8") as stream:
            return [line.rstrip("\n") for line in stream if line.rstrip("\n")]
    except (OSError, UnicodeDecodeError):
        raise Stop(PACKAGE)


def member_bytes(package, name, limit):
    """The whole content of one member, refused above limit bytes."""
    try:
        member = package.getmember(name)
    except KeyError:
        raise Stop(PACKAGE)
    if member.size > limit:
        raise Stop(PACKAGE)
    try:
        stream = package.extractfile(member)
        if stream is None:
            raise Stop(PACKAGE)
        return stream.read(limit + 1)
    except (OSError, tarfile.TarError):
        raise Stop(PACKAGE)


def check(arguments):
    if len(arguments) != 3:
        raise Stop(USAGE)
    archive, version, members_file = arguments
    expected = read_members(members_file)
    if not expected:
        raise Stop(PACKAGE)
    try:
        package = tarfile.open(archive, "r:gz")
    except (tarfile.TarError, OSError):
        raise Stop(PACKAGE)
    with package:
        try:
            entries = package.getmembers()
        except (tarfile.TarError, OSError):
            raise Stop(PACKAGE)
        names = [member.name for member in entries]
        if any(member.isdir() for member in entries) or names != expected:
            return 1, "FAIL reason=" + MEMBERS
        top = expected[0].split("/", 1)[0]
        info = member_bytes(package, top + "/" + INFO_NAME, INFO_LIMIT)
        try:
            lines = info.decode("utf-8").splitlines()
        except UnicodeDecodeError:
            return 1, "FAIL reason=" + VERSION
        if 'display_version = "' + version + '"' not in lines:
            return 1, "FAIL reason=" + VERSION
        module = member_bytes(package, top + "/" + MODULE_NAME, MODULE_LIMIT)
        if version.encode("utf-8") not in module:
            return 1, "FAIL reason=" + MODULE
    return 0, "PASS members=%d version=%s" % (len(expected), version)


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = check(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR reason=%s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR reason=%s" % INTERNAL
    print("package-check: " + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
