# SPDX-License-Identifier: Apache-2.0
"""usage: release_receipt.py

Plants release receipt defects against tools/release-receipt.py and
tools/check-release-receipt.py: an unchanged control, a canary pass, a
publish-shaped receipt, unreadable and malformed input, a wrong argument count
and an unknown writer scope. It shows these planted cases are refused, not that
every encoding of a bad receipt would be.
"""

import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
WRITER = os.path.join(ROOT, "tools", "release-receipt.py")
CHECKER = os.path.join(ROOT, "tools", "check-release-receipt.py")
PREFIX = "release-receipt-check: "
WRITER_PREFIX = "release-receipt: "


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


def write(path, text):
    with open(path, "w", encoding="utf-8") as stream:
        stream.write(text)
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

    def expect(self, status, line, arguments, tool=CHECKER, prefix=PREFIX):
        """Run a tool and require the exact status and fixed line."""
        command = [sys.executable, "-I", tool, *arguments]
        done = run(command, self.work)
        out = done.stdout.decode()
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(prefix), out
        assert out.count("\n") == 1, out
        assert self.work not in out, out
        assert done.returncode == status and out == prefix + line + "\n", (
            done.returncode, out)
        self.cases += 1

    def write(self, output, arguments, line=None):
        """Run the writer, require success and return the output path."""
        command = [sys.executable, "-I", WRITER, "--output", output, *arguments]
        done = run(command, self.work)
        out = done.stdout.decode()
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(WRITER_PREFIX), out
        assert out.count("\n") == 1, out
        assert self.work not in out, out
        assert done.returncode == 0, (done.returncode, out)
        if line is not None:
            assert out == WRITER_PREFIX + line + "\n", out
        self.cases += 1
        return output


def main():
    with tempfile.TemporaryDirectory(
            prefix="mappyhour-release-receipt-") as work:
        stand = Stand(os.path.realpath(work))

        # The unchanged control passes first.
        control = stand.write(stand.path("control.json"),
                              ["--scope", "draft", "--stage", "source",
                               "--result", "pass"],
                              line="PASS scope=draft verdict=pass "
                                   "stage=source")
        stand.expect(0, "PASS schema=1 scope=draft verdict=pass stage=none",
                     [control])

        # The same inputs write byte-identical bytes.
        again = stand.write(stand.path("again.json"),
                            ["--scope", "draft", "--stage", "source",
                             "--result", "pass"])
        with open(control, "rb") as first, open(again, "rb") as second:
            assert first.read() == second.read(), "the receipt is not stable"
        stand.cases += 1

        # A canary pass receipt round-trips.
        canary = stand.write(stand.path("canary-pass.json"),
                             ["--scope", "canary", "--stage", "digest",
                              "--result", "pass"])
        stand.expect(0, "PASS schema=1 scope=canary verdict=pass stage=none",
                     [canary, "--expect-verdict", "pass"])

        # A publish-shaped receipt carries the smoke stages and no gate.
        publish = stand.write(stand.path("publish.json"), [
            "--scope", "publish", "--stage", "launch", "--result", "pass",
            "--verify-command", "gh attestation verify",
            "--publish-observed", "--immutable",
            "--smoke-result", "pass",
            "--smoke-download", "pass", "--smoke-digest", "pass",
            "--smoke-attestation", "pass", "--smoke-launch", "pass",
        ])
        stand.expect(0, "PASS schema=1 scope=publish verdict=pass stage=none",
                     [publish, "--expect-verdict", "pass"])
        with open(publish, encoding="utf-8") as stream:
            body = json.load(stream)
        assert body["gate"]["result"] is None, body["gate"]
        assert body["attest"]["result"] is None, body["attest"]
        assert set(body["smoke"]["stages"]) == {
            "download", "digest", "attestation", "launch"}, body["smoke"]
        stand.cases += 1

        # Unreadable input, a malformed body and no arguments.
        stand.expect(2, "ERROR reason=receipt",
                     [os.path.join(work, "absent.json")])
        stand.expect(2, "ERROR reason=receipt",
                     [write(stand.path("broken.json"), "{not json\n")])
        stand.expect(2, "ERROR reason=usage", [])

        # The writer refuses an unknown scope.
        stand.expect(2, "ERROR reason=usage",
                     ["--scope", "other", "--stage", "source", "--result",
                      "pass", "--output", stand.path("unused.json")],
                     tool=WRITER, prefix=WRITER_PREFIX)

        print("release receipt ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
