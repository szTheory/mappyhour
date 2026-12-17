# SPDX-License-Identifier: Apache-2.0
"""usage: public_tree.py

Plants reserved private paths in temporary repositories and checks that
tools/check-public-tree.sh refuses them. It shows nothing about file content,
which tools/check-private-content.py covers.
"""

import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
CHECK = os.path.join(ROOT, "tools", "check-public-tree.sh")
BLOCKED = "Public Git contains a reserved private path"
SHALLOW = "The public history check requires a full checkout."
INDEX = ("--index",)
HISTORY = ("--history", "HEAD")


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


def add(repo, name):
    path = os.path.join(repo, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as stream:
        stream.write("stand-in\n")
    git(repo, "add", "-f", "--", name)


def commit(repo):
    git(repo, "commit", "-q", "--allow-empty", "-m", "step")


def clean(work, name):
    """A repository with two commits and nothing reserved."""
    repo = os.path.join(work, name)
    os.mkdir(repo)
    git(repo, "init", "-q", "-b", "main")
    for tracked in ("a.txt", "b.txt"):
        add(repo, tracked)
        commit(repo)
    return repo


class Cases:
    def __init__(self):
        self.count = 0

    def expect(self, repo, arguments, message=None):
        """Pass when message is None, else refused with that message. The
        status and text are both checked so that a usage or git error cannot
        count as a refusal."""
        done = run([CHECK, *arguments], repo)
        error = done.stderr.decode()
        if message is None:
            assert done.returncode == 0 and error == "", (
                arguments, done.returncode, error)
        else:
            assert done.returncode == 1 and message in error, (
                arguments, done.returncode, error)
        self.count += 1


def main():
    cases = Cases()
    with tempfile.TemporaryDirectory(prefix="mappyhour-public-") as work:
        work = os.path.realpath(work)

        repo = clean(work, "clean")
        cases.expect(repo, INDEX)
        cases.expect(repo, HISTORY)

        shallow = os.path.join(work, "shallow")
        # A plain path would ignore the depth.
        git(work, "clone", "-q", "--depth", "1", "file://" + repo, shallow)
        assert git(shallow, "rev-parse",
                   "--is-shallow-repository") == "true\n"
        cases.expect(shallow, HISTORY, SHALLOW)

        repo = clean(work, "staged")
        add(repo, ".local/note")
        cases.expect(repo, INDEX, BLOCKED)

        commit(repo)
        cases.expect(repo, INDEX, BLOCKED)
        cases.expect(repo, HISTORY, BLOCKED)

        git(repo, "rm", "-q", "--", ".local/note")
        commit(repo)
        cases.expect(repo, INDEX)
        cases.expect(repo, HISTORY, BLOCKED)
    print("public tree ok cases=%d" % cases.count)


if __name__ == "__main__":
    main()
