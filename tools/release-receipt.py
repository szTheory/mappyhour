#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usage: release-receipt.py --scope SCOPE --stage STAGE --result RESULT --output PATH [OPTIONS]

Writes a canonical schema_version 1 release receipt with exactly eleven
top-level keys, sorted keys, two-space indent and one trailing newline, so a
second write of the same inputs is byte-identical. It refuses an unknown scope,
stage or result, a non-numeric run id, a private token and a value beginning
with a slash. Prints one fixed line and never a path, private value or
exception text. Exit status 0: PASS; 2: the receipt could not be written.
"""

import argparse
import json
import sys

# Every reason an ERROR line can give.
USAGE = "usage"
VALUE = "value"
PRIVATE = "private"
OUTPUT = "output"
INTERNAL = "internal error"

SCHEMA_VERSION = 1

# The fixed scope, stage and result sets.
SCOPES = ("draft", "publish", "canary")
STAGES = ("source", "gate", "attest", "verify", "download", "digest",
          "attestation", "launch", "publish", "internal")
RESULTS = ("pass", "fail")

# Private paths and identities the receipt must not name.
FORBIDDEN = ("/Users/", "/home/", ".local", "owner", "gho_", "Bearer ")


class Stop(Exception):
    """The receipt cannot be written; the argument is one of the reasons above."""


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(USAGE)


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


def smoke(parsed):
    """The smoke object, or None when no smoke result was given."""
    if parsed.smoke_result is None:
        return None
    return {
        "result": parsed.smoke_result,
        "stages": {
            "download": parsed.smoke_download,
            "digest": parsed.smoke_digest,
            "attestation": parsed.smoke_attestation,
            "launch": parsed.smoke_launch,
        },
    }


def receipt(parsed):
    """The canonical receipt for the parsed arguments."""
    jobs = parsed.gate_jobs.split(",") if parsed.gate_jobs else []
    return {
        "schema_version": SCHEMA_VERSION,
        "scope": parsed.scope,
        "release": {
            "tag": parsed.tag,
            "version": parsed.version,
            "tag_revision": parsed.tag_revision,
            "run_id": parsed.run_id,
            "run_attempt": parsed.run_attempt,
        },
        "source": {
            "ref": parsed.source_ref,
            "digest": parsed.source_digest,
            "result": parsed.source_result or "pass",
        },
        "gate": {"result": parsed.gate_result, "jobs": jobs},
        "attest": {"result": parsed.attest_result,
                   "subject_digest": parsed.subject_digest},
        "verify": {"result": parsed.verify_result,
                   "command": parsed.verify_command},
        "publish": {"observed": parsed.publish_observed,
                    "immutable": parsed.immutable},
        "smoke": smoke(parsed),
        "verdict": parsed.result,
        "failure_stage": parsed.stage if parsed.result == "fail" else None,
    }


def check(arguments):
    parser = Arguments(add_help=False, allow_abbrev=False)
    parser.add_argument("--scope", required=True, choices=SCOPES)
    parser.add_argument("--stage", required=True, choices=STAGES)
    parser.add_argument("--result", required=True, choices=RESULTS)
    parser.add_argument("--output", required=True)
    parser.add_argument("--tag")
    parser.add_argument("--version")
    parser.add_argument("--tag-revision")
    parser.add_argument("--run-id")
    parser.add_argument("--run-attempt")
    parser.add_argument("--source-ref")
    parser.add_argument("--source-digest")
    parser.add_argument("--source-result", choices=RESULTS)
    parser.add_argument("--subject-digest")
    parser.add_argument("--gate-result", choices=RESULTS)
    parser.add_argument("--gate-jobs")
    parser.add_argument("--attest-result", choices=RESULTS)
    parser.add_argument("--verify-result", choices=RESULTS)
    parser.add_argument("--verify-command")
    parser.add_argument("--publish-observed", action="store_true")
    parser.add_argument("--immutable", action="store_true")
    parser.add_argument("--smoke-result", choices=RESULTS)
    parser.add_argument("--smoke-download", choices=RESULTS)
    parser.add_argument("--smoke-digest", choices=RESULTS)
    parser.add_argument("--smoke-attestation", choices=RESULTS)
    parser.add_argument("--smoke-launch", choices=RESULTS)
    parsed = parser.parse_args(arguments)

    for name in ("run_id", "run_attempt"):
        value = getattr(parsed, name)
        if value is not None and not value.isdigit():
            raise Stop(VALUE)

    data = receipt(parsed)
    if private(data):
        raise Stop(PRIVATE)
    try:
        with open(parsed.output, "w", encoding="utf-8") as stream:
            json.dump(data, stream, sort_keys=True, indent=2)
            stream.write("\n")
    except OSError:
        raise Stop(OUTPUT)
    return 0, "PASS scope=%s verdict=%s stage=%s" % (
        parsed.scope, parsed.result, parsed.stage)


def main():
    # Exception text can carry paths, so none of it is printed.
    try:
        status, line = check(sys.argv[1:])
    except Stop as stop:
        status, line = 2, "ERROR reason=%s" % stop.args[0]
    except BaseException:
        status, line = 2, "ERROR reason=%s" % INTERNAL
    print("release-receipt: " + line)
    return status


if __name__ == "__main__":
    sys.exit(main())
