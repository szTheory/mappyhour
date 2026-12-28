# SPDX-License-Identifier: Apache-2.0
"""usage: check_receipt.py

Plants receipt defects against tools/check-receipt.py: a missing fixed word, a
duplicate key, values outside the allowed sets, wrong digests, an empty or
incomplete not-observed list, a private token, a fifth 64-hex value and
unreadable input. It shows these planted cases are refused, not that every
encoding of a bad receipt would be.
"""

import gzip
import hashlib
import io
import os
import subprocess
import sys
import tarfile
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SCANNER = os.path.join(ROOT, "tools", "check-receipt.py")
PREFIX = "receipt-check: "
TEMPLATE = os.path.join(ROOT, "docs", "deck-receipt-template.md")

ARCHIVE_SHA256 = "71babe2ea58c6bc2ad8ddc2803f0e6ef7c9e93e0d65785fafac5ec2cad719f35"
MODULE_SHA256 = "f995ce7a51ff452178510dea6e07eb422aae11651788c16c7f10e823bc44f3d2"
REVISION_SHA = "33" * 20
INFO_SHA256 = "11" * 32
COMMIT_SHA256 = "22" * 32
INFO_MEMBER = ("mappyhour-0.5.0-preview-linux-x86_64"
               "/info/mappyhour_libretro.info")

# Private paths and identities the template must not name.
FORBIDDEN = ("/Users/", "/home/", ".local", "owner")

# The fixed words the tracked template must carry.
REQUIRED = (
    "artifact archive_sha256=",
    "module_sha256=",
    "info_sha256=",
    "revision=",
    "frontend retroarch_flatpak_commit=",
    "version=",
    "launcher=",
    "firmware sizes=4096,1024",
    "content size=8192",
    "title=",
    "gameplay=",
    "keypad_step=",
    "keypad_press=",
    "pause=",
    "quit=",
    "relaunch=",
    "audio=",
    "silent_control=",
    "not observed:",
)


def environment():
    env = dict(os.environ)
    for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE",
                 "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR"):
        env.pop(name, None)
    env["GIT_CONFIG_NOSYSTEM"] = "1"
    env["GIT_CONFIG_GLOBAL"] = os.devnull
    return env


def run(command, cwd):
    return subprocess.run(command, cwd=cwd, env=environment(), timeout=60,
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE)


def receipt_text(**overrides):
    """A complete valid receipt, with named lines or the list overridden."""
    fixed = [
        ("artifact", "artifact archive_sha256=%s module_sha256=%s "
                     "info_sha256=%s"
                     % (ARCHIVE_SHA256, MODULE_SHA256, INFO_SHA256)),
        ("revision", "revision=%s" % REVISION_SHA),
        ("frontend", "frontend retroarch_flatpak_commit=%s version=1.22.2"
                     % COMMIT_SHA256),
        ("launcher", "launcher=es-de version=3.1.1"),
        ("firmware", "firmware sizes=4096,1024"),
        ("content", "content size=8192"),
        ("title", "title=observed"),
        ("gameplay", "gameplay=observed"),
        ("keypad_step", "keypad_step=observed"),
        ("keypad_press", "keypad_press=observed"),
        ("pause", "pause=observed"),
        ("quit", "quit=returned"),
        ("relaunch", "relaunch=observed"),
        ("audio", "audio=heard"),
        ("silent_control", "silent_control=silent"),
    ]
    items = overrides.pop("not_observed",
                          ["real-hardware comparison (no original hardware)"])
    extra = overrides.pop("extra", [])
    lines = []
    for name, line in fixed:
        if name in overrides:
            replacement = overrides.pop(name)
            if replacement is not None:
                lines.append(replacement)
        else:
            lines.append(line)
    assert not overrides, "receipt test: unknown override"
    lines.extend(extra)
    lines.append("")
    lines.append("not observed:")
    for item in items:
        lines.append("- " + item)
    return "\n".join(lines) + "\n"


def write(path, text):
    with open(path, "w", encoding="utf-8") as stream:
        stream.write(text)
    return path


def archive(path, content):
    """A byte-stable gzip tar holding only the .info member."""
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w",
                      format=tarfile.USTAR_FORMAT) as package:
        entry = tarfile.TarInfo(INFO_MEMBER)
        entry.mtime = 0
        entry.uid = 0
        entry.gid = 0
        entry.uname = ""
        entry.gname = ""
        entry.mode = 0o644
        entry.size = len(content)
        package.addfile(entry, io.BytesIO(content))
    with open(path, "wb") as stream:
        stream.write(gzip.compress(out.getvalue(), mtime=0))
    return path


class Stand:
    """The temporary directory, and the cases run in it."""

    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0

    def path(self, name):
        self.count += 1
        return os.path.join(self.work, "%d-%s" % (self.count, name))

    def expect(self, status, line, arguments):
        """Run the check and require the exact status and fixed line."""
        command = [sys.executable, "-I", SCANNER, *arguments]
        done = run(command, self.work)
        out = done.stdout.decode()
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(PREFIX), out
        assert out.count("\n") == 1, out
        assert self.work not in out, out
        assert done.returncode == status and out == PREFIX + line + "\n", (
            done.returncode, out)
        self.cases += 1


