# SPDX-License-Identifier: Apache-2.0
"""usage: maintenance_config.py

Checks the committed Dependabot configuration, both Docker base lines and the
package script's base extraction. It also checks that every Ubuntu runner is
pinned to ubuntu-24.04 and that the four refreshed Node-24 action pins appear
exactly and no Node-20 pin remains. The Dockerfiles name a codename tag before
the digest, so Dependabot refreshes the digest on the same release line, and the
sed accepts both the tagged and the historical untagged form. It shows the
committed shape is what is intended, not that Dependabot has run.
"""

import os
import re
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
LIMIT = 64 * 1024
TOKEN = "maintenance config:"

ENTRY = re.compile(r'^  - package-ecosystem: "?([a-z-]+)"?\s*$')
DOCKER_BASE = re.compile(r'^FROM ubuntu:([a-z][a-z0-9]*)@sha256:([0-9a-f]{64})$')
# Any Ubuntu FROM line, so a second untagged base cannot hide from the count.
FROM_UBUNTU = re.compile(r'^\s*FROM\s+(?:--\S+\s+)*ubuntu(?:[:\s@]|$)', re.IGNORECASE)
DIRECTORY = re.compile(r'^\s+directory:\s*"?([^"\s]+)"?\s*$')
INTERVAL = re.compile(r'^\s+interval:\s*"?([a-z]+)"?\s*$')
LIMIT_LINE = re.compile(r'^\s+open-pull-requests-limit:\s*(\d+)\s*$')
DAYS = re.compile(r'^\s+default-days:\s*(\d+)\s*$')
APPLIES = re.compile(r'^\s+applies-to:\s*"?([a-z-]+)"?\s*$')
PATTERNS = re.compile(r'^\s+patterns:\s*\["([^"]*)"\]\s*$')
RUNNER = re.compile(r'^\s*runs-on:\s*(.+?)\s*$')

WORKFLOWS_DIR = ".github/workflows"

# The four refreshed Node-24 actions and the exact number of times each full-SHA
# pin appears across every workflow.
CHECKOUT = "3d3c42e5aac5ba805825da76410c181273ba90b1"  # v7.0.1
UPLOAD = "cf430e030ddbb5b0abf93d22962f4752f3646cd9"  # v7.0.2
DOWNLOAD = "9000827ccba6bdab643e8b6fd33ac0654aef8333"  # v8.0.2
CACHE = "55cc8345863c7cc4c66a329aec7e433d2d1c52a9"  # v6.1.0
NEW_PINS = {CHECKOUT: 12, UPLOAD: 6, DOWNLOAD: 2, CACHE: 1}

# The Node-20 pins these replace. None may remain.
OLD_PINS = (
    "11bd71901bbe5b1630ceea73d27597364c9af683",  # checkout v4.2.2
    "ea165f8d65b6e75b540449e92b4886f43607fa02",  # upload-artifact v4.6.2
    "d3f86a106a0bac45b974a628896c90dbdf5c8093",  # download-artifact v4.3.0
    "0400d5f644dc74513175e3cd8d07132dd4860809",  # cache v4.2.4
)

PACKAGE_DOCKERFILE = "tools/package-linux.Dockerfile"
RETROARCH_DOCKERFILE = "tools/retroarch-check.Dockerfile"
PACKAGE_SCRIPT = "tools/package-linux.sh"

PACKAGE_TAG = "jammy"
RETROARCH_TAG = "resolute"

# The one expression the package script uses: an optional codename tag between
# the image name and the digest, with the digest as the captured value.
SED_EXPRESSION = \
    r's/^FROM ubuntu\(:[^@ ]*\)\{0,1\}@\(sha256:[0-9a-f]\{64\}\)$/\2/p'
SED_FAILURE = "package: the base is not pinned"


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


def nested(lines, key):
    """The lines nested under the first `key:` line."""
    for index, line in enumerate(lines):
        if line.strip() == key:
            body = []
            for item in lines[index + 1:]:
                if item.strip() and len(item) - len(item.lstrip()) <= 4:
                    break
                body.append(item)
            return body
    return None


