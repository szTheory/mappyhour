MappyHour Linux preview (libretro core, x86-64)

An experimental preview of an Epoch Super Cassette Vision emulator. Its own
diagnostic, a MappyHour .mhd image, needs no firmware. It can also start an
8 KiB cartridge with your own firmware; see CARTRIDGES. Retail play is silent
and reaches the title and first gameplay screen; video the target does not use
is refused. Not verified on real hardware.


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

     retroarch --load-menu-on-error -L "$(pwd)/cores/mappyhour_libretro.so" "$(pwd)/content/diag.mhd"

Neither this command nor the ES-DE entry below has been run in a real
frontend. The frontend check used its own configuration file.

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


CARTRIDGES (EXPERIMENTAL)

The package holds no firmware and no cartridge. You supply your own files.

Put these in RetroArch's system directory, under exactly these names:

  upd7801g.s01       the CPU's internal ROM, 4096 bytes. Needed.
  epochtv.chr.s02    the character ROM, 1024 bytes. Needed for text: the
                     title and gameplay use it.

The system directory depends on your RetroArch install:

  ~/.var/app/org.libretro.RetroArch/config/retroarch/system  RetroArch Flatpak
  ~/.config/retroarch/system                                  AppImage or source build
  <RetroArch AppImage>.home/.config/retroarch/system          portable AppImage
  ~/retrodeck/bios                                            RetroDECK

The AppImage or source build uses the value in Settings, Directory,
System/BIOS if you changed it; a portable AppImage uses the value under its
<RetroArch AppImage>.home directory. RetroDECK's is
/var/config/retroarch/system from inside the sandbox. ES-DE and RetroArch's
Online Updater do not install these files.

Then start a cartridge of exactly 8192 bytes (.bin or .0) in place of
content/diag.mhd in the command above. Other sizes and bank-switched
cartridges are not supported.

Retail play is silent: the sound path produces no samples. The title and first
gameplay screen are supported, with text, sprites and semi-graphics; video the
target does not use is refused with a message. A later screen may show "video
unsupported", and a cartridge may still stop. On one machine's private files
the title and gameplay match MAME pixel for pixel; nothing has been verified on
real hardware.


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

Refusal: a file that cannot be started is refused with one of these messages:

  content malformed          a damaged .mhd image
  content unsupported        an unsupported image format or profile
  cartridge wrong size       neither a .mhd image nor 8192 bytes
  firmware missing           upd7801g.s01 was not found
  firmware unreadable        upd7801g.s01 cannot be opened or read, or its
                             path is too long
  firmware wrong size        upd7801g.s01 is not 4096 bytes
  character ROM unreadable   epochtv.chr.s02 is there and cannot be opened or
                             read, or its path is too long
  character ROM wrong size   epochtv.chr.s02 is there but not 1024 bytes

The launch commands here pass --load-menu-on-error, so RetroArch stays open in
its menu and draws the message. Without that option a refused load from the
command line makes RetroArch exit before the message can be seen.

A system file of the right size that is not the usual one still loads, with the
warning "firmware unrecognized" or "character ROM unrecognized".

If the emulated program faults, a message such as

  guest stopped: opcode pc=8005 opcode=06 address=8005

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

Experimental: the diagnostic needs no firmware; 8 KiB cartridges with your own
firmware reach the title and first gameplay screen, silent, with video the
target does not use refused. Real hardware has not been compared. No save
states.

The package build checks the extracted module with a test host, not with a
frontend. The ES-DE entry ships, but ES-DE dispatch and Deck play are not
observed. For this archive:

  ES-DE dispatch: not observed.
  Deck play: not observed.
  Audible sound and physical controllers: not checked.


INSTALLING THE ES-DE ENTRY

There is no standalone ES-DE Flatpak: ES-DE is the AppImage, or RetroDECK's
bundled copy. Copy es-de/es_systems.xml into ES-DE's custom_systems directory:

  ~/ES-DE/custom_systems/            the ES-DE AppImage
  ~/retrodeck/ES-DE/custom_systems/  RetroDECK

The mappyhour system lists .mhd .bin .0 content from %ROMPATH%/mappyhour. The
bundled scv system is unchanged. If you followed the 0.2.0 preview recipe,
remove or replace the old mappyhour-preview block in your custom_systems
es_systems.xml.

On RetroDECK older than 0.10.10, an update could overwrite your custom_systems
copy; keep a backup. This was fixed in 0.10.10, so a current install keeps the
file.

Copy cores/mappyhour_libretro.so into RetroArch's cores directory:

  ~/.var/app/org.libretro.RetroArch/config/retroarch/cores   RetroArch Flatpak
  ~/.config/retroarch/cores                                  AppImage or source build
  <RetroArch AppImage>.home/.config/retroarch/cores          portable AppImage
  /var/config/retroarch/cores                                RetroDECK, from inside the sandbox

The AppImage or source build uses the value in Settings, Directory, Cores if
you changed it; a portable AppImage uses the value under its
<RetroArch AppImage>.home directory. RetroDECK's /var/config/retroarch/cores
is ~/.var/app/net.retrodeck.retrodeck/config/retroarch/cores on the host.

Copy cores/mappyhour-quit.cfg into ROMs/mappyhour/ next to the cartridges.
Keep the shipped fragment: do not accept a replacement from a cartridge bundle.
The command loads whatever fragment is in that directory.

The quit chord is View+Menu (Select+Start); Start alone is console pause. The
shipped fragment pins raw buttons 6 (Select or View) and 7 (Start or Menu),
which match Xbox-style pads; the Steam Deck's Xbox-compatible Gaming Mode
mapping should also apply, but Deck play was not observed. For another pad,
change the two numbers in mappyhour-quit.cfg. config_save_on_exit = "false"
keeps the appended values out of your main RetroArch config on exit. It also
stops RetroArch from saving other setting changes made during that session;
use Save Configuration in the menu if you change something (that will write
the appended values too).

info/mappyhour_libretro.info is reference only; the core is launched by path.


TRYING IT FROM ES-DE, IN ISOLATION

This adds one system to a new, empty ES-DE home, so your own ES-DE data and
ROMs are not touched. The isolation covers only those: RetroArch still reads
your own configuration.

This entry has not been run in ES-DE.

From the extracted top directory:

     es_de="$HOME/ES-DE_x64.AppImage"    # or ES-DE_x64_SteamDeck.AppImage
     preview="$HOME/mappyhour-preview-home"
     mkdir "$preview"
     mkdir -p "$preview/ES-DE/custom_systems" "$preview/ROMs/mappyhour" "$preview/.config/retroarch/cores"
     cp es-de/es_systems.xml "$preview/ES-DE/custom_systems/"
     cp cores/mappyhour_libretro.so "$preview/.config/retroarch/cores/"
     cp cores/mappyhour-quit.cfg "$preview/ROMs/mappyhour/"
     cp content/diag.mhd "$preview/ROMs/mappyhour/"
     "$es_de" --home "$preview"

es_de is the ES-DE AppImage you downloaded. Choose a directory that does not
exist yet. RetroDECK runs ES-DE through RetroDECK, so this recipe is for the
AppImage.

To check later which core ES-DE runs: start it with --debug, launch diag.mhd,
and look in ES-DE/logs/es_log.txt under the preview home for the expanded
command naming this module's absolute path.


LICENSES

LICENSE (Apache-2.0) and THIRD-PARTY-NOTICES.txt.
