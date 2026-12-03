# Streets of Rage 2 for the Amiga with a Warp card

**Streets of Rage 2** (Sega / Ancient, 1992) from the Mega Drive on the Amiga. This port runs the
**original Mega Drive code natively on the 68060** of a Warp card: the 68000 code of the cartridge
is not emulated, only the Mega Drive hardware (the VDP picture chip, the sound, the pads) is replaced
by Amiga code.

**This is a special port for the Amiga 500 / 1200 / 3000 / 4000 with a Warp accelerator card:
Warp 560, Warp 1240, Warp 1260, Warp 1260 Extreme or Warp 7060.** It was ported and tested on an
A1200 with a Warp 1260 (68060) and an A4000 with a Warp 7060 (68060). The Warp's graphics card makes
full speed possible: the game runs like the American console (NTSC, 60 frames per second) on an RTG
screen, also in the heaviest two-player fights.

This is a test (beta) version.

- the original game, full speed, on an RTG screen
- **two players at once**: two joysticks (joystick port and mouse port) or keyboard + joystick,
  CD32 pads; player 2 joins with Start
- a settings window for both players: Paula or AHI sound, device of each player, the game's actions
  (punch, jump, special attack, Start, pause) with the key or button next to each, a live view of the
  buttons
- keys: cursor keys, Z punch, X jump, A special attack, Return Start, P pause; Esc asks before
  quitting; joystick: button 1 punch, 2 jump, both together special attack
- **bug reports from the game**: F10 saves a picture and the state of the game and opens the
  WarpReport window (e-mail, description) to send them to the game server

## Play it

The release is in [`releases/amiga`](releases/amiga): `SoR2-<version>.zip`, also unpacked next to
it. On the Amiga: `UnZip SoR2-<version>.zip -d Work:Games`, then put your ROM into `SoR2/rom` and
double-click **SoR2**. Read [`SoR2_en.txt`](releases/amiga/SoR2/doc/SoR2_en.txt) (Polish:
[`SoR2.txt`](releases/amiga/SoR2/doc/SoR2.txt)),
[`Install.txt`](releases/amiga/SoR2/doc/Install.txt) and the release history
[`SoR2_release_en.txt`](releases/amiga/SoR2/doc/SoR2_release_en.txt).

**Requirements:** an Amiga with a 68060 (Warp card), at least 16 MB of free Fast RAM (about 40 MB with music),
AmigaOS 3.2, RTG (Picasso96),
`mmu.library` (MMULib by Thomas Richter). Bug reports need a TCP/IP stack.

**The ROM is not included.** You need your own dump of the cartridge **Streets of Rage 2 (USA)**,
2 097 152 bytes, SHA-1 `8b656eec9692d88bbbb84787142aa732b44ce0be`, as `SoR2/rom/sor2.md`.
The program reads it at start; the game code is never stored in this repository or in the release.

**The sound recordings are not included.** The game plays its sounds from recordings in `sounds/`
(`index.txt` and `*.snd`); without them the game is silent.

## How it works

The 68000 code runs on the 68060 under `mmu.library`: the Mega Drive address space (ROM at
`$000000`, RAM at `$FF0000`) is mapped into the game's own MMU context, accesses to the Mega Drive
hardware fault and are handled by a fast bus error handler, the VBlank interrupt is delivered as a
task exception, and the game's busy wait for the next frame is patched into a real wait. The VDP
picture (two planes, the window plane with the status bar, sprites, per-line scrolling) is drawn by a
line renderer into an 8-bit RTG screen; composed planes are kept between frames and only the places
where sprites were drawn are restored. Sound: the game's music driver runs on the 68000; the port
takes the sound commands at its entry and plays recordings through Paula or AHI. Both Mega Drive pad
ports are read, so two players can play at once.

The port is built on the code of the Ranger X, Contra Hard Corps and RoboCop versus The Terminator
ports. The full story, the measurements and the decisions: [`docs/PORTING.md`](docs/PORTING.md).

## Building

- Amiga: bebbo's gcc in Docker (`amigadev/crosstools:m68k-amigaos-gcc10`):
  `port\amiga\native\build.ps1` (game), `port\amiga\launcher\build.ps1` (settings window).
- PC reference version (Musashi + SDL2, MSYS2 UCRT64): `port\pc\build.ps1`.
- Release: `sh tools/make_release.sh`.

## Licence

The port code is under the GNU GPL 2 (`COPYING`). Streets of Rage 2 (C) 1992 Sega, Ancient – not
included.
