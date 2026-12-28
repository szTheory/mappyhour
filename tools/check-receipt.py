#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-receipt.py RECEIPT [--archive ARCHIVE]

Checks that RECEIPT carries every fixed word once, that its values are in the
allowed sets, that its artifact digests are the recorded 0.5.0-preview ones,
and that its not-observed list is non-empty. It refuses a private token, a
fifth 64-hex value and any slash. With --archive it also derives the .info
member's digest and requires it to equal info_sha256. Prints one fixed line
and never a path, private value or exception text. Exit status 0: PASS; 1:
FAIL; 2: the check could not run.
"""

import argparse
import hashlib
import re
import sys
import tarfile

# Every reason a FAIL or ERROR line can give.
USAGE = "usage"
RECEIPT = "receipt"
WORDS = "words"
VALUE = "value"
DIGEST = "digest"
PRIVATE = "private"
NOT_OBSERVED = "not-observed"
ARCHIVE = "archive"
INTERNAL = "internal error"

# Bounds on the untrusted inputs, so a crafted receipt or archive cannot spend
# the check's memory.
RECEIPT_LIMIT = 64 * 1024
INFO_LIMIT = 64 * 1024

# The recorded 0.5.0-preview artifact, from docs/releases/0.5.0-preview.md.
ARCHIVE_SHA256 = "71babe2ea58c6bc2ad8ddc2803f0e6ef7c9e93e0d65785fafac5ec2cad719f35"
MODULE_SHA256 = "f995ce7a51ff452178510dea6e07eb422aae11651788c16c7f10e823bc44f3d2"
INFO_MEMBER = ("mappyhour-0.5.0-preview-linux-x86_64"
               "/info/mappyhour_libretro.info")

# Private paths and identities the receipt must not name.
FORBIDDEN = ("/Users/", "/home/", ".local", "owner")

# The labels that scope key=value pairs, and the keys each must carry once.
LABELS = ("artifact", "frontend", "firmware", "content")
EXPECTED = {
    "artifact": ("archive_sha256", "module_sha256", "info_sha256"),
    "frontend": ("retroarch_flatpak_commit", "version"),
    "launcher": ("launcher", "version"),
    "firmware": ("sizes",),
    "content": ("size",),
}
RESULTS = ("title", "gameplay", "keypad_step", "keypad_press", "pause", "quit",
           "relaunch", "revision", "audio", "silent_control")

HEX40 = re.compile(r"^[0-9a-f]{40}$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
ANY_HEX64 = re.compile(r"(?<![0-9A-Fa-f])[0-9A-Fa-f]{64}(?![0-9A-Fa-f])")
TOKEN = re.compile(r"^[A-Za-z0-9._+-]{1,32}$")


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


def pair(token):
    """The key and value of a key=value token, or None."""
    if "=" not in token:
        return None
    return token.split("=", 1)


def parse(text):
    """The scoped values, bare results, not-observed items and a bad flag."""
    scoped = {label: [] for label in EXPECTED}
    bare = []
    items = []
    marker = False
    malformed = False
    in_items = False
    for raw in text.splitlines():
        line = raw.strip()
        if not line:
            continue
        if line == "not observed:":
            marker = True
            in_items = True
            continue
        if in_items:
            if line.startswith("-"):
                item = line[1:].strip()
                if item:
                    items.append(item)
            continue
        tokens = line.split()
        first = tokens[0]
        if first in LABELS:
            for token in tokens[1:]:
                found = pair(token)
                if found is None:
                    malformed = True
                else:
                    scoped[first].append(found)
            continue
        found = pair(first)
        if found is None:
            continue
        key, value = found
        if key == "launcher":
            scoped["launcher"].append(("launcher", value))
            for token in tokens[1:]:
                rest = pair(token)
                if rest is None:
                    malformed = True
                else:
                    scoped["launcher"].append(rest)
        elif key in RESULTS:
            bare.append((key, value))
    return scoped, bare, items, marker, malformed


def lookup(scoped, label, key):
    """The single value of key on label's line, or None."""
    for name, value in scoped[label]:
        if name == key:
            return value
    return None


def lookup_bare(bare, key):
    """The single value of a bare result key, or None."""
    for name, value in bare:
        if name == key:
            return value
    return None


def words_ok(scoped, bare, malformed):
    """Every fixed key appears exactly once on its expected line."""
    if malformed:
        return False
    for label, keys in EXPECTED.items():
        counts = {}
        for key, value in scoped[label]:
            counts[key] = counts.get(key, 0) + 1
        if set(counts) != set(keys) or any(counts[key] != 1 for key in keys):
            return False
    counts = {}
    for key, value in bare:
        counts[key] = counts.get(key, 0) + 1
    if set(counts) != set(RESULTS) or any(counts[key] != 1
                                          for key in RESULTS):
        return False
    return True


