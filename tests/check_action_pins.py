# SPDX-License-Identifier: Apache-2.0
"""usage: check_action_pins.py

Plants workflow trees against tools/check-action-pins.py: the unchanged control
passes first, then each planted shape is refused or accepted with its exact
line. It shows these planted cases are classified, not that every encoding of
an action reference would be.
"""

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(ROOT, "tools", "check-action-pins.py")
PREFIX = "action-pins: "


def environment():
    """The environment the verifier runs in."""
    return dict(os.environ)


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
            {"ci.yml": (
                "name: ci\n"
                "jobs:\n"
                "  build:\n"
                "    steps:\n"
                "      - uses: actions/checkout@"
                "3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1\n"
                "      - uses: ./.github/workflows/package.yml\n")})

        # A trailing comment and a quoted pin are still pinned.
        stand.expect(
            0, "PASS workflows=1 uses=2 pinned=2 local=0",
            {"ci.yml": (
                "name: ci\n"
                "jobs:\n"
                "  build:\n"
                "    steps:\n"
                "      - uses: actions/checkout@"
                "3d3c42e5aac5ba805825da76410c181273ba90b1 # v1\n"
                "      - uses: \"actions/upload-artifact@"
                "cf430e030ddbb5b0abf93d22962f4752f3646cd9\"\n")})

        print("action pins ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
