# SPDX-License-Identifier: Apache-2.0
"""usage: provenance.py

Plants table shapes in temporary git repositories and checks that
tools/check-provenance.py refuses the known ROM-derived shapes by their fixed
reason while accepting an authored table, prose and a clean tree. Every table is
built from its shape at run time, never written as a literal, so this file does
not itself hold the shape it denies. It shows these planted cases are
classified, not that every possible derivation would be caught.
"""

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(ROOT, "tools", "check-provenance.py")
PREFIX = "provenance: "


def environment():
    """The environment the checker runs in, with overriding variables gone."""
    env = dict(os.environ)
    for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE",
                 "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR"):
        env.pop(name, None)
    env["GIT_CONFIG_NOSYSTEM"] = "1"
    env["GIT_CONFIG_GLOBAL"] = os.devnull
    return env


def git(repo, *arguments):
    done = subprocess.run(
        ["git", "-c", "user.name=x", "-c", "user.email=x@example.invalid",
         *arguments],
        cwd=repo, env=environment(), timeout=60, stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert done.returncode == 0, (arguments, done.stderr)
    return done.stdout.decode()


def table(rows, columns, name="samples"):
    """A C initializer of the given shape, built rather than written out."""
    body = "\n".join(
        "    {" + ", ".join(str(value % 10) for value in range(columns)) + "},"
        for _ in range(rows))
    return ("static const unsigned char %s[%d][%d] = {\n%s\n};\n"
            % (name, rows, columns, body))


def markdown(text):
    """A Markdown file with one paragraph and a fenced C block."""
    return "A note.\n\n```c\n%s```\n" % text


def review():
    """The provenance review section of the audio contract."""
    with open(os.path.join(ROOT, "docs", "audio.md"),
              encoding="utf-8") as stream:
        text = stream.read()
    start = text.find("### Provenance review")
    assert start >= 0, "the audio contract has no provenance review"
    end = text.find("###", start + 1)
    section = text[start:] if end < 0 else text[start:end]
    assert "no known ROM-derived table" in section, section
    assert "tools/check-provenance.py" in section, section
    assert "the remainder is a documented review" in section, section


class Stand:
    """The temporary repositories and the cases run against them."""
    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0

    def path(self, name):
        self.count += 1
        return os.path.join(self.work, "%d-%s" % (self.count, name))

    def expect(self, status, line, name, text):
        """Stage one file in a new repository and require the exact result."""
        repo = self.path("repo")
        os.mkdir(repo)
        git(repo, "init", "-q", "-b", "main")
        if text is not None:
            with open(os.path.join(repo, name), "w", encoding="utf-8") as stream:
                stream.write(text)
            git(repo, "add", "-f", "--", name)
        command = [sys.executable, "-I", TOOL, "--root", repo]
        done = subprocess.run(command, cwd=self.work, env=environment(),
                              timeout=60, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out = done.stdout.decode()
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(PREFIX), out
        assert out.count("\n") == 1, out
        assert self.work not in out, out
        assert repo not in out, out
        assert done.returncode == status and out == PREFIX + line + "\n", (
            done.returncode, out)
        self.cases += 1


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-provenance-") as work:
        stand = Stand(os.path.realpath(work))

        # The known MAME high-level wavetable shape is refused.
        stand.expect(1, "FAIL reason=wavetable-shape file=#1", "wide.c",
                     table(8, 32))

        # The known eSCV timbre-table shape is refused.
        stand.expect(1, "FAIL reason=timbre-table-shape file=#1", "timbre.c",
                     table(8, 256))

        # A renamed identifier does not hide the shape: shape wins.
        stand.expect(1, "FAIL reason=wavetable-shape file=#1", "renamed.c",
                     table(8, 32, "samples"))

        # The authored eight-mask table, one value per row, is accepted.
        stand.expect(0, "PASS files=1", "masks.c", table(8, 1, "masks"))

        # A definition with a known table name is refused by name.
        stand.expect(1, "FAIL reason=table-name file=#1", "named.c",
                     "static const unsigned char timbre_table[8][1] = {\n"
                     + "\n".join("    {%d}," % value for value in range(8))
                     + "\n};\n")

        # A prose mention of a table name is ignored.
        stand.expect(0, "PASS files=1", "prose.md",
                     "The eSCV timbre_table is not copied here.\n")

        # A table inside a Markdown fenced block is scanned and refused.
        stand.expect(1, "FAIL reason=wavetable-shape file=#1", "fenced.md",
                     markdown(table(8, 32)))

        # A clean file with no table is accepted.
        stand.expect(0, "PASS files=1", "clean.c",
                     "int main(void) { return 0; }\n")

        # An empty repository has nothing to refuse.
        stand.expect(0, "PASS files=0", "unused", None)

        # The audio contract states the exact claim and bounds it.
        review()
        stand.cases += 1

        print("provenance ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
