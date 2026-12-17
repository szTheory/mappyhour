# SPDX-License-Identifier: Apache-2.0
"""usage: private_content.py

Plants seeded pseudo-random stand-ins for private files in temporary
directories and checks what tools/check-private-content.py refuses, including
through a real git push with the repository's hook. It shows that planted
copies are found, not that every encoding of private content would be. It never
reads the real .local/owner.
"""

import bz2
import gzip
import io
import lzma
import os
import random
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SCANNER = os.path.join(ROOT, "tools", "check-private-content.py")
HOOK_FILES = (".githooks/pre-push", "tools/check-public-tree.sh",
              "tools/check-private-content.py")
# Stand-in names that must never reach any output.
NAMES = ("standin-cartridge", "standin-firmware", "standin-short")
PREFIX = "private-content: "
# Every line the scanner can print.
FORMS = re.compile(PREFIX.encode() + rb"(?:"
                   rb"PASS (?:objects|members)=\d+ windows=\d+ files=\d+"
                   rb" unchecked=\d+"
                   rb"|SKIPPED \((?:no private files|nothing checkable)\)"
                   rb"(?: files=\d+)?"
                   rb"|FAIL (?:object=[0-9a-f]+|member=#\d+)"
                   rb" (?:offset=\d+ private-file=#\d+|reason=archive)"
                   rb"|ERROR [a-z ]+)\n")
SEED = 20261217
ITERATIONS = 200


def environment():
    env = dict(os.environ)
    for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE",
                 "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR"):
        env.pop(name, None)
    env["GIT_CONFIG_NOSYSTEM"] = "1"
    env["GIT_CONFIG_GLOBAL"] = os.devnull
    return env


def run(command, cwd):
    return subprocess.run(command, cwd=cwd, env=environment(), timeout=60,
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE)


def git(repo, *arguments):
    done = run(["git", "-c", "user.name=x", "-c",
                "user.email=x@example.invalid", *arguments], repo)
    assert done.returncode == 0, (arguments, done.stderr)
    return done.stdout.decode()


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as stream:
        stream.write(content)


def noise(seed, length):
    """Stand-in bytes: the same for a seed on every run."""
    return random.Random(seed).randbytes(length)


class Stand:
    """The temporary directory, and the cases run in it."""

    def __init__(self, work):
        self.work = work
        self.count = 0
        self.cases = 0
        self.cartridge = noise(1, 4096)
        self.firmware = noise(2, 1024)

    def directory(self, name):
        self.count += 1
        path = os.path.join(self.work, "%d-%s" % (self.count, name))
        os.mkdir(path)
        return path

    def private(self, files=None):
        """A stand-in private directory; by default two ROM-like files."""
        if files is None:
            files = {"standin-cartridge.bin": self.cartridge,
                     "sub/standin-firmware.bin": self.firmware}
        path = self.directory("private")
        for name, content in files.items():
            write(os.path.join(path, name), content)
        return path

    def repository(self, *commits):
        """A repository with one commit for each mapping of name to content.
        None in place of content deletes the file."""
        repo = self.directory("repo")
        git(repo, "init", "-q", "-b", "main")
        for number, files in enumerate(commits or ({"a.txt": b"clean\n"},)):
            for name, content in files.items():
                if content is None:
                    git(repo, "rm", "-q", "--", name)
                else:
                    write(os.path.join(repo, name), content)
                    git(repo, "add", "--", name)
            git(repo, "commit", "-q", "--allow-empty", "-m",
                "commit %d" % number)
        return repo

    def scan(self, arguments, cwd, private):
        """Run the scanner and check the form of everything it printed."""
        command = [sys.executable, "-I", SCANNER, *arguments]
        if private is not None:
            command += ["--private", private]
        done = run(command, cwd)
        out = done.stdout.decode()
        check_quiet(out, private)
        assert done.stderr == b"", done.stderr
        assert out.endswith("\n") and out.startswith(PREFIX), out
        assert out.count("\n") == 1, out
        return done.returncode, out[len(PREFIX):-1]

    def expect(self, status, start, arguments, cwd, private):
        code, line = self.scan(arguments, cwd, private)
        assert code == status and line.startswith(start), (code, line)
        self.cases += 1
        return line

    def scan_error(self, reason, package_arguments, content, private):
        """Exit status 2 for content as a package, or as a private file."""
        directory = self.directory("refused")
        path = os.path.join(directory, "standin-cartridge.bin")
        write(path, content)
        if package_arguments is None:
            path = os.path.join(self.directory("package"), "p")
            write(path, zipped({"a": b"clean\n"}))
            private = directory
        self.expect(2, "ERROR " + reason, ["--package", path], self.work,
                    private)

    def history(self, status, start, repo, private):
        return self.expect(status, start, ["--history", "HEAD"], repo,
                           private)


