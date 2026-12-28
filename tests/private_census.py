# SPDX-License-Identifier: Apache-2.0
"""usage: private_census.py

Runs tools/private-census.py on authored stand-ins only, each case in a
temporary private directory. It never reads the real private directory.
"""

import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tools", "private-census.py")
CART_NAME = "planted-title-name.rom"
FIRMWARE_NAME = "upd7801g.s01"

# A minimal valid script: both shots and a few frames.
SCRIPT = "hold 10\nshot title\nhold 10\nshot gameplay\n"

# The fixed key set of a schema 1 receipt.
KEYS = frozenset((
    "schema_version", "tool", "tool_version", "revision", "frames",
    "sound_bytes", "sound_silence", "sound_tone", "sound_noise", "sound_pcm",
    "sound_unknown", "sound_abandoned", "pcm_bytes", "pcm_commands",
    "pcm_terminators", "pcm_unfinished", "pcm_open", "sound_acks",
    "noise_fields", "invariants", "result",
))

# No path, byte value, target name or temporary directory may appear.
PLANTED = ("planted", "title", ".rom", "upd", "epochtv", "local", "owner", "/")


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    mode = "wb" if isinstance(content, bytes) else "w"
    with open(path, mode) as stream:
        stream.write(content)


def stand_ins(work):
    """The firmware and cartridges that tests/fixture.c writes."""
    fixture = os.path.join(work, "fixture")
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-Isrc", "tests/fixture.c",
         "-o", fixture], cwd=ROOT, check=True, timeout=120)
    return {variant: subprocess.run(
        [fixture, variant], stdout=subprocess.PIPE, check=True,
        timeout=60).stdout
        for variant in ("firmware", "cart", "pcm-abandon", "pcm-open",
                        "tone-abandon")}


def plant(top, firmware, cart):
    owner = os.path.join(top, "owner")
    write(os.path.join(owner, "roms", "scv", FIRMWARE_NAME), firmware)
    write(os.path.join(owner, "cart", CART_NAME), cart)
    write(os.path.join(top, "reference", "script.txt"), SCRIPT)


def run(top, status, *arguments):
    """One run's single fixed line, which names no path."""
    result = subprocess.run(
        [sys.executable, "-I", TOOL, "--root", top, *arguments],
        cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        universal_newlines=True, timeout=600)
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    output = result.stdout
    for planted in (top, *PLANTED):
        assert planted not in output, (planted, output)
    assert output.endswith("\n") and output.count("\n") == 1, output
    return output.rstrip("\n")


def receipt(top):
    with open(os.path.join(top, "receipt", "census.json"),
              encoding="utf-8") as stream:
        return json.load(stream)


def figures(**overrides):
    """The fixed-name figures a stand-in runner prints."""
    values = {
        "frames": 20,
        "sound_bytes": 3,
        "sound_silence": 0,
        "sound_tone": 0,
        "sound_noise": 0,
        "sound_pcm": 0,
        "sound_unknown": 0,
        "sound_abandoned": 0,
        "pcm_bytes": 3,
        "pcm_commands": 1,
        "pcm_terminators": 0,
        "pcm_unfinished": 0,
        "pcm_open": 0,
        "sound_acks": 3,
        "noise_varied": 0,
        "noise_enable_varied": 0,
        "ack_unfinished": 0,
    }
    values.update(overrides)
    return values


def stub(top, name, values):
    """A stand-in runner that prints one fixed-name line and ignores its
    arguments."""
    line = "stop=none video=ok " + " ".join(
        "%s=%d" % (key, value) for key, value in values.items()) + \
        " digest=0000000000000000"
    path = os.path.join(top, name)
    write(path, "#!/bin/sh\nprintf '%s\\n' '" + line + "'\n")
    os.chmod(path, 0o755)
    return path


def check_skipped(top, stand):
    os.makedirs(os.path.join(top, "owner"))
    assert run(top, 0) == "private-census: SKIPPED reason=no-files"


def check_pass(top, stand):
    """A clean boot plus play passes and writes a schema 1 receipt."""
    plant(top, stand["firmware"], stand["cart"])
    line = run(top, 0)
    assert line == \
        "private-census: PASS schema=1 bytes=4 acks=4 invariants=2", line
    data = receipt(top)
    assert set(data) == KEYS, sorted(data)
    assert data["schema_version"] == 1 and data["tool"] == "private-census"
    assert data["tool_version"] == 1 and data["result"] == "PASS"
    assert data["sound_bytes"] == 4 and data["sound_tone"] == 1
    assert data["invariants"] == {"bytes": True, "pcm": True}
    assert data["noise_fields"] == {"enable_bits": 0, "period_fields": 0,
                                    "volume_fields": 0, "control_varied": 0}
    assert "date" not in data
    text = json.dumps(data)
    for planted in (top, *PLANTED):
        assert planted not in text, (planted, text)
    # A valid receipt passes the schema check.
    path = os.path.join(top, "receipt", "census.json")
    assert run(top, 0, "--check-receipt", path) == line


def check_abandoned(top, stand):
    """A PCM command abandoned by PC3 low counts as unfinished."""
    plant(top, stand["pcm-abandon"], stand["cart"])
    line = run(top, 0)
    assert line.startswith("private-census: PASS schema=1 "), line
    data = receipt(top)
    assert data["pcm_commands"] == 1 and data["pcm_unfinished"] == 1
    assert data["pcm_terminators"] == 0 and data["pcm_open"] == 0
    assert data["invariants"] == {"bytes": True, "pcm": True}
    assert data["sound_bytes"] == 3 and data["pcm_bytes"] == 3


