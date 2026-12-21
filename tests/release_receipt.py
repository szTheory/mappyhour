# SPDX-License-Identifier: Apache-2.0
"""usage: release_receipt.py

Plants release receipt defects against tools/release-receipt.py and
tools/check-release-receipt.py: an unchanged control, a canary pass and a
planted digest failure, a publish-shaped receipt, a missing, extra or duplicate
key, a bad schema, unknown values, a wrong verdict/stage relationship, bad
digests, a private token, a leading slash, malformed input and a wrong argument
count. It shows these planted cases are refused, not that every encoding of a
bad receipt would be.
"""

import copy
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

TAG_REVISION = "ab" * 20
SOURCE_DIGEST = "cd" * 20
SUBJECT_DIGEST = "sha256:" + "ef" * 32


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


def valid_receipt():
    """A complete valid draft receipt."""
    return {
        "schema_version": 1,
        "scope": "draft",
        "release": {"tag": "v0.4.0-preview", "version": "0.4.0-preview",
                    "tag_revision": TAG_REVISION, "run_id": "123",
                    "run_attempt": "1"},
        "source": {"ref": "refs/heads/main", "digest": SOURCE_DIGEST,
                   "result": "pass"},
        "gate": {"result": "pass",
                 "jobs": ["protection", "linux", "platforms", "package"]},
        "attest": {"result": "pass", "subject_digest": SUBJECT_DIGEST},
        "verify": {"result": "pass", "command": "gh attestation verify"},
        "publish": {"observed": False, "immutable": False},
        "smoke": None,
        "verdict": "pass",
        "failure_stage": None,
    }