def check_quiet(output, private):
    for line in output.splitlines():
        for name in NAMES:
            assert name not in line, line
        assert private is None or private not in line, line


def check_push(stand):
    """A real push through the hook, to a bare remote."""
    planted = stand.cartridge[100:228]
    for label, commits, refused in (
            ("kept", ({"table.bin": planted},), True),
            ("deleted", ({"table.bin": planted}, {"table.bin": None}), True),
            ("clean", ({"a.txt": b"clean\n"},), False)):
        repo = stand.repository(*commits)
        for name in HOOK_FILES:
            target = os.path.join(repo, name)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copy(os.path.join(ROOT, name), target)
        git(repo, "config", "core.hooksPath", ".githooks")
        private = os.path.join(repo, ".local", "owner")
        write(os.path.join(private, "standin-cartridge.bin"), stand.cartridge)
        remote = stand.directory("remote")
        git(remote, "init", "-q", "--bare")
        done = run(["git", "push", remote, "main"], repo)
        output = (done.stdout + done.stderr).decode()
        check_quiet(output, private)
        refs = git(remote, "for-each-ref")
        if refused:
            assert done.returncode != 0, (label, output)
            assert PREFIX + "FAIL" in output, (label, output)
            assert refs == "", (label, refs)
        else:
            assert done.returncode == 0, (label, output)
            assert PREFIX + "PASS objects=" in output, (label, output)
            assert " windows=" in output and " files=1 " in output, output
            assert "refs/heads/main" in refs, (label, refs)
        stand.cases += 1


def check_nothing_private(stand):
    """No private files: allowed, and never worded as a pass."""
    repo = stand.repository()
    empty = stand.private({})
    ignored = stand.private({".DS_Store": noise(3, 4096)})
    missing = os.path.join(stand.work, "absent")
    for private in (empty, ignored, missing, None):
        line = stand.history(0, "SKIPPED (no private files)", repo, private)
        assert "PASS" not in line, line


def check_uninformative(stand):
    """Fills, ramps and tiny files are counted and never matched."""
    files = {"zero.bin": b"\x00" * 4096, "ff.bin": b"\xff" * 4096,
             "ramp.bin": bytes(range(256)) * 4, "tiny.bin": noise(4, 15)}
    repo = stand.repository(files)
    line = stand.history(0, "SKIPPED (nothing checkable) files=4", repo,
                         stand.private(files))
    assert "PASS" not in line, line
    files["standin-cartridge.bin"] = stand.cartridge
    line = stand.history(0, "PASS ", repo, stand.private(files))
    assert line.endswith(" files=5 unchecked=4"), line


def check_matches(stand):
    short = noise(5, 24)
    private = stand.private({"standin-short.bin": short})
    repo = stand.repository({"a.bin": b"before" + short + b"after"})
    stand.history(1, "FAIL object=", repo, private)

    # 32 bytes are enough, at any offset on either side; 31 are not a window.
    private = stand.private()
    repo = stand.repository({"a.bin": b"x" * 7 + stand.firmware[501:533]})
    line = stand.history(1, "FAIL object=", repo, private)
    assert " offset=7 private-file=#" in line, line
    repo = stand.repository({"a.bin": stand.firmware[501:532]})
    stand.history(0, "PASS ", repo, private)

    # An annotated tag message is history too.
    repo = stand.repository()
    write(os.path.join(repo, "message"),
          b"tag " + noise(6, 8).hex().encode() + b"\n")
    with open(os.path.join(repo, "message"), "ab") as stream:
        stream.write(stand.firmware[:64].replace(b"\x00", b"\x01"))
    git(repo, "tag", "-a", "-F", "message", "--cleanup=verbatim", "t")
    changed = stand.private(
        {"standin-firmware.bin": stand.firmware.replace(b"\x00", b"\x01")})
    stand.expect(1, "FAIL object=", ["--history", "t"], repo, changed)


