# SPDX-License-Identifier: Apache-2.0
"""usage: release_notes.py

Checks every docs/releases/<version>.md for exactly one digest, module and
revision line, the fixed words, no private path or identity, and the
display_version of the revision it names. It also checks that the README's
current-version sentence names the declared version. It shows the notes match
the record, not that the artifact was observed.
"""

import os
import re
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
RELEASES = os.path.join(ROOT, "docs", "releases")
README = os.path.join(ROOT, "README.md")
INFO = os.path.join(ROOT, "src", "mappyhour_libretro.info")
VERSION = re.compile(r"^(\d+\.\d+\.\d+-preview)\.md$")
DIGEST = re.compile(r"^digest: ([0-9a-f]{64})$", re.M)
MODULE = re.compile(r"^module: ([0-9a-f]{64})$", re.M)
REVISION = re.compile(r"^revision: ([0-9a-f]{40})$", re.M)
CURRENT = re.compile(r"The Linux x86-64 libretro core is `([^`]+)`")
DECLARED = re.compile(r'^display_version = "([^"]+)"$', re.M)

# The fixed words the release notes must keep.
REQUIRED = (
    "Observed",
    "Not observed",
    "title",
    "first gameplay screen",
    "silent",
    "RetroArch",
    "13 RetroArch cases",
    "ES-DE dispatch",
    "Deck play",
    "real hardware",
    "audible sound",
    "4096 bytes",
    "1024 bytes",
)

# Words a single note must keep because they name its own release, rather than
# words every note must carry.
VERSION_WORDS = {
    "0.3.0-preview": ("0.3.0-preview",),
    "0.4.0-preview": ("0.4.0-preview",),
}

# Private paths and identities the notes must not name. The same six tokens the
# release receipt checker refuses.
FORBIDDEN = ("/Users/", "/home/", ".local", "owner", "gho_", "Bearer ")

# The qualified 0.2 artifact: the private qualification record and the archive
# entry in docs/libretro.md. The triple is (archive, module, revision).
QUALIFIED = {
    "0.2.0-preview": (
        "40ff5679bfe176e743172229a095f3fc4d092cad09a6bde4741a2c51a9cb53af",
        "372f599c72bcb6973e5321477a7a37a85bbf78ab86c9b77c12e19ac366447c05",
        "62a2f7c073c92ffdd505db48bec7c419922ffe4c",
    ),
    "0.3.0-preview": (
        "017026dddc5b1f334b3fcde9ca8c3b92e1f9baffc428739e66fbe20bb6114c64",
        "d30ed219bc70d54f7877642eb6f6b04f733c34a1de1d5ecf1847be921f4a0847",
        "32301cab796c909e3fda89fdb498ce85357008a3",
    ),
    "0.4.0-preview": (
        "66176d3ef0522520e86abef8c4fe0e893ffa398128ab7ffd533ce3d933e333d2",
        "5d09d93c877ea17655374f920dafe1addb0da1f597650f112101d1503aa60ac7",
        "ba16d85d3374042a787988aacb920d988f27d4a0",
    ),
}


def once(pattern, text, name):
    """The single match of pattern in text."""
    found = pattern.findall(text)
    assert len(found) == 1, "release notes: expected one %s line" % name
    return found[0]


def check(path):
    """The notes at path match their record and name no private material."""
    match = VERSION.match(os.path.basename(path))
    assert match, "release notes: unexpected file name"
    version = match.group(1)
    with open(path, encoding="utf-8") as stream:
        text = stream.read()
    digest = once(DIGEST, text, "digest")
    module = once(MODULE, text, "module")
    revision = once(REVISION, text, "revision")
    for word in REQUIRED + VERSION_WORDS.get(version, ()):
        assert word in text, "release notes: the notes do not say %r" % word
    for token in FORBIDDEN:
        assert token not in text, "release notes: the notes name a private token"
    info = subprocess.run(
        ["git", "show", "%s:src/mappyhour_libretro.info" % revision],
        cwd=ROOT, check=True, stdout=subprocess.PIPE).stdout.decode("utf-8")
    assert 'display_version = "%s"' % version in info, \
        "release notes: the revision does not declare the version"
    if version in QUALIFIED:
        assert (digest, module, revision) == QUALIFIED[version], \
            "release notes: the recorded artifact is not the qualified one"


def check_readme():
    """The README's current-version sentence names the declared version."""
    with open(README, encoding="utf-8") as stream:
        current = CURRENT.findall(stream.read())
    assert len(current) == 1, \
        "release notes: expected one current-version sentence"
    with open(INFO, encoding="utf-8") as stream:
        declared = DECLARED.findall(stream.read())
    assert len(declared) == 1, "release notes: expected one display_version"
    assert current[0] == declared[0], \
        "release notes: the README does not name the declared version"


def main():
    assert os.path.isdir(RELEASES), "release notes: no notes directory"
    files = sorted(os.path.join(RELEASES, name)
                   for name in os.listdir(RELEASES)
                   if VERSION.match(name))
    assert files, "release notes: no release notes"
    for path in files:
        check(path)
    check_readme()
    print("release notes ok files=%d" % len(files))


if __name__ == "__main__":
    main()