def check_template():
    """The tracked template carries the words and no private token."""
    with open(TEMPLATE, encoding="utf-8") as stream:
        text = stream.read()
    for word in REQUIRED:
        assert word in text, "receipt template: missing %r" % word
    assert "real-hardware comparison" in text, \
        "receipt template: missing the not-observed item"
    for token in FORBIDDEN:
        assert token not in text, "receipt template: names a private token"
    assert "/" not in text, "receipt template: contains a slash"


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-receipt-") as work:
        stand = Stand(os.path.realpath(work))

        # The unchanged control passes first.
        control = write(stand.path("control.md"), receipt_text())
        stand.expect(0, "PASS words=19", [control])

        # A missing fixed word and a duplicate key are shape failures.
        stand.expect(1, "FAIL reason=words",
                     [write(stand.path("missing.md"),
                            receipt_text(title=None))])
        stand.expect(1, "FAIL reason=words",
                     [write(stand.path("duplicate.md"),
                            receipt_text(extra=["title=observed"]))])
        stand.expect(1, "FAIL reason=words",
                     [write(stand.path("missing-audio.md"),
                            receipt_text(audio=None))])

        # Values outside their allowed sets.
        stand.expect(1, "FAIL reason=value",
                     [write(stand.path("title.md"),
                            receipt_text(title="title=maybe"))])
        stand.expect(1, "FAIL reason=value",
                     [write(stand.path("quit.md"),
                            receipt_text(quit="quit=maybe"))])
        stand.expect(1, "FAIL reason=value",
                     [write(stand.path("launcher.md"),
                            receipt_text(
                                launcher="launcher=other version=3.1.1"))])
        stand.expect(1, "FAIL reason=value",
                     [write(stand.path("sizes.md"),
                            receipt_text(firmware="firmware sizes=4096"))])
        stand.expect(1, "FAIL reason=value",
                     [write(stand.path("size.md"),
                            receipt_text(content="content size=4097"))])
        stand.expect(1, "FAIL reason=value",
                     [write(stand.path("silent.md"),
                            receipt_text(
                                silent_control="silent_control=maybe"))])

        # Digests that disagree with the record or with the 64-hex shape.
        stand.expect(1, "FAIL reason=digest",
                     [write(stand.path("archive.md"),
                            receipt_text(
                                artifact="artifact archive_sha256=%s "
                                         "module_sha256=%s info_sha256=%s"
                                         % ("00" * 32, MODULE_SHA256,
                                            INFO_SHA256)))])
        stand.expect(1, "FAIL reason=digest",
                     [write(stand.path("module.md"),
                            receipt_text(
                                artifact="artifact archive_sha256=%s "
                                         "module_sha256=%s info_sha256=%s"
                                         % (ARCHIVE_SHA256, "00" * 32,
                                            INFO_SHA256)))])
        stand.expect(1, "FAIL reason=digest",
                     [write(stand.path("info.md"),
                            receipt_text(
                                artifact="artifact archive_sha256=%s "
                                         "module_sha256=%s info_sha256=xyz"
                                         % (ARCHIVE_SHA256, MODULE_SHA256)))])

        # The not-observed list.
        stand.expect(1, "FAIL reason=not-observed",
                     [write(stand.path("empty.md"),
                            receipt_text(not_observed=[]))])
        stand.expect(1, "FAIL reason=not-observed",
                     [write(stand.path("other.md"),
                            receipt_text(not_observed=["something else"]))])
        stand.expect(1, "FAIL reason=not-observed",
                     [write(stand.path("direct.md"),
                            receipt_text(
                                launcher="launcher=direct version=3.1.1"))])
        stand.expect(0, "PASS words=19",
                     [write(stand.path("direct-ok.md"),
                            receipt_text(
                                launcher="launcher=direct version=3.1.1",
                                not_observed=[
                                    "real-hardware comparison "
                                    "(no original hardware)",
                                    "es-de launch"]))])

        # A private token and a fifth 64-hex value.
        stand.expect(1, "FAIL reason=private",
                     [write(stand.path("owner.md"),
                            receipt_text(extra=["note owner"]))])
        stand.expect(1, "FAIL reason=private",
                     [write(stand.path("fifth.md"),
                            receipt_text(extra=["note " + "ab" * 32]))])

        # Unreadable input and the wrong argument count.
        stand.expect(2, "ERROR reason=receipt",
                     [os.path.join(work, "absent.md")])
        stand.expect(2, "ERROR reason=usage", [])

        # The optional archive derives and compares the .info digest.
        info = b'display_version = "0.5.0-preview"\n'
        good = archive(stand.path("good.tar.gz"), info)
        digest = hashlib.sha256(info).hexdigest()
        stand.expect(0, "PASS words=19",
                     [write(stand.path("archive-ok.md"),
                            receipt_text(
                                artifact="artifact archive_sha256=%s "
                                         "module_sha256=%s info_sha256=%s"
                                         % (ARCHIVE_SHA256, MODULE_SHA256,
                                            digest))),
                      "--archive", good])
        stand.expect(1, "FAIL reason=digest",
                     [write(stand.path("archive-bad.md"),
                            receipt_text(
                                artifact="artifact archive_sha256=%s "
                                         "module_sha256=%s info_sha256=%s"
                                         % (ARCHIVE_SHA256, MODULE_SHA256,
                                            INFO_SHA256))),
                      "--archive", good])
        plain = stand.path("plain.tar.gz")
        with open(plain, "wb") as stream:
            stream.write(b"plain text\n")
        stand.expect(2, "ERROR reason=archive", [control, "--archive", plain])

        check_template()
        print("receipt ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
