# SPDX-License-Identifier: Apache-2.0
"""usage: package_instructions.py MODULE FIXTURE

Runs the launch and ES-DE commands of packaging/README.txt, as written, in a
stand-in for the extracted package, with stub retroarch and es-de programs and
a fresh HOME. It shows what the commands hand to those programs, not that
either program accepts it.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree

MODULE = "cores/mappyhour_libretro.so"
FIXTURE = "content/diag.mhd"
TEMPLATE = "es-de/es_systems.xml.in"

STUB = """#!/bin/sh
for argument; do printf '%s\\n' "$argument"; done >"$0.arguments"
"""

# Stand-ins for the user's own ES-DE data and ROMs under HOME.
OWN = {"ES-DE/custom_systems/es_systems.xml": b"own systems\n",
       "ROMs/own/game": b"own game\n"}


def own_files(home):
    """What the user's own ES-DE and ROM directories hold now."""
    found = {}
    for top in ("ES-DE", "ROMs"):
        for directory, _, names in os.walk(os.path.join(home, top)):
            for name in names:
                path = os.path.join(directory, name)
                with open(path, "rb") as stream:
                    found[os.path.relpath(path, home)] = stream.read()
    return found


def commands(text, after):
    """The first indented block that follows the line equal to after."""
    lines = text.split("\n")
    at = lines.index(after) + 1
    while at < len(lines) and not lines[at].startswith("     "):
        at += 1
    block = []
    while at < len(lines) and lines[at].startswith("     "):
        block.append(lines[at][5:])
        at += 1
    assert block, "no commands after %r" % after
    return "\n".join(block) + "\n"


class Stand:
    """An extracted package, the stub programs and a HOME in use."""

    def __init__(self, work, module, fixture):
        # The space checks that the commands quote the extraction path.
        self.top = os.path.join(work, "extracted preview")
        self.home = os.path.join(work, "home")
        self.stubs = os.path.join(work, "stubs")
        os.mkdir(self.stubs)
        for name, content in OWN.items():
            path = os.path.join(self.home, name)
            os.makedirs(os.path.dirname(path))
            with open(path, "wb") as stream:
                stream.write(content)
        with open("tools/package-linux-build.sh") as stream:
            packaged = stream.read().split("\n")
        for name, source in ((MODULE, module), (FIXTURE, fixture),
                             (TEMPLATE, "packaging/es_systems.xml.in")):
            assert name in packaged, "the package does not list %s" % name
            target = os.path.join(self.top, name)
            os.makedirs(os.path.dirname(target))
            shutil.copy(source, target)
        for name in ("retroarch", "es-de"):
            path = os.path.join(self.stubs, name)
            with open(path, "w") as stream:
                stream.write(STUB)
            os.chmod(path, 0o755)

    def run(self, script, program):
        """Run the commands and return what the stub program was given."""
        path = self.stubs + os.pathsep + os.environ["PATH"]
        subprocess.run(["sh", "-e", "-u", "-c", script], cwd=self.top,
                       env={"HOME": self.home, "PATH": path}, check=True,
                       timeout=30)
        with open(os.path.join(self.stubs, program + ".arguments")) as stream:
            return stream.read().splitlines()


def check_launch(stand, readme):
    arguments = stand.run(commands(readme, "LAUNCH"), "retroarch")
    assert arguments == ["--load-menu-on-error", "-L", os.path.join(stand.top, MODULE),
                         os.path.join(stand.top, FIXTURE)], arguments


def check_es_de(stand, readme):
    arguments = stand.run(commands(readme, "From the extracted top directory:"),
                          "es-de")
    assert len(arguments) == 2 and arguments[0] == "--home", arguments
    preview = arguments[1]
    # A new directory of its own, leaving the user's data as it was.
    assert os.path.dirname(preview) == stand.home, preview
    assert os.path.basename(preview) not in ("ES-DE", "ROMs"), preview
    assert own_files(stand.home) == OWN, own_files(stand.home)

    systems = ElementTree.parse(os.path.join(
        preview, "ES-DE", "custom_systems", "es_systems.xml")).getroot()
    assert systems.tag == "systemList", systems.tag
    assert [child.tag for child in systems] == ["system"]
    system = systems[0]

    command = system.findtext("command")
    assert command == '%%EMULATOR_RETROARCH%% --load-menu-on-error -L "%s" %%ROM%%' % os.path.join(
        stand.top, MODULE), command

    path = system.findtext("path")
    assert path.startswith("%ROMPATH%/"), path
    roms = os.path.join(preview, "ROMs", path.removeprefix("%ROMPATH%/"))
    assert os.listdir(roms) == ["diag.mhd"], os.listdir(roms)
    assert ".mhd" in system.findtext("extension").split()
    with open(os.path.join(roms, "diag.mhd"), "rb") as copy:
        with open(os.path.join(stand.top, FIXTURE), "rb") as original:
            assert copy.read() == original.read(), "the fixture changed"


def main():
    module, fixture = sys.argv[1:3]
    with open("packaging/README.txt", encoding="utf-8") as stream:
        readme = stream.read()
    with tempfile.TemporaryDirectory(prefix="mappyhour-instructions-") as work:
        stand = Stand(os.path.realpath(work), module, fixture)
        check_launch(stand, readme)
        check_es_de(stand, readme)
    print("package instructions ok launch=checked es-de=checked")


if __name__ == "__main__":
    main()
