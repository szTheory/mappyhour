# SPDX-License-Identifier: Apache-2.0
"""usage: check_protection.py

Plants ruleset, settings and probe drift against tools/check-protection.py
with a fake gh on PATH: the unchanged committed state passes first, then a
changed approval count, a disabled rule, a bypass actor, a changed check
context, a disabled ruleset, a missing tags ruleset, an extra ruleset, legacy
protection, malformed committed JSON, malformed API bodies, a missing gh and a
404 are each refused with their exact line. A weakened committed main ruleset
is refused in every mode and --apply deletes no legacy protection. The apply
cases assert the write order, the settings patch body, idempotence and the
admin guard from the request log; the probe cases assert the refused move and
delete, the teardown and the leftover-tag recovery. It shows these planted
cases are refused, not that every encoding of drift would be.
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
PASS_LINE = "PASS rulesets=2 settings=7 immutable=enabled legacy=absent"
RULESETS = os.path.join(ROOT, ".github", "rulesets")
MISSING = object()
PROBE_REF = "refs/tags/v0.0.0-probe"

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
state_path = os.environ.get("MAPPY_PROTECTION_STATE")
state = {"refs": {}, "repo": None, "immutable": None, "legacy": None,
         "rulesets": {}, "disabled_seen": False, "enforcing": True}
if state_path and os.path.exists(state_path):
    with open(state_path, encoding="utf-8") as stream:
        state.update(json.load(stream))
state.setdefault("refs", {})
state.setdefault("rulesets", {})


def save():
    if state_path:
        with open(state_path, "w", encoding="utf-8") as stream:
            json.dump(state, stream)


def ok(value):
    print(json.dumps(value))


def fail(status, message="Not Found"):
    print(json.dumps({"message": message, "status": str(status)}))
    sys.exit(1)


def summary(value):
    keys = ("id", "node_id", "name", "target", "source_type", "source",
            "enforcement", "created_at", "updated_at", "_links")
    return {key: value[key] for key in keys}


def full(value, ident):
    value = dict(value)
    value.update({
        "id": ident,
        "node_id": "RRS_new",
        "source_type": "Repository",
        "source": "szTheory/mappyhour",
        "created_at": "2026-12-19T00:00:00Z",
        "updated_at": "2026-12-19T00:00:00Z",
        "_links": {"self": {"href": "https://api.github.com/rulesets/%d" % ident}},
        "current_user_can_bypass": "never",
    })
    return value


parsed = None
if body.strip():
    try:
        parsed = json.loads(body)
    except ValueError:
        parsed = None

parts = path.split("/", 3)
tail = parts[3] if len(parts) > 3 else ""
tail = tail.split("?", 1)[0]

if tail == "rulesets":
    if method == "GET":
        listed = list(fixture.get("list", []))
        listed += [summary(value) for value in state["rulesets"].values()]
        ok(listed)
    elif method == "POST":
        value = parsed if isinstance(parsed, dict) else {}
        ident = 90 + len(state["rulesets"])
        value = full(value, ident)
        state["rulesets"][str(ident)] = value
        save()
        ok(value)
    else:
        fail(404)
elif tail.startswith("rulesets/"):
    ident = tail.rsplit("/", 1)[-1]
    if method == "GET":
        if fixture.get("single_status") == 404:
            fail(404)
        if ident in state["rulesets"]:
            ok(state["rulesets"][ident])
        elif ident in fixture.get("rulesets", {}):
            ok(fixture["rulesets"][ident])
        else:
            fail(404)
    elif method == "PUT":
        value = parsed if isinstance(parsed, dict) else {}
        if (fixture.get("fail_restore") and value.get("enforcement") == "active"
                and state.get("disabled_seen")):
            fail(403, "Forbidden")
        if value.get("enforcement") == "disabled":
            state["disabled_seen"] = True
            state["enforcing"] = False
        elif value.get("enforcement") == "active":
            state["enforcing"] = True
        # Persist every PUT body so the post-write read-back exercises it.
        state["rulesets"][ident] = full(value, int(ident))
        save()
        ok(value)
    else:
        fail(404)
elif tail == "immutable-releases":
    if method == "GET":
        value = state["immutable"]
        if value is None:
            value = fixture.get("immutable")
        if value == 404:
            fail(404)
        ok(value)
    elif method == "PUT":
        if fixture.get("immutable_put", 204) != 204:
            fail(fixture.get("immutable_put", 204), "Forbidden")
        state["immutable"] = {"enabled": True, "enforced_by_owner": False}
        save()
        ok(state["immutable"])
    else:
        fail(404)
elif tail == "branches/main/protection":
    legacy = state["legacy"]
    if legacy is None:
        legacy = fixture.get("legacy", "absent")
    if method == "GET":
        if legacy == "present":
            ok({})
        else:
            fail(404, "Branch not protected")
    elif method == "DELETE":
        if legacy == "present":
            state["legacy"] = "absent"
            save()
            ok({})
        else:
            fail(404, "Branch not protected")
    else:
        fail(404)
elif tail == "git/ref/heads/main":
    ok({"ref": "refs/heads/main",
        "object": {"sha": fixture["main_sha"], "type": "commit"}})
elif tail.startswith("commits/"):
    ok({"sha": fixture["main_sha"],
        "parents": [{"sha": fixture["parent_sha"]}]})
elif tail == "git/refs":
    if method == "POST":
        value = parsed if isinstance(parsed, dict) else {}
        ref = value.get("ref")
        if ref in state["refs"]:
            fail(422, "Reference already exists")
        state["refs"][ref] = value.get("sha")
        save()
        ok({"ref": ref, "object": {"sha": value.get("sha"),
                                   "type": "commit"}})
    else:
        fail(404)
elif tail == "git/ref/tags/v0.0.0-probe":
    sha = state["refs"].get("refs/tags/v0.0.0-probe")
    if method == "GET" and sha is not None:
        ok({"ref": "refs/tags/v0.0.0-probe",
            "object": {"sha": sha, "type": "commit"}})
    else:
        fail(404)
elif tail == "git/refs/tags/v0.0.0-probe":
    ref = "refs/tags/v0.0.0-probe"
    if method == "PATCH":
        if fixture.get("refuse_move", True):
            fail(fixture.get("move_status", 422),
                 "Repository rule violations found")
        value = parsed if isinstance(parsed, dict) else {}
        state["refs"][ref] = value.get("sha")
        save()
        ok({"ref": ref, "object": {"sha": value.get("sha"),
                                   "type": "commit"}})
    elif method == "DELETE":
        if state.get("enforcing", True) and ref in state["refs"]:
            fail(fixture.get("delete_status", 422),
                 "Repository rule violations found")
        state["refs"].pop(ref, None)
        save()
        ok({})
    else:
        fail(404)
elif tail == "":
    if method == "GET":
        value = state["repo"]
        if value is None:
            value = fixture.get("repo")
        ok(value)
    elif method == "PATCH":
        value = state["repo"]
        if value is None:
            value = dict(fixture.get("repo"))
        value = dict(value)
        value.update(parsed if isinstance(parsed, dict) else {})
        state["repo"] = value
        save()
        ok(value)
    else:
        fail(404)
else:
    fail(404)
'''


def committed(name):
    with open(os.path.join(RULESETS, name + ".json"),
              encoding="utf-8") as stream:
        return json.load(stream)


def committed_settings():
    with open(os.path.join(ROOT, ".github", "repository-settings.json"),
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


def repo(admin=True, **overrides):
    """The live repository object: the committed settings and permissions."""
    value = dict(committed_settings()["settings"])
    value["permissions"] = {"admin": admin}
    value.update(overrides)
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
          extra=None, repo_value=None, immutable=MISSING, refs=None,
          main_sha="1" * 40, parent_sha="2" * 40, refuse_move=True,
          refuse_delete=True, immutable_put=204, fail_restore=False,
          move_status=422, delete_status=422):
    """The live fixture for the rulesets, settings and refs."""
    main = live("main", 42) if main is MISSING else main
    tags = live("tags", 43) if tags is MISSING else tags
    listed = []
    rulesets = {}
    if main is not None:
        listed.append(summary(main))
        rulesets[str(main["id"])] = main
    if tags is not None:
        listed.append(summary(tags))
        rulesets[str(tags["id"])] = tags
    if extra is not None:
        listed.append(summary(extra))
        rulesets[str(extra["id"])] = extra
    return {
        "list": listed,
        "rulesets": rulesets,
        "legacy": legacy,
        "single_status": single_status,
        "repo": repo() if repo_value is None else repo_value,
        "immutable": {"enabled": True} if immutable is MISSING else immutable,
        "refs": {} if refs is None else refs,
        "main_sha": main_sha,
        "parent_sha": parent_sha,
        "refuse_move": refuse_move,
        "refuse_delete": refuse_delete,
        "move_status": move_status,
        "delete_status": delete_status,
        "immutable_put": immutable_put,
        "fail_restore": fail_restore,
    }


def route(path):
    """The path after repos/{owner}/{repo}/, without a query string."""
    parts = path.split("/", 3)
    value = parts[3] if len(parts) > 3 else ""
    return value.split("?", 1)[0]


def read_log(path):
    """Every request the fake gh recorded."""
    with open(path, encoding="utf-8") as stream:
        return [json.loads(line) for line in stream if line.strip()]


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


def check_main_ruleset():
    """The committed main ruleset pins every security-relevant field."""
    main = committed("main")
    assert main["name"] == "main"
    assert main["target"] == "branch"
    assert main["enforcement"] == "active", main
    assert main["bypass_actors"] == [], main
    assert main["conditions"]["ref_name"]["include"] == ["refs/heads/main"]
    assert main["conditions"]["ref_name"]["exclude"] == [], main
    rules = {rule["type"]: rule.get("parameters", {})
             for rule in main["rules"]}
    assert set(rules) == {
        "deletion", "non_fast_forward", "required_linear_history",
        "pull_request", "required_status_checks"}, rules
    pull = rules["pull_request"]
    assert pull["required_approving_review_count"] == 0, pull
    assert pull["require_code_owner_review"] is False, pull
    assert pull["require_last_push_approval"] is False, pull
    checks = rules["required_status_checks"]["required_status_checks"]
    assert checks[0]["context"] == gate_job(), checks


def check_tags_ruleset():
    """The committed tags ruleset pins every security-relevant field."""
    tags = committed("tags")
    assert tags["name"] == "tags"
    assert tags["target"] == "tag"
    assert tags["enforcement"] == "active", tags
    assert tags["bypass_actors"] == [], tags
    assert tags["conditions"]["ref_name"]["include"] == ["refs/tags/v*"]
    assert tags["conditions"]["ref_name"]["exclude"] == [], tags
    rules = {rule["type"]: rule.get("parameters", {})
             for rule in tags["rules"]}
    assert set(rules) == {"update", "deletion", "non_fast_forward"}, rules


# The maintainer workflow must keep the policy words, the shipped maintenance
# automation and the download/verify recipe.
DOC_WORDS = (
    "required_approving_review_count", "require_code_owner_review",
    "require_last_push_approval", "bypass",
    "check-protection.py --apply", "check-protection.py --probe",
    "check-protection.py --check", "immutable", "Phase 13",
    "one operator",
    "protection-drift.yml", "PROTECTION_TOKEN",
    "protection-drift: SKIPPED reason=no-token",
    "ubuntu-24.04", "check-action-pins.py", "Dependabot", "Scorecard",
    "gh release download", "sha256sum -c", "gh attestation verify",
    "gh release verify", "gh release verify-asset", "isImmutable",
)
DOC_FORBIDDEN = ("/Users/", "/home/", "gho_", "Bearer ")


def check_docs_text(text):
    """The maintainer workflow carries the fixed words and no private token."""
    for word in DOC_WORDS:
        assert word in text, word
    for token in DOC_FORBIDDEN:
        assert token not in text, token


def check_docs():
    """The policy and recipe carry the fixed words and no token or home path."""
    with open(os.path.join(ROOT, "docs", "maintainer-workflow.md"),
              encoding="utf-8") as stream:
        text = stream.read()
    check_docs_text(text)
    with open(os.path.join(ROOT, ".github", "CODEOWNERS"),
              encoding="utf-8") as stream:
        routes = {line.strip() for line in stream}
    for route in ("/.github/ @szTheory", "/tools/ @szTheory",
                  "/tests/ @szTheory"):
        assert route in routes, route


def check_libretro_link():
    """The libretro record names the release record that repeats the match."""
    with open(os.path.join(ROOT, "docs", "libretro.md"),
              encoding="utf-8") as stream:
        text = stream.read()
    assert "docs/releases/0.4.0-preview.md" in text, \
        "docs/libretro.md does not name the release record"


class Stand:
    """The temporary directory, the fake gh, and the cases run in it."""

    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0
        self.last_state = None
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
        state_path = self.path("state.json")
        with open(state_path, "w", encoding="utf-8") as stream:
            json.dump({
                "refs": dict(fixture_value.get("refs") or {}),
                "repo": fixture_value.get("repo"),
                "immutable": fixture_value.get("immutable"),
                "legacy": fixture_value.get("legacy"),
                "rulesets": {},
                "disabled_seen": False,
                "enforcing": True,
            }, stream)
        self.last_state = state_path
        log = self.path("requests.log")
        env = dict(os.environ)
        env["PATH"] = path if path is not None else (
            self.stubs + os.pathsep + os.environ["PATH"])
        env["MAPPY_PROTECTION_FIXTURE"] = fixture_path
        env["MAPPY_PROTECTION_LOG"] = log
        env["MAPPY_PROTECTION_STATE"] = state_path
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
    settings = committed_settings()["settings"]

    def wrong(key):
        """A live value that differs from the committed one."""
        if key == "default_branch":
            return "other"
        return not settings[key]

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

        # The approval count changed.
        broken = live("main", 42)
        for rule in broken["rules"]:
            if rule["type"] == "pull_request":
                rule["parameters"]["required_approving_review_count"] = 1
        stand.expect(
            1,
            "FAIL reason=drift field=ruleset.main.pull_request."
            "required_approving_review_count",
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

        # A list item without source_type is not silently accepted.
        fixture = state()
        fixture["list"][0].pop("source_type")
        stand.expect(1, "FAIL reason=drift field=ruleset.main", fixture)

        # A single-ruleset body without rules is drift, not a pass.
        broken = live("main", 42)
        del broken["rules"]
        stand.expect(1, "FAIL reason=drift field=ruleset.main.rule",
                     state(main=broken))

        # A single-ruleset body without conditions is drift.
        broken = live("main", 42)
        del broken["conditions"]
        stand.expect(1, "FAIL reason=drift field=ruleset.main.conditions",
                     state(main=broken))

        # Without bypass_actors and an unverified bypass state, refuse.
        broken = live("main", 42)
        del broken["bypass_actors"]
        broken["current_user_can_bypass"] = "always"
        stand.expect(2, "ERROR reason=bypass-unverified", state(main=broken))

        # A GET /repos missing a pinned key is drift.
        repo_value = repo()
        del repo_value["default_branch"]
        stand.expect(1, "FAIL reason=drift field=settings.default_branch",
                     state(repo_value=repo_value))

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
        route_line = "/tools/ @szTheory\n"
        assert text.count(route_line) == 1, "the planted route is not there"
        with open(path, "w", encoding="utf-8") as stream:
            stream.write(text.replace(route_line, ""))
        stand.expect(1, "FAIL reason=drift field=contract.codeowners", {},
                     ["--offline", "--root", root])

        # A weakened committed main ruleset is refused in every mode, and
        # --apply deletes no legacy protection.
        def weakened(name, mutate, ruleset="main"):
            root = stand.copy(name)
            path = os.path.join(root, ".github", "rulesets",
                                ruleset + ".json")
            with open(path, encoding="utf-8") as stream:
                value = json.load(stream)
            mutate(value)
            with open(path, "w", encoding="utf-8") as stream:
                json.dump(value, stream)
            return root

        def disable(value):
            value["enforcement"] = "disabled"

        def drop_delete(value):
            value["rules"] = [rule for rule in value["rules"]
                              if rule["type"] != "deletion"]

        def add_bypass(value):
            value["bypass_actors"] = [{"actor_id": 1, "actor_type": "User",
                                       "bypass_mode": "always"}]

        def retarget(value):
            value["conditions"]["ref_name"]["include"] = ["refs/heads/other"]

        def exclude_main(value):
            # GitHub applies exclude over include, so this leaves main
            # unprotected even though include still names it.
            value["conditions"]["ref_name"]["exclude"] = ["refs/heads/main"]

        def approve(value):
            for rule in value["rules"]:
                if rule["type"] == "pull_request":
                    rule["parameters"]["required_approving_review_count"] = 1

        for name, mutate in (("weaken-disabled", disable),
                             ("weaken-delete", drop_delete),
                             ("weaken-bypass", add_bypass),
                             ("weaken-retarget", retarget),
                             ("weaken-exclude", exclude_main),
                             ("weaken-approve", approve)):
            root = weakened(name, mutate)
            stand.expect(2, "ERROR reason=committed", {},
                         ["--offline", "--root", root])
            log = stand.expect(2, "ERROR reason=committed",
                               state(legacy="present"),
                               ["--apply", "--root", root])
            assert not os.path.exists(log), log

        # A weakened committed tags ruleset is refused too, so a bypass actor
        # or an exclude that neutralizes release-tag immutability cannot ship.
        def tag_disable(value):
            value["enforcement"] = "disabled"

        def tag_drop_update(value):
            value["rules"] = [rule for rule in value["rules"]
                              if rule["type"] != "update"]

        def tag_bypass(value):
            value["bypass_actors"] = [{"actor_id": 1, "actor_type": "User",
                                       "bypass_mode": "always"}]

        def tag_exclude(value):
            value["conditions"]["ref_name"]["exclude"] = ["refs/tags/v*"]

        for name, mutate in (("weaken-tag-disabled", tag_disable),
                             ("weaken-tag-update", tag_drop_update),
                             ("weaken-tag-bypass", tag_bypass),
                             ("weaken-tag-exclude", tag_exclude)):
            root = weakened(name, mutate, "tags")
            stand.expect(2, "ERROR reason=committed", {},
                         ["--offline", "--root", root])
            log = stand.expect(2, "ERROR reason=committed",
                               state(legacy="present"),
                               ["--apply", "--root", root])
            assert not os.path.exists(log), log

        # The first apply: POST both rulesets, PATCH settings, delete legacy.
        log = stand.expect(
            0, "PASS applied rulesets=2 settings=7 legacy=removed",
            state(main=None, tags=None, legacy="present",
                  repo_value=repo(allow_merge_commit=True,
                                  delete_branch_on_merge=False)),
            ["--apply"])
        requests = read_log(log)
        writes = [item for item in requests if item["method"] != "GET"]
        assert [(item["method"], route(item["path"])) for item in writes] == [
            ("POST", "rulesets"), ("POST", "rulesets"),
            ("PATCH", ""), ("DELETE", "branches/main/protection")], writes
        posts = [item for item in writes if item["method"] == "POST"]
        assert [json.loads(item["body"])["name"] for item in posts] == [
            "main", "tags"], posts
        assert not [item for item in writes
                    if route(item["path"]) == "immutable-releases"], writes
        patch = next(item for item in writes if item["method"] == "PATCH")
        body = json.loads(patch["body"])
        assert set(body) == set(settings), body
        assert "immutable_releases" not in body, body

        # The second apply: PUT each ruleset by id and POST none.
        log = stand.expect(
            0, "PASS applied rulesets=2 settings=7 legacy=absent", state(),
            ["--apply"])
        writes = [item for item in read_log(log) if item["method"] != "GET"]
        assert sorted(route(item["path"]) for item in writes
                      if item["method"] == "PUT") == [
            "rulesets/42", "rulesets/43"], writes
        assert not [item for item in writes if item["method"] == "POST"], writes
        puts = {route(item["path"]): json.loads(item["body"])
                for item in writes if item["method"] == "PUT"}
        assert puts["rulesets/42"] == committed("main"), puts["rulesets/42"]
        assert puts["rulesets/43"] == committed("tags"), puts["rulesets/43"]

        # Immutable releases disabled live: one PUT enables them.
        log = stand.expect(
            0, "PASS applied rulesets=2 settings=7 legacy=absent",
            state(immutable={"enabled": False}), ["--apply"])
        writes = [item for item in read_log(log) if item["method"] != "GET"]
        assert [(item["method"], route(item["path"])) for item in writes
                if route(item["path"]) == "immutable-releases"] == [
            ("PUT", "immutable-releases")], writes

        # A refused immutable PUT is a named owner step, not a silent pass.
        log = stand.expect(
            1, "FAIL reason=owner-step field=immutable-releases",
            state(immutable={"enabled": False}, immutable_put=403),
            ["--apply"])
        writes = [item for item in read_log(log) if item["method"] != "GET"]
        assert not [item for item in writes
                    if item["method"] == "DELETE"], writes

        # A token without administration writes nothing.
        log = stand.expect(2, "ERROR reason=not-admin",
                           state(repo_value=repo(admin=False)), ["--apply"])
        assert not [item for item in read_log(log)
                    if item["method"] != "GET"]

        # Every settings key drifts and is named.
        for key in settings:
            stand.expect(1, "FAIL reason=drift field=settings.%s" % key,
                         state(repo_value=repo(**{key: wrong(key)})))

        # A token that cannot see the settings is unverified, never drift.
        stand.expect(2, "ERROR reason=settings-unverified",
                     state(repo_value=repo(**{key: None for key in settings})))
        omitted = repo()
        for key in settings:
            if key != "default_branch":
                del omitted[key]
        stand.expect(2, "ERROR reason=settings-unverified",
                     state(repo_value=omitted))

        # A 404 from immutable releases means disabled, not an error.
        stand.expect(1, "FAIL reason=drift field=settings.immutable_releases",
                     state(immutable=404))

        # Malformed committed settings.
        root = stand.copy("settings-json")
        with open(os.path.join(root, ".github", "repository-settings.json"),
                  "w", encoding="utf-8") as stream:
            stream.write("{")
        stand.expect(2, "ERROR reason=committed", {},
                     ["--offline", "--root", root])

        # The probe: the forced move and the delete are refused, and the
        # teardown restores the tag rules with active enforcement.
        log = stand.expect(0, "PASS probe=refused", state(), ["--probe"])
        requests = read_log(log)
        creates = [item for item in requests
                   if item["method"] == "POST" and route(item["path"]) == "git/refs"]
        assert len(creates) == 1, creates
        assert json.loads(creates[0]["body"])["ref"] == PROBE_REF, creates
        for item in requests:
            if "refs/tags/" in item["path"]:
                assert item["path"].endswith("v0.0.0-probe"), item
        bodies = [json.loads(item["body"]) for item in requests
                  if item["method"] == "PUT"
                  and route(item["path"]) == "rulesets/43"]
        assert [body["enforcement"] for body in bodies] == [
            "disabled", "active"], bodies
        known_good = committed("tags")
        for body, enforcement in zip(bodies, ("disabled", "active")):
            # The teardown PUTs the known-good live body, never a partial one.
            assert body == dict(known_good, enforcement=enforcement), body
        with open(stand.last_state, encoding="utf-8") as stream:
            assert PROBE_REF not in json.load(stream)["refs"]

        # An allowed forced move is not a refusal.
        log = stand.expect(1, "FAIL reason=probe-not-refused",
                           state(refuse_move=False), ["--probe"])
        modes = [json.loads(item["body"])["enforcement"]
                 for item in read_log(log)
                 if item["method"] == "PUT"
                 and route(item["path"]) == "rulesets/43"]
        assert modes[-2:] == ["disabled", "active"], modes

        # Only 409/422 is a ruleset refusal; any other status is an API error.
        for status in (500, 403):
            stand.expect(2, "ERROR reason=api",
                         state(move_status=status), ["--probe"])
            stand.expect(2, "ERROR reason=api",
                         state(delete_status=status), ["--probe"])

        # A tag ruleset body that lost its rules is refused, not used for the
        # teardown (a degenerate keyed body is not a complete body).
        broken = live("tags", 43)
        broken["rules"] = []
        stand.expect(2, "ERROR reason=api", state(tags=broken), ["--probe"])

        # A tag ruleset body without conditions.ref_name is refused too.
        broken = live("tags", 43)
        broken["conditions"] = {}
        stand.expect(2, "ERROR reason=api", state(tags=broken), ["--probe"])

        # A failed restoration is an error, not a pass.
        stand.expect(2, "ERROR reason=probe-restore",
                     state(fail_restore=True), ["--probe"])

        # A leftover probe tag is recovered before the new one is created.
        log = stand.expect(
            0, "PASS probe=refused",
            state(refs={PROBE_REF: "3" * 40}), ["--probe"])
        writes = [item for item in read_log(log) if item["method"] != "GET"]
        assert [(item["method"], route(item["path"])) for item in writes[:4]] == [
            ("PUT", "rulesets/43"),
            ("DELETE", "git/refs/tags/v0.0.0-probe"),
            ("PUT", "rulesets/43"),
            ("POST", "git/refs")], writes

        check_docs()
        # Plant defects in the maintainer workflow text; each must be refused.
        with open(os.path.join(ROOT, "docs", "maintainer-workflow.md"),
                  encoding="utf-8") as stream:
            docs_text = stream.read()

        def refuses(mutate):
            mutated = mutate(docs_text)
            assert mutated != docs_text, \
                "the planted doc defect did not change the text"
            try:
                check_docs_text(mutated)
            except AssertionError:
                stand.cases += 1
                return
            raise AssertionError("the planted doc defect passed")

        for word in ("Phase 13", "PROTECTION_TOKEN", "ubuntu-24.04",
                     "check-action-pins.py", "Dependabot"):
            refuses(lambda value, word=word: value.replace(word, ""))
        refuses(lambda value: value + "\n/Users/x\n")
        check_libretro_link()
        check_contracts()
        check_main_ruleset()
        check_tags_ruleset()
        print("protection ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