def check_dependabot(text):
    """The Dependabot file has two weekly grouped ecosystems with a cooldown."""
    lines = text.splitlines()
    assert "version: 2" in [line.strip() for line in lines], \
        TOKEN + " the version is not 2"
    starts = [index for index, line in enumerate(lines) if ENTRY.match(line)]
    assert len(starts) == 2, TOKEN + " expected two package-ecosystem entries"
    blocks = []
    for position, start in enumerate(starts):
        end = starts[position + 1] if position + 1 < len(starts) else len(lines)
        blocks.append((ENTRY.match(lines[start]).group(1), lines[start:end]))
    assert [name for name, _ in blocks] == ["github-actions", "docker"], \
        TOKEN + " expected github-actions then docker"
    directories = {"github-actions": "/", "docker": "/tools"}
    for name, block in blocks:
        body = block[1:]
        found = [DIRECTORY.match(line).group(1) for line in body
                 if DIRECTORY.match(line)]
        assert found == [directories[name]], \
            TOKEN + " the %s directory is not %s" % (name, directories[name])
        assert "schedule:" in [line.strip() for line in body], \
            TOKEN + " the %s entry has no schedule" % name
        found = [INTERVAL.match(line).group(1) for line in body
                 if INTERVAL.match(line)]
        assert found == ["weekly"], \
            TOKEN + " the %s schedule is not weekly" % name
        group = nested(body, "groups:")
        assert group is not None, TOKEN + " the %s entry has no groups" % name
        found = [APPLIES.match(line).group(1) for line in group
                 if APPLIES.match(line)]
        assert found == ["version-updates"], \
            TOKEN + " the %s group does not apply to version updates" % name
        found = [PATTERNS.match(line).group(1) for line in group
                 if PATTERNS.match(line)]
        assert found == ["*"], TOKEN + " the %s group does not match every update" \
            % name
        cooldown = nested(body, "cooldown:")
        assert cooldown is not None, \
            TOKEN + " the %s entry has no cooldown" % name
        found = [DAYS.match(line).group(1) for line in cooldown
                 if DAYS.match(line)]
        assert found == ["3"], TOKEN + " the %s cooldown is not three days" % name
        found = [LIMIT_LINE.match(line).group(1) for line in body
                 if LIMIT_LINE.match(line)]
        assert found == ["5"], \
            TOKEN + " the %s pull-request limit is not five" % name


def check_dockerfile(text, tag):
    """The file has one base line: the codename tag and a pinned digest.

    The digest value is deliberately not pinned: Dependabot refreshes it, and a
    test that hard-codes it would fail every dependency PR. The tag is pinned so
    a digest refresh cannot jump the base release. Every Ubuntu FROM line is
    counted, so an extra untagged base cannot hide from a tagged-line count.
    """
    bases = [line for line in text.splitlines() if FROM_UBUNTU.match(line)]
    assert len(bases) == 1, TOKEN + " expected one Ubuntu base line"
    match = DOCKER_BASE.match(bases[0])
    assert match, TOKEN + " the base line is not the tagged digest form"
    assert match.group(1) == tag, \
        TOKEN + " the base tag is not %s" % tag
    # DOCKER_BASE already requires a 64-lowercase-hex digest in the match.


