# SPDX-License-Identifier: Apache-2.0
"""usage: maintenance_workflows.py

Checks the committed Scorecard, protection-drift and release-protection
workflows: the canonical weekly and dispatch triggers, the least-privilege
permissions, the pinned actions, the Scorecard publish shape and the guarded
uploads, the drift job's step-scoped token, fixed skip line and read-only check,
and the release preflight's event guard, fail-closed token and default-branch
checkout. It plants a defect for each of those properties. It shows the
committed shape is what is intended, not that GitHub has run any workflow.
"""

import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
LIMIT = 64 * 1024
TOKEN = "maintenance workflows:"

SCORECARD = ".github/workflows/scorecard.yml"
DRIFT = ".github/workflows/protection-drift.yml"
RELEASE = ".github/workflows/release.yml"

# The four actions the Scorecard publish accepts, each at a full commit SHA.
CHECKOUT = "actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1"
SCORECARD_ACTION = \
    "ossf/scorecard-action@23f22cd43608bae7a1f1fa2603d7314dee9538a5"
UPLOAD = "actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9"
SARIF = \
    "github/codeql-action/upload-sarif@536ab0cf61cdc964bbc218ac93b5274e7c297b2c"
ACTIONS = (CHECKOUT, SCORECARD_ACTION, UPLOAD, SARIF)

DEFAULT_BRANCH = \
    "if: ${{ github.event.repository.default_branch == github.ref_name }}"

# The one fixed line a missing token prints, and the shell guard around it.
SKIP = "protection-drift: SKIPPED reason=no-token"
GUARD = 'if [ -z "${GH_TOKEN:-}" ]'
SECRET = "secrets.PROTECTION_TOKEN"

# Both words a secret expression must carry, however it is spelled: the dot
# form, the bracket form and a folded value all name them.
SECRET_WORDS = ("secrets", "PROTECTION_TOKEN")

# The release preflight: its event guard, fail-closed line, repository scope and
# the authoritative default-branch checkout.
RELEASE_GUARD = 'if [ "$GITHUB_EVENT_NAME" != "workflow_dispatch" ]; then'
RELEASE_FAIL = "protection-drift: FAIL reason=no-token"
RELEASE_REPO = "szTheory/mappyhour"
RELEASE_REF = "ref: ${{ github.event.repository.default_branch }}"

# The exact gate-jobs argument the draft receipt records. The canary proves the
# receipt control ran, so its removal must fail the release.
GATE_JOBS = "--gate-jobs protection,linux,platforms,package,canary"

# The eight fixed markers the assembled draft body must carry before publish,
# and the exact token-boundary token the workflow greps with. The boundary is
# required so the longer `gh release verify-asset` cannot satisfy the shorter
# `gh release verify`.
DRAFT_MARKERS = (
    "## Verify the download",
    "two-build: match",
    "gh release download",
    "sha256sum -c",
    "gh attestation verify",
    "gh release verify",
    "gh release verify-asset",
    "isImmutable",
)
MARKER_BOUNDARY = "'([^A-Za-z0-9_-]|$)'"
DRAFT_REFUSAL = "the draft body is missing a fixed marker"

USES = re.compile(r"^\s*-?\s*uses:\s*(\S+)")


def read(relative):
    """The UTF-8 text at relative, bounded and fixed on failure."""
    path = os.path.join(ROOT, relative)
    try:
        with open(path, "rb") as stream:
            data = stream.read(LIMIT + 1)
    except OSError:
        raise AssertionError(TOKEN + " cannot read " + relative)
    assert len(data) <= LIMIT, TOKEN + " too large " + relative
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise AssertionError(TOKEN + " not UTF-8 " + relative)


def indent(line):
    """The leading spaces of a line."""
    return len(line) - len(line.lstrip())