def receipt_file(stand, name, body):
    """Write the JSON body and return the path."""
    text = json.dumps(body, sort_keys=True, indent=2) + "\n"
    return write(stand.path(name), text)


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

        # A passing smoke block needs every stage to pass, and a failing one
        # needs every stage to carry a result, so a null is never evidence.
        pass_smoke = copy.deepcopy(valid_receipt())
        pass_smoke["scope"] = "publish"
        pass_smoke["smoke"] = {"result": "pass", "stages": {
            "download": "pass", "digest": None, "attestation": "pass",
            "launch": "pass"}}
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "smoke-null.json", pass_smoke)])

        fail_smoke = copy.deepcopy(valid_receipt())
        fail_smoke["scope"] = "publish"
        fail_smoke["verdict"] = "fail"
        fail_smoke["failure_stage"] = "launch"
        fail_smoke["smoke"] = {"result": "fail", "stages": {
            "download": "pass", "digest": "pass", "attestation": "pass",
            "launch": None}}
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "smoke-fail-null.json", fail_smoke)])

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

        # A missing, extra and duplicate top-level key are shape failures.
        missing = copy.deepcopy(valid_receipt())
        del missing["verdict"]
        stand.expect(1, "FAIL reason=words",
                     [receipt_file(stand, "missing.json", missing)])

        extra = copy.deepcopy(valid_receipt())
        extra["extra"] = "x"
        stand.expect(1, "FAIL reason=words",
                     [receipt_file(stand, "extra.json", extra)])

        duplicate = json.dumps(valid_receipt(), sort_keys=True, indent=2)
        duplicate = duplicate.replace('"schema_version": 1,',
                                      '"schema_version": 1, '
                                      '"schema_version": 1,')
        stand.expect(1, "FAIL reason=words",
                     [write(stand.path("duplicate.json"), duplicate + "\n")])

        # A schema version other than 1 is a schema failure.
        bad_schema = copy.deepcopy(valid_receipt())
        bad_schema["schema_version"] = 2
        stand.expect(1, "FAIL reason=schema",
                     [receipt_file(stand, "schema.json", bad_schema)])

        # A boolean or float 1 is not the integer schema version.
        for name, value in (("schema-true", True), ("schema-float", 1.0)):
            bad_schema = copy.deepcopy(valid_receipt())
            bad_schema["schema_version"] = value
            stand.expect(1, "FAIL reason=schema",
                         [receipt_file(stand, name + ".json", bad_schema)])

        # An unknown scope and a verdict outside pass|fail are value failures.
        bad_scope = copy.deepcopy(valid_receipt())
        bad_scope["scope"] = "other"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "scope.json", bad_scope)])

        bad_verdict = copy.deepcopy(valid_receipt())
        bad_verdict["verdict"] = "maybe"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "verdict.json", bad_verdict)])

        # The verdict and the failure stage must agree.
        stage_on_pass = copy.deepcopy(valid_receipt())
        stage_on_pass["failure_stage"] = "digest"
        stand.expect(1, "FAIL reason=stage",
                     [receipt_file(stand, "stage-pass.json", stage_on_pass)])

        null_on_fail = copy.deepcopy(valid_receipt())
        null_on_fail["verdict"] = "fail"
        stand.expect(1, "FAIL reason=stage",
                     [receipt_file(stand, "stage-fail.json", null_on_fail)])

        # Bad digest shapes are value failures.
        bad_revision = copy.deepcopy(valid_receipt())
        bad_revision["release"]["tag_revision"] = "abc"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "revision.json", bad_revision)])

        bad_subject = copy.deepcopy(valid_receipt())
        bad_subject["attest"]["subject_digest"] = "sha256:xyz"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "subject.json", bad_subject)])

        # A digest with a trailing newline is not the exact shape.
        newline_revision = copy.deepcopy(valid_receipt())
        newline_revision["release"]["tag_revision"] = TAG_REVISION + "\n"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "revision-newline.json",
                                   newline_revision)])

        newline_digest = copy.deepcopy(valid_receipt())
        newline_digest["source"]["digest"] = SOURCE_DIGEST + "\n"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "digest-newline.json",
                                   newline_digest)])

        newline_subject = copy.deepcopy(valid_receipt())
        newline_subject["attest"]["subject_digest"] = SUBJECT_DIGEST + "\n"
        stand.expect(1, "FAIL reason=value",
                     [receipt_file(stand, "subject-newline.json",
                                   newline_subject)])

        # A private token and a leading slash are private failures.
        private_token = copy.deepcopy(valid_receipt())
        private_token["release"]["tag"] = "v0.4.0-preview owner"
        stand.expect(1, "FAIL reason=private",
                     [receipt_file(stand, "private.json", private_token)])

        slash = copy.deepcopy(valid_receipt())
        slash["verify"]["command"] = "/usr/bin/gh"
        stand.expect(1, "FAIL reason=private",
                     [receipt_file(stand, "slash.json", slash)])

        # An unknown --expect-stage is a usage error.
        stand.expect(2, "ERROR reason=usage",
                     [control, "--expect-stage", "bogus"])

        # The canary control (pass) ran first; now the planted failure. The
        # same receipt must pass the exact stage and fail a different one.
        canary_fail = stand.write(stand.path("canary-fail.json"),
                                  ["--scope", "canary", "--stage", "digest",
                                   "--result", "fail"],
                                  line="PASS scope=canary verdict=fail "
                                       "stage=digest")
        stand.expect(0, "PASS schema=1 scope=canary verdict=fail stage=digest",
                     [canary_fail, "--expect-stage", "digest",
                      "--expect-verdict", "fail"])
        stand.expect(1, "FAIL reason=stage",
                     [canary_fail, "--expect-stage", "gate",
                      "--expect-verdict", "fail"])
        stand.expect(1, "FAIL reason=verdict",
                     [canary_fail, "--expect-stage", "digest",
                      "--expect-verdict", "pass"])
        stand.expect(1, "FAIL reason=stage",
                     [canary, "--expect-stage", "digest"])

        # The writer refuses a non-numeric run id and a private token.
        stand.expect(2, "ERROR reason=value",
                     ["--scope", "draft", "--stage", "source", "--result",
                      "pass", "--run-id", "abc", "--output",
                      stand.path("bad-run.json")],
                     tool=WRITER, prefix=WRITER_PREFIX)
        stand.expect(2, "ERROR reason=private",
                     ["--scope", "draft", "--stage", "source", "--result",
                      "pass", "--tag", "owner", "--output",
                      stand.path("private-out.json")],
                     tool=WRITER, prefix=WRITER_PREFIX)

        print("release receipt ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