def check_private_input(stand):
    """Private input that cannot be read in full is an error, not a pass."""
    repo = stand.repository({"a.bin": stand.cartridge[:64]})
    outside = stand.private()
    linked = stand.private({})
    os.symlink(outside, os.path.join(linked, "directory"))
    os.symlink(linked, os.path.join(outside, "loop"))
    stand.history(1, "FAIL object=", repo, linked)

    dangling = stand.private()
    os.symlink(os.path.join(stand.work, "absent"),
               os.path.join(dangling, "standin-cartridge.lnk"))
    stand.history(2, "ERROR private input unreadable", repo, dangling)

    special = stand.private()
    os.mkfifo(os.path.join(special, "pipe"))
    stand.history(2, "ERROR private input unreadable", repo, special)

    if os.geteuid() != 0:
        locked = stand.private()
        os.chmod(os.path.join(locked, "sub"), 0)
        try:
            stand.history(2, "ERROR private input unreadable", repo, locked)
        finally:
            os.chmod(os.path.join(locked, "sub"), 0o755)

    large = stand.private()
    with open(os.path.join(large, "large.bin"), "wb") as stream:
        stream.truncate(64 * 1024 * 1024 + 1)
    stand.history(2, "ERROR private input too large", repo, large)


def check_git_errors(stand):
    private = stand.private()
    repo = stand.repository({"a.txt": b"one\n"}, {"a.txt": b"two\n"})
    for wrong in ("0" * 40, "nonsense", "--all"):
        stand.expect(2, "ERROR ", ["--history", wrong], repo, private)
    stand.expect(2, "ERROR usage", ["--history"], repo, private)
    stand.expect(2, "ERROR usage", [], repo, private)

    shallow = os.path.join(stand.work, "shallow")
    git(stand.work, "clone", "-q", "--depth", "1", "file://" + repo, shallow)
    assert git(shallow, "rev-parse", "--is-shallow-repository") == "true\n"
    stand.history(2, "ERROR shallow repository", shallow, private)


def compressible(seed, length):
    """Stand-in bytes that compression changes, unlike plain noise, which
    a compressor stores as it is."""
    source = random.Random(seed)
    return bytes(source.choice(b"\x00\x0b\x17\x22\x31\x48\x5c\x66"
                               b"\x73\x89\x94\xa5\xb1\xc7\xd8\xfe")
                 for _ in range(length))


def zipped(members):
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, content in members.items():
            archive.writestr(name, content)
    return out.getvalue()


def tarred(members, mode="w"):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode=mode) as archive:
        for name, content in members.items():
            entry = tarfile.TarInfo(name)
            entry.size = len(content)
            archive.addfile(entry, io.BytesIO(content))
    return out.getvalue()


def containers(members):
    """The members in each format the scanner expands."""
    first = next(iter(members.values()))
    return {"zip": zipped(members), "gzip": gzip.compress(first, mtime=0),
            "bz2": bz2.compress(first), "xz": lzma.compress(first),
            "tar": tarred(members), "tar.gz": tarred(members, "w:gz")}


def c_array(data):
    lines = [", ".join("0x%x" % byte for byte in data[at:at + 12])
             for at in range(0, len(data), 12)]
    return "static const unsigned char t[] = {\n    %s\n};\n" % (
        ",\n    ".join(lines))


def xxd_dump(data):
    lines = []
    for at in range(0, len(data), 16):
        row = data[at:at + 16]
        groups = " ".join(row[i:i + 2].hex() for i in range(0, len(row), 2))
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in row)
        lines.append("%08x: %-39s  %s" % (at, groups, text))
    return "\n".join(lines) + "\n"


def hexdump_dump(data):
    lines = []
    for at in range(0, len(data), 16):
        row = data[at:at + 16]
        left = " ".join("%02x" % b for b in row[:8])
        right = " ".join("%02x" % b for b in row[8:])
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in row)
        lines.append("%08x  %-23s  %-23s  |%s|" % (at, left, right, text))
    lines.append("%08x" % len(data))
    return "\n".join(lines) + "\n"


def paired_dump(data):
    """Offsets with a colon, two groups of eight, no text column."""
    return "".join("%04X: %s  %s\n" % (
        at, data[at:at + 8].hex(" "), data[at + 8:at + 16].hex(" "))
        for at in range(0, len(data), 16))


def od_dump(data, offset):
    """As GNU od writes it: an offset, then one space."""
    lines = [(offset + " %s\n") % (at, data[at:at + 16].hex(" "))
             for at in range(0, len(data), 16)]
    return "".join(lines) + offset % len(data) + "\n"


def rows(data, width):
    return [(at, data[at:at + width]) for at in range(0, len(data), width)]