def stripped(lines):
    """The lines without indentation, a list dash or a trailing comment."""
    values = []
    for line in lines:
        value = line.split(" #", 1)[0].strip()
        if value.startswith("- "):
            value = value[2:].strip()
        values.append(value)
    return values


def nested(lines, key, level):
    """The lines nested under the first key: line at the given indent."""
    for index, line in enumerate(lines):
        if indent(line) == level and line.strip() == key:
            body = []
            for item in lines[index + 1:]:
                if item.strip() and indent(item) <= level:
                    break
                body.append(item)
            return body
    return None


def secret_in_if(lines):
    """True when an if: value, inline or folded, names the protection secret."""
    for index, line in enumerate(lines):
        stripped = line.strip()
        base = indent(line)
        if stripped.startswith("- "):
            stripped = stripped[2:].lstrip()
            base += 2
        if not stripped.startswith("if:"):
            continue
        value = stripped[3:].strip()
        if value[:1] in ("|", ">"):
            body = []
            for item in lines[index + 1:]:
                if item.strip() and indent(item) <= base:
                    break
                body.append(item)
            value = "\n".join(body)
        if all(word in value for word in SECRET_WORDS):
            return True
    return False


def check_scorecard(text):
    """The Scorecard workflow is the canonical least-privilege publish shape."""
    lines = text.splitlines()
    plain = stripped(lines)
    assert plain and plain[0] == "name: Scorecard supply-chain security", \
        TOKEN + " the name is not the canonical one"
    assert '    - cron: "15 14 * * 0"' in lines, \
        TOKEN + " the schedule is not the weekly cron"
    assert "  workflow_dispatch:" in lines, \
        TOKEN + " the workflow is not dispatchable"
    assert "jobs:" in lines, TOKEN + " the workflow has no jobs"
    top = lines[:lines.index("jobs:")]
    permissions = [line.strip() for line in top
                   if indent(line) == 0 and line.strip().startswith("permissions:")]
    assert permissions == ["permissions: {}"], \
        TOKEN + " the top-level permissions are not empty"
    assert "cache-mode: none" in stripped(top), \
        TOKEN + " the cache is not disabled"
    for line in top:
        if indent(line) == 0 and line.startswith(("env:", "defaults:")):
            raise AssertionError(
                TOKEN + " a top-level " + line.split(":", 1)[0] + " is forbidden")
    assert plain.count("runs-on: ubuntu-24.04") == 1, \
        TOKEN + " the runner is not exactly ubuntu-24.04"
    assert "runs-on: ubuntu-latest" not in plain, TOKEN + " the runner floats"

    jobs = nested(lines, "jobs:", 0)
    assert jobs is not None, TOKEN + " the jobs block is missing"
    job = nested(jobs, "analysis:", 2)
    assert job is not None, TOKEN + " the analysis job is missing"
    job_plain = stripped(job)
    assert "name: Scorecard analysis" in job_plain, \
        TOKEN + " the analysis job is unnamed"
    assert "timeout-minutes: 10" in job_plain, \
        TOKEN + " the job has no ten-minute bound"
    assert DEFAULT_BRANCH in job_plain, \
        TOKEN + " the job does not require the default branch"
    granted = nested(job, "permissions:", 4)
    assert granted is not None, TOKEN + " the job has no permissions"
    found = {}
    for line in granted:
        if not line.strip():
            continue
        key, value = line.split(" #", 1)[0].strip().split(": ", 1)
        found[key] = value
    assert found == {"security-events": "write", "id-token": "write",
                     "contents": "read"}, \
        TOKEN + " the job permissions are not the least-privilege three"
    assert text.count("id-token: write") == 1, \
        TOKEN + " id-token: write is not confined to the analysis job"
    assert "env:" not in [line.strip() for line in job], \
        TOKEN + " the analysis job carries an env"
    used = sorted(match.group(1) for match in
                  (USES.match(line) for line in lines) if match)
    assert used == sorted(ACTIONS), \
        TOKEN + " the job does not use exactly the four approved actions"
    assert "results_format: sarif" in job_plain, \
        TOKEN + " the result is not SARIF"
    assert "publish_results: true" in job_plain, \
        TOKEN + " the result is not published"
    assert "fail_on_publish_error: true" in job_plain, \
        TOKEN + " a refused publish would not fail the job"
    assert job_plain.count("if: ${{ always() }}") == 2, \
        TOKEN + " both uploads are not guarded with always()"
    assert "persist-credentials: false" in job_plain, \
        TOKEN + " the checkout keeps its credentials"


