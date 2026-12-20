#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-protection.py [--check | --apply | --probe]
                             [--offline] [--root DIR]

Compares the committed repository rulesets under .github/rulesets/ and the
committed settings in .github/repository-settings.json with the live
repository read through gh, or, with --offline, validates the committed files
without any network call. --apply creates or updates both rulesets, patches
the settings, enables immutable releases when needed, and removes the legacy
branch protection last. --probe proves the tag ruleset refuses a forced move
and a delete. Prints one fixed line and never a token, header, path or
exception text. Exit status 0: PASS; 1: FAIL; 2: the check could not run.
"""

import argparse
import json
import os
import selectors
import subprocess
import sys
import threading
import time

# Every reason an ERROR line can give.
USAGE = "usage"
GH = "gh"
API = "api"
JSON = "json"
NOT_ADMIN = "not-admin"
COMMITTED = "committed"
BYPASS_UNVERIFIED = "bypass-unverified"
SETTINGS_UNVERIFIED = "settings-unverified"
PROBE_EXISTS = "probe-exists"
PROBE_RESTORE = "probe-restore"
INTERNAL = "internal"

# Every reason a FAIL line can give.
DRIFT = "drift"
PROBE_NOT_REFUSED = "probe-not-refused"
OWNER_STEP = "owner-step"

# Bounds on the committed files and the API responses.
LIMIT = 64 * 1024

# A stalled gh call is killed and reported as an API error.
TIMEOUT = 60

# The seven repository settings the committed wrapper pins.
SETTINGS_KEYS = (
    "default_branch", "allow_merge_commit", "allow_squash_merge",
    "allow_rebase_merge", "delete_branch_on_merge", "allow_update_branch",
    "allow_auto_merge",
)

# The one tag the probe creates; no real release tag is named.
PROBE_REF = "refs/tags/v0.0.0-probe"

# The fields the server assigns; the comparison ignores them.
SERVER_FIELDS = frozenset((
    "id", "node_id", "created_at", "updated_at", "source", "source_type",
    "_links", "current_user_can_bypass",
))

# The rules a committed ruleset must carry to protect refs/heads/main.
MAIN_RULES = frozenset((
    "deletion", "non_fast_forward", "pull_request",
    "required_linear_history", "required_status_checks",
))

# The rules a committed ruleset must carry to keep release tags immutable.
TAG_RULES = frozenset(("update", "deletion", "non_fast_forward"))


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


def checkout():
    """The checkout that holds this script, whose .github/ is read."""
    return os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def read(path):
    """The bounded UTF-8 text of a file."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(LIMIT + 1)
    except OSError:
        raise Stop(COMMITTED)
    if len(data) > LIMIT:
        raise Stop(COMMITTED)
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Stop(COMMITTED)


def json_file(path):
    """The parsed JSON of a committed file."""
    try:
        return json.loads(read(path))
    except json.JSONDecodeError:
        raise Stop(COMMITTED)


def shape(ruleset):
    """Refuse a committed ruleset that is not the API's shape."""
    if not isinstance(ruleset, dict):
        raise Stop(COMMITTED)
    if not isinstance(ruleset.get("name"), str) or not ruleset["name"]:
        raise Stop(COMMITTED)
    if ruleset.get("target") not in ("branch", "tag"):
        raise Stop(COMMITTED)
    if ruleset.get("enforcement") not in ("active", "disabled"):
        raise Stop(COMMITTED)
    if not isinstance(ruleset.get("bypass_actors"), list):
        raise Stop(COMMITTED)
    conditions = ruleset.get("conditions")
    if not isinstance(conditions, dict):
        raise Stop(COMMITTED)
    ref_name = conditions.get("ref_name")
    if not isinstance(ref_name, dict):
        raise Stop(COMMITTED)
    for key in ("include", "exclude"):
        values = ref_name.get(key)
        if not isinstance(values, list) or not all(
                isinstance(value, str) for value in values):
            raise Stop(COMMITTED)
    rules = ruleset.get("rules")
    if not isinstance(rules, list):
        raise Stop(COMMITTED)
    for rule in rules:
        if not isinstance(rule, dict) or not isinstance(rule.get("type"), str):
            raise Stop(COMMITTED)
        if "parameters" in rule and not isinstance(rule["parameters"], dict):
            raise Stop(COMMITTED)