def short_lines(data):
    """Short groups on each line, which can look like an offset column."""
    return {
        "xxd-c3": "".join(row.hex() + "\n" for _, row in rows(data, 3)),
        "xxd-c4": "".join(row.hex() + "\n" for _, row in rows(data, 4)),
        "two-words": "".join("%s  %s\n" % (row[:4].hex(), row[4:].hex())
                             for _, row in rows(data, 8)),
    }


def marked_up(data):
    """Bytes with what a note or a source file puts around them."""
    lines = rows(data, 8)

    def each(form):
        return "".join(form(at, row) + "\n" for at, row in lines)

    def listed(form, row):
        return ",".join(form % byte for byte in row)

    return {
        "offset-4": each(lambda at, row: "%04x  %s" % (at, row.hex(" "))),
        "offset-8": each(lambda at, row: "%08x %s" % (at, row.hex(" "))),
        "offset-0x": each(lambda at, row: "0x%04x %s" % (
            at, " ".join("0x%02x" % byte for byte in row))),
        "c-line-comment": each(lambda at, row: "    %s, // %04x" % (
            listed("0x%02x", row), at)),
        "c-block-comment": each(lambda at, row: "    /* %04x */ %s," % (
            at, listed("0x%02x", row))),
        "asm-dollar": each(lambda at, row: "    db " + listed("$%02X", row)),
        "asm-suffix": each(lambda at, row: "    DB " + listed("0%02Xh", row)),
        "asm-byte": each(lambda at, row: "    .byte %s ; %04x" % (
            listed("$%02x", row), at)),
        "colons": each(lambda at, row: row.hex(":")),
        "quoted": each(lambda at, row: "> " + row.hex(" ")),
        "quoted-xxd": "".join("> " + line + "\n"
                              for line in xxd_dump(data).splitlines()),
    }


def pasted(data):
    """The data as each kind of pasted text."""
    return {
        "c-array": c_array(data),
        "spaced": data.hex(" ").upper() + "\n",
        "wrapped": "".join(data[at:at + 16].hex(" ") + "\n"
                           for at in range(0, len(data), 16)),
        "one-string": "rom = " + data.hex() + "\n",
        "odd-nibble": "f" + data.hex() + "\n",
        "escapes": "".join('    "%s"\n' % "".join(
            "\\x%02x" % b for b in data[at:at + 8])
            for at in range(0, len(data), 8)),
        "xxd": xxd_dump(data),
        "hexdump-C": hexdump_dump(data),
        "paired": paired_dump(data),
        "od-hex-offset": od_dump(data, "%06x"),
        "od-octal-offset": od_dump(data, "%07o"),
        "paired-0x": "".join("0x" + line + "\n"
                             for line in paired_dump(data).splitlines()),
        "indented-C": "".join("    " + line + "\r\n"
                              for line in hexdump_dump(data).splitlines()),
        **short_lines(data),
        **marked_up(data),
    }


def check_pasted(stand):
    private = stand.private()
    planted = stand.cartridge[256:352]
    for label, text in pasted(planted).items():
        repo = stand.repository({"notes.txt": text.encode()})
        stand.history(1, "FAIL object=", repo, private)
    # The same forms of other bytes are not private.
    other = pasted(noise(7, 96))
    repo = stand.repository({name: text.encode()
                             for name, text in other.items()})
    stand.history(0, "PASS ", repo, private)

    repo = stand.repository()
    git(repo, "commit", "-q", "--allow-empty", "-m",
        "table " + planted.hex())
    stand.history(1, "FAIL object=", repo, private)
    # Copied as it is. git re-encodes a commit message that is not UTF-8, so
    # this stand-in is printable.
    source = random.Random(15)
    printable = bytes(source.randrange(33, 127) for _ in range(256))
    repo = stand.repository()
    git(repo, "commit", "-q", "--allow-empty", "-m",
        "table " + printable[64:128].decode())
    stand.history(1, "FAIL object=", repo, stand.private(
        {"standin-cartridge.bin": printable}))


