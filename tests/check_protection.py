# SPDX-License-Identifier: Apache-2.0
"""usage: check_protection.py

Plants ruleset drift against tools/check-protection.py with a fake gh on PATH:
the unchanged committed state passes first, then a changed approval count is
refused and names its field. It shows these planted cases are refused, not
that every encoding of drift would be.
"""

import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(ROOT, "tools", "check-protection.py")
PREFIX = "protection-check: "
PASS_LINE = "PASS rulesets=1"
RULESETS = os.path.join(ROOT, ".github", "rulesets")

STUB = r'''#!/usr/bin/env python3
import json
import os
import sys

arguments = sys.argv[1:]
method = "GET"
for flag in ("-X", "--method"):
    if flag in arguments:
        method = arguments[arguments.index(flag) + 1]
path = next(argument for argument in arguments
            if argument.startswith("repos/") or argument == "graphql")
body = ""
if "--input" in arguments and arguments[arguments.index("--input") + 1] == "-":
    body = sys.stdin.read()
with open(os.environ["MAPPY_PROTECTION_LOG"], "a", encoding="utf-8") as log:
    log.write(json.dumps({"method": method, "path": path, "body": body}) + "\n")
with open(os.environ["MAPPY_PROTECTION_FIXTURE"], encoding="utf-8") as stream:
    fixture = json.load(stream)
if "/rulesets?" in path or path.endswith("/rulesets"):
    print(json.dumps(fixture["list"]))
elif "/rulesets/" in path:
    if fixture.get("single_status") == 404:
        print(json.dumps({"message": "Not Found", "status": "404"}))
        sys.exit(1)
    print(json.dumps(fixture["rulesets"][path.rsplit("/", 1)[-1]]))
elif "/branches/main/protection" in path:
    if fixture.get("legacy") == "present":
        print(json.dumps({}))
    else:
        print(json.dumps({"message": "Branch not protected", "status": "404"}))
        sys.exit(1)
else:
    print(json.dumps({"message": "Not Found", "status": "404"}))
    sys.exit(1)
'''


def committed(name):
    with open(os.path.join(RULESETS, name + ".json"),
              encoding="utf-8") as stream:
        return json.load(stream)


def live(name="main", ident=42):
    """The committed ruleset as the API returns it, with server fields."""
    value = json.loads(json.dumps(committed(name)))
    value.update({
        "id": ident,
        "node_id": "RRS_live",
        "source_type": "Repository",
        "source": "szTheory/mappyhour",
        "created_at": "2026-12-19T00:00:00Z",
        "updated_at": "2026-12-19T00:00:00Z",
        "_links": {"self": {"href": "https://api.github.com/rulesets/%d" % ident}},
        "current_user_can_bypass": "never",
    })
    return value


def summary(ruleset):
    """The fields the list endpoint returns for one ruleset."""
    keys = ("id", "node_id", "name", "target", "source_type", "source",
            "enforcement", "created_at", "updated_at", "_links")
    return {key: ruleset[key] for key in keys}


def fixture(ruleset):
    return {
        "list": [summary(ruleset)],
        "rulesets": {str(ruleset["id"]): ruleset},
        "legacy": "absent",
        "single_status": 200,
    }


class Stand:
    """The temporary directory, the fake gh, and the cases run in it."""

    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0
        self.stubs = os.path.join(work, "stubs")
        os.mkdir(self.stubs)
        path = os.path.join(self.stubs, "gh")
        with open(path, "w", encoding="utf-8") as stream:
            stream.write(STUB)
        os.chmod(path, 0o755)

    def path(self, name):
        self.count += 1
        return os.path.join(self.work, "%d-%s" % (self.count, name))

    def expect(self, status, line, fixture_value, arguments=()):
        """Run the check and require the exact status and fixed line."""
        fixture_path = self.path("fixture.json")
        with open(fixture_path, "w", encoding="utf-8") as stream:
            json.dump(fixture_value, stream)
        log = self.path("requests.log")
        env = dict(os.environ)
        env["PATH"] = self.stubs + os.pathsep + os.environ["PATH"]
        env["MAPPY_PROTECTION_FIXTURE"] = fixture_path
        env["MAPPY_PROTECTION_LOG"] = log
        command = [sys.executable, "-I", TOOL, *arguments]
        done = subprocess.run(command, cwd=self.work, env=env, timeout=60,
                              stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out = done.stdout.decode()
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(PREFIX), out
        assert out.count("\n") == 1, out
        assert self.work not in out, out
        assert done.returncode == status and out == PREFIX + line + "\n", (
            done.returncode, out)
        self.cases += 1
        return log


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-protection-") as work:
        stand = Stand(os.path.realpath(work))

        # The unchanged committed state passes first.
        stand.expect(0, PASS_LINE, fixture(live()))

        # A planted approval-count drift is refused and names the field.
        drifted = live()
        for rule in drifted["rules"]:
            if rule["type"] == "pull_request":
                rule["parameters"]["required_approving_review_count"] = 1
        stand.expect(
            1,
            "FAIL reason=drift field="
            "ruleset.main.pull_request.required_approving_review_count",
            fixture(drifted))

        print("protection ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
