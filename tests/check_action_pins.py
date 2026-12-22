# SPDX-License-Identifier: Apache-2.0
"""usage: check_action_pins.py

Plants workflow trees against tools/check-action-pins.py: the unchanged control
passes first, then every unpinned shape, an ignored comment, a commented block
header that must not hide a step, an ignored run-block line, each ordinary YAML
spelling of a uses: key, the allowed docker digest, local and reusable forms,
and the missing or empty workflow directory are each classified with their
exact line. A quoted asterisk is a literal. A flow collection, an anchor, an
alias, a tag, a duplicate key and a second document are each refused. It shows
these planted cases are classified, not that every encoding of an action
reference would be.
"""

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(ROOT, "tools", "check-action-pins.py")
PREFIX = "action-pins: "

# Two full 40 lowercase hex commit SHAs.
SHA = "3d3c42e5aac5ba805825da76410c181273ba90b1"
OTHER = "cf430e030ddbb5b0abf93d22962f4752f3646cd9"
# The 64 lowercase hex of a sha256 digest.
DIGEST = "a" * 64


def environment():
    """The environment the verifier runs in."""
    return dict(os.environ)


def workflow(*steps):
    """A workflow whose given lines are step items."""
    return ("name: test\n"
            "jobs:\n"
            "  build:\n"
            "    steps:\n"
            + "".join("      " + step + "\n" for step in steps))


def reusable(value):
    """A workflow whose job calls a reusable workflow."""
    return "name: test\njobs:\n  call:\n    uses: %s\n" % value