def check_tone_abandoned(top, stand):
    """A non-PCM command abandoned mid-run counts its bytes in sound_abandoned,
    so the byte invariant still holds."""
    plant(top, stand["tone-abandon"], stand["cart"])
    line = run(top, 0)
    assert line.startswith("private-census: PASS schema=1 "), line
    data = receipt(top)
    assert data["sound_bytes"] == 3 and data["sound_abandoned"] == 3
    assert data["sound_tone"] == 0
    assert data["invariants"] == {"bytes": True, "pcm": True}


def check_open(top, stand):
    """An open PCM command is allowed, recorded and counted."""
    plant(top, stand["pcm-open"], stand["cart"])
    line = run(top, 0)
    assert line.startswith("private-census: PASS schema=1 "), line
    data = receipt(top)
    assert data["pcm_commands"] == 1 and data["pcm_open"] == 1
    assert data["pcm_terminators"] == 0 and data["pcm_unfinished"] == 0
    assert data["invariants"] == {"bytes": True, "pcm": True}
    assert data["sound_bytes"] == 1 and data["pcm_bytes"] == 1


def check_stub_pcm(top, stand):
    """A runner that drops an abandoned PCM command fails the PCM invariant."""
    plant(top, stand["pcm-abandon"], stand["cart"])
    path = stub(top, "stub", figures())
    assert run(top, 1, "--runner", path) == \
        "private-census: FAIL reason=pcm"
    assert not os.path.exists(os.path.join(top, "receipt", "census.json"))


def check_stub_bytes(top, stand):
    """A runner whose byte total is off by one fails the byte invariant."""
    plant(top, stand["firmware"], stand["cart"])
    path = stub(top, "stub", figures(sound_bytes=4, pcm_terminators=1))
    assert run(top, 1, "--runner", path) == \
        "private-census: FAIL reason=bytes"


def check_stub_partial(top, stand):
    """A partial non-PCM command fails before the byte invariant is asserted."""
    plant(top, stand["firmware"], stand["cart"])
    path = stub(top, "stub", figures(
        ack_unfinished=1, sound_bytes=0, pcm_bytes=0, pcm_commands=0))
    assert run(top, 1, "--runner", path) == \
        "private-census: FAIL reason=partial"


def check_schema(top, stand):
    """A receipt with an extra key fails schema 1 through --check-receipt."""
    plant(top, stand["firmware"], stand["cart"])
    run(top, 0)
    path = os.path.join(top, "receipt", "census.json")
    data = receipt(top)
    data["extra"] = 1
    write(path, json.dumps(data, sort_keys=True, indent=2) + "\n")
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=schema"


def valid_receipt(top, stand):
    """Run the clean firmware and return the path of its valid receipt."""
    plant(top, stand["firmware"], stand["cart"])
    run(top, 0)
    return os.path.join(top, "receipt", "census.json")


def rewrite(path, data):
    write(path, json.dumps(data, sort_keys=True, indent=2) + "\n")


def check_receipt_result(top, stand):
    """A receipt whose result is not PASS fails schema."""
    path = valid_receipt(top, stand)
    data = receipt(top)
    data["result"] = "FAIL"
    rewrite(path, data)
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=schema"


def check_receipt_invariant(top, stand):
    """A receipt whose invariants are not both true fails schema."""
    path = valid_receipt(top, stand)
    data = receipt(top)
    data["invariants"] = {"bytes": False, "pcm": True}
    rewrite(path, data)
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=schema"


def check_receipt_types(top, stand):
    """A malformed invariants value is FAIL schema, not ERROR internal."""
    path = valid_receipt(top, stand)
    data = receipt(top)
    data["invariants"] = []
    rewrite(path, data)
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=schema"


def check_receipt_forged(top, stand):
    """A receipt whose counters break the byte invariant fails bytes."""
    path = valid_receipt(top, stand)
    data = receipt(top)
    data["sound_bytes"] += 1
    rewrite(path, data)
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=bytes"


def check_receipt_negative(top, stand):
    """A receipt with a negative counter fails schema, even when the byte
    invariant still holds."""
    path = valid_receipt(top, stand)
    data = receipt(top)
    # The census runner prints uint64_t values, so no counter can be negative.
    data["sound_bytes"] -= 1
    data["sound_silence"] -= 1
    rewrite(path, data)
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=schema"


def check_receipt_pcm_open(top, stand):
    """A receipt whose pcm_open is not 0 or 1 fails schema, even when the PCM
    invariant still holds."""
    path = valid_receipt(top, stand)
    data = receipt(top)
    # pcm_open is ack.pcm != 0 ? 1 : 0, so 2 is impossible; pcm_commands
    # follows it so the PCM invariant alone would not catch the forgery.
    data["pcm_commands"] = 2
    data["pcm_open"] = 2
    rewrite(path, data)
    assert run(top, 1, "--check-receipt", path) == \
        "private-census: FAIL reason=schema"


def main():
    with tempfile.TemporaryDirectory() as work:
        stand = stand_ins(work)
    cases = (check_skipped, check_pass, check_abandoned, check_tone_abandoned,
             check_open, check_stub_pcm, check_stub_bytes, check_stub_partial,
             check_schema, check_receipt_result, check_receipt_invariant,
             check_receipt_types, check_receipt_forged, check_receipt_negative,
             check_receipt_pcm_open)
    for check in cases:
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), stand)
    print("private_census ok cases=%d" % len(cases))


if __name__ == "__main__":
    main()