def run_sed(expression, line):
    """The output of the expression on one input line."""
    done = subprocess.run(["sed", "-n", expression], input=line.encode("utf-8"),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert done.returncode == 0, TOKEN + " sed failed"
    return done.stdout.decode("utf-8")


def check_sed(script):
    """The script extracts the digest from the tagged and the untagged forms."""
    assert SED_EXPRESSION in script, \
        TOKEN + " the sed does not accept an optional tag"
    assert SED_FAILURE in script, TOKEN + " the sed failure line is missing"
    expected = "sha256:" + "a" * 64 + "\n"
    for line in ("FROM ubuntu:jammy@sha256:" + "a" * 64 + "\n",
                 "FROM ubuntu@sha256:" + "a" * 64 + "\n"):
        assert run_sed(SED_EXPRESSION, line) == expected, \
            TOKEN + " the sed did not extract the digest"


def workflow_texts():
    """Every workflow's name and text, sorted."""
    directory = os.path.join(ROOT, WORKFLOWS_DIR)
    try:
        names = sorted(name for name in os.listdir(directory)
                       if name.endswith((".yml", ".yaml")))
    except OSError:
        raise AssertionError(TOKEN + " cannot read " + WORKFLOWS_DIR)
    assert names, TOKEN + " no workflows in " + WORKFLOWS_DIR
    return [(name, read(WORKFLOWS_DIR + "/" + name)) for name in names]


def check_runners(texts):
    """Every Ubuntu runner is pinned; macOS and Windows keep their labels."""
    for name, text in texts:
        for line in text.splitlines():
            match = RUNNER.match(line)
            if not match:
                continue
            label = match.group(1).split(" #", 1)[0].strip()
            if label.startswith(("${{", "[")):
                raise AssertionError(
                    TOKEN + " %s runs on a non-literal runner %s" % (name, label))
            if label.startswith("ubuntu"):
                assert label == "ubuntu-24.04", \
                    TOKEN + " %s runs on %s" % (name, label)
            elif label in ("macos-latest", "windows-latest"):
                continue
            else:
                raise AssertionError(
                    TOKEN + " %s has an unknown runner %s" % (name, label))


def check_pins(texts):
    """The four refreshed pins appear exactly; no Node-20 pin remains."""
    combined = "\n".join(text for _, text in texts)
    for pin, expected in NEW_PINS.items():
        found = combined.count(pin)
        assert found == expected, \
            TOKEN + " expected %d of %s, found %d" % (
                expected, pin[:7], found)
    for pin in OLD_PINS:
        assert pin not in combined, \
            TOKEN + " an old Node-20 pin remains: " + pin[:7]


# The historical expression: it matches only a bare digest, so a tagged base
# yields nothing. Planted to prove the optional-tag expression is required.
OLD_SED_EXPRESSION = r's/^FROM ubuntu@\(sha256:[0-9a-f]\{64\}\)$/\1/p'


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
    dependabot = read(".github/dependabot.yml")
    package_dockerfile = read(PACKAGE_DOCKERFILE)
    retroarch_dockerfile = read(RETROARCH_DOCKERFILE)
    package_script = read(PACKAGE_SCRIPT)

    # The unchanged control passes first.
    check_dependabot(dependabot)
    cases += 1
    check_dockerfile(package_dockerfile, PACKAGE_TAG)
    cases += 1
    check_dockerfile(retroarch_dockerfile, RETROARCH_TAG)
    cases += 1
    check_sed(package_script)
    cases += 1

    workflows = workflow_texts()
    check_runners(workflows)
    cases += 1
    check_pins(workflows)
    cases += 1

    # The cooldown block removed.
    refused(check_dependabot, dependabot.replace(
        "    cooldown:\n      default-days: 3\n", ""), "cooldown")
    cases += 1

    # A daily schedule.
    refused(check_dependabot,
            dependabot.replace('interval: "weekly"', 'interval: "daily"'),
            "interval")
    cases += 1

    # The docker entry removed.
    refused(check_dependabot,
            dependabot[:dependabot.index('  - package-ecosystem: "docker"')],
            "docker entry")
    cases += 1

    # The group block removed.
    refused(check_dependabot, dependabot.replace(
        "    groups:\n"
        "      github-actions:\n"
        "        applies-to: version-updates\n"
        '        patterns: ["*"]\n', ""), "groups")
    cases += 1

    # A base line with no tag.
    refused(lambda text: check_dockerfile(text, PACKAGE_TAG),
            package_dockerfile.replace("FROM ubuntu:jammy@", "FROM ubuntu@"),
            "tag")
    cases += 1

    # A base line tagged with the comparable 22.04 version.
    refused(lambda text: check_dockerfile(text, PACKAGE_TAG),
            package_dockerfile.replace("FROM ubuntu:jammy@",
                                       "FROM ubuntu:22.04@"),
            "comparable tag")
    cases += 1

    # A digest that is not 64 lowercase hex.
    refused(lambda text: check_dockerfile(text, PACKAGE_TAG),
            re.sub(r"sha256:[0-9a-f]{64}", "sha256:" + "A" * 64,
                   package_dockerfile, count=1),
            "digest")
    cases += 1

    # An extra untagged Ubuntu base hides from a count of tagged lines.
    refused(lambda text: check_dockerfile(text, PACKAGE_TAG),
            package_dockerfile + "FROM ubuntu@sha256:" + "a" * 64 + "\n",
            "extra untagged base")
    cases += 1

    # A flagged extra base cannot hide behind the platform option.
    refused(lambda text: check_dockerfile(text, PACKAGE_TAG),
            package_dockerfile
            + "FROM --platform=linux/amd64 ubuntu@sha256:" + "a" * 64 + "\n",
            "flagged extra base")
    cases += 1

    # A sed that only matches the untagged form: the tagged line is empty.
    old_script = "base=$(sed -n '%s' \"$work/Dockerfile\")" % OLD_SED_EXPRESSION
    assert run_sed(OLD_SED_EXPRESSION,
                   "FROM ubuntu:jammy@sha256:" + "a" * 64 + "\n") == "", \
        TOKEN + " the old sed matched a tagged base"
    refused(check_sed, old_script, "sed tag")
    cases += 1

    # A floating Ubuntu label replaces the pinned one.
    refused(check_runners,
            [("planted.yml", "    runs-on: ubuntu-latest\n")],
            "floating runner")
    cases += 1

    # A trailing comment does not hide a floating runner.
    refused(check_runners,
            [("planted.yml", "    runs-on: ubuntu-latest # not pinned\n")],
            "commented runner")
    cases += 1

    # A matrix expression could resolve to a floating runner.
    refused(check_runners,
            [("planted.yml", "    runs-on: ${{ matrix.os }}\n")],
            "matrix runner")
    cases += 1

    # An old Node-20 checkout pin is appended: the refreshed counts still hold,
    # but the old SHA must be refused.
    refused(check_pins,
            workflows + [("planted.yml",
                          "      - uses: actions/checkout@%s # v4.2.2\n"
                          % OLD_PINS[0])],
            "old pin")
    cases += 1

    # The non-Ubuntu labels are accepted unchanged.
    check_runners([("planted.yml", "    runs-on: macos-latest\n")])
    cases += 1
    check_runners([("planted.yml", "    runs-on: windows-latest\n")])
    cases += 1

    # One expected new pin is missing.
    missing = []
    removed = False
    for name, text in workflows:
        if not removed and CHECKOUT in text:
            text = text.replace(CHECKOUT, "", 1)
            removed = True
        missing.append((name, text))
    assert removed, TOKEN + " the checkout pin was not found to remove"
    refused(check_pins, missing, "missing pin")
    cases += 1

    print("maintenance config ok cases=%d" % cases)


if __name__ == "__main__":
    main()