def check_linked_worktree(stand):
    """A linked worktree has no .local of its own; the main one's counts."""
    planted = stand.cartridge[:64]
    repo = stand.repository({"a.bin": planted})
    for name in HOOK_FILES:
        target = os.path.join(repo, name)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copy(os.path.join(ROOT, name), target)
    linked = os.path.join(stand.directory("linked"), "tree")
    git(repo, "worktree", "add", "-q", "--detach", linked)
    script = os.path.join(linked, "tools", "check-private-content.py")
    os.makedirs(os.path.dirname(script))
    shutil.copy(SCANNER, script)
    archive = os.path.join(stand.directory("package"), "p.tar.gz")
    write(archive, tarred({"a": planted}, "w:gz"))
    commands = (("--history", "HEAD"), ("--package", archive))

    def expect(status, start):
        for arguments in commands:
            done = run([sys.executable, "-I", script, *arguments], linked)
            line = done.stdout.decode()
            check_quiet(line, repo)
            assert done.returncode == status and done.stderr == b"", line
            assert line.startswith(PREFIX + start), (arguments, line)
            assert FORMS.fullmatch(done.stdout), line
            stand.cases += 1

    expect(0, "SKIPPED (no private files)")
    write(os.path.join(repo, ".local", "owner", "standin-cartridge.bin"),
          stand.cartridge)
    expect(1, "FAIL ")
    # An empty directory in the linked worktree does not hide them.
    os.makedirs(os.path.join(linked, ".local", "owner"))
    expect(1, "FAIL ")


def check_private_containers(stand):
    """Content that exists only compressed in the private directory."""
    content = compressible(8, 2048)
    repo = stand.repository({"table.bin": content[640:768]})
    stand.history(0, "PASS ", repo, stand.private())
    for label, packed in containers({"standin-cartridge.bin": content}).items():
        # A tar alone stores its members as they are.
        assert label == "tar" or content[640:768] not in packed, label
        private = stand.private({"standin-cartridge." + label: packed})
        stand.history(1, "FAIL object=", repo, private)
    nested = zipped({"standin-cartridge.zip": zipped({"a": content})})
    stand.history(1, "FAIL object=", repo,
                  stand.private({"standin-cartridge.zip": nested}))


def check_archive_objects(stand):
    """Any archive in history is refused, whatever it holds."""
    private = stand.private()
    empty = stand.private({})
    for label, packed in containers({"a.txt": b"harmless\n" * 8}).items():
        for later in ((), ({"blob": None},)):
            repo = stand.repository({"blob": packed}, *later)
            line = stand.history(1, "FAIL object=", repo, private)
            assert line.endswith(" reason=archive"), (label, line)
        stand.history(0, "SKIPPED", repo, empty)
    for signature in (b"7z\xbc\xaf\x27\x1c", b"Rar!\x1a\x07\x00",
                      b"\x28\xb5\x2f\xfd"):
        repo = stand.repository({"blob": signature + b"\x00" * 32})
        line = stand.history(1, "FAIL object=", repo, private)
        assert line.endswith(" reason=archive"), line
    pasted_zip = zipped({"a.txt": b"harmless\n"}).hex()
    repo = stand.repository({"notes.txt": pasted_zip.encode() + b"\n"})
    line = stand.history(1, "FAIL object=", repo, private)
    assert line.endswith(" reason=archive"), line


def package(stand, status, start, content, private, name="p.tar.gz"):
    path = os.path.join(stand.directory("package"), name)
    write(path, content)
    return stand.expect(status, start, ["--package", path], stand.work,
                        private)


def check_package(stand):
    private = stand.private()
    planted = stand.cartridge[1000:1100]
    clean = {"top/a.txt": b"clean\n", "top/b.bin": noise(9, 512)}
    package(stand, 0, "PASS members=2 ", tarred(clean, "w:gz"), private)
    dirty = dict(clean)
    dirty["top/c.bin"] = b"head" + planted
    line = package(stand, 1, "FAIL member=#3 offset=4 ",
                   tarred(dirty, "w:gz"), private)
    assert "top/" not in line and "c.bin" not in line, line
    package(stand, 0, "SKIPPED (no private files)", tarred(dirty, "w:gz"),
            stand.private({}))
    for label, packed in containers({"a": planted}).items():
        package(stand, 1, "FAIL member=#", packed, private, "p.bin")
    package(stand, 1, "FAIL member=#",
            tarred({"inner.zip": zipped({"a": compressible(10, 64),
                                         "b": planted})}, "w:gz"), private)
    package(stand, 1, "FAIL member=#",
            tarred({"notes.txt": c_array(planted).encode()}, "w:gz"), private)
    # In a member's name, not its content.
    package(stand, 1, "FAIL member=#",
            zipped({planted.hex(): b""}), private)


