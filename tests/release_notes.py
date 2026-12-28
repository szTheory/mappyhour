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
AUDIO = os.path.join(ROOT, "docs", "audio.md")
ADAPTER = os.path.join(ROOT, "docs", "libretro.md")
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
    "0.5.0-preview": ("0.5.0-preview",),
}

# The download/verify recipe and the two-build record the newest note must carry.
# A later release note repeats them; the older notes predate the recipe.
RECIPE = (
    "gh release download",
    "sha256sum -c",
    "gh attestation verify",
    "gh release verify",
    "gh release verify-asset",
    "isImmutable",
)
TWO_BUILD = ("two-build: match",)

# The one-line behavioral claim and its docs/audio.md pointer, and the public
# census counts with the not-synthesized phrase. The 0.5.0-preview note and
# every later one repeat them; the older notes predate the claim and census.
NOTE_CLAIM = (
    "Retail play is audible",
    "behavioral sound model, not a hardware-accurate one",
    "[the audio notes](docs/audio.md)",
)
NOTE_CENSUS = (
    "42,876",
    "34 silence",
    "823 tone",
    "3,955 noise",
    "0 `1Fh` PCM",
    "0 unknown",
    "38,065 acknowledges",
    "not synthesized",
)

# The pinned behavioral claim in docs/audio.md: the heading and every invented
# mapping it must name. The README repeats only the one-line claim and points
# to this block; it does not restate the mapping values.
CLAIM = (
    "## Behavioral claim",
    "behavioral model, not hardware-accurate",
    "no known ROM-derived table",
    "invented",
    "`f = 24000 / (period + 1)` Hz",
    "eight authored 8-bit timbre masks",
    "16-bit Galois LFSR",
    "mask `B400h`",
    "seed `ACE1h`",
    "5-bit volume steps",
    "96-sample release ramp",
)
README_CLAIM = (
    "Retail play is audible",
    "behavioral sound model, not a hardware-accurate one",
    "[the audio notes](docs/audio.md)",
)

# The public census counts the audio notes must publish in one paragraph, and
# the only byte value that paragraph may name.
CENSUS = (
    "42,876",
    "34 silence",
    "823 tone",
    "3,955 noise",
    "0 `1Fh` PCM",
    "0 unknown",
    "38,065 acknowledges",
    "not synthesized",
)

# The positive accuracy claims the public docs must never make. The first three
# are refused anywhere; bare `hardware-accurate` is refused unless the same
# sentence carries `not ` before it, which admits the pinned negated form.
ACCURACY = (
    "matches the hardware exactly",
    "reproduces the hardware exactly",
    "sounds identical to the hardware",
    "hardware-accurate",
)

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
        "78c75dc767965f84f7a8f7c4d885ef9589f7e567e5f14586108d64d8cf862d9f",
        "5d09d93c877ea17655374f920dafe1addb0da1f597650f112101d1503aa60ac7",
        "ba16d85d3374042a787988aacb920d988f27d4a0",
    ),
    "0.5.0-preview": (
        "71babe2ea58c6bc2ad8ddc2803f0e6ef7c9e93e0d65785fafac5ec2cad719f35",
        "f995ce7a51ff452178510dea6e07eb422aae11651788c16c7f10e823bc44f3d2",
        "ae74dc8e707f9fdb91f54d80d4fd0c05394b47fc",
    ),
}


def once(pattern, text, name):
    """The single match of pattern in text."""
    found = pattern.findall(text)
    assert len(found) == 1, "release notes: expected one %s line" % name
    return found[0]


def version_tuple(version):
    """The numeric version of a preview name, for ordering the notes."""
    return tuple(int(part) for part in version.split("-", 1)[0].split("."))


def word_present(word, text):
    """True when word appears on a token boundary in text.

    The same trailing boundary the draft-body check uses, so the longer
    `gh release verify-asset` cannot satisfy the shorter `gh release verify`.
    """
    return re.search(re.escape(word) + r"(?![A-Za-z0-9_-])", text) is not None


def check_text(version, text, newest):
    """The notes text matches its record and names no private material."""
    digest = once(DIGEST, text, "digest")
    module = once(MODULE, text, "module")
    revision = once(REVISION, text, "revision")
    for word in REQUIRED + VERSION_WORDS.get(version, ()):
        assert word in text, "release notes: the notes do not say %r" % word
    if newest:
        for word in RECIPE + TWO_BUILD:
            assert word_present(word, text), \
                "release notes: the newest notes do not say %r" % word
    if version_tuple(version) >= (0, 5, 0):
        for word in NOTE_CLAIM + NOTE_CENSUS:
            assert word in text, \
                "release notes: the notes do not say %r" % word
    for token in FORBIDDEN:
        assert token not in text, "release notes: the notes name a private token"
    return digest, module, revision


def check(version, path, newest):
    """The notes at path match their record and name no private material."""
    with open(path, encoding="utf-8") as stream:
        text = stream.read()
    digest, module, revision = check_text(version, text, newest)
    info = subprocess.run(
        ["git", "show", "%s:src/mappyhour_libretro.info" % revision],
        cwd=ROOT, check=True, stdout=subprocess.PIPE).stdout.decode("utf-8")
    assert 'display_version = "%s"' % version in info, \
        "release notes: the revision does not declare the version"
    if version in QUALIFIED:
        assert (digest, module, revision) == QUALIFIED[version], \
            "release notes: the recorded artifact is not the qualified one"


