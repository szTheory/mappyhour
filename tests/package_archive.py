# SPDX-License-Identifier: Apache-2.0
"""usage: package_archive.py

Plants archive defects against tools/check-package.py: an extra member, a
directory entry, a missing member, a .info and module version disagreement, and
input that is not an archive. It shows these planted cases are refused, not
that every encoding of a bad package would be.
"""

import gzip
import io
import os
import subprocess
import sys
import tarfile
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SCANNER = os.path.join(ROOT, "tools", "check-package.py")
PREFIX = "package-check: "
TOP = "mappyhour-0.4.0-preview-linux-x86_64"
VERSION = "0.4.0-preview"
INFO = TOP + "/info/mappyhour_libretro.info"
MODULE = TOP + "/cores/mappyhour_libretro.so"
MEMBERS = (INFO, MODULE)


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


def archive(path, members):
    """A byte-stable gzip tar; a None content is a directory entry."""
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w", format=tarfile.USTAR_FORMAT) as package:
        for name, content in members:
            entry = tarfile.TarInfo(name)
            entry.mtime = 0
            entry.uid = 0
            entry.gid = 0
            entry.uname = ""
            entry.gname = ""
            entry.mode = 0o644
            if content is None:
                entry.type = tarfile.DIRTYPE
                entry.mode = 0o755
                package.addfile(entry)
            else:
                entry.size = len(content)
                package.addfile(entry, io.BytesIO(content))
    with open(path, "wb") as stream:
        stream.write(gzip.compress(out.getvalue(), mtime=0))


def members_file(path, names):
    with open(path, "w", encoding="utf-8") as stream:
        for name in names:
            stream.write(name + "\n")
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


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-archive-") as work:
        stand = Stand(os.path.realpath(work))
        members = members_file(os.path.join(work, "members"), MEMBERS)
        good = [(INFO, ('display_version = "%s"\n' % VERSION).encode()),
                (MODULE, (VERSION + "\n").encode())]

        # The unchanged control passes first.
        control = stand.path("control.tar.gz")
        archive(control, good)
        stand.expect(0, "PASS members=2 version=" + VERSION,
                     [control, VERSION, members])

        # An extra member is not in the list.
        path = stand.path("extra.tar.gz")
        archive(path, good + [(TOP + "/extra.txt", b"extra\n")])
        stand.expect(1, "FAIL reason=members", [path, VERSION, members])
        # A directory at an expected member name is refused as a directory,
        # not because the names differ.
        path = stand.path("directory.tar.gz")
        archive(path, [(INFO, None), good[1]])
        stand.expect(1, "FAIL reason=members", [path, VERSION, members])

        # A member the list names but the archive lacks.
        path = stand.path("missing.tar.gz")
        archive(path, good[:1])
        stand.expect(1, "FAIL reason=members", [path, VERSION, members])

        # The .info and the module each disagree with the version argument.
        path = stand.path("version.tar.gz")
        archive(path, [(INFO, b'display_version = "0.9.9-preview"\n'),
                       good[1]])
        stand.expect(1, "FAIL reason=version", [path, VERSION, members])
        path = stand.path("module.tar.gz")
        archive(path, [good[0], (MODULE, b"no version here\n")])
        stand.expect(1, "FAIL reason=module", [path, VERSION, members])

        # Input that is not a gzip archive, and the wrong argument count.
        path = stand.path("plain.tar.gz")
        with open(path, "wb") as stream:
            stream.write(b"plain text\n")
        stand.expect(2, "ERROR reason=package", [path, VERSION, members])
        stand.expect(2, "ERROR reason=usage", [control, VERSION])

        print("package archive ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