def check_drift(text):
    """The drift workflow is weekly, read-only and skips cleanly without the PAT."""
    lines = text.splitlines()
    plain = stripped(lines)
    assert plain and plain[0] == "name: Protection drift", \
        TOKEN + " the name is not Protection drift"
    assert '    - cron: "23 7 * * 1"' in lines, \
        TOKEN + " the schedule is not the weekly cron"
    assert "  workflow_dispatch:" in lines, \
        TOKEN + " the workflow is not dispatchable"
    assert "jobs:" in lines, TOKEN + " the workflow has no jobs"
    top = lines[:lines.index("jobs:")]
    permissions = [line.strip() for line in top
                   if indent(line) == 0 and line.strip().startswith("permissions:")]
    assert permissions == ["permissions:"], \
        TOKEN + " the top-level permissions are not a block"
    granted = nested(top, "permissions:", 0)
    assert granted is not None, TOKEN + " the permissions block is missing"
    assert [line.strip() for line in granted if line.strip()] == ["contents: read"], \
        TOKEN + " the workflow permissions are not contents: read"
    assert plain.count("runs-on: ubuntu-24.04") == 1, \
        TOKEN + " the runner is not exactly ubuntu-24.04"
    assert "runs-on: ubuntu-latest" not in plain, TOKEN + " the runner floats"

    jobs = nested(lines, "jobs:", 0)
    assert jobs is not None, TOKEN + " the jobs block is missing"
    job = nested(jobs, "drift:", 2)
    assert job is not None, TOKEN + " the drift job is missing"
    job_plain = stripped(job)
    assert "timeout-minutes: 10" in job_plain, \
        TOKEN + " the job has no ten-minute bound"
    assert DEFAULT_BRANCH in job_plain, \
        TOKEN + " the job does not require the default branch"
    for line in job:
        if indent(line) == 4 and line.strip().startswith("env:"):
            raise AssertionError(TOKEN + " a job-level env exposes the token")
    assert not secret_in_if(lines), \
        TOKEN + " a secret is referenced in an if:"

    found = [index for index, line in enumerate(job) if line.strip() == "env:"]
    assert len(found) == 1, TOKEN + " expected one step-scoped env"
    assert indent(job[found[0]]) > 4, TOKEN + " the token env is not step-scoped"
    following = stripped(job[found[0] + 1:found[0] + 2])
    assert following == ["GH_TOKEN: ${{ secrets.PROTECTION_TOKEN }}"], \
        TOKEN + " the step env does not carry GH_TOKEN from the secret"
    assert text.count(SECRET) == 1, TOKEN + " the secret appears more than once"
    assert text.count(SKIP) == 1, TOKEN + " the fixed skip line is missing"
    assert GUARD in text, TOKEN + " the token guard is missing"
    assert "python3 -I tools/check-protection.py --check" in text, \
        TOKEN + " the read-only check is missing"
    assert "--apply" not in text and "--probe" not in text, \
        TOKEN + " a write command runs on a schedule"
    assert "persist-credentials: false" in job_plain, \
        TOKEN + " the checkout keeps its credentials"


