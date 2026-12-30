# vitaquake3

A libretro core for **Quake III: Arena** and the games built on its engine, for
RetroArch and other libretro frontends. It is based on ioquake3 by way of
vitaQuakeIII, and shows up in the frontend as `vitaQuakeIII`.

- Eight games in one core, picked by the file you load
- OpenGL, OpenGL ES, Vulkan, Direct3D 9, 11 and 12, Metal and deko3d
- 50 to 360 fps, and up to 3840x2160
- Savestates, rewind and run-ahead
- Menus and text entry with nothing but a gamepad
- Matches between consoles over the frontend's link cable

## Getting started

1. Put the game's `.pk3` files in a folder with the name from the table below.
2. Load `pak0.pk3`, or any other `.pk3` in that folder, in your frontend.

No game data comes with the core. Leave the paks as they are: they are not
unpacked, and the core reads them from their folder.

A game that is not installed is loaded as it is, see [Discs and archives](#discs-and-archives).

| Game | Folder | Data needed |
|---|---|---|
| Quake III: Arena | `baseq3` | the retail game's |
| Quake III: Team Arena | `missionpack`, beside `baseq3` | the retail game's |
| OpenArena | `baseoa` | free download |
| Urban Terror | `q3ut4`, beside `baseq3` | the mod's |
| Q3 Rally | `baseq3r` | free download |
| World of Padman 1.7 | `wop` | free download; the whole folder, with its `default.cfg` |
| Smokin' Guns 1.1 | `smokinguns`, beside its own `baseq3` | free download; its Windows installer `Smokin_Guns_1_1.exe` as it is, or the folders it installs. Load `sg_pak0.pk3` |
| Star Trek: Voyager – Elite Force, Holomatch | `baseEF` | the retail game's `pak0.pk3` and the 1.2 patch's paks |
| Return to Castle Wolfenstein, single player | `main` | the retail game's, or id's free single-player demo |

- **World of Padman** has all of its game types, with bots or online. Other versions
  than 1.7 have not been tried.
- **Smokin' Guns** has deathmatch, team deathmatch, round teamplay, bank robbery and
  duels, with bots or online. It needs no Quake III: its `baseq3` has a small
  `pak0.pk3` that is not the retail game's.
- **Elite Force** is its multiplayer half, Holomatch, with bots or online. Its
  single-player campaign is another program and does not run here. This core
  replaces vitaVoyager.
- **Return to Castle Wolfenstein** is its single-player half. Its multiplayer and
  Enemy Territory are not in the core.

## Discs and archives

These are loaded like a `.pk3`. But for an installer's, nothing of them is unpacked to
the disk:

- **Disc images**: `.iso`, `.img`, `.bin`, or the `.cue` or `.ccd` sheet of one. The
  game may lie on the disc in the open or be in its setup program's InstallShield
  cabinets.
- **Archives**: a `.zip`, `.7z` or `.rar` of the game's folder or of such an image. A
  RAR 5 may be in volumes (load `part1.rar`), and may not be solid. What is in a `.7z`
  or `.rar` is held in memory, so the others are better for a large game.
- **Installers** made with Inno Setup 5 or 6: the `.exe`, with its `-1.bin` and so on
  beside it if it has them. What a game needs of it is
  unpacked the first time, which can take half a minute, and stays in `vitaquake3` in
  the frontend's system directory: about 400 MB for Smokin' Guns. To delete that is
  safe, and then it is unpacked again.
- **Games on several discs**: put the images together and give them the same name but
  for the number, such as `Wolfenstein (Disc 1).iso` and `Wolfenstein (Disc 2).iso`,
  and load any of them. Or list them in an `.m3u`.

A patch or a map goes into a folder with the game's name beside the image, such as
`baseq3`, and comes before what is on the disc. Saves and settings go to the
frontend's save directory, or to that folder where there is none.

Of a disc with several games the first of the table is played. `game.iso#missionpack`
asks for another.

## Core options

| Option | Default | |
|---|---|---|
| Renderer * | Auto | the graphics API; Auto takes that of the frontend's video driver, or OpenGL |
| Framerate * | Auto | 50 to 360 fps; Auto takes the frontend's refresh rate, or 60 |
| Sound Samplerate * | Auto | 32 to 96 kHz; Auto takes the frontend's rate, or 48 kHz |
| Internal resolution * | 960x544 | 480x272 to 3840x2160 |
| Overbrights * | on | a wider range of light, with less precise colours |
| Widescreen | Hor+ | Hor+ shows more at the sides, Vert- cuts off above and below |
| Invert Y Axis | on | the right stick's vertical axis |
| Gamepad Menu Navigation | on | menus without a pointer, see [Controls](#controls) |
| Compile Game Code | on | runs the games' own code as native code where the platform allows it; takes effect at the next map |
| Strict Pak Checking * | off | on, Quake III needs all of its paks up to version 1.32; off, a partial or CD install starts too |
| 2D Pickups Rendering | off | items as flat icons |
| Show Equipped Weapon | on | |
| Shadows Quality | Low | off, Low or High |
| Dynamic Lights | on | rockets, explosions and muzzle flashes light up what is around them |
| Textures Filter | Bilinear | |

\* takes effect when the content is closed and loaded again.

The options are in English and Italian.

## Controls

Pick a device type for each port in the frontend's Controls menu, which also names
what each button does.

| Device | |
|---|---|
| Gamepad Modern | two sticks: the left moves, the right looks. The best choice for most |
| Gamepad Classic | moves with the D-pad or stick, strafes and swims with the face buttons |
| Gamepad Classic Alt | looks with the face buttons |
| RetroKeyboard + Mouse | the keyboard as it is, and the mouse to look |

World of Padman has buttons of its own: A uses the item that is carried, Y drops the
cartridge, L2 zooms and L3 walks on Gamepad Modern.

So has Smokin' Guns. On Gamepad Modern Y opens the menu to buy weapons, X reloads, A
opens doors, L2 is the weapon's other way to fire, R3 uses an item, L3 crouches and
D-pad down drops the weapon. On the others Select opens the menu to buy. There the
left stick or the D-pad moves the pointer, A buys and B closes it.

In menus the D-pad or left stick moves the highlight, A selects and B goes back. X
deletes, and Y opens an on-screen keyboard for text such as the player's name. A
mouse works as well. A, B, X, Y and Start skip a film.

## Link Play

In a frontend that joins consoles with a link cable, such as RetroArch with
`--session`, two or more of them play one match, each with a screen and gamepad of its
own and without a network:

```
retroarch -L vitaquake3_libretro.so --session baseq3/pak0.pk3 baseq3/pak0.pk3
```

Quake III: Arena and OpenArena 0.8.8 then have **LINK PLAY** in the main menu. It
shows who is on the link. Whoever presses **FIGHT** starts a match with the game type,
map, limits and bots on their screen, and takes along the others who have the menu
open; opening it later joins the match.

- All need the same game and the same paks.
- The match runs on the console that started it, and ends when that player leaves.
- Savestates, rewind and run-ahead work while linked. A saved session also loads after
  the frontend was closed: all consoles are taken back into the match.
- In the other games, such as Smokin' Guns and World of Padman, one starts a match in
  the multiplayer menu (Create) and the others choose Join. While there is a link that
  looks for local servers, and the match shows up by itself. In Smokin' Guns, press
  Up and then A to join the one that is selected.

## Rendering

| | Windows | Linux | macOS | Switch | Switch 2 | Android, iOS, tvOS, webOS |
|---|---|---|---|---|---|---|
| OpenGL | yes | yes | yes | yes | | |
| OpenGL ES | | | | | yes | yes |
| Vulkan | yes | yes | yes | | | |
| Direct3D 9, 11, 12 | yes | | | | | |
| deko3d | | | | yes | yes | |
| Metal | | | yes | | | iOS, tvOS |

OpenGL ES 3 is best; version 2 works too. The other APIs share one renderer
(`code/renderergl1`), and OpenGL ES has its own (`code/renderergl2`). All the games run
in both.

The Metal renderer draws on the frontend's device and hands each frame over as a
texture, with no copy. Its shaders are in the tree as AIR, the bitcode that Metal's
own compiler makes, built from the Vulkan renderer's shaders
(`code/renderergl1/mtl_shaders`): no shader is compiled from source, and the core
links the Objective-C runtime and nothing else of Apple's. It needs macOS 10.11, iOS 9
or tvOS 9. It has no temporal upscaler.

On Vulkan and Direct3D 12 the core gives the frontend what a temporal upscaler (DLSS,
FSR, XeSS) needs, if the frontend has one. It is switched on there.

## Sound, saves and timing

- WAV, Ogg Vorbis and MP3 are played. Sound is mixed in float, and goes to the
  frontend in float where it takes that.
- Settings, and the saved games of Return to Castle Wolfenstein, are kept as the games
  keep them. No save RAM is exposed.
- A savestate slot loads on another map and after the frontend was closed too. It then
  starts its map first, which takes as long as loading any map. It needs the same game
  with the same paks. Return to Castle Wolfenstein's slots are for the map and the
  session they were made in; its own saved games are for later.
- Nothing can be saved to a slot while a demo plays.
- Time goes by the frames the frontend runs, never by the system's clock, so the same
  input always plays the same.
- The frontend's Restart goes back to the main menu.
- Rumble is not supported.

## Building

```
make
```

builds for the computer it runs on. For anything else, name the platform:

| | |
|---|---|
| Linux, Windows, macOS | `make platform=unix`, `win`, `osx` |
| iOS, tvOS | `make platform=ios-arm64`, `ios9`, `tvos-arm64` |
| Switch, Switch 2 | `make platform=libnx`, `libounce` |
| webOS | `make platform=webos` |
| PS Vita, Emscripten | `make platform=vita`, `emscripten` |
| Android | `ndk-build -C jni` |

The headers of Vulkan and deko3d and the compiled shaders are in the tree. Linux needs
the OpenGL library besides a compiler.

| Variable | |
|---|---|
| `HAVE_VULKAN=0`, `HAVE_D3D9=0`, `HAVE_D3D11=0`, `HAVE_D3D12=0`, `HAVE_DEKO3D=0`, `HAVE_METAL=0` | leaves that API out |
| `HAVE_OPENGL=0` | no OpenGL renderer at all: Metal (or deko3d) alone |
| `HAVE_GLES=1` | the OpenGL ES renderer |
| `RENDERER_GL2=1` | that renderer on desktop OpenGL 3.2 |
| `DEBUG=1` | a debug build |
| `SANITIZER=address,undefined` | a build that checks its memory use |

Run `make clean` before changing any of them.

## Tests

`make -C tests` runs the unit tests. The scripts in `tests` play a built core without a
window and check what is drawn and heard, savestates, run-ahead, the menus, Link Play
and more. The first lines of each say what it needs; for most that is OpenArena's data.
`tests/metal.sh` draws with the Metal renderer where there is no Mac, on a stand-in for
Metal that runs the core's AIR; `tests/metal_mac.sh` does on a Mac.

## Licence

The core comes from id Software's GPL release of Quake III: Arena, by way of ioquake3
and Rinnegatamante's vitaQuakeIII. It is under the **GPL, version 2 or later**
(`COPYING.txt`). The parts for Return to Castle Wolfenstein, from iortcw, are under the
**GPL, version 3 or later, with id Software's additional terms**, and so is the core as
a whole, which contains them: see `code/wolf/README.md`.
