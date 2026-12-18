# SPDX-License-Identifier: Apache-2.0
"""In-container driver of tools/retroarch-check.sh.

usage: retroarch-check.py ARCHIVE CONTROLS OUTPUT [SHARD COUNT]

Installs the module and fixture of ARCHIVE, runs them in RetroArch and checks
the frontend log, its own screenshots and the samples that reached the ALSA
device. CONTROLS holds the negative-control images. Each case passes only on
its own assertions. With SHARD and COUNT, runs only the cases whose index
modulo COUNT is SHARD, and names the total case count in its last line so the
caller can tell that every case ran once.
"""

import array
import hashlib
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import zlib

RETROARCH = "/usr/bin/retroarch"
RETROARCH_SHA256 = "b74b401106ecac95029737f859ef784ad9ac8f5a57651c39ff9769e370312fe5"
VERSION = "1.22.2"
COMMAND_PORT = 55355
REMOTE_PORT = 55400
CASE_SECONDS = 60

# RetroPad button numbers of libretro.h.
B = 0
X = 9
R = 11

YELLOW = 0xFFFF00
GREEN = 0x00FF00
CYAN = 0x00FFFF
UNLIT = 0xA1A09D
BLACK = 0x000000


class Failure(Exception):
    pass


class WrongSize(Failure):
    """A PNG that is not the size asked for."""


def require(condition, message):
    if not condition:
        raise Failure(message)


