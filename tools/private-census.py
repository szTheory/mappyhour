# SPDX-License-Identifier: Apache-2.0
"""usage: private-census.py [--root DIR] [--runner PATH] [--check-receipt PATH]

Runs the owner's firmware and cartridge on the MappyHour machine over the boot
and the scripted play, asserts the framing invariants, and writes a
schema_version 1 counts-only receipt under DIR/receipt/census.json. It prints
exactly one fixed line and never a path, byte value or target name. DIR is the
repository's .local directory by default. Inputs are read from DIR/owner and
DIR/reference; nothing but the receipt is written under DIR.

Two testing seams are documented here and never used by the normal run:
--runner substitutes a stand-in runner for the one private-boot.build produces,
and --check-receipt validates an existing receipt instead of running.

Exit status: 0 PASS or SKIPPED, 1 FAIL, 2 ERROR or usage.
"""

import argparse
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile

# The tools loaded below must leave no cache beside them.
sys.dont_write_bytecode = True

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)

SCHEMA_VERSION = 1
TOOL_NAME = "private-census"
TOOL_VERSION = 1

# The fixed receipt keys, in no particular order; the writer sorts them.
KEYS = frozenset((
    "schema_version", "tool", "tool_version", "revision", "frames",
    "sound_bytes", "sound_silence", "sound_tone", "sound_noise", "sound_pcm",
    "sound_unknown", "sound_abandoned", "pcm_bytes", "pcm_commands",
    "pcm_terminators", "pcm_unfinished", "pcm_open", "sound_acks",
    "noise_fields", "invariants", "result",
))

# The receipt's integer counters; bool is rejected even though it is an int
# subclass. schema_version and tool_version are integers too.
INT_KEYS = frozenset((
    "schema_version", "tool_version", "frames", "sound_bytes", "sound_silence",
    "sound_tone", "sound_noise", "sound_pcm", "sound_unknown",
    "sound_abandoned", "pcm_bytes", "pcm_commands", "pcm_terminators",
    "pcm_unfinished", "pcm_open", "sound_acks",
))


def load(name, filename):
    spec = importlib.util.spec_from_file_location(
        name, os.path.join(TOOLS, filename))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


boot = load("private_boot", "private-boot.py")
frames_tool = load("private_frames", "private-frames.py")


class Stop(Exception):
    """Ends the run with one status line made of fixed words."""

    def __init__(self, kind, reason):
        super().__init__(kind, reason)
        self.line = "private-census: %s reason=%s" % (kind, reason)
        self.status = {"SKIPPED": 0, "FAIL": 1, "ERROR": 2}[kind]


def revision():
    """The 40-hex HEAD of the repository, or forty zeros when git is absent."""
    try:
        result = subprocess.run(
            ["git", "-C", ROOT, "rev-parse", "HEAD"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, timeout=60)
        head = result.stdout.decode("ascii").strip()
        if result.returncode == 0 and re.fullmatch("[0-9a-f]{40}", head):
            return head
    except (OSError, ValueError, subprocess.TimeoutExpired):
        pass
    return "0" * 40


def report(inputs, root, runner):
    """The runner's fixed-name figures for the boot plus scripted play."""
    steps = frames_tool.read_script(root)
    with tempfile.TemporaryDirectory(prefix="mappyhour-census-") as work:
        binary = runner or os.path.join(work, "play-run")
        if not runner:
            boot.build(binary, "tools/play-run.c")
        values, _ = frames_tool.run_steps(
            binary, inputs, steps, work, shots=False)
    return values


def popcount(value):
    return bin(value).count("1")


def fields(values):
    """The counts-only noise variation, derived from the two masks."""
    varied = values["noise_varied"]
    return {
        "enable_bits": popcount(values["noise_enable_varied"] & 0x0f),
        "period_fields": popcount(varied & 0x55),  # payload bytes 0, 2, 4, 6
        "volume_fields": popcount(varied & 0xaa),  # payload bytes 1, 3, 5, 7
        "control_varied": (varied >> 8) & 1,       # payload byte 8
    }


def write(root, receipt):
    """Write the canonical counts-only receipt."""
    folder = os.path.join(root, "receipt")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "census.json"), "w",
              encoding="utf-8") as stream:
        json.dump(receipt, stream, sort_keys=True, indent=2)
        stream.write("\n")


def pass_line(receipt):
    return "private-census: PASS schema=%d bytes=%d acks=%d invariants=%d" % (
        receipt["schema_version"], receipt["sound_bytes"],
        receipt["sound_acks"],
        sum(1 for value in receipt["invariants"].values() if value))