def check_release_protection(text):
    """The release preflight guards the event, fails closed and reads main."""
    lines = text.splitlines()
    jobs = nested(lines, "jobs:", 0)
    assert jobs is not None, TOKEN + " the release jobs block is missing"
    job = nested(jobs, "protection:", 2)
    assert job is not None, TOKEN + " the protection job is missing"
    body = "\n".join(job)
    assert RELEASE_GUARD in body, \
        TOKEN + " the protection job has no release-event guard"
    assert RELEASE_FAIL in body, \
        TOKEN + " a missing token does not fail the release"
    assert RELEASE_REPO in body, \
        TOKEN + " the fail-closed guard is not scoped to this repository"
    assert "exit 1" in body, \
        TOKEN + " a missing token does not stop the release"
    assert RELEASE_REF in body, \
        TOKEN + " the checkout does not read the default branch"
    assert not secret_in_if(lines), \
        TOKEN + " a secret is referenced in an if:"


def check_release_gate_jobs(text):
    """The draft receipt records every gate job, including the canary."""
    assert GATE_JOBS in text, \
        TOKEN + " the draft receipt does not record the canary gate job"


def marker_hit(marker, body):
    """True when marker appears on a token boundary in body."""
    return re.search(re.escape(marker) + r"(?![A-Za-z0-9_-])", body) is not None


def body_markers(body):
    """Every fixed marker appears on a token boundary in body."""
    for marker in DRAFT_MARKERS:
        assert marker_hit(marker, body), \
            TOKEN + " " + DRAFT_REFUSAL


def check_release_draft_body(text):
    """The release job checks the assembled draft body for the fixed markers."""
    assert "grep -qE -- " in text, \
        TOKEN + " the draft body check does not grep"
    assert MARKER_BOUNDARY in text, \
        TOKEN + " the draft body check has no token boundary"
    for marker in DRAFT_MARKERS:
        assert "'%s'" % marker in text, \
            TOKEN + " the draft body check misses a fixed marker"
    assert DRAFT_REFUSAL in text, \
        TOKEN + " the draft body refusal is missing"


def refused(function, argument, label):
    """The function raises a named AssertionError for the planted defect."""
    try:
        function(argument)
    except AssertionError as error:
        assert TOKEN in str(error), TOKEN + " the %s case lost its token" % label
        return
    raise AssertionError(TOKEN + " the planted %s defect was not refused" % label)


