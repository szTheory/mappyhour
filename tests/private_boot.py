# SPDX-License-Identifier: Apache-2.0
"""usage: private_boot.py

Runs tools/private-boot.py on authored stand-ins only, each case in a temporary
private directory. It never reads the real private directory.
"""

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tools", "private-boot.py")
CART_NAME = "planted-title-name.rom"
FIRMWARE_NAME = "upd7801g.s01"
CHR_NAME = "epochtv.chr.s02"
LATENCIES = ("50", "170", "1000")

# A jump to itself at 8006h, after five bytes of the cartridge's own.
SPIN = b"\x54\x06\x80"
# 'H', then the first byte of a tone command and nothing more.
STALLED = b"H" + b"\x24\x00\x36" + b"\x4a\x02" + SPIN
# 'H', then an encoding no instruction has.
ILLEGAL = b"H\x06"
# 'H', DI at once: no vblank interrupt is taken in the cartridge.
NO_VBLANK = b"H" + b"\x48\x24" + b"\x00\x00\x00" + SPIN
# 'H', HLT until one vblank interrupt, then DI: they stop arriving.
VBLANK_STOPS = b"H" + b"\x01" + b"\x48\x24" + b"\x00\x00" + SPIN


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as stream:
        stream.write(content)


def files(top):
    return sorted(os.path.relpath(os.path.join(directory, name), top)
                  for directory, _, names in os.walk(top) for name in names)


def stand_ins(work):
    """The firmware and cartridge that tests/fixture.c writes."""
    fixture = os.path.join(work, "fixture")
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-Isrc", "tests/fixture.c",
         "-o", fixture], cwd=ROOT, check=True, timeout=120)
    return [subprocess.run([fixture, variant], stdout=subprocess.PIPE,
                           check=True, timeout=60).stdout
            for variant in ("firmware", "cart")]


def plant(top, firmware=None, cart=None, chr_rom=None):
    owner = os.path.join(top, "local", "owner")
    if firmware is not None:
        write(os.path.join(owner, "roms", "scv", FIRMWARE_NAME), firmware)
    if chr_rom is not None:
        write(os.path.join(owner, "roms", "scv", CHR_NAME), chr_rom)
    if cart is not None:
        write(os.path.join(owner, "cart", CART_NAME), cart)
        # Finder leaves dot files behind.
        write(os.path.join(owner, "cart", ".DS_Store"), b"x")


def run(top, status, **environment):
    """The lines of one run, which leaves its root as it was."""
    local = os.path.join(top, "local")
    before = files(local)
    result = subprocess.run(
        [sys.executable, "-I", "-B", TOOL, "--root", local],
        cwd=top, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        universal_newlines=True, timeout=600,
        env=dict(os.environ, **environment))
    assert result.returncode == status, (result.returncode, result.stdout,
                                         result.stderr)
    assert result.stderr == "", result.stderr
    assert files(local) == before, files(local)
    output = result.stdout
    for planted in (top, "planted", "title", ".rom", "upd", "epochtv",
                    "local", "owner", "/"):
        assert planted not in output, (planted, output)
    return output.splitlines()


def results(lines):
    """The fields of the result line of each latency."""
    found = {}
    for line in lines:
        fields = line.split()
        if len(fields) > 1 and fields[1].startswith("latency="):
            values = dict(field.split("=", 1) for field in fields[1:])
            found[values["latency"]] = values
    assert tuple(found) == LATENCIES, lines
    return found


def check_skipped(top, firmware, cart):
    os.makedirs(os.path.join(top, "local"))
    skipped = ["private-boot: SKIPPED reason=no-files"]
    assert run(top, 0) == skipped
    plant(top, cart=cart)
    assert run(top, 0) == skipped
    plant(top, firmware=firmware)
    write(os.path.join(top, "local", "owner", "cart", "second.rom"), cart)
    assert run(top, 0) == ["private-boot: SKIPPED reason=cartridge-count"]


def check_wrong_size(top, firmware, cart):
    wrong = ["private-boot: FAIL reason=wrong-size"]
    for name, inputs in (
            ("firmware", {"firmware": firmware[:-1], "cart": cart}),
            ("cart", {"firmware": firmware, "cart": cart + b"\x00"}),
            ("chr", {"firmware": firmware, "cart": cart,
                     "chr_rom": bytes(1023)})):
        plant(os.path.join(top, name), **inputs)
        assert run(os.path.join(top, name), 1) == wrong


def check_pass(top, firmware, cart):
    for name, chr_rom in (("bare", None), ("chr", bytes(1024))):
        case = os.path.join(top, name)
        plant(case, firmware=firmware, cart=cart, chr_rom=chr_rom)
        lines = run(case, 0)
        assert lines[-1] == "private-boot: PASS", lines
        for values in results(lines).values():
            assert values["result"] == "PASS", values
            assert values["reason"] == "none", values
            assert int(values["sound_bytes"]) == 4, values
            assert int(values["sound_acks"]) == 4, values
            assert int(values["vblank_irqs"]) == 1199, values
            assert int(values["acks_last"]) == 0, values
            assert int(values["distinct_last"]) > 1, values


def failing(top, firmware, cart, reason, last):
    plant(top, firmware=firmware, cart=cart.ljust(8192, b"\x00"))
    lines = run(top, 1)
    assert lines[-1] == "private-boot: FAIL reason=%s" % reason, lines
    values = results(lines)["170"]
    assert values["result"] == "FAIL", values
    assert values["reason"] == reason, values
    missed = "checkpoint missed: last=%s stop=" % last
    assert any(line.startswith(missed) for line in lines), lines
    return lines


def check_fail(top, firmware, cart):
    cases = (
        ("unmarked", b"h" + cart[1:], "not-entered", "running"),
        ("stalled", STALLED, "sound-stalled", "entered"),
        ("illegal", ILLEGAL, "guest-stop", "entered"),
        ("deaf", NO_VBLANK, "no-vblank", "entered"),
        ("late", VBLANK_STOPS, "vblank-stopped", "entered"))
    for name, patched, reason, last in cases:
        lines = failing(os.path.join(top, name), firmware, patched, reason,
                        last)
        stops = [line for line in lines if line.startswith("stop ")]
        if name == "illegal":
            assert stops == [
                "stop reason=opcode pc=8001 opcode=06 address=8001"], lines
        else:
            assert stops == [], lines


def check_build_failure(top, firmware, cart):
    """A runner that cannot run is neither a pass nor a fail."""
    plant(top, firmware=firmware, cart=cart)
    assert run(top, 2, CC="false") == ["private-boot: ERROR reason=build"]
    assert run(top, 2, CC="no-such-compiler") == \
        ["private-boot: ERROR reason=build"]


def main():
    with tempfile.TemporaryDirectory() as work:
        firmware, cart = stand_ins(work)
    for check in (check_skipped, check_wrong_size, check_pass, check_fail,
                  check_build_failure):
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), firmware, cart)
    print("private boot ok")


if __name__ == "__main__":
    main()
