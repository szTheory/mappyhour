# SPDX-License-Identifier: Apache-2.0
"""usage: private_content.py

Plants seeded pseudo-random stand-ins for private files in temporary
directories and checks what tools/check-private-content.py refuses, including
through a real git push with the repository's hook. It shows that planted
copies are found, not that every encoding of private content would be. It never
reads the real .local/owner.
"""

import os
import random
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SCANNER = os.path.join(ROOT, "tools", "check-private-content.py")
HOOK_FILES = (".githooks/pre-push", "tools/check-public-tree.sh",
              "tools/check-private-content.py")
# Stand-in names that must never reach any output.
NAMES = ("standin-cartridge", "standin-firmware", "standin-short")
PREFIX = "private-content: "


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


def git(repo, *arguments):
    done = run(["git", "-c", "user.name=x", "-c",
                "user.email=x@example.invalid", *arguments], repo)
    assert done.returncode == 0, (arguments, done.stderr)
    return done.stdout.decode()


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as stream:
        stream.write(content)


def noise(seed, length):
    """Stand-in bytes: the same for a seed on every run."""
    return random.Random(seed).randbytes(length)


class Stand:
    """The temporary directory, and the cases run in it."""

    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0
        self.cartridge = noise(1, 4096)
        self.firmware = noise(2, 1024)

    def directory(self, name):
        self.count += 1
        path = os.path.join(self.work, "%d-%s" % (self.count, name))
        os.mkdir(path)
        return path

    def private(self, files=None):
        """A stand-in private directory; by default two ROM-like files."""
        if files is None:
            files = {"standin-cartridge.bin": self.cartridge,
                     "sub/standin-firmware.bin": self.firmware}
        path = self.directory("private")
        for name, content in files.items():
            write(os.path.join(path, name), content)
        return path

    def repository(self, *commits):
        """A repository with one commit for each mapping of name to content.
        None in place of content deletes the file."""
        repo = self.directory("repo")
        git(repo, "init", "-q", "-b", "main")
        for number, files in enumerate(commits or ({"a.txt": b"clean\n"},)):
            for name, content in files.items():
                if content is None:
                    git(repo, "rm", "-q", "--", name)
                else:
                    write(os.path.join(repo, name), content)
                    git(repo, "add", "--", name)
            git(repo, "commit", "-q", "--allow-empty", "-m",
                "commit %d" % number)
        return repo

    def scan(self, arguments, cwd, private):
        """Run the scanner and check the form of everything it printed."""
        command = [sys.executable, "-I", SCANNER, *arguments]
        if private is not None:
            command += ["--private", private]
        done = run(command, cwd)
        out = done.stdout.decode()
        check_quiet(out, private)
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(PREFIX), out
        assert out.count("\n") == 1, out
        return done.returncode, out[len(PREFIX):-1]

    def expect(self, status, start, arguments, cwd, private):
        code, line = self.scan(arguments, cwd, private)
        assert code == status and line.startswith(start), (code, line)
        self.cases += 1
        return line

    def history(self, status, start, repo, private):
        return self.expect(status, start, ["--history", "HEAD"], repo,
                           private)


def check_quiet(output, private):
    for line in output.splitlines():
        for name in NAMES:
            assert name not in line, line
        assert private is None or private not in line, line


def check_push(stand):
    """A real push through the hook, to a bare remote."""
    planted = stand.cartridge[100:228]
    for label, commits, refused in (
            ("kept", ({"table.bin": planted},), True),
            ("deleted", ({"table.bin": planted}, {"table.bin": None}), True),
            ("clean", ({"a.txt": b"clean\n"},), False)):
        repo = stand.repository(*commits)
        for name in HOOK_FILES:
            target = os.path.join(repo, name)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copy(os.path.join(ROOT, name), target)
        git(repo, "config", "core.hooksPath", ".githooks")
        private = os.path.join(repo, ".local", "owner")
        write(os.path.join(private, "standin-cartridge.bin"), stand.cartridge)
        remote = stand.directory("remote")
        git(remote, "init", "-q", "--bare")
        done = run(["git", "push", remote, "main"], repo)
        output = (done.stdout + done.stderr).decode()
        check_quiet(output, private)
        refs = git(remote, "for-each-ref")
        if refused:
            assert done.returncode != 0, (label, output)
            assert PREFIX + "FAIL" in output, (label, output)
            assert refs == "", (label, refs)
        else:
            assert done.returncode == 0, (label, output)
            assert PREFIX + "PASS objects=" in output, (label, output)
            assert " windows=" in output and " files=1 " in output, output
            assert "refs/heads/main" in refs, (label, refs)
        stand.cases += 1