def main():
    cases = 0
    scorecard = read(SCORECARD)
    drift = read(DRIFT)
    release = read(RELEASE)

    # The unchanged controls pass first.
    check_scorecard(scorecard)
    cases += 1
    check_drift(drift)
    cases += 1
    check_release_protection(release)
    cases += 1
    check_release_gate_jobs(release)
    cases += 1
    check_release_draft_body(release)
    cases += 1

    # The publish is removed: the result would never reach the OpenSSF API.
    refused(check_scorecard,
            scorecard.replace("          publish_results: true\n", ""),
            "publish")
    cases += 1

    # id-token: write is moved into the workflow permissions, which the publish
    # rejects.
    refused(check_scorecard,
            scorecard.replace("permissions: {}\n",
                              "permissions:\n  id-token: write\n"),
            "workflow permission")
    cases += 1

    # A top-level env is forbidden by the publish restrictions.
    refused(check_scorecard,
            scorecard.replace("\njobs:\n",
                              "\nenv:\n  SCORECARD_TEST: 1\n\njobs:\n"),
            "top-level env")
    cases += 1

    # The skip guard is removed: a missing token would fall through to the
    # live check instead of skipping with the fixed line.
    refused(check_drift,
            drift.replace("            printf '%s\\n' "
                          "'protection-drift: SKIPPED reason=no-token'\n", ""),
            "skip guard")
    cases += 1

    # The secret is added to a step if:, which the expression context forbids.
    refused(check_drift,
            drift.replace(
                "      - name: Drift check\n",
                "      - name: Drift check\n"
                "        if: ${{ secrets.PROTECTION_TOKEN != '' }}\n"),
            "secret in if")
    cases += 1

    # The bracket form is the same secret in the same forbidden context.
    refused(check_drift,
            drift.replace(
                "      - name: Drift check\n",
                "      - name: Drift check\n"
                "        if: ${{ secrets['PROTECTION_TOKEN'] != '' }}\n"),
            "bracket secret in if")
    cases += 1

    # A folded if: puts the expression on a later line and is still refused.
    refused(check_drift,
            drift.replace(
                "      - name: Drift check\n",
                "      - name: Drift check\n"
                "        if: >\n"
                "          ${{ secrets.PROTECTION_TOKEN != '' }}\n"),
            "folded secret in if")
    cases += 1

    # A step if: on the dash line is the same forbidden context.
    refused(check_drift,
            drift.replace(
                "      - name: Drift check\n",
                "      - if: ${{ secrets.PROTECTION_TOKEN != '' }}\n"
                "        name: Drift check\n"),
            "dash secret in if")
    cases += 1

    # A write command runs beside the read-only check on the schedule.
    refused(check_drift,
            drift.replace(
                "          if ! python3 -I tools/check-protection.py --check; then\n",
                "          python3 -I tools/check-protection.py --apply\n"
                "          if ! python3 -I tools/check-protection.py --check; then\n"),
            "write command")
    cases += 1

    # The inline permissions form is invalid YAML and is refused.
    refused(check_drift,
            drift.replace("permissions:\n  contents: read\n",
                          "permissions: contents: read\n"),
            "inline permissions")
    cases += 1

    # A floating runner label replaces the pinned one.
    refused(check_drift,
            drift.replace("runs-on: ubuntu-24.04", "runs-on: ubuntu-latest"),
            "floating runner")
    cases += 1

    # The release-event guard is removed: a pull request would run the check.
    refused(check_release_protection,
            release.replace(RELEASE_GUARD, ""),
            "release guard")
    cases += 1

    # A missing token falls back to the old skip and the release proceeds.
    refused(check_release_protection,
            release.replace(RELEASE_FAIL,
                            "protection-drift: SKIPPED reason=no-token"),
            "fail-closed token")
    cases += 1

    # The checkout reads the dispatched ref again instead of the default branch.
    refused(check_release_protection,
            release.replace(
                "          ref: ${{ github.event.repository.default_branch }}\n",
                ""),
            "default-branch checkout")
    cases += 1

    # A secret is added to a step if:, which the expression context forbids.
    refused(check_release_protection,
            release.replace(
                "          REPO: ${{ github.repository }}\n",
                "          REPO: ${{ github.repository }}\n"
                "        if: ${{ secrets.PROTECTION_TOKEN != '' }}\n"),
            "release secret in if")
    cases += 1

    # The canary is dropped from the gate jobs: the receipt would not record
    # the control that proves the receipt path ran.
    refused(check_release_gate_jobs,
            release.replace(
                GATE_JOBS,
                "--gate-jobs protection,linux,platforms,package"),
            "canary gate job")
    cases += 1

    # Each fixed marker is required: removing any quoted marker from the
    # workflow source makes the draft-body check fail.
    for marker in DRAFT_MARKERS:
        refused(check_release_draft_body,
                release.replace("'%s'" % marker, ""),
                "draft marker")
        cases += 1

    # A body that carries every marker with a trailing argument is accepted.
    body = "\n".join(marker + " tail" for marker in DRAFT_MARKERS)
    body_markers(body)
    cases += 1

    # A body whose only standalone verify is part of verify-asset is refused:
    # the shorter marker must not be satisfied by the longer command.
    negative = body.replace("gh release verify tail",
                            "gh release verify-asset tail")
    assert negative != body, \
        TOKEN + " the planted boundary body did not change"
    refused(body_markers, negative, "draft marker boundary")
    cases += 1

    print("maintenance workflows ok cases=%d" % cases)


if __name__ == "__main__":
    main()
