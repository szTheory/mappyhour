#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: check-release-receipt.py RECEIPT [--expect-stage STAGE] [--expect-verdict pass|fail]

Checks that RECEIPT is a schema_version 1 release receipt: exactly eleven
top-level keys, the fixed nested key sets, the fixed scope and stage sets, the
verdict/failure_stage relationship and the digest, boolean, list and string
shapes. It refuses a private token and a value beginning with a slash. With
--expect-stage or --expect-verdict it also asserts the exact stage and verdict.
Prints one fixed line and never a path, private value or exception text. Exit
status 0: PASS; 1: FAIL; 2: the check could not run.
"""

import argparse
import json
import re
import sys

# Every reason a FAIL or ERROR line can give.
USAGE = "usage"
RECEIPT = "receipt"
WORDS = "words"
SCHEMA = "schema"
VALUE = "value"
STAGE = "stage"
VERDICT = "verdict"
PRIVATE = "private"
INTERNAL = "internal error"

# A bound on the untrusted receipt, so a crafted file cannot spend the check's
# memory.
RECEIPT_LIMIT = 64 * 1024

SCHEMA_VERSION = 1

# The fixed scope, stage and result sets.
SCOPES = ("draft", "publish", "canary")
STAGES = ("source", "gate", "attest", "verify", "download", "digest",
          "attestation", "launch", "publish", "internal")
RESULTS = ("pass", "fail")
SMOKE_STAGES = ("download", "digest", "attestation", "launch")

# Private paths and identities the receipt must not name.
FORBIDDEN = ("/Users/", "/home/", ".local", "owner", "gho_", "Bearer ")

# Matched with fullmatch: `$` alone would accept a trailing newline.
HEX40 = re.compile(r"[0-9a-f]{40}")
SHA256 = re.compile(r"sha256:[0-9a-f]{64}")

# The exact key set at every level.
TOP_KEYS = {"schema_version", "scope", "release", "source", "gate", "attest",
            "verify", "publish", "smoke", "verdict", "failure_stage"}
RELEASE_KEYS = {"tag", "version", "tag_revision", "run_id", "run_attempt"}
SOURCE_KEYS = {"ref", "digest", "result"}
GATE_KEYS = {"result", "jobs"}
ATTEST_KEYS = {"result", "subject_digest"}
VERIFY_KEYS = {"result", "command"}
PUBLISH_KEYS = {"observed", "immutable"}
SMOKE_KEYS = {"result", "stages"}


class Stop(Exception):
    """The check cannot run; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


class Duplicate(Exception):
    """A JSON object repeats a key."""


def no_duplicates(pairs):
    """The object from its pairs, refused when a key repeats."""
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise Duplicate()
        seen[key] = value
    return seen


def private(value):
    """A forbidden token, or a value beginning with a slash."""
    if isinstance(value, str):
        return value.startswith("/") or any(token in value
                                            for token in FORBIDDEN)
    if isinstance(value, list):
        return any(private(item) for item in value)
    if isinstance(value, dict):
        return any(private(item) for item in value.values())
    return False


def read_receipt(path):
    """The receipt text, refused above the limit or outside UTF-8."""
    try:
        with open(path, "rb") as stream:
            data = stream.read(RECEIPT_LIMIT + 1)
    except OSError:
        raise Stop(RECEIPT)
    if len(data) > RECEIPT_LIMIT:
        raise Stop(RECEIPT)
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Stop(RECEIPT)


def keys_ok(mapping, expected):
    """A dict with exactly the expected key set."""
    return isinstance(mapping, dict) and set(mapping) == expected


def result_ok(value):
    """pass, fail or null."""
    return value is None or value in RESULTS


