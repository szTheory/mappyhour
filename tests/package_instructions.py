# SPDX-License-Identifier: Apache-2.0
"""usage: package_instructions.py MODULE FIXTURE [PACKAGE_ROOT]

With two arguments, runs the launch and ES-DE commands of packaging/README.txt,
as written, in a stand-in for the extracted package, with stub retroarch and
ES-DE AppImage programs and a fresh HOME. It shows what the commands hand to
those programs, not that either program accepts it.

With PACKAGE_ROOT, does the same with an extracted archive's own files, so the
instructions that archive ships are checked rather than the working tree's.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
MODULE = "cores/mappyhour_libretro.so"
FIXTURE = "content/diag.mhd"
SYSTEMS = "es-de/es_systems.xml"
QUIT = "cores/mappyhour-quit.cfg"
INFO = "info/mappyhour_libretro.info"

# The ready-to-copy system, exactly as shipped.
COMMAND = ('%EMULATOR_RETROARCH% --load-menu-on-error '
           '--appendconfig %ROMPATH%/mappyhour/mappyhour-quit.cfg '
           '-L "%CORE_RETROARCH%/mappyhour_libretro.so" %ROM%')
FRAGMENT = ('input_enable_hotkey_btn = "6"\n'
            'input_exit_emulator_btn = "7"\n'
            'config_save_on_exit = "false"\n')

# The fixed words the player instructions must keep.
README_STRINGS = (
    "View+Menu",
    "Start alone is console pause",
    "config_save_on_exit",
    "Keep the shipped",
    "do not accept a replacement from a cartridge bundle",
    "reference only",
    "upd7801g.s01",
    "epochtv.chr.s02",
    "4096 bytes",
    "1024 bytes",
    "~/.var/app/org.libretro.RetroArch/config/retroarch/cores",
    "~/.config/retroarch/cores",
    "<RetroArch AppImage>.home/.config/retroarch/cores",
    "/var/config/retroarch/cores",
    "~/ES-DE/custom_systems",
    "~/retrodeck/ES-DE/custom_systems",
    "remove or replace",
    "~/.var/app/org.libretro.RetroArch/config/retroarch/system",
    "~/.config/retroarch/system",
    "<RetroArch AppImage>.home/.config/retroarch/system",
    "~/retrodeck/bios",
    "Online Updater",
    "AppImage",
    "ES-DE_x64.AppImage",
    "RetroDECK",
    "0.10.10",
    "backup",
    "ES-DE dispatch: not observed.",
    "Deck play: not observed.",
)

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


def supported_extensions(path):
    """The core's extension list, from its metadata file."""
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            key, _, value = line.partition("=")
            if key.strip() == "supported_extensions":
                return value.strip().strip('"').split("|")
    raise AssertionError("no supported_extensions")


class Stand:
    """An extracted package, the stub programs and a HOME in use."""

    def __init__(self, work, module, fixture, package=None):
        # The space checks that the commands quote the extraction path.
        self.top = package or os.path.join(work, "extracted preview")
        self.home = os.path.join(work, "home")
        self.stubs = os.path.join(work, "stubs")
        os.mkdir(self.stubs)
        for name, content in OWN.items():
            path = os.path.join(self.home, name)
            os.makedirs(os.path.dirname(path))
            with open(path, "wb") as stream:
                stream.write(content)
        if package is None:
            listed = subprocess.run(
                ["sh", "-c", ". tools/sources.sh; printf '%s\\n' $PACKAGE_CONTENTS"],
                cwd=ROOT, check=True, stdout=subprocess.PIPE).stdout.decode()
            packaged = {line for line in listed.split("\n") if line}
            for name, source in ((MODULE, module), (FIXTURE, fixture),
                                 (SYSTEMS, "packaging/es_systems.xml"),
                                 (QUIT, "packaging/mappyhour-quit.cfg"),
                                 (INFO, "src/mappyhour_libretro.info")):
                assert name in packaged, "the package does not list %s" % name
                target = os.path.join(self.top, name)
                os.makedirs(os.path.dirname(target), exist_ok=True)
                shutil.copy(source, target)
        path = os.path.join(self.stubs, "retroarch")
        with open(path, "w") as stream:
            stream.write(STUB)
        os.chmod(path, 0o755)
        # The README recipe runs the downloaded ES-DE AppImage by its own name,
        # not a command from a package install.
        self.es_de = os.path.join(self.home, "ES-DE_x64.AppImage")
        with open(self.es_de, "w") as stream:
            stream.write(STUB)
        os.chmod(self.es_de, 0o755)

    def run(self, script, program, cwd=None):
        """Run the commands and return what the stub program was given."""
        path = self.stubs + os.pathsep + os.environ["PATH"]
        subprocess.run(["sh", "-e", "-u", "-c", script], cwd=cwd or self.top,
                       env={"HOME": self.home, "PATH": path}, check=True,
                       timeout=30)
        if not os.path.isabs(program):
            program = os.path.join(self.stubs, program)
        with open(program + ".arguments") as stream:
            return stream.read().splitlines()