def digest(path):
    with open(path, "rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def cell(column, row):
    """The guest pixel at the centre of a diagnostic cell."""
    return 8 * column - 20, 16 * row - 15


TRIGGER = cell(9, 4)
PLAYER_2_TRIGGER = cell(9, 8)
MARKER = cell(23, 5)
KEY_2 = cell(18, 3)
KEY_5 = cell(18, 5)
LAST_KEY = cell(18, 12)
BACKGROUND = (96, 200)


def read_png(path, size=None):
    """Width, height and RGB rows of an 8-bit, non-interlaced PNG. A size,
    (width, height), is checked before anything is inflated."""
    with open(path, "rb") as stream:
        data = stream.read()
    require(data[:8] == b"\x89PNG\r\n\x1a\n", "screenshot is not a PNG")
    at, header, packed = 8, None, bytearray()
    while at + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            packed += body
        at += 12 + length
    require(header is not None, "screenshot has no header")
    width, height, depth, colour, _, _, interlace = header
    require(depth == 8 and colour in (2, 6) and interlace == 0,
            "unsupported PNG layout")
    if size is not None and (width, height) != size:
        raise WrongSize("PNG is not the expected size")
    channels = 3 if colour == 2 else 4
    stride = width * channels
    # Never inflate more than one byte past what the header implies.
    wanted = height * (stride + 1)
    stream = zlib.decompressobj()
    raw = stream.decompress(packed, wanted + 1)
    require(len(raw) == wanted and stream.eof, "screenshot is truncated")
    rows, above = [], bytes(stride)
    for y in range(height):
        start = y * (stride + 1)
        method = raw[start]
        row = bytearray(raw[start + 1:start + 1 + stride])
        require(method <= 4, "unknown PNG filter")
        for i in range(stride):
            left = row[i - channels] if i >= channels else 0
            up = above[i]
            corner = above[i - channels] if i >= channels else 0
            if method == 1:
                add = left
            elif method == 2:
                add = up
            elif method == 3:
                add = (left + up) // 2
            elif method == 4:
                guess = left + up - corner
                add = min((left, up, corner), key=lambda v: abs(guess - v))
            else:
                add = 0
            row[i] = (row[i] + add) & 0xFF
        above = bytes(row)
        rows.append(b"".join(above[x:x + 3] for x in range(0, stride, channels)))
    return width, height, rows


class Picture:
    def __init__(self, path):
        self.width, self.height, self.rows = read_png(path)

    def lit(self):
        """The pixels that are far from black."""
        return {(x // 3, y) for y, row in enumerate(self.rows)
                for x in range(0, len(row), 3) if max(row[x:x + 3]) > 128}

    def bright(self):
        """How many pixels are far from black."""
        return len(self.lit())

    def changed(self, other):
        """How many pixels are lit in one of two pictures only."""
        require((self.width, self.height) == (other.width, other.height),
                "screenshots differ in size")
        return len(self.lit() ^ other.lit())

    def colour(self, pixel):
        x = int((pixel[0] + 0.5) * self.width / 192)
        y = int((pixel[1] + 0.5) * self.height / 222)
        return tuple(self.rows[y][3 * x:3 * x + 3])

    def expect(self, pixel, wanted, what):
        found = self.colour(pixel)
        target = (wanted >> 16, wanted >> 8 & 0xFF, wanted & 0xFF)
        require(all(abs(a - b) <= 4 for a, b in zip(found, target)),
                "%s is %02x%02x%02x, expected %06x" % (what, *found, wanted))


class Install:
    """The archive, checked and installed into fresh directories."""

    def __init__(self, archive, controls, output, work):
        with open(archive + ".sha256") as stream:
            expected = stream.read().split()[0]
        require(digest(archive) == expected, "archive digest mismatch")
        print("archive sha256 %s" % expected)

        unpacked = os.path.join(work, "unpacked")
        os.mkdir(unpacked)
        with tarfile.open(archive) as bundle:
            bundle.extractall(unpacked, filter="data")
        tops = os.listdir(unpacked)
        require(len(tops) == 1, "archive has no single top directory")
        top = os.path.join(unpacked, tops[0])
        subprocess.run(["sha256sum", "--quiet", "-c", "SHA256SUMS"], cwd=top,
                       check=True, timeout=30)

        cores = os.path.join(work, "cores")
        self.info = os.path.join(work, "info")
        os.mkdir(cores)
        os.mkdir(self.info)
        self.core = shutil.copy(
            os.path.join(top, "cores", "mappyhour_libretro.so"), cores)
        shutil.copy(os.path.join(top, "info", "mappyhour_libretro.info"),
                    self.info)
        with open(os.path.join(top, "SHA256SUMS")) as stream:
            sums = {name: value for value, name in
                    (line.split(None, 1) for line in stream.read().splitlines())}
        module = digest(self.core)
        require(module == sums.get("cores/mappyhour_libretro.so")
                or module == sums.get("./cores/mappyhour_libretro.so"),
                "installed module digest mismatch")
        print("module sha256 %s" % module)
        with open(os.path.join(top, "BUILD-INFO.txt")) as stream:
            revisions = [line.split(": ", 1)[1] for line in
                         stream.read().splitlines()
                         if line.startswith("revision: ")]
        require(len(revisions) == 1, "BUILD-INFO.txt names no one revision")
        stale = revisions[0] != os.environ.get("HARNESS_HEAD")
        print("archive revision %s%s" %
              (revisions[0], " (stale archive)" if stale else ""))
        require(digest(RETROARCH) == RETROARCH_SHA256,
                "retroarch binary digest mismatch")
        print("retroarch sha256 %s" % RETROARCH_SHA256)
        with open("/etc/mappyhour-ca-certificates.version") as stream:
            print("ca-certificates %s" % stream.read().strip())

        self.diag = os.path.join(top, "content", "diag.mhd")
        self.nosound = os.path.join(controls, "nosound.mhd")
        self.truncated = os.path.join(controls, "truncated.mhd")
        self.fault = os.path.join(controls, "fault.mhd")
        self.cart = os.path.join(controls, "cart.bin")
        self.firmware = os.path.join(controls, "firmware-known.bin")
        self.chr_short = os.path.join(controls, "chr-short.bin")
        self.stop_cart = os.path.join(controls, "stop.bin")
        self.blank = os.path.join(controls, "blank.mhd")
        self.quiet_cart = os.path.join(controls, "quiet.bin")
        self.output = output
        self.work = work


class Run:
    """One RetroArch process with its own home, configuration and capture.
    System maps a name in the system directory to the file copied there.
    Arguments go to the command line; without content none is named."""

    def __init__(self, install, name, content, settings=None, verbose=True,
                 system=None, arguments=()):
        self.name = name
        self.output = install.output
        self.core = install.core
        self.content = content
        self.deadline = time.monotonic() + CASE_SECONDS
        root = os.path.join(install.work, name)
        directories = {key: os.path.join(root, key)
                       for key in ("home", "shots", "saves", "system")}
        for path in (root, *directories.values()):
            os.mkdir(path)
        for wanted, source in (system or {}).items():
            shutil.copy(source, os.path.join(directories["system"], wanted))
        self.shots = directories["shots"]
        self.audio_path = os.path.join(self.output, name + ".raw")
        self.log_path = os.path.join(self.output, name + ".log")
        self.display_path = os.path.join(root, "display")

        config = {
            "video_driver": "glcore",
            "video_vsync": "false",
            "video_fullscreen": "false",
            "video_scale": "2.000000",
            "video_gpu_screenshot": "true",
            "video_smooth": "false",
            "video_font_enable": "true",
            "menu_enable_widgets": "true",
            "audio_driver": "alsa",
            "audio_device": "default",
            "audio_rate_control": "false",
            "vrr_runloop_enable": "true",
            "pause_nonactive": "false",
            "config_save_on_exit": "false",
            "quit_press_twice": "false",
            "input_autodetect_enable": "false",
            "network_cmd_enable": "true",
            "network_cmd_port": str(COMMAND_PORT),
            "network_remote_enable": "true",
            "network_remote_enable_user_p1": "true",
            "network_remote_base_port": str(REMOTE_PORT),
            "notification_show_screenshot": "false",
            "auto_screenshot_filename": "false",
            "libretro_info_path": install.info,
            "screenshot_directory": self.shots,
            "savefile_directory": directories["saves"],
            "system_directory": directories["system"],
        }
        config.update(settings or {})
        config_path = os.path.join(root, "retroarch.cfg")
        with open(config_path, "w") as stream:
            for key, value in config.items():
                stream.write('%s = "%s"\n' % (key, value))
        # The default device writes what it is given to a file. Without the
        # forced slave format the capture is misread.
        with open(os.path.join(directories["home"], ".asoundrc"), "w") as stream:
            stream.write('pcm.!default { type plug slave { pcm "cap"\n'
                         '  format S16_LE rate 48000 channels 2 } }\n'
                         'pcm.cap { type file slave.pcm "null"\n'
                         '  file "%s" format "raw" }\n' % self.audio_path)

        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.log_file = open(self.log_path, "wb")
        self.process = subprocess.Popen(
            ["xvfb-run", "-a", "-s", "-screen 0 1024x768x24 -nolisten tcp",
             "sh", "-c",
             'printf "%s\\n%s\\n" "$DISPLAY" "$XAUTHORITY" >"$0"; exec "$@"',
             self.display_path, RETROARCH,
             *(["--verbose"] if verbose else []), *arguments,
             "--config", config_path, "-L", self.core,
             *([] if content is None else [content])],
            env=dict(os.environ, HOME=directories["home"]),
            stdin=subprocess.DEVNULL, stdout=self.log_file,
            stderr=subprocess.STDOUT, start_new_session=True)

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        if self.process.poll() is None:
            try:
                os.killpg(self.process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            self.process.wait(timeout=10)
        self.log_file.close()
        self.socket.close()

    def remaining(self):
        left = self.deadline - time.monotonic()
        require(left > 0, "case deadline passed")
        return left

    def pause(self, seconds):
        require(self.remaining() > seconds, "case deadline passed")
        time.sleep(seconds)

    def command(self, text):
        self.socket.sendto(text.encode(), ("127.0.0.1", COMMAND_PORT))

    def version(self):
        """The reply to VERSION, or None."""
        self.socket.settimeout(0.5)
        try:
            self.command("VERSION")
            return self.socket.recv(64).decode("ascii", "replace").strip()
        except (TimeoutError, ConnectionError):
            return None

    def ready(self):
        while True:
            self.remaining()
            require(self.process.poll() is None, "frontend exited early")
            reply = self.version()
            if reply == VERSION:
                break
            require(reply is None, "unexpected version reply %r" % reply)
            time.sleep(0.1)
        # Let some frames be presented.
        self.pause(2)

    def button(self, identifier, held, port=0):
        """The remote pad of a frontend port, which listens on its own UDP
        port and has to be enabled for any port but 0."""
        datagram = struct.pack("<iiiiH2x", port, 1, 0, identifier, int(held))
        self.socket.sendto(datagram, ("127.0.0.1", REMOTE_PORT + port))

    def key(self, name, held):
        with open(self.display_path) as stream:
            display, authority = stream.read().split("\n")[:2]
        subprocess.run(
            ["xdotool", "keydown" if held else "keyup", name], check=True,
            timeout=self.remaining(),
            env=dict(os.environ, DISPLAY=display, XAUTHORITY=authority))

    def screenshot(self, label):
        require(not os.listdir(self.shots), "screenshot directory not empty")
        self.command("SCREENSHOT")
        while True:
            self.remaining()
            names = os.listdir(self.shots)
            if names:
                path = os.path.join(self.shots, names[0])
                with open(path, "rb") as stream:
                    complete = stream.read().endswith(b"IEND\xaeB`\x82")
                if complete:
                    break
            time.sleep(0.1)
        kept = os.path.join(self.output, "%s-%s.png" % (self.name, label))
        shutil.move(path, kept)
        return Picture(kept)

    def log(self):
        with open(self.log_path, "rb") as stream:
            return stream.read().decode("utf-8", "replace")

    def expect_log(self, *lines):
        log = self.log()
        for line in lines:
            require(line in log, "log lacks %r" % line)

    def expect_loaded(self):
        self.expect_log(
            '[INFO] [Core] Loading dynamic libretro core from: "%s".' % self.core,
            '[INFO] [Content] Loading content file: "%s".' % self.content,
            "[INFO] [Core] Geometry: 192x222, Aspect: 1.333, FPS: 59.92, "
            "Sample rate: 48000.00 Hz.",
            "[libretro INFO] content loaded")

    def quit(self):
        """Stop the frontend and require a clean end after some frames."""
        self.command("QUIT")
        status = self.process.wait(timeout=self.remaining())
        require(status == 0, "exit status %d" % status)
        marker = "[libretro INFO] unloaded frames="
        self.expect_log(marker)
        frames = self.log().split(marker, 1)[1].split()[0]
        require(int(frames) > 0, "no frames ran")

    def end(self):
        """Stop the frontend without asking anything of its log."""
        self.command("QUIT")
        status = self.process.wait(timeout=self.remaining())
        require(status == 0, "exit status %d" % status)

    def samples(self):
        with open(self.audio_path, "rb") as stream:
            data = stream.read()
        values = array.array("h")
        values.frombytes(data[:len(data) // 2 * 2])
        if sys.byteorder != "little":
            values.byteswap()
        # Silence proves nothing unless samples reached the device.
        require(len(values) >= 2 * 48000, "under a second of audio captured")
        return values

    def expect_silence(self):
        require(not any(self.samples()), "audio capture is not silent")


def case_pad(install):
    with Run(install, "pad", install.diag) as run:
        run.ready()
        before = run.screenshot("before")
        before.expect(TRIGGER, UNLIT, "idle trigger cell")
        before.expect(BACKGROUND, BLACK, "background")
        run.button(B, True)
        run.pause(2)
        held = run.screenshot("held")
        held.expect(TRIGGER, YELLOW, "held trigger cell")
        held.expect(MARKER, GREEN, "sound marker")
        run.button(B, False)
        run.pause(0.5)
        run.quit()
        run.expect_loaded()
        peak = max(abs(value) for value in run.samples())
        require(6000 <= peak <= 12000, "audio peak %d" % peak)
        print("pad audio peak %d" % peak)


def case_idle(install):
    with Run(install, "idle", install.diag) as run:
        run.ready()
        run.pause(2)
        picture = run.screenshot("idle")
        picture.expect(TRIGGER, UNLIT, "trigger cell")
        picture.expect(MARKER, UNLIT, "sound marker")
        picture.expect(BACKGROUND, BLACK, "background")
        run.quit()
        run.expect_loaded()
        run.expect_silence()


def case_selector(install):
    """R selects key 2 and X holds it, by pad alone."""
    with Run(install, "selector", install.diag) as run:
        run.ready()
        run.screenshot("before").expect(KEY_2, UNLIT, "idle key 2 cell")
        run.button(R, True)
        run.pause(0.5)
        run.button(R, False)
        run.pause(0.5)
        run.button(X, True)
        # Long enough for the selection message to leave the picture.
        run.pause(3.5)
        held = run.screenshot("held")
        held.expect(KEY_2, CYAN, "key 2 cell")
        held.expect(LAST_KEY, GREEN, "last-key cell")
        run.button(X, False)
        run.pause(0.5)
        run.quit()
        run.expect_loaded()
        run.expect_log("[INFO] [Environ] SET_MESSAGE_EXT: Keypad: 2")


def case_keyboard(install):
    """A keypad key from the X keyboard, with the remote pad off."""
    settings = {"input_driver": "x", "network_remote_enable": "false"}
    with Run(install, "keyboard", install.diag, settings) as run:
        run.ready()
        run.screenshot("before").expect(KEY_5, UNLIT, "idle key 5 cell")
        run.key("KP_5", True)
        run.pause(1)
        run.screenshot("held").expect(KEY_5, CYAN, "key 5 cell")
        run.key("KP_5", False)
        run.pause(0.5)
        run.quit()
        run.expect_loaded()


def case_bad_content(install):
    with Run(install, "bad-content", install.truncated) as run:
        while run.process.poll() is None:
            run.remaining()
            require(run.version() is None, "frontend ran with bad content")
            time.sleep(0.1)
        require(run.process.returncode == 1,
                "exit status %d" % run.process.returncode)
        run.expect_log("[libretro ERROR] content malformed",
                       "SET_MESSAGE_EXT: content malformed",
                       "[ERROR] [Content] Failed to load content.")


def stopped(run):
    """Run the faulting image to a clean exit."""
    run.ready()
    run.command("QUIT")
    status = run.process.wait(timeout=run.remaining())
    require(status == 0, "exit status %d" % status)


STOP = "guest opcode pc=8005 opcode=06 address=8005 cycles=17"
SHOWN = "guest stopped: opcode pc=8005 opcode=06 address=8005"


def case_guest_stop(install):
    """With core logging cut to errors, the stop is still logged."""
    settings = {"libretro_log_level": "3"}
    with Run(install, "guest-stop", install.fault, settings) as run:
        stopped(run)
        run.expect_log("[libretro ERROR] " + STOP,
                       "SET_MESSAGE_EXT: " + SHOWN)
        require("[libretro INFO]" not in run.log(),
                "the core log level was not applied")


def quiet_pictures(install, name, content, system=None):
    """How many pixels are bright at two times of a run with logging off, and
    its log: after the frontend's own notice has gone, which was measured at 6
    seconds, and after the ten that a core message asks for."""
    with Run(install, name, content, verbose=False, system=system) as run:
        run.ready()
        run.pause(4)
        shown = run.screenshot("shown").bright()
        run.pause(12)
        after = run.screenshot("after").bright()
        run.end()
        return shown, after, run.log()


def quiet_stop(install, name, content, silent, system=None):
    """A stop's message while it is shown, then a black picture alone. The
    control, which differs only in neither stopping nor drawing, must be black
    both times, so nothing that the frontend or a load draws counts as the
    message. Returns how many pixels the message lit, and the log."""
    shown, after, _ = quiet_pictures(install, name + "-control", silent,
                                     system)
    require(shown == 0 and after == 0,
            "the control without a stop drew %d and %d bright pixels"
            % (shown, after))
    drawn, left, log = quiet_pictures(install, name, content, system)
    require(drawn > 200, "no message on screen: %d bright pixels" % drawn)
    require(left == 0, "%d bright pixels after the message" % left)
    return drawn, log


def case_quiet_stop(install):
    """Without --verbose this frontend logs no core line, errors included, but
    still draws the message. The faulting image draws nothing, so anything
    bright that the control lacks is the stop's. The text itself is left to a
    reader of the saved screenshot."""
    drawn, log = quiet_stop(install, "quiet-stop", install.fault,
                            install.blank)
    require(STOP not in log and SHOWN not in log,
            "the stop was logged without --verbose")
    print("quiet-stop message bright pixels %d" % drawn)


def case_no_sound(install):
    """The same press lights the cell, but this image writes no sound."""
    with Run(install, "no-sound", install.nosound) as run:
        run.ready()
        run.button(B, True)
        run.pause(2)
        run.screenshot("held").expect(TRIGGER, YELLOW, "held trigger cell")
        run.button(B, False)
        run.pause(0.5)
        run.quit()
        run.expect_loaded()
        run.expect_silence()


def case_input_off(install):
    """The pad case's datagram with its delivery path off changes nothing."""
    settings = {"network_remote_enable": "false"}
    with Run(install, "input-off", install.diag, settings) as run:
        run.ready()
        run.button(B, True)
        run.pause(2)
        run.screenshot("held").expect(TRIGGER, UNLIT, "trigger cell")
        run.button(B, False)
        run.pause(0.5)
        run.quit()
        run.expect_loaded()


def case_retail(install):
    """A stand-in cartridge with stand-in firmware from the system directory,
    logging off."""
    system = {"upd7801g.s01": install.firmware}
    with Run(install, "retail", install.cart, verbose=False,
             system=system) as run:
        run.ready()
        before = run.screenshot("before")
        before.expect(TRIGGER, UNLIT, "idle trigger block")
        before.expect(BACKGROUND, BLACK, "background")
        run.button(B, True)
        run.pause(2)
        held = run.screenshot("held")
        held.expect(TRIGGER, YELLOW, "held trigger block")
        held.expect(BACKGROUND, BLACK, "background")
        run.button(B, False)
        run.pause(0.5)
        run.end()
        require("[libretro" not in run.log(),
                "a core line was logged without --verbose")


def refusal_pictures(install, name, content, system=None):
    """Screenshots of a frontend that stays up after a load, logging off: one
    after its own notice has gone and one after the core's ten seconds."""
    settings = {"menu_driver": "rgui", "menu_timedate_enable": "false",
                "menu_battery_level_enable": "false",
                "rgui_particle_effect": "0"}
    with Run(install, name, content, settings, verbose=False, system=system,
             arguments=["--load-menu-on-error"]) as run:
        run.ready()
        # About 8 and 18 seconds after the start. The frontend's own notice was
        # measured gone by 6, and the core's asks for ten from the load.
        run.pause(4)
        early = run.screenshot("early")
        run.pause(10)
        late = run.screenshot("late")
        require(run.process.poll() is None and run.version() == VERSION,
                "frontend did not stay up")
        run.end()
        log = run.log()
        require("firmware missing" not in log
                and "character ROM wrong size" not in log,
                "a refusal was logged without --verbose")
    return early, late


def case_quiet_refusal(install):
    """A refused load is drawn when the frontend stays up. These screenshots hold
    the frontend's notices over its picture, without the menu layer; the text is
    left to a reader of the saved files. Measured with no core message: no lit
    pixel changes."""
    short = {"upd7801g.s01": install.firmware,
             "epochtv.chr.s02": install.chr_short}
    drawn = []
    for name, system in (("quiet-refusal-firmware", None),
                         ("quiet-refusal-chr", short)):
        early, late = refusal_pictures(install, name, install.cart, system)
        count = early.changed(late)
        require(count > 500, "%s drew no message: %d pixels" % (name, count))
        print("%s message pixels %d" % (name, count))
        drawn.append(early)
    between = drawn[0].changed(drawn[1])
    require(between > 200, "two reasons draw alike: %d pixels" % between)
    print("quiet-refusal pixels between reasons %d" % between)
    early, late = refusal_pictures(install, "quiet-refusal-none", None)
    idle = early.changed(late)
    require(idle == 0, "%d pixels change with nothing refused" % idle)


def case_quiet_retail_stop(install):
    """A stand-in cartridge that stops the guest, logging off."""
    drawn, log = quiet_stop(
        install, "quiet-retail-stop", install.stop_cart, install.quiet_cart,
        {"upd7801g.s01": install.firmware})
    require("guest opcode" not in log and "guest stopped" not in log,
            "the stop was logged without --verbose")
    print("quiet-retail-stop message bright pixels %d" % drawn)


def case_port_two(install):
    """A pad on port index 1 drives player 2 and not player 1."""
    settings = {"network_remote_enable_user_p2": "true"}
    with Run(install, "port-two", install.diag, settings) as run:
        run.ready()
        before = run.screenshot("before")
        before.expect(PLAYER_2_TRIGGER, UNLIT, "idle player 2 trigger cell")
        before.expect(TRIGGER, UNLIT, "idle player 1 trigger cell")
        run.button(B, True, port=1)
        run.pause(2)
        held = run.screenshot("held")
        held.expect(PLAYER_2_TRIGGER, YELLOW, "held player 2 trigger cell")
        held.expect(TRIGGER, UNLIT, "player 1 trigger cell")
        run.button(B, False, port=1)
        run.pause(0.5)
        run.quit()
        run.expect_loaded()


CASES = (
    ("pad", case_pad),
    ("idle", case_idle),
    ("selector", case_selector),
    ("keyboard", case_keyboard),
    ("bad-content", case_bad_content),
    ("guest-stop", case_guest_stop),
    ("quiet-stop", case_quiet_stop),
    ("no-sound", case_no_sound),
    ("input-off", case_input_off),
    ("retail", case_retail),
    ("quiet-refusal", case_quiet_refusal),
    ("quiet-retail-stop", case_quiet_retail_stop),
    ("port-two", case_port_two),
)


def usage():
    print("usage: retroarch-check.py ARCHIVE CONTROLS OUTPUT [SHARD COUNT]")
    return 2


def main():
    arguments = sys.argv[1:]
    if len(arguments) not in (3, 5):
        return usage()
    archive, controls, output = arguments[:3]
    shard, count = 0, 1
    if len(arguments) == 5:
        try:
            shard, count = int(arguments[3]), int(arguments[4])
        except ValueError:
            return usage()
        if count < 1 or shard < 0 or shard >= count:
            return usage()
    cases = tuple(case for index, case in enumerate(CASES)
                  if index % count == shard)
    sys.stdout.reconfigure(line_buffering=True)
    with tempfile.TemporaryDirectory(prefix="mappyhour-ra-") as work:
        try:
            install = Install(archive, controls, output, work)
        except (Failure, OSError, subprocess.SubprocessError) as error:
            print("install failed: %s" % error)
            return 1
        passed = 0
        for name, case in cases:
            try:
                case(install)
            except (Failure, OSError, ValueError,
                    subprocess.SubprocessError) as error:
                print("case %s failed: %s" % (name, error))
                return 1
            passed += 1
            print("case %s ok" % name)
    if count == 1:
        print("retroarch check ok cases=%d" % passed)
    else:
        print("retroarch check ok cases=%d total=%d" % (passed, len(CASES)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