def private_scan(text, scoped):
    """A slash, a forbidden word or a 64-hex value not named by the four keys."""
    if "/" in text or any(token in text for token in FORBIDDEN):
        return True
    allowed = set()
    for label, keys in (("artifact", ("archive_sha256", "module_sha256",
                                     "info_sha256")),
                        ("frontend", ("retroarch_flatpak_commit",))):
        for key in keys:
            value = lookup(scoped, label, key)
            if value is not None:
                allowed.add(value)
    for token in ANY_HEX64.findall(text):
        if token not in allowed:
            return True
    return False


def read_receipt(path):
    """The receipt text, refused above the limit or outside UTF-8."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(RECEIPT_LIMIT + 1)
    except OSError:
        raise Stop(RECEIPT)
    if len(data) > RECEIPT_LIMIT:
        raise Stop(RECEIPT)
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Stop(RECEIPT)


def archive_info_digest(path):
    """The SHA-256 of the bounded .info member, or Stop(ARCHIVE)."""
    try:
        with tarfile.open(path, "r:gz") as package:
            try:
                member = package.getmember(INFO_MEMBER)
            except KeyError:
                raise Stop(ARCHIVE)
            if member.size > INFO_LIMIT:
                raise Stop(ARCHIVE)
            try:
                stream = package.extractfile(member)
            except (KeyError, OSError):
                raise Stop(ARCHIVE)
            if stream is None:
                raise Stop(ARCHIVE)
            try:
                data = stream.read(INFO_LIMIT + 1)
            except OSError:
                raise Stop(ARCHIVE)
    except (tarfile.TarError, OSError):
        raise Stop(ARCHIVE)
    if len(data) > INFO_LIMIT:
        raise Stop(ARCHIVE)
    return hashlib.sha256(data).hexdigest()


def check(arguments):
    parser = Arguments(add_help=False, allow_abbrev=False)
    parser.add_argument("receipt")
    parser.add_argument("--archive")
    parsed = parser.parse_args(arguments)
    text = read_receipt(parsed.receipt)
    scoped, bare, items, marker, malformed = parse(text)

    # A private token or a fifth digest is named before a missing word or a bad
    # value, so a planted private value cannot be reported as a shape failure.
    if private_scan(text, scoped):
        return 1, "FAIL reason=" + PRIVATE
    if not words_ok(scoped, bare, malformed):
        return 1, "FAIL reason=" + WORDS

    archive = lookup(scoped, "artifact", "archive_sha256")
    module = lookup(scoped, "artifact", "module_sha256")
    info = lookup(scoped, "artifact", "info_sha256")
    commit = lookup(scoped, "frontend", "retroarch_flatpak_commit")
    frontend_version = lookup(scoped, "frontend", "version")
    launcher = lookup(scoped, "launcher", "launcher")
    launcher_version = lookup(scoped, "launcher", "version")
    sizes = lookup(scoped, "firmware", "sizes")
    size = lookup(scoped, "content", "size")

    if archive != ARCHIVE_SHA256 or module != MODULE_SHA256:
        return 1, "FAIL reason=" + DIGEST
    if not HEX64.match(info):
        return 1, "FAIL reason=" + DIGEST
    if commit != "unknown" and not HEX64.match(commit):
        return 1, "FAIL reason=" + VALUE
    for version in (frontend_version, launcher_version):
        if not TOKEN.match(version):
            return 1, "FAIL reason=" + VALUE
    if launcher not in ("direct", "es-de", "retrodeck"):
        return 1, "FAIL reason=" + VALUE
    if sizes != "4096,1024" or size != "8192":
        return 1, "FAIL reason=" + VALUE
    for key in ("title", "gameplay", "keypad_step", "keypad_press", "pause",
                "relaunch"):
        if lookup_bare(bare, key) not in ("observed", "not-observed"):
            return 1, "FAIL reason=" + VALUE
    if lookup_bare(bare, "quit") not in ("returned", "not-returned"):
        return 1, "FAIL reason=" + VALUE
    revision = lookup_bare(bare, "revision")
    if revision != "unknown" and not HEX40.match(revision):
        return 1, "FAIL reason=" + VALUE
    if lookup_bare(bare, "audio") not in ("heard", "not-heard"):
        return 1, "FAIL reason=" + VALUE
    if lookup_bare(bare, "silent_control") not in ("silent", "not-silent"):
        return 1, "FAIL reason=" + VALUE

    if not marker or not items:
        return 1, "FAIL reason=" + NOT_OBSERVED
    if not any("real-hardware comparison" in item for item in items):
        return 1, "FAIL reason=" + NOT_OBSERVED
    if launcher != "es-de" and not any("es-de launch" in item
                                       for item in items):
        return 1, "FAIL reason=" + NOT_OBSERVED

    if parsed.archive is not None:
        if archive_info_digest(parsed.archive) != info:
            return 1, "FAIL reason=" + DIGEST
    return 0, "PASS words=19"


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = check(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR reason=%s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR reason=%s" % INTERNAL
    print("receipt-check: " + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
