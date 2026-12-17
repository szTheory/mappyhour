# SPDX-License-Identifier: Apache-2.0
"""usage: private-trace.py [--root DIR]

Traces the owner's firmware and cartridge under MAME and prints names and
counts only. DIR is the repository's .local directory by default. Inputs are
read from DIR/owner and every file written lands under DIR/trace; traces are
firmware-derived and stay there. Inside a Git work tree, DIR/trace must be
ignored.

Exit status: 0 summary, 1 ERROR, 2 usage, 3 OUTSTANDING.
"""

import argparse
import collections
import os
import re
import shutil
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))

SOUND_ROM = "upd1771c-017.s03"
FIRMWARE = {"upd7801g.s01": 4096, "epochtv.chr.s02": 1024, SOUND_ROM: 1024}
CART_SIZE = 8192

SECONDS = 60          # emulated
VERIFY_BOUND = 120    # wall seconds
RUN_BOUND = 900       # wall seconds, one traced run

# Verdict thresholds. A blank-sound-ROM run that reaches fewer than STALL_RATIO
# of the addresses, or misses a video mode, has stalled. One that reaches
# SAME_RATIO and every mode has made the same progress.
STALL_RATIO = 0.5
SAME_RATIO = 0.9
REPEATED_F1 = 16

# Only these names are ever printed; anything else is counted as "other".
MNEMONICS = frozenset("""
ACI ADC ADCW ADCX ADD ADDNC ADDNCW ADDNCX ADDW ADDX ADI ADINC ANA ANAW ANAX
ANI ANIW BIT BLOCK CALB CALF CALL CALT CLC DAA DCR DCRW DCX DI EI EQA EQAW EQAX
EQI EQIW EX EXX GTA GTAW GTAX GTI GTIW HLT IN INR INRW INX JB JMP JR JRE LBCD
LDAW LDAX LDED LHLD LSPD LTA LTAW LTAX LTI LTIW LXI MOV MVI MVIW MVIX NEA NEAW
NEAX NEI NEIW NOP OFFA OFFAW OFFAX OFFI OFFIW ONA ONAW ONAX ONI ONIW ORA ORAW
ORAX ORI ORIW OUT PER PEX POP PUSH RET RETI RETS RLD RLL RLR RRD SBB SBBW SBBX
SBCD SBI SDED SHLD SIO SK SKIT SKN SKNIT SLL SLR SOFTI SSPD STAW STAX STC STM
SUB SUBNB SUBNBW SUBNBX SUBW SUBX SUI SUINB TABLE XRA XRAW XRAX XRI
""".split())
PORTS = ("MB", "MC", "MK", "PA", "PB", "PC", "S", "TM0", "TM1")
# Immediate forms that only test their operand.
TESTS = frozenset(("EQI", "GTI", "LTI", "NEI", "OFFI", "ONI"))
VECTORS = ("0004", "0008", "0010", "0020")

# Watchpoint lines go to the trace file. Only the video register's value is
# logged. The syntax was checked against MAME 0.289.
SCRIPT = """\
trace run.tr,maincpu,noloop
wpset 3600,1,w,1,{tracelog "MH-W36\\n"; go}
wpset 3400,1,w,1,{tracelog "MH-W34 %02X\\n",wpdata; go}
go
"""

INSTRUCTION = re.compile(r"([0-9A-F]{4}): (\S+)\s*(.*?)\s*\Z")
VIDEO = re.compile(r"MH-W34 ([0-9A-F]{2})\s*\Z")


class Stop(Exception):
    """Ends the run with one status line made of fixed words."""

    def __init__(self, kind, reason):
        super().__init__(kind, reason)
        self.line = "private-trace: %s reason=%s" % (kind, reason)
        self.status = 3 if kind == "OUTSTANDING" else 1