def rulesets(root):
    """Every committed ruleset under .github/rulesets/, in file order."""
    directory = os.path.join(root, ".github", "rulesets")
    try:
        names = sorted(name for name in os.listdir(directory)
                       if name.endswith(".json"))
    except OSError:
        raise Stop(COMMITTED)
    if not names:
        raise Stop(COMMITTED)
    loaded = []
    for name in names:
        value = json_file(os.path.join(directory, name))
        shape(value)
        loaded.append(value)
    return loaded


def settings(root):
    """The committed settings wrapper, validated."""
    value = json_file(os.path.join(
        root, ".github", "repository-settings.json"))
    if not isinstance(value, dict):
        raise Stop(COMMITTED)
    pinned = value.get("settings")
    if not isinstance(pinned, dict) or set(pinned) != set(SETTINGS_KEYS):
        raise Stop(COMMITTED)
    branch = pinned["default_branch"]
    if not isinstance(branch, str) or not branch:
        raise Stop(COMMITTED)
    for key in SETTINGS_KEYS[1:]:
        if not isinstance(pinned[key], bool):
            raise Stop(COMMITTED)
    if not isinstance(value.get("immutable_releases"), bool):
        raise Stop(COMMITTED)
    return value


def gh(*arguments, body=None):
    """The exit status and bounded stdout of one bounded gh call.

    stdout is read at most LIMIT + 1 bytes under a wall-clock deadline, so a
    broken or hostile API/proxy response cannot be buffered whole. The request
    body, if any, is written from a helper thread so a large body cannot
    deadlock against the bounded read. A timeout or an over-limit response
    kills the child and reports an API error.
    """
    command = ["gh", *arguments]
    try:
        child = subprocess.Popen(
            command,
            stdin=subprocess.DEVNULL if body is None else subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    except OSError:
        raise Stop(GH)
    deadline = time.monotonic() + TIMEOUT
    chunks = []
    total = 0
    writer = None
    if body is not None:
        def write_body():
            try:
                child.stdin.write(body)
                child.stdin.close()
            except (OSError, ValueError):
                pass
        writer = threading.Thread(target=write_body, daemon=True)
        writer.start()
    selector = selectors.DefaultSelector()
    try:
        selector.register(child.stdout, selectors.EVENT_READ)
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise Stop(API)
            if not selector.select(remaining):
                raise Stop(API)
            chunk = os.read(child.stdout.fileno(), min(LIMIT + 1 - total, 65536))
            if not chunk:
                break
            chunks.append(chunk)
            total += len(chunk)
            if total > LIMIT:
                raise Stop(API)
        child.wait(timeout=max(0.0, deadline - time.monotonic()))
    except Stop:
        child.kill()
        child.wait()
        raise
    except subprocess.TimeoutExpired:
        child.kill()
        child.wait()
        raise Stop(API)
    except OSError:
        child.kill()
        child.wait()
        raise Stop(GH)
    finally:
        selector.close()
        if writer is not None:
            writer.join()
    return child.returncode, b"".join(chunks)


def attempt(path, method="GET", body=None):
    """The HTTP status and parsed body of one gh api call.

    A 2xx is status 0. A refused write keeps its status so the probe can
    require a non-2xx without treating it as an error.
    """
    arguments = ["api", "-X", method, path]
    if body is not None:
        arguments += ["--input", "-"]
    returncode, out = gh(*arguments, body=body)
    if not out.strip():
        if returncode == 0:
            return 0, None
        raise Stop(API)
    try:
        value = json.loads(out.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        raise Stop(GH if returncode != 0 else API)
    if returncode == 0:
        return 0, value
    status = value.get("status") if isinstance(value, dict) else None
    try:
        return int(status), value
    except (TypeError, ValueError):
        raise Stop(API)


def api(path, method="GET", body=None, allow_404=False):
    """The status and parsed body of one gh api call; 404 is optional."""
    status, value = attempt(path, method, body)
    if status == 0:
        return 0, value
    if status == 404 and allow_404:
        return 404, None
    raise Stop(API)


def listing():
    """The live repository rulesets by name, as ids."""
    status, listed = api(
        "repos/{owner}/{repo}/rulesets?includes_parents=false&per_page=100")
    if not isinstance(listed, list):
        raise Stop(API)
    by_name = {}
    for item in listed:
        if isinstance(item, dict) and item.get("source_type") == "Repository":
            name = item.get("name")
            if isinstance(name, str):
                by_name[name] = item.get("id")
    return by_name


def immutable_enabled():
    """The live immutable-release flag; a 404 means disabled."""
    status, value = api(
        "repos/{owner}/{repo}/immutable-releases", allow_404=True)
    if status == 404:
        return False
    if not isinstance(value, dict) or not isinstance(value.get("enabled"), bool):
        raise Stop(API)
    return value["enabled"]


def drift(committed, live):
    """The first drifted field path, or None."""
    name = committed["name"]
    bypass_state = live.get("current_user_can_bypass")
    live = {key: value for key, value in live.items()
            if key not in SERVER_FIELDS}
    for key in ("name", "target", "enforcement", "conditions"):
        if key in committed and committed[key] != live.get(key):
            return "ruleset.%s.%s" % (name, key)
    if "bypass_actors" in live:
        if committed.get("bypass_actors") != live["bypass_actors"]:
            return "ruleset.%s.bypass_actors" % name
    elif bypass_state != "never":
        raise Stop(BYPASS_UNVERIFIED)
    want = {rule["type"]: rule.get("parameters", {})
            for rule in committed["rules"]}
    got = {rule["type"]: rule.get("parameters", {})
           for rule in live.get("rules", [])}
    if set(want) != set(got):
        return "ruleset.%s.rule" % name
    for kind, parameters in want.items():
        for parameter, value in parameters.items():
            if got[kind].get(parameter) != value:
                return "ruleset.%s.%s.%s" % (name, kind, parameter)
    return None


def status_context(ruleset):
    """The committed required check context, or None."""
    for rule in ruleset["rules"]:
        if rule["type"] == "required_status_checks":
            parameters = rule.get("parameters", {})
            checks = parameters.get("required_status_checks")
            if isinstance(checks, list) and checks and isinstance(checks[0], dict):
                return checks[0].get("context")
    return None


def gate_job(root):
    """The job name whose block carries `if: always()`."""
    lines = read(os.path.join(
        root, ".github", "workflows", "ci.yml")).splitlines()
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
    if len(gates) != 1:
        raise Stop(COMMITTED)
    return gates[0]


def codeowners(root):
    """The stripped lines of the committed CODEOWNERS."""
    return {line.strip() for line in read(
        os.path.join(root, ".github", "CODEOWNERS")).splitlines()}


def contracts(root, committed):
    """The first static contract drift, or None."""
    main = next((ruleset for ruleset in committed
                 if ruleset.get("name") == "main"), None)
    if main is None or status_context(main) != gate_job(root):
        return "contract.ci_gate"
    routes = codeowners(root)
    for route in ("/.github/ @szTheory", "/tools/ @szTheory",
                  "/tests/ @szTheory"):
        if route not in routes:
            return "contract.codeowners"
    return None


def require_main_protection(root, committed):
    """Refuse unless a committed active ruleset protects refs/heads/main.

    --apply deletes legacy branch protection last, so every mode proves first
    that the committed set it would apply leaves main protected.
    """
    gate = gate_job(root)
    for ruleset in committed:
        if (ruleset.get("target") != "branch"
                or ruleset.get("enforcement") != "active"
                or ruleset.get("bypass_actors") != []):
            continue
        # GitHub applies exclude over include, so an exclude that matches main
        # leaves it unprotected even when include names it. The committed shape
        # pins exclude to [], so require that.
        ref_name = ruleset["conditions"]["ref_name"]
        if "refs/heads/main" not in ref_name["include"] or ref_name["exclude"]:
            continue
        rules = {rule["type"]: rule.get("parameters", {})
                 for rule in ruleset["rules"]}
        if not MAIN_RULES <= set(rules):
            continue
        if status_context(ruleset) != gate:
            continue
        if rules["pull_request"].get(
                "required_approving_review_count") != 0:
            continue
        return
    raise Stop(COMMITTED)


def require_tag_protection(committed):
    """Refuse unless a committed active ruleset keeps refs/tags/v* immutable.

    The release-tag ruleset is what keeps a published tag immutable, so every
    mode proves the committed set carries it before applying or probing.
    """
    for ruleset in committed:
        if (ruleset.get("target") != "tag"
                or ruleset.get("enforcement") != "active"
                or ruleset.get("bypass_actors") != []):
            continue
        ref_name = ruleset["conditions"]["ref_name"]
        if "refs/tags/v*" not in ref_name["include"] or ref_name["exclude"]:
            continue
        rules = {rule["type"] for rule in ruleset["rules"]}
        if TAG_RULES <= rules:
            return
    raise Stop(COMMITTED)


def check_live(committed, config):
    """Compare every committed ruleset and setting with the live state."""
    by_name = listing()
    for ruleset in committed:
        name = ruleset["name"]
        if name not in by_name:
            return 1, "FAIL reason=%s field=ruleset.%s" % (DRIFT, name)
        ident = by_name[name]
        if not isinstance(ident, int):
            raise Stop(API)
        status, live = api(
            "repos/{owner}/{repo}/rulesets/%d" % ident, allow_404=True)
        if status == 404:
            return 1, "FAIL reason=%s field=ruleset.%s" % (DRIFT, name)
        if not isinstance(live, dict):
            raise Stop(API)
        rules = live.get("rules", [])
        if not isinstance(rules, list) or not all(
                isinstance(rule, dict) and isinstance(rule.get("type"), str)
                for rule in rules):
            raise Stop(API)
        field = drift(ruleset, live)
        if field is not None:
            return 1, "FAIL reason=%s field=%s" % (DRIFT, field)
    committed_names = {ruleset["name"] for ruleset in committed}
    for name in by_name:
        if name not in committed_names:
            return 1, "FAIL reason=%s field=ruleset.extra" % DRIFT
    status, repo = api("repos/{owner}/{repo}")
    if not isinstance(repo, dict):
        raise Stop(API)
    # The token may not see the merge settings at all: GitHub omits them from
    # the repository object without Administration read. A wholly absent group
    # is a permission gap, never drift; a single missing key still is drift.
    merge_keys = [key for key in SETTINGS_KEYS if key != "default_branch"]
    if not any(key in repo for key in merge_keys) or any(
            key in repo and repo[key] is None for key in merge_keys):
        raise Stop(SETTINGS_UNVERIFIED)
    for key in SETTINGS_KEYS:
        if repo.get(key) != config["settings"][key]:
            return 1, "FAIL reason=%s field=settings.%s" % (DRIFT, key)
    enabled = immutable_enabled()
    if enabled != config["immutable_releases"]:
        return 1, "FAIL reason=%s field=settings.immutable_releases" % DRIFT
    status, _ = api("repos/{owner}/{repo}/branches/main/protection",
                    allow_404=True)
    if status == 0:
        return 1, "FAIL reason=%s field=legacy.protection" % DRIFT
    return 0, "PASS rulesets=%d settings=%d immutable=%s legacy=absent" % (
        len(committed), len(SETTINGS_KEYS),
        "enabled" if enabled else "disabled")


def admin():
    """Refuse a token without repository administration before any write."""
    status, repo = api("repos/{owner}/{repo}")
    if not isinstance(repo, dict):
        raise Stop(API)
    permissions = repo.get("permissions")
    if not isinstance(permissions, dict) or permissions.get("admin") is not True:
        raise Stop(NOT_ADMIN)


def put_immutable():
    """Enable immutable releases; False when the write is refused."""
    returncode, _ = gh(
        "api", "-X", "PUT", "repos/{owner}/{repo}/immutable-releases")
    return returncode == 0


def apply(root, config, committed):
    """Create or update both rulesets, patch settings, delete legacy last."""
    admin()
    by_name = listing()
    for ruleset in committed:
        body = json.dumps(ruleset).encode("utf-8")
        ident = by_name.get(ruleset["name"])
        if ident is None:
            api("repos/{owner}/{repo}/rulesets", method="POST", body=body)
        else:
            if not isinstance(ident, int):
                raise Stop(API)
            api("repos/{owner}/{repo}/rulesets/%d" % ident,
                method="PUT", body=body)
    api("repos/{owner}/{repo}", method="PATCH",
        body=json.dumps(config["settings"]).encode("utf-8"))
    if config["immutable_releases"] and not immutable_enabled():
        if not put_immutable():
            return 1, "FAIL reason=%s field=immutable-releases" % OWNER_STEP
    # Never delete the legacy protection unless the committed set leaves main
    # protected.
    require_main_protection(root, committed)
    status, _ = api("repos/{owner}/{repo}/branches/main/protection",
                    method="DELETE", allow_404=True)
    legacy = "removed" if status == 0 else "absent"
    outcome, line = check_live(committed, config)
    if outcome != 0:
        return outcome, line
    return 0, "PASS applied rulesets=%d settings=%d legacy=%s" % (
        len(committed), len(SETTINGS_KEYS), legacy)


def full_ruleset(value):
    """True when a body carries every field a replacing PUT must carry.

    A body that keeps the keys but has lost their contents (empty rules, no
    ref_name) would reset the rules on PUT, so only a body that still carries
    the known-good content is complete.
    """
    if not isinstance(value, dict):
        return False
    rules = value.get("rules")
    if not isinstance(rules, list) or not rules:
        return False
    if not all(isinstance(rule, dict) and isinstance(rule.get("type"), str)
               for rule in rules):
        return False
    conditions = value.get("conditions")
    if not isinstance(conditions, dict):
        return False
    ref_name = conditions.get("ref_name")
    if not isinstance(ref_name, dict):
        return False
    for key in ("include", "exclude"):
        values = ref_name.get(key)
        if not isinstance(values, list) or not all(
                isinstance(item, str) for item in values):
            return False
    if not isinstance(value.get("bypass_actors"), list):
        return False
    return True


def ruleset_body(live):
    """The live ruleset without the fields the server assigns.

    A partial body risks replacing the rules with defaults, so every rule,
    condition and bypass field is carried; only the read-only fields go.
    """
    return {key: value for key, value in live.items()
            if key not in SERVER_FIELDS}


def tag_ruleset():
    """The active live tag ruleset's id and full body."""
    ident = listing().get("tags")
    if not isinstance(ident, int):
        raise Stop(API)
    status, live = api("repos/{owner}/{repo}/rulesets/%d" % ident)
    if not full_ruleset(live) or live.get("enforcement") != "active":
        raise Stop(API)
    return ident, live


def probe_exists():
    """True when the temporary probe tag is already present."""
    status, _ = api("repos/{owner}/{repo}/git/ref/tags/v0.0.0-probe",
                    allow_404=True)
    return status == 0


def recover(ident, live):
    """Disable, delete a leftover probe tag, and re-enable enforcement."""
    failed = False
    payload = ruleset_body(live)
    try:
        api("repos/{owner}/{repo}/rulesets/%d" % ident, method="PUT",
            body=json.dumps(dict(payload, enforcement="disabled")).encode(
                "utf-8"))
    except Stop:
        failed = True
    if not failed:
        try:
            status, _ = attempt(
                "repos/{owner}/{repo}/git/refs/tags/v0.0.0-probe",
                method="DELETE")
            if status not in (0, 404):
                failed = True
        except Stop:
            failed = True
    try:
        api("repos/{owner}/{repo}/rulesets/%d" % ident, method="PUT",
            body=json.dumps(dict(payload, enforcement="active")).encode(
                "utf-8"))
    except Stop:
        failed = True
    if failed:
        raise Stop(PROBE_EXISTS)


def restore(ident, live):
    """Always disable, remove the probe tag, and restore active enforcement.

    The replacing PUT always carries the known-good live body captured by
    tag_ruleset(); a freshly GETted body could have lost its contents and
    would reset the rules on PUT.
    """
    failed = False
    payload = ruleset_body(live)
    try:
        api("repos/{owner}/{repo}/rulesets/%d" % ident, method="PUT",
            body=json.dumps(dict(payload, enforcement="disabled")).encode(
                "utf-8"))
    except Stop:
        failed = True
    try:
        api("repos/{owner}/{repo}/git/refs/tags/v0.0.0-probe",
            method="DELETE", allow_404=True)
    except Stop:
        failed = True
    try:
        api("repos/{owner}/{repo}/rulesets/%d" % ident, method="PUT",
            body=json.dumps(dict(payload, enforcement="active")).encode(
                "utf-8"))
    except Stop:
        failed = True
    if failed:
        raise Stop(PROBE_RESTORE)


def shas():
    """The main commit and a different parent commit."""
    status, ref = api("repos/{owner}/{repo}/git/ref/heads/main")
    if not isinstance(ref, dict) or not isinstance(ref.get("object"), dict):
        raise Stop(API)
    main = ref["object"].get("sha")
    if not isinstance(main, str) or not main:
        raise Stop(API)
    status, commit = api("repos/{owner}/{repo}/commits/%s" % main)
    parents = commit.get("parents") if isinstance(commit, dict) else None
    if (not isinstance(parents, list) or not parents
            or not isinstance(parents[0], dict)):
        raise Stop(API)
    other = parents[0].get("sha")
    if not isinstance(other, str) or not other or other == main:
        raise Stop(API)
    return main, other


def refusals(main, other):
    """True when the host refused both the forced move and the delete."""
    move, _ = attempt("repos/{owner}/{repo}/git/refs/tags/v0.0.0-probe",
                      method="PATCH",
                      body=json.dumps({"sha": other, "force": True}).encode(
                          "utf-8"))
    # Only 409 and 422 are a ruleset refusal; any other non-2xx is an error.
    if move not in (0, 409, 422):
        raise Stop(API)
    status, ref = api("repos/{owner}/{repo}/git/ref/tags/v0.0.0-probe")
    if not isinstance(ref, dict) or not isinstance(ref.get("object"), dict):
        raise Stop(API)
    sha = ref["object"].get("sha")
    if not isinstance(sha, str):
        raise Stop(API)
    moved = move == 0 or sha != main
    delete, _ = attempt("repos/{owner}/{repo}/git/refs/tags/v0.0.0-probe",
                        method="DELETE")
    if delete not in (0, 409, 422):
        raise Stop(API)
    return move in (409, 422) and not moved and delete in (409, 422)


def probe(root, config, committed):
    """Prove the tag ruleset refuses a forced move and a delete."""
    require_main_protection(root, committed)
    admin()
    ident, live = tag_ruleset()
    if probe_exists():
        recover(ident, live)
    main, other = shas()
    api("repos/{owner}/{repo}/git/refs", method="POST",
        body=json.dumps({"ref": PROBE_REF, "sha": main}).encode("utf-8"))
    try:
        refused = refusals(main, other)
    finally:
        restore(ident, live)
    outcome, line = check_live(committed, config)
    if outcome != 0:
        raise Stop(PROBE_RESTORE)
    if not refused:
        return 1, "FAIL reason=%s" % PROBE_NOT_REFUSED
    return 0, "PASS probe=refused"


def check(arguments):
    parser = Arguments(add_help=False, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--apply", action="store_true")
    mode.add_argument("--probe", action="store_true")
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--root")
    parsed = parser.parse_args(arguments)
    if parsed.offline and (parsed.apply or parsed.probe):
        raise Stop(USAGE)
    root = os.path.abspath(parsed.root) if parsed.root else checkout()
    committed = rulesets(root)
    config = settings(root)
    field = contracts(root, committed)
    if field is not None:
        return 1, "FAIL reason=%s field=%s" % (DRIFT, field)
    require_main_protection(root, committed)
    require_tag_protection(committed)
    if parsed.offline:
        return 0, "PASS rulesets=%d settings=%d" % (
            len(committed), len(SETTINGS_KEYS))
    # gh resolves {owner}/{repo} from the working directory, so live calls run
    # from the checkout whose committed files were read.
    os.chdir(root)
    if parsed.apply:
        return apply(root, config, committed)
    if parsed.probe:
        return probe(root, config, committed)
    return check_live(committed, config)


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = check(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR reason=%s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR reason=%s" % INTERNAL
    print("protection-check: " + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
