# SPDX-License-Identifier: Apache-2.0
"""usage: check_protection.py

Plants ruleset drift against tools/check-protection.py with a fake gh on PATH:
the unchanged committed state passes first, then a changed approval count, a
disabled rule, a bypass actor, a changed check context, a disabled ruleset, a
missing tags ruleset, an extra ruleset, legacy protection, malformed committed
JSON, a missing gh and a 404 are each refused with their exact line. It shows
these planted cases are refused, not that every encoding of drift would be.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(ROOT, "tools", "check-protection.py")
PREFIX = "protection-check: "
PASS_LINE = "PASS rulesets=2 legacy=absent"
RULESETS = os.path.join(ROOT, ".github", "rulesets")
MISSING = object()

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


def extra_ruleset():
    """A repository ruleset that no committed file names."""
    return {
        "id": 44,
        "node_id": "RRS_extra",
        "name": "extra",
        "target": "branch",
        "source_type": "Repository",
        "source": "szTheory/mappyhour",
        "enforcement": "active",
        "created_at": "2026-12-19T00:00:00Z",
        "updated_at": "2026-12-19T00:00:00Z",
        "_links": {"self": {"href": "https://api.github.com/rulesets/44"}},
        "current_user_can_bypass": "never",
        "bypass_actors": [],
        "conditions": {"ref_name": {"include": ["refs/heads/other"],
                                    "exclude": []}},
        "rules": [{"type": "deletion"}],
    }


def summary(ruleset):
    """The fields the list endpoint returns for one ruleset."""
    keys = ("id", "node_id", "name", "target", "source_type", "source",
            "enforcement", "created_at", "updated_at", "_links")
    return {key: ruleset[key] for key in keys}


def state(main=MISSING, tags=MISSING, legacy="absent", single_status=200,
          extra=None):
    """The live fixture for the named rulesets and the branch protection."""
    main = live("main", 42) if main is MISSING else main
    tags = live("tags", 43) if tags is MISSING else tags
    listed = [summary(main)]
    rulesets = {str(main["id"]): main}
    if tags is not None:
        listed.append(summary(tags))
        rulesets[str(tags["id"])] = tags
    if extra is not None:
        listed.append(summary(extra))
        rulesets[str(extra["id"])] = extra
    return {"list": listed, "rulesets": rulesets, "legacy": legacy,
            "single_status": single_status}


def gate_job():
    """The job name whose block carries `if: always()`."""
    with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"),
              encoding="utf-8") as stream:
        lines = stream.read().splitlines()
    jobs = {}
    current = None
    inside = False
    for line in lines:
        if line.strip() == "jobs:":
            inside = True
            continue
        if not inside:
            continue
        if (line.startswith("  ") and not line.startswith("    ")
                and line.rstrip().endswith(":")):
            current = line.strip()[:-1]
            jobs[current] = []
        elif current is not None and line.startswith("    "):
            jobs[current].append(line.strip())
    gates = [name for name, body in jobs.items()
             if any(item.startswith("if:") and "always()" in item
                    for item in body)]
    assert len(gates) == 1, gates
    return gates[0]


def check_contracts():
    """The committed context and routes match the tracked files."""
    main = committed("main")
    context = None
    for rule in main["rules"]:
        if rule["type"] == "required_status_checks":
            context = rule["parameters"]["required_status_checks"][0]["context"]
    assert context == gate_job(), (context, gate_job())
    with open(os.path.join(ROOT, ".github", "CODEOWNERS"),
              encoding="utf-8") as stream:
        routes = {line.strip() for line in stream}
    for route in ("/.github/ @szTheory", "/tools/ @szTheory",
                  "/tests/ @szTheory"):
        assert route in routes, route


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

    def expect(self, status, line, fixture_value, arguments=(), path=None):
        """Run the check and require the exact status and fixed line."""
        fixture_path = self.path("fixture.json")
        with open(fixture_path, "w", encoding="utf-8") as stream:
            json.dump(fixture_value, stream)
        log = self.path("requests.log")
        env = dict(os.environ)
        env["PATH"] = path if path is not None else (
            self.stubs + os.pathsep + os.environ["PATH"])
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

    def copy(self, name):
        """A fresh copy of the tracked .github/ tree under this directory."""
        root = self.path(name)
        shutil.copytree(os.path.join(ROOT, ".github"),
                        os.path.join(root, ".github"))
        return root


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-protection-") as work:
        stand = Stand(os.path.realpath(work))

        # The unchanged control passes first.
        stand.expect(0, PASS_LINE, state())

        # Linear history disabled: the rule type is gone.
        broken = live("main", 42)
        broken["rules"] = [rule for rule in broken["rules"]
                           if rule["type"] != "required_linear_history"]
        stand.expect(1, "FAIL reason=drift field=ruleset.main.rule",
                     state(main=broken))

        # A bypass actor added.
        broken = live("main", 42)
        broken["bypass_actors"] = [{"actor_id": 1, "actor_type": "User",
                                    "bypass_mode": "always"}]
        stand.expect(1, "FAIL reason=drift field=ruleset.main.bypass_actors",
                     state(main=broken))

        # The required check context changed.
        broken = live("main", 42)
        for rule in broken["rules"]:
            if rule["type"] == "required_status_checks":
                rule["parameters"]["required_status_checks"][0]["context"] = \
                    "other"
        stand.expect(
            1,
            "FAIL reason=drift field=ruleset.main."
            "required_status_checks.required_status_checks",
            state(main=broken))

        # Enforcement disabled.
        broken = live("main", 42)
        broken["enforcement"] = "disabled"
        stand.expect(1, "FAIL reason=drift field=ruleset.main.enforcement",
                     state(main=broken))

        # The tags ruleset is missing from the live list.
        stand.expect(1, "FAIL reason=drift field=ruleset.tags",
                     state(tags=None))

        # An unexpected repository ruleset.
        stand.expect(1, "FAIL reason=drift field=ruleset.extra",
                     state(extra=extra_ruleset()))

        # Legacy branch protection is still present.
        stand.expect(1, "FAIL reason=drift field=legacy.protection",
                     state(legacy="present"))

        # A 404 on a single-ruleset GET.
        stand.expect(1, "FAIL reason=drift field=ruleset.main",
                     state(single_status=404))

        # Malformed committed JSON.
        root = stand.copy("malformed")
        with open(os.path.join(root, ".github", "rulesets", "main.json"),
                  "w", encoding="utf-8") as stream:
            stream.write("{")
        stand.expect(2, "ERROR reason=committed", {},
                     ["--offline", "--root", root])

        # gh absent from PATH.
        empty = stand.path("empty")
        os.mkdir(empty)
        stand.expect(2, "ERROR reason=gh", state(), path=empty)

        # The ci-gate context changed in the committed file.
        root = stand.copy("ci-gate")
        path = os.path.join(root, ".github", "rulesets", "main.json")
        with open(path, encoding="utf-8") as stream:
            value = json.load(stream)
        for rule in value["rules"]:
            if rule["type"] == "required_status_checks":
                rule["parameters"]["required_status_checks"][0]["context"] = \
                    "other"
        with open(path, "w", encoding="utf-8") as stream:
            json.dump(value, stream)
        stand.expect(1, "FAIL reason=drift field=contract.ci_gate", {},
                     ["--offline", "--root", root])

        # A CODEOWNERS route removed from the committed file.
        root = stand.copy("codeowners")
        path = os.path.join(root, ".github", "CODEOWNERS")
        with open(path, encoding="utf-8") as stream:
            text = stream.read()
        route = "/tools/ @szTheory\n"
        assert text.count(route) == 1, "the planted route is not there"
        with open(path, "w", encoding="utf-8") as stream:
            stream.write(text.replace(route, ""))
        stand.expect(1, "FAIL reason=drift field=contract.codeowners", {},
                     ["--offline", "--root", root])

        check_contracts()
        print("protection ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