def find_inputs(owner):
    roms = os.path.join(owner, "roms", "scv")
    carts = os.path.join(owner, "cart")
    names = []
    if os.path.isdir(carts):
        # Finder leaves dot files behind.
        names = [name for name in os.listdir(carts)
                 if not name.startswith(".")
                 and os.path.isfile(os.path.join(carts, name))]
    paths = {name: os.path.join(roms, name) for name in FIRMWARE}
    if not names or not all(map(os.path.isfile, paths.values())):
        raise Stop("OUTSTANDING", "no-files")
    if len(names) != 1:
        raise Stop("OUTSTANDING", "cartridge-count")
    cart = os.path.join(carts, names[0])
    sizes = [(paths[name], size) for name, size in FIRMWARE.items()]
    if any(os.path.getsize(path) != size
           for path, size in sizes + [(cart, CART_SIZE)]):
        raise Stop("OUTSTANDING", "wrong-size")
    return paths, cart


def check_ignored(trace):
    """Refuses a trace directory that Git would offer to commit."""
    real = os.path.realpath(trace)
    top = os.path.dirname(real)
    while not os.path.exists(os.path.join(top, ".git")):
        if os.path.dirname(top) == top:
            return
        top = os.path.dirname(top)
    environment = {name: value for name, value in os.environ.items()
                   if not name.startswith("GIT_")}
    result = subprocess.run(
        ["git", "-C", top, "check-ignore", "-q", "--", real + os.sep],
        env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL)
    if result.returncode != 0:
        raise Stop("ERROR", "root-not-ignored")


def fresh_work(trace):
    """A new, empty DIR/trace/work. Nothing else is removed."""
    work = os.path.join(trace, "work")
    # A link would carry the writes somewhere else.
    if os.path.islink(trace) or os.path.islink(work):
        raise Stop("ERROR", "work-directory")
    if os.path.exists(work):
        shutil.rmtree(work)
    os.makedirs(work)
    return work


def emulate(mame, directory, bound, arguments):
    """Runs MAME with every place it writes to inside directory."""
    home = os.path.join(directory, "home")
    temporary = os.path.join(directory, "tmp")
    os.makedirs(home, exist_ok=True)
    os.makedirs(temporary, exist_ok=True)
    command = ["perl", os.path.join(TOOLS, "deadline.pl"), str(bound), mame,
               "-noreadconfig", "-homepath", home]
    for name in ("cfg", "nvram", "input", "state", "snapshot", "diff",
                 "comment"):
        command += ["-%s_directory" % name, os.path.join(directory, name)]
    environment = dict(os.environ, HOME=home, TMPDIR=temporary)
    # Its output may name files or show guest data, so it is never echoed.
    result = subprocess.run(
        command + arguments, cwd=directory, env=environment,
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL)
    if result.returncode == 124:
        raise Stop("ERROR", "timeout")
    return result.returncode, result.stdout.decode("utf-8", "replace")


def verify(mame, work, roms):
    directory = os.path.join(work, "verify")
    os.makedirs(directory)
    _, output = emulate(mame, directory, VERIFY_BOUND,
                        ["-rompath", roms, "-verifyroms", "scv"])
    found = re.search(r"^romset scv is (good|best available)\s*$", output,
                      re.MULTILINE)
    if not found:
        raise Stop("OUTSTANDING", "unverified")
    return found.group(1).replace(" ", "-")


def traced(mame, directory, roms, cart):
    script = os.path.join(directory, "script.cmd")
    with open(script, "w") as stream:
        stream.write(SCRIPT)
    link = os.path.join(directory, "cart.bin")
    os.symlink(cart, link)
    status, _ = emulate(
        mame, directory, RUN_BOUND,
        ["-rompath", roms, "scv", "-cart", link, "-window", "-nothrottle",
         "-sound", "none", "-seconds_to_run", str(SECONDS), "-debug",
         "-debugscript", script])
    if status != 0:
        raise Stop("ERROR", "emulator")
    return summarize(os.path.join(directory, "run.tr"))


