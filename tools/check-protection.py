#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-protection.py [--check | --apply | --probe]
                             [--offline] [--root DIR]

Compares the committed repository rulesets under .github/rulesets/ with the
live rulesets read through gh, or, with --offline, validates the committed
files without any network call. Prints one fixed line and never a token,
header, path or exception text. Exit status 0: PASS; 1: FAIL; 2: the check
could not run.
"""

import argparse
import json
import os
import subprocess
import sys

# Every reason an ERROR line can give.
USAGE = "usage"
GH = "gh"
API = "api"
JSON = "json"
NOT_ADMIN = "not-admin"
COMMITTED = "committed"
BYPASS_UNVERIFIED = "bypass-unverified"
PROBE_EXISTS = "probe-exists"
PROBE_RESTORE = "probe-restore"
INTERNAL = "internal"

# Every reason a FAIL line can give.
DRIFT = "drift"
PROBE_NOT_REFUSED = "probe-not-refused"
OWNER_STEP = "owner-step"

# Bounds on the committed files and the API responses.
LIMIT = 64 * 1024

# The fields the server assigns; the comparison ignores them.
SERVER_FIELDS = frozenset((
    "id", "node_id", "created_at", "updated_at", "source", "source_type",
    "_links", "current_user_can_bypass",
))


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


def checkout():
    """The checkout that holds this script, whose .github/ is read."""
    return os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def read(path, reason=COMMITTED):
    """The bounded UTF-8 text of a file."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(LIMIT + 1)
    except OSError:
        raise Stop(reason)
    if len(data) > LIMIT:
        raise Stop(reason)
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Stop(reason)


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


def gh(*arguments, body=None):
    """The exit status and bounded stdout of one gh call."""
    command = ["gh", *arguments]
    try:
        if body is None:
            child = subprocess.Popen(command, stdin=subprocess.DEVNULL,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL)
            try:
                out = child.stdout.read(LIMIT + 1)
            finally:
                child.stdout.close()
            if len(out) > LIMIT:
                child.kill()
                child.wait()
                raise Stop(API)
            return child.wait(), out
        child = subprocess.Popen(command, stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL)
        out, _ = child.communicate(body)
    except OSError:
        raise Stop(GH)
    if len(out) > LIMIT:
        raise Stop(API)
    return child.returncode, out


def api(path, method="GET", body=None, allow_404=False):
    """The status and parsed body of one gh api call; 404 is optional."""
    arguments = ["api", "-X", method, path]
    if body is not None:
        arguments += ["--input", "-"]
    returncode, out = gh(*arguments, body=body)
    try:
        value = json.loads(out.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        raise Stop(GH if returncode != 0 else API)
    if returncode == 0:
        return 0, value
    status = value.get("status") if isinstance(value, dict) else None
    if str(status) == "404" and allow_404:
        return 404, None
    raise Stop(API)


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


def check_live(committed):
    """Compare every committed ruleset with its live counterpart."""
    _, listed = api(
        "repos/{owner}/{repo}/rulesets?includes_parents=false&per_page=100")
    if not isinstance(listed, list):
        raise Stop(API)
    repository = [item for item in listed
                  if isinstance(item, dict)
                  and item.get("source_type") == "Repository"]
    by_name = {}
    for item in repository:
        name = item.get("name")
        if isinstance(name, str):
            by_name[name] = item
    for ruleset in committed:
        name = ruleset["name"]
        item = by_name.get(name)
        if item is None:
            return 1, "FAIL reason=%s field=ruleset.%s" % (DRIFT, name)
        ident = item.get("id")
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
    for item in repository:
        if item.get("name") not in committed_names:
            return 1, "FAIL reason=%s field=ruleset.extra" % DRIFT
    status, _ = api("repos/{owner}/{repo}/branches/main/protection",
                    allow_404=True)
    if status == 0:
        return 1, "FAIL reason=%s field=legacy.protection" % DRIFT
    return 0, "PASS rulesets=%d legacy=absent" % len(committed)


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
    root = parsed.root or checkout()
    committed = rulesets(root)
    if parsed.offline:
        field = contracts(root, committed)
        if field is not None:
            return 1, "FAIL reason=%s field=%s" % (DRIFT, field)
        return 0, "PASS rulesets=%d" % len(committed)
    if parsed.apply or parsed.probe:
        # The mutating modes arrive with the settings and probe work.
        raise Stop(USAGE)
    return check_live(committed)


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