def check_launch(stand, readme):
    arguments = stand.run(commands(readme, "LAUNCH"), "retroarch")
    assert arguments == ["--load-menu-on-error", "-L", os.path.join(stand.top, MODULE),
                         os.path.join(stand.top, FIXTURE)], arguments


def check_es_de(stand, readme):
    arguments = stand.run(commands(readme, "From the extracted top directory:"),
                          stand.es_de)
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
    assert system.findtext("name") == "mappyhour", system.findtext("name")
    assert system.findtext("fullname") == "MappyHour", system.findtext("fullname")
    assert system.findtext("path") == "%ROMPATH%/mappyhour", system.findtext("path")
    extension = system.findtext("extension")
    assert extension == ".mhd .bin .0", extension
    assert system.findtext("platform") == "scv", system.findtext("platform")
    assert system.findtext("theme") == "scv", system.findtext("theme")

    command = system.findtext("command")
    assert command == COMMAND, command
    assert command.count("%CORE_") == 1, command

    info = supported_extensions(os.path.join(stand.top, INFO))
    assert set(extension.split()) == {"." + name for name in info}, (extension, info)

    roms = os.path.join(preview, "ROMs", "mappyhour")
    assert sorted(os.listdir(roms)) == ["diag.mhd", "mappyhour-quit.cfg"], \
        os.listdir(roms)
    fragment = os.path.join(roms, "mappyhour-quit.cfg")
    with open(fragment, encoding="utf-8") as stream:
        assert stream.read() == FRAGMENT, "the quit fragment differs"
    core = os.path.join(preview, ".config", "retroarch", "cores", MODULE.rsplit("/", 1)[1])
    assert os.path.isfile(core), core
    with open(os.path.join(roms, "diag.mhd"), "rb") as copy:
        with open(os.path.join(stand.top, FIXTURE), "rb") as original:
            assert copy.read() == original.read(), "the fixture changed"

    assert "This entry has not been run in ES-DE." in readme, "the README claim is gone"
    assert "names no theme" not in readme, "the README still names the theme gap"

    # Expand the command as ES-DE does, run it, and check the arguments.
    expanded = (command
                .replace("%EMULATOR_RETROARCH%", os.path.join(stand.stubs, "retroarch"))
                .replace("%CORE_RETROARCH%", os.path.dirname(core))
                .replace("%ROMPATH%", os.path.join(preview, "ROMs"))
                .replace("%ROM%", os.path.join(roms, "diag.mhd")))
    arguments = stand.run(expanded, "retroarch", cwd=preview)
    assert arguments == ["--load-menu-on-error", "--appendconfig", fragment,
                         "-L", core, os.path.join(roms, "diag.mhd")], arguments


def check_readme(readme):
    """The fixed words the player instructions must keep, and no private paths."""
    for text in README_STRINGS:
        assert text in readme, "the README does not say %r" % text
    for path in ("/home/", "/Users/"):
        assert path not in readme, "the README names %r" % path


def main():
    if len(sys.argv) == 4:
        module, fixture, package = sys.argv[1:4]
        package = os.path.realpath(package)
        with open(os.path.join(package, "README.txt"), encoding="utf-8") as stream:
            readme = stream.read()
        with tempfile.TemporaryDirectory(prefix="mappyhour-archive-") as work:
            stand = Stand(os.path.realpath(work), module, fixture, package=package)
            check_launch(stand, readme)
            check_es_de(stand, readme)
            check_readme(readme)
        print("package archive ok launch=checked es-de=checked quit=checked "
              "readme=checked")
    elif len(sys.argv) == 3:
        module, fixture = sys.argv[1:3]
        with open("packaging/README.txt", encoding="utf-8") as stream:
            readme = stream.read()
        with tempfile.TemporaryDirectory(prefix="mappyhour-instructions-") as work:
            stand = Stand(os.path.realpath(work), module, fixture)
            check_launch(stand, readme)
            check_es_de(stand, readme)
            check_readme(readme)
        print("package instructions ok launch=checked es-de=checked quit=checked "
              "readme=checked")
    else:
        raise SystemExit("usage: package_instructions.py MODULE FIXTURE "
                         "[PACKAGE_ROOT]")


if __name__ == "__main__":
    main()
