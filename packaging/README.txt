MappyHour Linux preview (libretro core, x86-64)

An experimental diagnostic preview of an Epoch Super Cassette Vision emulator.
It runs only MappyHour .mhd images. It runs no firmware and no retail
cartridges.


REQUIREMENTS

x86-64 Linux with RetroArch, and glibc at least the glibc-max value in
BUILD-INFO.txt.


INSTALL

1. Next to the downloaded archive, check it against its .sha256 file:

     sha256sum -c mappyhour-*-linux-x86_64.tar.gz.sha256

2. Extract it into a new, empty directory.

3. Inside the extracted top directory, check the files:

     sha256sum -c SHA256SUMS

These are checksums, not signatures. They show that files arrived unchanged,
not who made them.


LAUNCH

Run this from the extracted top directory. Both paths are absolute, so a core
of the same name elsewhere on your system is not used.

     retroarch -L "$(pwd)/cores/mappyhour_libretro.so" "$(pwd)/content/diag.mhd"

Neither this command nor the --appendconfig isolation below has been run as
written. The frontend check used its own configuration file.

Optional: to keep the preview out of your own save and state directories, make
two empty directories and a file, for example preview.cfg, holding

     savefile_directory = "/absolute/path/to/preview/saves"
     savestate_directory = "/absolute/path/to/preview/states"
     config_save_on_exit = "false"

and add   --appendconfig /absolute/path/to/preview.cfg   to the command.
RetroArch still reads your configuration and may record the launch in its
history.

info/mappyhour_libretro.info is the core's metadata file for a frontend's core
info directory. The command above does not need it.


CONTROLS

Pad. "Port 1" and "port 2" are the frontend's controller ports.

  Xbox       RetroPad     Port 1                       Port 2
  D-pad      D-pad        player 1 directions          player 2 directions
  A          B            player 1 trigger 1           player 2 trigger 1
  B          A            player 1 trigger 2           player 2 trigger 2
  Menu       Start        console pause while held     unused
  LB         L            Previous Keypad Key          unused
  RB         R            Next Keypad Key              unused
  Y          X            Press Selected Key           unused
  LT, RT     L2, R2       unused                       unused
  View, X    Select, Y    unused                       unused

Xbox names are for RetroArch's default binds. LB and RB are the bumpers, not
the triggers; on a Steam Deck they are L1 and R1. To use a keypad key, choose
it with LB or RB, then hold Y.

The keypad selector steps through 1 2 3 4 5 6 7 8 9 CL 0 EN, wrapping, once
per press. It starts at 1 and returns to 1 on load and reset. L and R do
nothing while X is held, and pressing both at once changes nothing.

Keyboard keys for the 12 console keys:

  Console key   Host keys
  0 to 9        number row 0 to 9, keypad 0 to 9
  CL            Backspace, keypad period
  EN            keypad Enter, =

The other controls come from RetroArch's default keyboard binds, which act as
the port 1 pad. If you have changed your binds, use your own. The binds below,
and p and Escape, are taken from RetroArch's defaults and have not been tried
with this core.

  Key           Pad button     Action
  arrows        D-pad          player 1 directions
  z             B              player 1 trigger 1
  x             A              player 1 trigger 2
  s             X              hold the selected keypad key
  q             L              previous keypad key
  w             R              next keypad key
  Return        Start          console pause

In RetroArch's defaults p pauses the frontend and Escape quits it.

The keyboard is read once per frame. A key pressed and released between two
reads is lost.


WHAT YOU SHOULD SEE AND HEAR

At start: grey blocks on a black screen and silence. Each grey block is one
control. It takes a colour while the control is held and turns grey again on
release.

  Control                          Where its block is            Colour
  Player 1 left, up, down, right   upper left, a cross of four   yellow
  Player 1 trigger 1, trigger 2    right of that cross           yellow
  Player 2 left, up, down, right   lower left, a cross of four   yellow
  Player 2 trigger 1, trigger 2    right of that cross           yellow
  Keypad 1 2 3                     right of centre, row 1         cyan
  Keypad 4 5 6                     right of centre, row 2         cyan
  Keypad 7 8 9                     right of centre, row 3         cyan
  Keypad CL 0 EN                   right of centre, row 4         cyan
  Pause                            top right                     red
  Sound marker                     below the pause block         green

Sound: while player 1 trigger 1 is held, the sound marker is green and a
1,000 Hz square-wave tone plays. No other control makes a sound.

Last keypad key: one more block appears below the keypad grid once any keypad
key has been pressed. It stays after release and its colour names the key:

  0 blue        1 purple      2 green       3 light green
  4 cyan        5 dark green  6 red         7 orange
  8 magenta     9 pink        CL yellow     EN olive

While several keypad keys are held, it shows one of them.

Selector message: each press of L or R shows a RetroArch message naming the
selected key, such as "Keypad: 5". It changes neither the picture the console
draws nor its sound. Notification settings can hide it.

Refusal: a file that is not a well-formed image, or names an unsupported format
or profile, does not start. The core sends the message "content malformed" or
"content unsupported". When content is given on the command line, RetroArch
exits, so the message may never be seen; run again with --verbose to read it in
the log.

If the emulated program faults, a message such as

  guest stopped: opcode pc=8005 opcode=01 address=8005

appears for about ten seconds, the last picture stays and the sound is silent.
The word after "stopped:" is the reason, and the numbers say where. The packaged
diag.mhd is not expected to do this. A video mode that is not supported shows
"video unsupported" in the same way. Notification settings can hide these
messages.

The same reasons go to the log as core errors, but RetroArch 1.22.2 writes none
of them unless logging is on, so add --verbose to the launch command to keep a
record.


FIXTURE

content/diag.mhd is an original image generated by tests/fixture.c of the
revision named in BUILD-INFO.txt. It is licensed under Apache-2.0 and contains
no firmware or game data.


LIMITS AND TESTED STATUS

Diagnostic only and experimental: no firmware, no retail cartridges, no save
states.

The package build checks the extracted module with a test host, not with a
frontend. For this archive:

  ES-DE dispatch: not observed.
  Deck play: not observed.
  Audible sound and physical controllers: not checked.


TRYING IT FROM ES-DE, IN ISOLATION

This adds one system to a new, empty ES-DE home, so your own ES-DE data and
ROMs are not touched. The isolation covers only those: RetroArch still reads
your own configuration.

This entry has not been run in ES-DE. It names no theme, and whether ES-DE
accepts it without one is untested.

From the extracted top directory:

     preview="$HOME/mappyhour-preview-home"
     mkdir "$preview"
     mkdir -p "$preview/ES-DE/custom_systems" "$preview/ROMs/mappyhour-preview"
     sed "s|@CORE_PATH@|$(pwd)/cores/mappyhour_libretro.so|" es-de/es_systems.xml.in \
         > "$preview/ES-DE/custom_systems/es_systems.xml"
     cp content/diag.mhd "$preview/ROMs/mappyhour-preview/"
     es-de --home "$preview"

Choose a directory that does not exist yet. The path of the extracted
directory must not contain | & \ " or <.

To check later which core ES-DE runs: start it with --debug, launch diag.mhd,
and look in ES-DE/logs/es_log.txt under the preview home for the expanded
command naming this module's absolute path.


LICENSES

LICENSE (Apache-2.0) and THIRD-PARTY-NOTICES.txt.