def check(arguments):
    parser = Arguments(add_help=False, allow_abbrev=False)
    parser.add_argument("receipt")
    parser.add_argument("--expect-stage", choices=STAGES)
    parser.add_argument("--expect-verdict", choices=RESULTS)
    parsed = parser.parse_args(arguments)
    text = read_receipt(parsed.receipt)
    try:
        receipt = json.loads(text, object_pairs_hook=no_duplicates)
    except Duplicate:
        return 1, "FAIL reason=" + WORDS
    except json.JSONDecodeError:
        raise Stop(RECEIPT)

    # A private token is named before a shape or value failure, so a planted
    # private value cannot be reported as something else.
    if not isinstance(receipt, dict):
        return 1, "FAIL reason=" + WORDS
    if private(receipt):
        return 1, "FAIL reason=" + PRIVATE
    if set(receipt) != TOP_KEYS:
        return 1, "FAIL reason=" + WORDS
    # A bool or float compares equal to 1, so the type is checked too.
    if type(receipt["schema_version"]) is not int \
            or receipt["schema_version"] != SCHEMA_VERSION:
        return 1, "FAIL reason=" + SCHEMA
    if receipt["scope"] not in SCOPES:
        return 1, "FAIL reason=" + VALUE

    release = receipt["release"]
    source = receipt["source"]
    gate = receipt["gate"]
    attest = receipt["attest"]
    verify = receipt["verify"]
    publish = receipt["publish"]
    smoke = receipt["smoke"]

    if not keys_ok(release, RELEASE_KEYS) or not keys_ok(source, SOURCE_KEYS) \
            or not keys_ok(gate, GATE_KEYS) \
            or not keys_ok(attest, ATTEST_KEYS) \
            or not keys_ok(verify, VERIFY_KEYS) \
            or not keys_ok(publish, PUBLISH_KEYS):
        return 1, "FAIL reason=" + WORDS
    if smoke is not None:
        if not keys_ok(smoke, SMOKE_KEYS) \
                or not keys_ok(smoke.get("stages"), set(SMOKE_STAGES)):
            return 1, "FAIL reason=" + WORDS

    # The top-level verdict, stage and nested result values.
    if receipt["verdict"] not in RESULTS:
        return 1, "FAIL reason=" + VALUE
    stage = receipt["failure_stage"]
    if stage is not None and stage not in STAGES:
        return 1, "FAIL reason=" + VALUE

    # The release block.
    for key in ("tag", "version"):
        if release[key] is not None and not isinstance(release[key], str):
            return 1, "FAIL reason=" + VALUE
    revision = release["tag_revision"]
    if revision is not None and not (isinstance(revision, str)
                                     and HEX40.fullmatch(revision)):
        return 1, "FAIL reason=" + VALUE
    for key in ("run_id", "run_attempt"):
        value = release[key]
        if value is not None and not (isinstance(value, str)
                                      and value.isdigit()):
            return 1, "FAIL reason=" + VALUE

    # The source block.
    if source["ref"] is not None and not isinstance(source["ref"], str):
        return 1, "FAIL reason=" + VALUE
    digest = source["digest"]
    if digest is not None and not (isinstance(digest, str)
                                   and HEX40.fullmatch(digest)):
        return 1, "FAIL reason=" + VALUE
    if not result_ok(source["result"]):
        return 1, "FAIL reason=" + VALUE

    # The gate block.
    if not result_ok(gate["result"]):
        return 1, "FAIL reason=" + VALUE
    jobs = gate["jobs"]
    if not isinstance(jobs, list) \
            or not all(isinstance(job, str) for job in jobs):
        return 1, "FAIL reason=" + VALUE

    # The attestation block.
    if not result_ok(attest["result"]):
        return 1, "FAIL reason=" + VALUE
    subject = attest["subject_digest"]
    if subject is not None and not (isinstance(subject, str)
                                    and SHA256.fullmatch(subject)):
        return 1, "FAIL reason=" + VALUE

    # The verification block.
    if not result_ok(verify["result"]):
        return 1, "FAIL reason=" + VALUE
    if verify["command"] is not None \
            and not isinstance(verify["command"], str):
        return 1, "FAIL reason=" + VALUE

    # The publish block.
    if not isinstance(publish["observed"], bool) \
            or not isinstance(publish["immutable"], bool):
        return 1, "FAIL reason=" + VALUE

    # The smoke block. A pass needs every stage to pass; a fail needs a result
    # for every stage, so a null never stands in for evidence.
    if smoke is not None:
        smoke_result = smoke["result"]
        if not result_ok(smoke_result):
            return 1, "FAIL reason=" + VALUE
        stages = smoke["stages"]
        if smoke_result == "pass":
            if any(stages[name] != "pass" for name in SMOKE_STAGES):
                return 1, "FAIL reason=" + VALUE
        elif any(stages[name] not in RESULTS for name in SMOKE_STAGES):
            return 1, "FAIL reason=" + VALUE

    # The verdict and the failure stage must agree.
    verdict = receipt["verdict"]
    if verdict == "pass" and stage is not None:
        return 1, "FAIL reason=" + STAGE
    if verdict == "fail" and stage is None:
        return 1, "FAIL reason=" + STAGE
    if parsed.expect_stage is not None and stage != parsed.expect_stage:
        return 1, "FAIL reason=" + STAGE
    if parsed.expect_verdict is not None and verdict != parsed.expect_verdict:
        return 1, "FAIL reason=" + VERDICT

    return 0, "PASS schema=1 scope=%s verdict=%s stage=%s" % (
        receipt["scope"], verdict, stage if stage is not None else "none")


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = check(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR reason=%s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR reason=%s" % INTERNAL
    print("release-receipt-check: " + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