def planted(version, path):
    """Every planted defect in the newest notes is refused, and counted."""
    with open(path, encoding="utf-8") as stream:
        text = stream.read()

    def refused(mutate, why):
        mutated = mutate(text)
        assert mutated != text, \
            "release notes: the planted defect did not change the notes"
        try:
            check_text(version, mutated, True)
        except AssertionError:
            return 1
        raise AssertionError(
            "release notes: the planted defect passed: %s" % why)

    count = 0
    count += refused(lambda value: value.replace("gh release download", ""),
                     "a missing recipe word")
    count += refused(lambda value: value.replace("two-build: match", ""),
                     "a missing two-build word")
    count += refused(
        lambda value: value.replace("[the audio notes](docs/audio.md)", ""),
        "a missing claim pointer")
    count += refused(lambda value: value.replace("34 silence", ""),
                     "a missing census count")
    count += refused(lambda value: value.replace("gh release verify ", ""),
                     "a standalone verify command")
    count += refused(lambda value: value + "\ndigest: " + "a" * 64 + "\n",
                     "a second digest line")
    count += refused(lambda value: value + "\nSee the owner notes.\n",
                     "a private token")
    count += refused(lambda value: value.replace(version, ""),
                     "a missing version word")
    count += refused(lambda value: value.replace("isImmutable", "isMutable"),
                     "a changed immutable word")
    return count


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


def claim_sources():
    """The public audio notes, the README and the adapter notes."""
    with open(AUDIO, encoding="utf-8") as stream:
        audio = stream.read()
    with open(README, encoding="utf-8") as stream:
        readme = stream.read()
    with open(ADAPTER, encoding="utf-8") as stream:
        adapter = stream.read()
    return audio, readme, adapter


def sentences(text):
    """The prose sentences of a document, with whitespace collapsed."""
    return re.split(r"(?<=[.!?])\s+", re.sub(r"\s+", " ", text))


def check_claim_text(audio, readme, adapter):
    """The pinned claim, census, pointers and accuracy rules all hold."""
    for word in CLAIM:
        assert word in audio, \
            "release notes: the audio notes do not say %r" % word
    for word in README_CLAIM:
        assert word in readme, "release notes: the README does not say %r" % word
    assert "docs/audio.md" in readme, \
        "release notes: the README does not point to the audio notes"
    for word in ("B400h", "ACE1h"):
        assert word not in readme, \
            "release notes: the README restates the LFSR values"
    # The public census is one counts-only paragraph: every count, and no byte
    # value but the documented `1Fh`, no path and no private token.
    paragraphs = [part for part in audio.split("\n\n") if "42,876" in part]
    assert len(paragraphs) == 1, \
        "release notes: expected one public census paragraph"
    census = paragraphs[0]
    for word in CENSUS:
        assert word in census, \
            "release notes: the public census does not say %r" % word
    for token in re.findall(r"\b[0-9A-F]{2,4}h\b", census):
        assert token == "1Fh", \
            "release notes: the public census names another byte value"
    assert "/" not in census, "release notes: the public census names a path"
    for token in FORBIDDEN:
        assert token not in census, \
            "release notes: the public census names a private token"
    # The adapter notes state the audible behavior and point to the audio notes.
    assert "audio.md" in adapter, \
        "release notes: the adapter notes do not point to the audio notes"
    # No positive accuracy claim: the first three phrases are refused anywhere,
    # and bare `hardware-accurate` only passes when its sentence negates it.
    for text in (audio, readme, adapter):
        for phrase in ACCURACY[:3]:
            assert phrase not in text, \
                "release notes: the docs make a positive accuracy claim"
        for sentence in sentences(text):
            position = sentence.find(ACCURACY[3])
            while position != -1:
                assert "not " in sentence[:position], \
                    "release notes: the docs claim hardware accuracy"
                position = sentence.find(ACCURACY[3], position + 1)


def check_claim():
    """The pinned claim and its pointers hold."""
    check_claim_text(*claim_sources())


def planted_claim():
    """Every planted claim removal is refused, and counted."""
    audio, readme, adapter = claim_sources()
    # The unchanged control passes first.
    check_claim_text(audio, readme, adapter)

    def refused(audio_text, readme_text, adapter_text, why):
        assert (audio_text, readme_text, adapter_text) \
            != (audio, readme, adapter), \
            "release notes: the planted claim defect did not change the text"
        try:
            check_claim_text(audio_text, readme_text, adapter_text)
        except AssertionError:
            return 1
        raise AssertionError(
            "release notes: the planted claim defect passed: %s" % why)

    count = 0
    count += refused(audio.replace("## Behavioral claim", ""), readme, adapter,
                     "a missing claim heading")
    count += refused(audio.replace("eight authored 8-bit timbre masks", ""),
                     readme, adapter, "a missing mapping word")
    count += refused(audio, readme.replace("docs/audio.md", "the audio notes"),
                     adapter, "a missing README pointer")
    count += refused(audio.replace("34 silence", ""), readme, adapter,
                     "a missing census count")
    count += refused(audio, readme,
                     adapter + "\nThe sound matches the hardware exactly.\n",
                     "a positive accuracy claim")
    return count


def main():
    assert os.path.isdir(RELEASES), "release notes: no notes directory"
    files = sorted(os.path.join(RELEASES, name)
                   for name in os.listdir(RELEASES)
                   if VERSION.match(name))
    assert files, "release notes: no release notes"
    entries = [(VERSION.match(os.path.basename(path)).group(1), path)
               for path in files]
    newest = max(entries, key=lambda item: version_tuple(item[0]))[0]
    for version, path in entries:
        check(version, path, version == newest)
    check_readme()
    check_claim()
    newest_entry = next(item for item in entries if item[0] == newest)
    planted_count = planted(*newest_entry)
    planted_count += planted_claim()
    print("release notes ok files=%d planted=%d"
          % (len(entries), planted_count))


if __name__ == "__main__":
    main()