def summarize(path):
    try:
        with open(path, errors="replace") as stream:
            # A long trace repeats a small number of distinct lines.
            lines = collections.Counter(stream)
    except FileNotFoundError:
        raise Stop("ERROR", "no-trace")
    figures = collections.Counter()
    mnemonics = collections.Counter()
    ports = collections.Counter()
    modes = collections.Counter()
    addresses = set()
    for line, count in lines.items():
        video = VIDEO.match(line)
        if video:
            modes[video.group(1)] += count
            continue
        if line.rstrip() == "MH-W36":
            figures["writes.3600h"] += count
            continue
        found = INSTRUCTION.match(line)
        if not found:
            continue
        address, name, text = found.groups()
        operands = text.split(",")
        addresses.add(address)
        mnemonics[name if name in MNEMONICS else "other"] += count
        for port in set(operands).intersection(PORTS):
            ports[port] += count
        if address in VECTORS:
            figures["exec.%sh" % address] += count
        if name in ("SKIT", "SKNIT") and text == "F1":
            figures["%s-f1" % name.lower()] += count
        if name in ("EI", "DI"):
            figures[name.lower()] += count
        if operands[0] == "MK" and name not in TESTS:
            figures["mk-writes"] += count
    if not addresses:
        raise Stop("ERROR", "no-trace")
    return figures, mnemonics, ports, modes, len(addresses)


def verdict(full, blank):
    figures, _, _, modes, distinct = full
    _, _, _, blank_modes, blank_distinct = blank
    # With no sound command there was no acknowledge to wait for, so the blank
    # run shows nothing either way.
    if not figures["writes.3600h"]:
        return "unclear"
    missed = set(modes) - set(blank_modes)
    if not missed and blank_distinct >= SAME_RATIO * distinct:
        return "no-hard-wait"
    positive = (figures["exec.0010h"] > 0 or
                figures["skit-f1"] + figures["sknit-f1"] >= REPEATED_F1)
    if positive and (missed or blank_distinct < STALL_RATIO * distinct):
        return "hard-wait"
    return "unclear"


def key_figures(prefix, result):
    figures, _, _, modes, distinct = result
    for key in (["skit-f1", "sknit-f1"] +
                ["exec.%sh" % address for address in VECTORS] +
                ["writes.3600h", "ei", "di", "mk-writes"]):
        print("%s.%s=%d" % (prefix, key, figures[key]))
    values = ",".join("%s:%d" % item for item in sorted(modes.items()))
    print("%s.video.3400h=%s" % (prefix, values or "none"))
    print("%s.distinct-pc=%d" % (prefix, distinct))


def run(root):
    paths, cart = find_inputs(os.path.join(root, "owner"))
    mame = shutil.which("mame")
    if mame is None:
        raise Stop("OUTSTANDING", "no-emulator")
    mame = os.path.abspath(mame)
    trace = os.path.join(root, "trace")
    check_ignored(trace)
    work = fresh_work(trace)
    roms = os.path.join(root, "owner", "roms")
    firmware = verify(mame, work, roms)

    blank_roms = os.path.join(work, "blank-roms")
    os.makedirs(os.path.join(blank_roms, "scv"))
    for name, path in paths.items():
        target = os.path.join(blank_roms, "scv", name)
        if name == SOUND_ROM:
            with open(target, "wb") as stream:
                stream.write(bytes(FIRMWARE[name]))
        else:
            os.symlink(path, target)

    results = []
    for label, rompath in (("full", roms), ("blank", blank_roms)):
        directory = os.path.join(work, label)
        os.makedirs(directory)
        results.append(traced(mame, directory, rompath, cart))
    full, blank = results
    # The firmware sets the video mode on any start, so its absence means the
    # watchpoints did not work.
    if not full[3]:
        raise Stop("ERROR", "no-video-writes")

    print("private-trace: OK firmware=%s cartridge=size-only observed=mame"
          % firmware)
    print("scope=title-only inputs=none")
    print("counts=traced-instructions skipped-included")
    for name, count in sorted(full[1].items(),
                              key=lambda item: (item[0] == "other", item[0])):
        print("full.mnemonic.%s=%d" % (name, count))
    for name, count in sorted(full[2].items()):
        print("full.port.%s=%d" % (name, count))
    key_figures("full", full)
    key_figures("blank", blank)
    print("sound-wait=%s observed=mame" % verdict(full, blank))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--root", default=os.path.join(os.path.dirname(TOOLS), ".local"))
    root = os.path.abspath(parser.parse_args().root)
    try:
        run(root)
    except Stop as stop:
        print(stop.line)
        return stop.status
    except (Exception, KeyboardInterrupt):
        # A traceback would show paths.
        print(Stop("ERROR", "internal").line)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
