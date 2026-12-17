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

SKIT_F1 = b"\x48\x02"
SKNIT_F1 = b"\x48\x12"
HLT = b"\x01"
ILLEGAL_BYTE = b"\x06"
SOUND = b"\x24\x00\x36"  # LXI D,3600h
TONE = (0x02, 0x00, 0x17, 0x10)


def jmp(offset):
    """JMP to this offset in the cartridge."""
    return b"\x54" + (0x8000 + offset).to_bytes(2, "little")


def send(byte):
    return bytes((0x4a, byte))  # MVIX D,byte


def wait(code):
    """code and then a poll of INT1 until it has been requested."""
    return code + SKIT_F1 + jmp(len(code))


def wait_inverse(code):
    """The same wait written with SKNIT."""
    loop = len(code)
    return code + SKNIT_F1 + jmp(loop + 8) + jmp(loop)


def waits_forever(byte, waiting=wait):
    """'H', the acknowledge of the sound reset, one byte that ends with no
    acknowledge, and a wait for one."""
    return waiting(wait(b"H") + SOUND + send(byte))


def stalls_late():
    """As above, but over 500 frames pass before the first byte, so that the
    last frames hold acknowledges too: of a tone command, whose last byte is
    then waited for."""
    code = wait(b"H") + b"\x6a\x04" + b"\x6b\x69"  # MVI B,4; MVI C,105
    loop = len(code)
    code += HLT + b"\x53" + jmp(loop) + b"\x52" + jmp(loop) + SOUND
    for byte in TONE:
        code = wait(code + send(byte))
    return code


def busy():
    """A tone command after each vblank interrupt, waited for byte by byte."""
    code = wait(b"H")
    loop = len(code)
    code += HLT + SOUND
    for byte in TONE[:-1]:
        code = wait(code + send(byte))
    return code + send(TONE[-1]) + jmp(loop)


def looks_once(turns):
    """'H', a tone's first byte and, after turns of a delay loop, one look for
    its acknowledge: in time it goes on, else it stops the guest."""
    code = wait(b"H") + SOUND + send(TONE[0]) + bytes((0x6b, turns))
    loop = len(code)
    code += b"\x53" + jmp(loop) + SKIT_F1
    bad = len(code) + 6  # the illegal byte, after two jumps
    code += jmp(bad) + jmp(bad + 1) + ILLEGAL_BYTE
    for byte in TONE[1:-1]:
        code = wait(code + send(byte))
    code += send(TONE[-1])
    return code + jmp(len(code))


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


def check_sound_wait(top, firmware, cart):
    """A guest that polls INT1 and gets no answer must not pass."""
    cases = (("silence", waits_forever(0x00)),
             ("unknown", waits_forever(0x7f)),
             ("inverse", waits_forever(0x00, wait_inverse)),
             ("late", stalls_late()))
    for name, patched in cases:
        lines = failing(os.path.join(top, name), firmware, patched,
                        "sound-wait", "entered")
        for values in results(lines).values():
            assert values["result"] == "FAIL", (name, values)
            assert values["reason"] == "sound-wait", (name, values)
            assert int(values["polls_last"]) > 0, (name, values)
            # The late one is told by its unanswered polls alone.
            assert (int(values["acks_last"]) > 0) == (name == "late"), \
                (name, values)


def check_answered_polls(top, firmware, cart):
    """Waits in the last frames that are answered pass."""
    plant(top, firmware=firmware, cart=busy().ljust(8192, b"\x00"))
    lines = run(top, 0)
    for values in results(lines).values():
        assert values["result"] == "PASS", values
        assert int(values["acks_last"]) > 100, values
        assert int(values["polls_last"]) > 256, values


def check_latency(top, firmware, cart):
    """The verdict is the run at 170 states, whatever the others show."""
    for name, turns, status, passes in (
            ("sooner", 6, 1, ("50",)),
            ("later", 28, 0, ("50", "170"))):
        case = os.path.join(top, name)
        plant(case, firmware=firmware,
              cart=looks_once(turns).ljust(8192, b"\x00"))
        lines = run(case, status)
        found = results(lines)
        for latency, values in found.items():
            expected = "PASS" if latency in passes else "FAIL"
            assert values["result"] == expected, (name, values)
        assert lines[-1] == ("private-boot: PASS" if status == 0 else
                             "private-boot: FAIL reason=guest-stop"), lines


def check_usage(top, firmware, cart):
    """A usage error names no argument."""
    usage = "usage: private-boot.py [--root DIR]\n"
    for arguments in (["/planted/title"], ["--root"],
                      ["--planted=/title"]):
        result = subprocess.run(
            [sys.executable, "-I", "-B", TOOL, *arguments], cwd=top,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True, timeout=600)
        assert (result.returncode, result.stdout, result.stderr) == \
            (2, "", usage), (result.returncode, result.stdout, result.stderr)


def check_run_failure(top, firmware, cart):
    """A built runner that ends any other way is no verdict."""
    plant(top, firmware=firmware, cart=cart)
    compiler = os.path.join(top, "cc")
    write(compiler, b"""#!/bin/sh
while [ "$1" != -o ]; do shift; done
printf '#!/bin/sh\\nexit 2\\n' >"$2"
chmod +x "$2"
""")
    os.chmod(compiler, 0o755)
    assert run(top, 2, CC=compiler) == ["private-boot: ERROR reason=run"]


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
                  check_sound_wait, check_answered_polls, check_latency,
                  check_usage, check_run_failure, check_build_failure):
        with tempfile.TemporaryDirectory() as top:
            check(os.path.realpath(top), firmware, cart)
    print("private boot ok")


if __name__ == "__main__":
    main()