class Stand:
    """The temporary directories and the cases run against them."""

    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0

    def path(self, name):
        self.count += 1
        return os.path.join(self.work, "%d-%s" % (self.count, name))

    def expect(self, status, line, files):
        """Run the verifier and require the exact status and fixed line."""
        root = self.path("root")
        os.mkdir(root)
        if files is not None:
            directory = os.path.join(root, ".github", "workflows")
            os.makedirs(directory)
            for name, text in files.items():
                with open(os.path.join(directory, name), "w",
                          encoding="utf-8") as stream:
                    stream.write(text)
        command = [sys.executable, "-I", TOOL, "--root", root]
        done = subprocess.run(command, cwd=self.work, env=environment(),
                              timeout=60, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out = done.stdout.decode()
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(PREFIX), out
        assert out.count("\n") == 1, out
        assert self.work not in out, out
        assert root not in out, out
        assert done.returncode == status and out == PREFIX + line + "\n", (
            done.returncode, out)
        self.cases += 1


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-pins-") as work:
        stand = Stand(os.path.realpath(work))

        # The unchanged control passes first: one SHA pin and one local call.
        stand.expect(
            0, "PASS workflows=1 uses=2 pinned=1 local=1",
            {"ci.yml": workflow(
                "- uses: actions/checkout@%s # v7.0.1" % SHA,
                "- uses: ./.github/workflows/package.yml")})

        # A quoted asterisk is a literal, not an alias: the same clean control
        # with an extra step still passes.
        stand.expect(
            0, "PASS workflows=1 uses=2 pinned=1 local=1",
            {"quoted-star.yml": workflow(
                '- name: "*"',
                "- uses: actions/checkout@%s # v7.0.1" % SHA,
                "- uses: ./.github/workflows/package.yml")})

        # A trailing comment and a quoted pin are still pinned.
        stand.expect(
            0, "PASS workflows=1 uses=2 pinned=2 local=0",
            {"ci.yml": workflow(
                "- uses: actions/checkout@%s # v1" % SHA,
                '- uses: "actions/upload-artifact@%s"' % OTHER)})

        # A tag ref is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=tag.yml "
               "uses=actions/checkout@v4.2.2",
            {"tag.yml": workflow("- uses: actions/checkout@v4.2.2")})

        # A branch ref is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=branch.yml "
               "uses=actions/checkout@main",
            {"branch.yml": workflow("- uses: actions/checkout@main")})

        # A 12-hex short SHA is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=short.yml "
               "uses=actions/checkout@3d3c42e5aac5",
            {"short.yml": workflow(
                "- uses: actions/checkout@3d3c42e5aac5")})

        # An uppercase 40-hex SHA is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=upper.yml "
               "uses=actions/checkout@3D3C42E5AAC5BA805825DA76410C181273BA90B1",
            {"upper.yml": workflow(
                "- uses: actions/checkout@%s" % SHA.upper())})

        # A 39-hex value is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=short39.yml "
               "uses=actions/checkout@%s" % SHA[:39],
            {"short39.yml": workflow(
                "- uses: actions/checkout@%s" % SHA[:39])})

        # A quoted tag ref is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=quoted.yml "
               "uses=actions/checkout@v4",
            {"quoted.yml": workflow('- uses: "actions/checkout@v4"')})

        # A docker reference without a digest is not a pin.
        stand.expect(
            1, "FAIL reason=unpinned workflow=docker.yml "
               "uses=docker://alpine:3.20",
            {"docker.yml": workflow("- uses: docker://alpine:3.20")})

        # A docker reference with a 64-hex sha256 digest is pinned.
        stand.expect(
            0, "PASS workflows=1 uses=1 pinned=1 local=0",
            {"docker.yml": workflow(
                "- uses: docker://alpine@sha256:%s" % DIGEST)})

        # A commented-out uses: line is ignored.
        stand.expect(
            0, "PASS workflows=1 uses=1 pinned=1 local=0",
            {"comment.yml": workflow(
                "# - uses: actions/checkout@v4",
                "- uses: actions/checkout@%s" % SHA)})

        # A commented block-scalar header must not swallow the step below it:
        # without the comment guard, `# run: |` would open a block and hide the
        # unpinned action.
        stand.expect(
            1, "FAIL reason=unpinned workflow=comment-block.yml "
               "uses=actions/checkout@v4",
            {"comment-block.yml": (
                "name: test\n"
                "jobs:\n"
                "  build:\n"
                "    steps:\n"
                "      - name: x\n"
                "        run: echo hi\n"
                "    # run: |\n"
                "      - uses: actions/checkout@v4\n")})

        # A uses: line at ten or more leading spaces inside a run block is
        # ignored; only the real step is counted.
        stand.expect(
            0, "PASS workflows=1 uses=1 pinned=1 local=0",
            {"run.yml": (
                "name: test\n"
                "jobs:\n"
                "  build:\n"
                "    steps:\n"
                "      - run: |\n"
                "          uses: actions/checkout@v4\n"
                "      - uses: actions/checkout@%s\n" % SHA)})

        # Each ordinary YAML spelling of an unpinned uses: is caught, not
        # skipped by an indentation bound or a key-shape assumption.
        stand.expect(
            1, "FAIL reason=unpinned workflow=deep.yml "
               "uses=actions/checkout@v4",
            {"deep.yml": (
                "name: test\n"
                "jobs:\n"
                "  build:\n"
                "    steps:\n"
                "          - uses: actions/checkout@v4\n")})
        stand.expect(
            1, "FAIL reason=unpinned workflow=twospace.yml "
               "uses=actions/checkout@v4",
            {"twospace.yml": workflow("-  uses: actions/checkout@v4")})
        stand.expect(
            1, "FAIL reason=unpinned workflow=spacecolon.yml "
               "uses=actions/checkout@v4",
            {"spacecolon.yml": workflow("- uses : actions/checkout@v4")})
        stand.expect(
            1, "FAIL reason=unpinned workflow=quotedkey.yml "
               "uses=actions/checkout@v4",
            {"quotedkey.yml": workflow('- "uses": actions/checkout@v4')})

        # A block scalar, an empty value and a multi-line value are refused
        # rather than skipped: an action reference cannot be a block scalar.
        stand.expect(
            1, "FAIL reason=unpinned workflow=block.yml uses=>-",
            {"block.yml": workflow("- uses: >-\n    actions/checkout@v4")})
        stand.expect(
            1, "FAIL reason=unpinned workflow=empty.yml uses=empty",
            {"empty.yml": workflow("- uses:\n    actions/checkout@v4")})

        # The YAML explicit-key spelling is refused, not skipped.
        stand.expect(
            1, "FAIL reason=unpinned workflow=explicit.yml uses=explicit",
            {"explicit.yml": workflow("- ? uses\n  : actions/checkout@v4")})

        # A trailing comment does not hide the explicit-key spelling.
        stand.expect(
            1, "FAIL reason=unpinned workflow=explicitnote.yml uses=explicit",
            {"explicitnote.yml": workflow(
                "- ? uses  # note\n  : actions/checkout@v4")})
        stand.expect(
            1, "FAIL reason=unpinned workflow=explicitquote.yml uses=explicit",
            {"explicitquote.yml": workflow(
                '- ? "uses"  # note\n  : actions/checkout@v4')})

        # A missing workflows directory cannot be scanned.
        stand.expect(2, "ERROR reason=workflows", None)

        # An empty workflows directory cannot be scanned.
        stand.expect(2, "ERROR reason=workflows", {})

        # A job-level local reusable workflow is allowed.
        stand.expect(
            0, "PASS workflows=1 uses=1 pinned=0 local=1",
            {"call.yml": reusable("./.github/workflows/package.yml")})

        # A job-level reusable workflow at a full SHA is pinned.
        stand.expect(
            0, "PASS workflows=1 uses=1 pinned=1 local=0",
            {"call.yml": reusable(
                "szTheory/mappyhour/.github/workflows/package.yml@%s" % SHA)})

        # A non-empty flow sequence on a value is refused, never half-parsed.
        stand.expect(
            2, "ERROR reason=flow",
            {"flow.yml": workflow("- uses: [actions/checkout@v4]")})

        # A non-empty flow mapping on a value is refused.
        stand.expect(
            2, "ERROR reason=flow",
            {"flowmap.yml": workflow("- uses: {a: b}")})

        # An anchor, an alias and a tag are each refused.
        stand.expect(
            2, "ERROR reason=anchor",
            {"anchor.yml": workflow("- uses: &x actions/checkout@v4")})
        stand.expect(
            2, "ERROR reason=alias",
            {"alias.yml": workflow("- uses: *x")})
        stand.expect(
            2, "ERROR reason=tag",
            {"tag.yml": workflow("- uses: !tag actions/checkout@v4")})

        # A duplicate uses: key within one step mapping is refused.
        stand.expect(
            2, "ERROR reason=duplicate",
            {"duplicate.yml": workflow(
                "- uses: actions/checkout@%s" % SHA,
                "  uses: actions/checkout@%s" % OTHER)})

        # A second document after --- is refused.
        stand.expect(
            2, "ERROR reason=documents",
            {"documents.yml": (
                "name: test\n"
                "jobs:\n"
                "  build:\n"
                "    steps:\n"
                "      - uses: actions/checkout@%s\n"
                "---\n"
                "name: other\n" % SHA)})

        print("action pins ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