def check_package_paths(stand):
    """Any path works, from any directory, with the script's own private
    directory by default."""
    checkout = stand.directory("checkout")
    script = os.path.join(checkout, "tools", "check-private-content.py")
    os.makedirs(os.path.dirname(script))
    shutil.copy(SCANNER, script)
    write(os.path.join(checkout, ".local", "owner", "standin-cartridge.bin"),
          stand.cartridge)
    elsewhere = stand.directory("elsewhere")
    archive = os.path.join(stand.directory("down loads"), "my draft.tar.gz")
    write(archive, tarred({"a": stand.cartridge[:64]}, "w:gz"))
    for path in (archive, os.path.relpath(archive, elsewhere)):
        done = run([sys.executable, "-I", script, "--package", path],
                   elsewhere)
        assert done.returncode == 1 and done.stderr == b"", done.returncode
        assert done.stdout.startswith(PREFIX.encode() + b"FAIL member=#1 ")
        assert FORMS.fullmatch(done.stdout), done.stdout
        stand.cases += 1


def check_refused_input(stand):
    """What cannot be expanded in full is an error on both sides."""
    private = stand.private()
    missing = os.path.join(stand.work, "absent.tar.gz")
    stand.expect(2, "ERROR package unreadable", ["--package", missing],
                 stand.work, private)
    package(stand, 2, "ERROR package unreadable", b"plain text\n", private)
    stand.expect(2, "ERROR usage", ["--package", missing, "--history",
                                    "HEAD"], stand.work, private)

    good = containers({"a": compressible(11, 4096)})
    bad = {label: packed[:len(packed) // 2]
           for label, packed in good.items()}
    # Half of this tar is only end padding; cut into the member instead.
    bad["tar"] = good["tar"][:2048]
    encrypted = bytearray(zipped({"a": b"secret\n"}))
    for signature, flags in ((b"PK\x03\x04", 6), (b"PK\x01\x02", 8)):
        encrypted[encrypted.index(signature) + flags] |= 1
    bad["encrypted"] = bytes(encrypted)
    deep = b"deep\n" * 8
    for _ in range(4):
        deep = zipped({"a": deep})
    bad["deep"] = deep
    bad["expands"] = gzip.compress(bytes(64 * 1024 * 1024 + 1), mtime=0)
    for label, packed in bad.items():
        stand.scan_error("package ", ["--package"], packed, private)
        stand.scan_error("private input ", None, packed, private)
    for signature in (b"7z\xbc\xaf\x27\x1c", b"Rar!\x1a\x07\x00",
                      b"\x28\xb5\x2f\xfd"):
        content = signature + noise(12, 64)
        stand.scan_error("private input unsupported", None, content, private)
        package(stand, 2, "ERROR package unreadable",
                tarred({"a": content}), private)


def check_corrupted(stand):
    """Damaged archives end in a fixed line, never in a traceback."""
    source = random.Random(SEED)
    originals = list(containers({"a": compressible(13, 600),
                                 "b": noise(14, 200)}).values())
    directory = stand.directory("corrupt")
    path = os.path.join(directory, "standin-cartridge.bin")
    archive = os.path.join(stand.directory("corrupt"), "p")
    write(archive, originals[0])
    private = stand.private()
    for iteration in range(ITERATIONS):
        damaged = bytearray(source.choice(originals))
        at = source.randrange(len(damaged))
        kind = source.randrange(3)
        if kind == 0:
            del damaged[at:]
        elif kind == 1:
            for _ in range(source.randrange(1, 5)):
                damaged[source.randrange(len(damaged))] ^= (
                    source.randrange(1, 256))
        else:
            damaged[at:at] = source.randbytes(source.randrange(1, 9))
        if source.randrange(2):
            write(path, bytes(damaged))
            arguments = ["--package", archive, "--private", directory]
        else:
            write(archive, bytes(damaged))
            arguments = ["--package", archive, "--private", private]
        done = run([sys.executable, "-I", SCANNER, *arguments], stand.work)
        sound = (done.returncode in (0, 1, 2) and done.stderr == b""
                 and FORMS.fullmatch(done.stdout))
        assert sound, "seed %d iteration %d" % (SEED, iteration)
        write(archive, originals[0])
    stand.cases += 1


def main():
    with tempfile.TemporaryDirectory(prefix="mappyhour-private-") as work:
        stand = Stand(os.path.realpath(work))
        check_push(stand)
        check_nothing_private(stand)
        check_uninformative(stand)
        check_matches(stand)
        check_private_input(stand)
        check_git_errors(stand)
        check_pasted(stand)
        check_linked_worktree(stand)
        check_private_containers(stand)
        check_archive_objects(stand)
        check_package(stand)
        check_package_paths(stand)
        check_refused_input(stand)
        check_corrupted(stand)
    print("private content ok cases=%d" % stand.cases)


if __name__ == "__main__":
    main()