def check_nothing_private(stand):
    """No private files: allowed, and never worded as a pass."""
    repo = stand.repository()
    empty = stand.private({})
    ignored = stand.private({".DS_Store": noise(3, 4096)})
    missing = os.path.join(stand.work, "absent")
    for private in (empty, ignored, missing, None):
        line = stand.history(0, "SKIPPED (no private files)", repo, private)
        assert "PASS" not in line, line


def check_uninformative(stand):
    """Fills, ramps and tiny files are counted and never matched."""
    files = {"zero.bin": b"\x00" * 4096, "ff.bin": b"\xff" * 4096,
             "ramp.bin": bytes(range(256)) * 4, "tiny.bin": noise(4, 15)}
    repo = stand.repository(files)
    line = stand.history(0, "SKIPPED (nothing checkable) files=4", repo,
                         stand.private(files))
    assert "PASS" not in line, line
    files["standin-cartridge.bin"] = stand.cartridge
    line = stand.history(0, "PASS ", repo, stand.private(files))
    assert line.endswith(" files=5 unchecked=4"), line


def check_matches(stand):
    short = noise(5, 24)
    private = stand.private({"standin-short.bin": short})
    repo = stand.repository({"a.bin": b"before" + short + b"after"})
    stand.history(1, "FAIL object=", repo, private)

    # 32 bytes are enough, at any offset on either side; 31 are not a window.
    private = stand.private()
    repo = stand.repository({"a.bin": b"x" * 7 + stand.firmware[501:533]})
    line = stand.history(1, "FAIL object=", repo, private)
    assert " offset=7 private-file=#" in line, line
    repo = stand.repository({"a.bin": stand.firmware[501:532]})
    stand.history(0, "PASS ", repo, private)

    # An annotated tag message is history too.
    repo = stand.repository()
    write(os.path.join(repo, "message"),
          b"tag " + noise(6, 8).hex().encode() + b"\n")
    with open(os.path.join(repo, "message"), "ab") as stream:
        stream.write(stand.firmware[:64].replace(b"\x00", b"\x01"))
    git(repo, "tag", "-a", "-F", "message", "--cleanup=verbatim", "t")
    changed = stand.private(
        {"standin-firmware.bin": stand.firmware.replace(b"\x00", b"\x01")})
    stand.expect(1, "FAIL object=", ["--history", "t"], repo, changed)


def check_private_input(stand):
    """Private input that cannot be read in full is an error, not a pass."""
    repo = stand.repository({"a.bin": stand.cartridge[:64]})
    outside = stand.private()
    linked = stand.private({})
    os.symlink(outside, os.path.join(linked, "directory"))
    os.symlink(linked, os.path.join(outside, "loop"))
    stand.history(1, "FAIL object=", repo, linked)

    dangling = stand.private()
    os.symlink(os.path.join(stand.work, "absent"),
               os.path.join(dangling, "standin-cartridge.lnk"))
    stand.history(2, "ERROR private input unreadable", repo, dangling)

    special = stand.private()
    os.mkfifo(os.path.join(special, "pipe"))
    stand.history(2, "ERROR private input unreadable", repo, special)

    if os.geteuid() != 0:
        locked = stand.private()
        os.chmod(os.path.join(locked, "sub"), 0)
        try:
            stand.history(2, "ERROR private input unreadable", repo, locked)
        finally:
            os.chmod(os.path.join(locked, "sub"), 0o755)

    large = stand.private()
    with open(os.path.join(large, "large.bin"), "wb") as stream:
        stream.truncate(64 * 1024 * 1024 + 1)
    stand.history(2, "ERROR private input too large", repo, large)


def check_git_errors(stand):
    private = stand.private()
    repo = stand.repository({"a.txt": b"one\n"}, {"a.txt": b"two\n"})
    for wrong in ("0" * 40, "nonsense", "--all"):
        stand.expect(2, "ERROR ", ["--history", wrong], repo, private)
    stand.expect(2, "ERROR usage", ["--history"], repo, private)
    stand.expect(2, "ERROR usage", [], repo, private)

    shallow = os.path.join(stand.work, "shallow")
    git(stand.work, "clone", "-q", "--depth", "1", "file://" + repo, shallow)
    assert git(shallow, "rev-parse", "--is-shallow-repository") == "true\n"
    stand.history(2, "ERROR shallow repository", shallow, private)


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-private-") as work:
        stand = Stand(os.path.realpath(work))
        check_push(stand)
        check_nothing_private(stand)
        check_uninformative(stand)
        check_matches(stand)
        check_private_input(stand)
        check_git_errors(stand)
    print("private content ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