def census(root, runner):
    inputs = boot.find_inputs(os.path.join(root, "owner"))
    values = report(inputs, root, runner)
    # A partial non-PCM command at the end breaks the byte total before the
    # invariant can be asserted; an open PCM command is allowed.
    if values["ack_unfinished"] and not values["pcm_open"]:
        raise Stop("FAIL", "partial")
    expected = (values["sound_silence"] + 4 * values["sound_tone"] +
                10 * values["sound_noise"] + values["pcm_bytes"] +
                values["sound_unknown"] + values["sound_abandoned"])
    if values["sound_bytes"] != expected:
        raise Stop("FAIL", "bytes")
    if values["pcm_commands"] != (values["pcm_terminators"] +
                                  values["pcm_unfinished"] +
                                  values["pcm_open"]):
        raise Stop("FAIL", "pcm")
    receipt = {
        "schema_version": SCHEMA_VERSION,
        "tool": TOOL_NAME,
        "tool_version": TOOL_VERSION,
        "revision": revision(),
        "frames": values["frames"],
        "sound_bytes": values["sound_bytes"],
        "sound_silence": values["sound_silence"],
        "sound_tone": values["sound_tone"],
        "sound_noise": values["sound_noise"],
        "sound_pcm": values["sound_pcm"],
        "sound_unknown": values["sound_unknown"],
        "sound_abandoned": values["sound_abandoned"],
        "pcm_bytes": values["pcm_bytes"],
        "pcm_commands": values["pcm_commands"],
        "pcm_terminators": values["pcm_terminators"],
        "pcm_unfinished": values["pcm_unfinished"],
        "pcm_open": values["pcm_open"],
        "sound_acks": values["sound_acks"],
        "noise_fields": fields(values),
        "invariants": {"bytes": True, "pcm": True},
        "result": "PASS",
    }
    write(root, receipt)
    print(pass_line(receipt))
    return 0


def check_receipt(path):
    """Validate an existing receipt: schema 1, exactly the fixed keys, a PASS
    result, both invariants true, non-negative integer counters, a binary
    pcm_open, and the two invariants re-derived from the counters. A structural
    fault, a false result, a false invariant or an impossible counter value is
    FAIL schema; a forged count is FAIL bytes or pcm."""
    try:
        with open(path, encoding="utf-8") as stream:
            receipt = json.load(stream)
    except (OSError, ValueError):
        raise Stop("FAIL", "schema")
    if (not isinstance(receipt, dict) or receipt.get("schema_version") !=
            SCHEMA_VERSION or set(receipt) != KEYS):
        raise Stop("FAIL", "schema")
    if receipt.get("result") != "PASS":
        raise Stop("FAIL", "schema")
    invariants = receipt.get("invariants")
    if not (isinstance(invariants, dict) and
            set(invariants) == {"bytes", "pcm"} and
            all(value is True for value in invariants.values())):
        raise Stop("FAIL", "schema")
    for key in INT_KEYS:
        value = receipt.get(key)
        if not isinstance(value, int) or isinstance(value, bool) or value < 0:
            raise Stop("FAIL", "schema")
    # pcm_open is ack.pcm != 0 ? 1 : 0, so any other value is forged.
    if receipt["pcm_open"] not in (0, 1):
        raise Stop("FAIL", "schema")
    expected = (receipt["sound_silence"] + 4 * receipt["sound_tone"] +
                10 * receipt["sound_noise"] + receipt["pcm_bytes"] +
                receipt["sound_unknown"] + receipt["sound_abandoned"])
    if receipt["sound_bytes"] != expected:
        raise Stop("FAIL", "bytes")
    if receipt["pcm_commands"] != (receipt["pcm_terminators"] +
                                  receipt["pcm_unfinished"] +
                                  receipt["pcm_open"]):
        raise Stop("FAIL", "pcm")
    print(pass_line(receipt))
    return 0


def run(root, runner, receipt):
    try:
        if receipt:
            return check_receipt(receipt)
        return census(root, runner)
    except boot.Stop as stop:
        raise Stop(*stop.args)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        # The message would repeat an argument, which may be a path.
        self.exit(2, "usage: private-census.py [--root DIR] "
                     "[--runner PATH] [--check-receipt PATH]\n")


def main():
    parser = Parser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=os.path.join(ROOT, ".local"))
    parser.add_argument("--runner")
    parser.add_argument("--check-receipt")
    parsed = parser.parse_args()
    root = os.path.abspath(parsed.root)
    try:
        return run(root, parsed.runner, parsed.check_receipt)
    except Stop as stop:
        print(stop.line)
        return stop.status
    except (Exception, KeyboardInterrupt):
        # A traceback would show paths.
        print("private-census: ERROR reason=internal")
        return 2


if __name__ == "__main__":
    sys.exit(main())
