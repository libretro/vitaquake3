# vitaquake3 (libretro)

```
,---------------------------------------.
|   _                     _       ____  |
|  (_)___  __ _ _  _ __ _| |_____|__ /  |
|  | / _ \/ _` | || / _` | / / -_)|_ \  |
|  |_\___/\__, |\_,_\__,_|_\_\___|___/  |
|            |_|                        |
`---------------------------------------'
```

A libretro core wrapping **vitaQuakeIII**, ioquake3 port, exposed
through the libretro API. It runs Quake III: Arena and several games and mods
built on the same engine, drawn with the graphics API of the frontend's video
driver: OpenGL, OpenGL ES, Vulkan, Direct3D 9, 11 or 12, or deko3d.

The core identifies itself as `vitaQuakeIII` and loads `.pk3` content directly
from disk (`need_fullpath`), so game data is read from the folder the loaded pak
lives in rather than being extracted by the frontend.

## Supported games

The active game is selected automatically from the path of the `.pk3` you load —
no separate cores, no command-line editing. The path is matched case-insensitively:

| Detected in path | Game                     | `fs_game` | Mode       |
|------------------|--------------------------|-----------|------------|
| *(default)*      | Quake III: Arena         | `baseq3`  | id data    |
| `missionpack`    | Quake III: Team Arena    | `missionpack` | id data |
| `q3ut4`          | Urban Terror             | `q3ut4`   | mod        |
| `baseoa`         | OpenArena                | `baseoa`  | standalone |
| `baseq3r`        | Q3 Rally                 | `baseq3r` | standalone |
| `baseEF` *(the pak's folder)* | Star Trek: Voyager – Elite Force, Holomatch | `baseEF` | retail data |
| `main` *(the pak's folder)* | Return to Castle Wolfenstein, single player | `main` | retail data |

Load any `.pk3` inside the corresponding game directory (for example
`baseq3/pak0.pk3`) and the core boots that game. Quake III: Arena and Team Arena
require the retail id Software pak set; OpenArena and Q3 Rally ship their own free
data and run standalone.

Elite Force is its multiplayer half, **Holomatch** (with bots, and online): the
single-player campaign is a separate program, which this engine cannot run. It
needs the retail game's `pak0.pk3` and the 1.2 patch's paks in a folder named
`baseEF`; load `baseEF/pak0.pk3`. It talks to servers and clients of the original
game (protocol 24) and of ioEF and Lilium Voyager (26). This replaces the
separate vitaVoyager core.

Return to Castle Wolfenstein's single player runs with the engine and the game
code that every build of the core has for it (`code/wolf`), from iortcw. Load
`main/pak0.pk3`: the retail game's paks (`pak0.pk3`, `sp_pak1.pk3` and on), or
those of id's free single-player demo. There is nothing to set: the core sees
which game it is, by the folder or, where that has another name, by the pak.
The levels' cutscenes, saved games (in the save directory), savestates and
run-ahead work as they do for Quake III. Its multiplayer half is not in the core,
nor is Enemy Territory.

## Rendering

A build of the core has one of two renderers:

- **On desktop** (Windows, Linux, macOS) and the Switch, the classic renderer,
  with several backends. The **Renderer** option picks one; **Auto** (default) uses
  the API of the frontend's video driver, and OpenGL where the core cannot draw with
  that one:

  | Backend     | Windows | Linux | macOS | Switch |
  |-------------|---------|-------|-------|--------|
  | OpenGL      | yes     | yes   | yes   | yes    |
  | Vulkan      | yes     | yes   | yes   |        |
  | Direct3D 9  | yes     |       |       |        |
  | Direct3D 11 | yes     |       |       |        |
  | Direct3D 12 | yes     |       |       |        |
  | deko3d      |         |       |       | yes    |

- **On OpenGL ES** (Android, iOS, tvOS, webOS, Switch 2), ioquake3's shader-based
  renderer.
  On the Switch 2 the classic renderer is in the core as well, for deko3d alone.

Both run every game above. A level is kept in the graphics card's memory and drawn
from there, dynamic lights and fog included, a lit wall is one draw, and sprites
that follow each other, such as smoke, are drawn together.

On Vulkan and Direct3D 12, a frontend that offers cores a **temporal upscaler**
(DLSS, FSR, XeSS) gets what it needs from the core: frames at the size it asks for,
with depth, motion vectors and jitter. The core has no option for it; it is
the frontend's to switch on.

Options:

- **Internal resolution** — from `480x272` up to `3840x2160` (default `960x544`).
  Higher than any native Q3 client thanks to the resolution-independent HUD/menu paths.
- **Widescreen** — `Hor+` (expand field of view, default) or `Vert-` (crop).
  Aspect ratio is reported to the frontend as 16:9 when enabled, otherwise
  derived from the internal resolution.
- **Overbrights** — wider lighting range at the cost of some colour precision (default on).
- **Shadows quality** — Disabled / Low / High (default Low).
- **Dynamic lights** — whether rockets, explosions and muzzle flashes light up
  what is around them (default on).
- **Texture filter** — Disabled / Linear / Bilinear / Trilinear (default Bilinear).
- **2D pickups rendering** — draw medkits, weapons, powerups etc. as flat 2D icons (default off).
- **Show equipped weapon** — draw the first-person weapon model (default on).

Renderer, resolution, framerate and overbrights changes are latched and take effect
when the content is closed and loaded again; the rest apply live.

## Framerate

**Framerate** can be pinned to a fixed value from 50 up to 360 fps, or left on
**Auto**, which queries the frontend's target refresh rate (falling back to 60 fps
if the frontend can't report one). The engine advances on a deterministic integer
frame clock — one fixed time quantum per frame with a millisecond remainder carry —
so the long-run rate matches the requested fps exactly, with no floating-point
drift. Nothing in the core reads the host's clock or calendar (`tests/no_clock.sh`
checks that the built core cannot): a mod that asks for the date is told 1 January
2000 plus the time played. Changing the framerate
requires closing the content and loading it again.

## Game code

A game's own code, and a mod's, comes in its paks as programs for a virtual machine
(QVM). **Compile Game Code** (default on) translates them to the processor's own
code when they load, on x86, x86-64, ARMv7 and ARM64, where the platform lets a
program do that. Elsewhere, or with the option off, they are interpreted, with the
same results. A change takes effect when the code next loads, such as at the next map.

## Audio

Each frame's sound is mixed once, in float, in the buffer that is handed to the
frontend; a frontend that takes no float gets it rounded to 16 bits with dither.
Sound effects are read where they were loaded, at the rate of their file, and
brought to the output's rate as they are mixed; music is decoded a frame at a time
straight into its resampler's buffer. Volumes glide from frame to frame, sounds
that are cut off fade within a couple of milliseconds, and a limiter keeps loud
moments from clipping. What plays is part of the savestates, so run-ahead and
rewind sound right.

The **Sound Samplerate (Hint)** option selects the output rate:

- **Auto** (default) matches the frontend's target sample rate. Rate-matching the
  frontend — not simply picking a bigger number — is what avoids the extra
  resampling, filtering and group delay a mismatch would introduce. Falls back to
  48 kHz if the frontend doesn't report a target rate.
- **32 / 44 / 48 / 96 kHz** are taken verbatim. Higher fixed rates do
  little for Quake's own low-rate sound effects.

Changing the samplerate requires closing the content and loading it again.

Music and sounds can be WAV, Ogg Vorbis (OpenArena's music) or MP3 (Elite Force's
music and voices).

## Restart

The frontend's Restart leaves whatever is on - a match, a demo, a video - for the
main menu. It loads nothing again, so options that ask for the content to be
closed and loaded again do not change with it.

## Input

Assign a controller type per port from the frontend's Controls menu. Four device
types are provided:

- **Gamepad Classic** — single-stick digital layout (movement + strafe, jump/fire
  on triggers, weapon cycling on shoulders).
- **Gamepad Classic Alt** — variant of the above with look bound to the face
  buttons and a run toggle.
- **Gamepad Modern** — twin-stick. Left stick moves, right stick looks (fed as
  relative mouse motion, 15% deadzone). This is the layout most players will want.
- **RetroKeyboard + Mouse** — full keyboard passthrough plus relative mouse look;
  left/right mouse buttons map to attack/altfire and the wheel to weapon
  next/previous. Native mouselook and console access, closest to the desktop Q3
  experience.

Return to Castle Wolfenstein and Elite Force have what is theirs on the same
layouts: leaning, reloading and kicking in the one, alternate fire in the other. The
frontend's Controls menu names what each button does.

The right stick's vertical look axis can be inverted with the **Invert Y Axis** option
(default on).

**Gamepad Menu Navigation** (default on) makes the menus work without a pointer: the
D-pad and the left stick move the highlight from item to item, A selects and B goes
back. X deletes, and Y opens an on-screen keyboard where there is something to type,
such as the player's name. The mouse still works, and its pointer hides when the mouse
is left alone.

## Link Play (link cable)

In a frontend that joins several consoles with a link cable, such as RetroArch's
`--session`, the core is one player's console and the cable is the network between
them: 2 or more of them play one match, each with its own screen and gamepad. No
network is used, and nothing has to be set up:

```
retroarch -L vitaquake3_libretro.so --session baseq3/pak0.pk3 baseq3/pak0.pk3
```

In Quake III: Arena and OpenArena 0.8.8, the main menu then has **LINK PLAY**. It shows how many
consoles are on the link and who is waiting in the same menu. Whoever presses
**FIGHT** starts a match with the game type (free for all, tournament, team
deathmatch, capture the flag; in OpenArena also its own, from One Flag Capture to
Domination), map, limits and bots set on his screen, and the others
who have the menu up are taken along; opening it later joins the match that runs.
If two press it at once, the first console's match is played. The settings are
remembered.

- The console that started the match runs it. When its player leaves, the match is
  over for everyone; anybody else can leave, and come back through the same menu.
- With two players in it, a match does not stop for one player's menu or pause.
- All need the same game and, as on a pure server, the same paks. Who does not have
  the map is told so and is back in the menu.
- Other versions of OpenArena, mods, Team Arena, Urban Terror, Q3 Rally and Elite
  Force bring their own menus, which have no such item. There, one player starts a server in the game's
  multiplayer menu, and the others find it among the local servers in the server
  list, or type `connect link0` in the console (`link1` for the second console's).
- Savestates, rewind and run-ahead work while linked, as the frontend saves all the consoles and
  the cable together.

Without a link, none of this shows and the core plays as before. How it works is told
in `code/libretro/net_link.c`; `tests/link.sh` plays it.

## Pak checking

**Strict Pak Checking** controls how strict the core is about game data:

- **Disabled** (default) — permissive. Partial or CD installs (e.g. only
  `pak0`–`pak6`) will still boot, so you can play with whatever data you have.
  Some content may be missing or incorrect, and pure online servers may refuse
  the connection. `pak0.pk3` is always required.
- **Enabled** — require the complete, checksum-verified id pak set (`pak0`–`pak8`,
  the 1.32 point release).

The setting is applied at startup, before the engine's pak-integrity gate runs.

## Localization

Core option labels and descriptions are available in **English** and **Italian**;
other frontend languages fall back to English.

## Not supported

- **SRAM / memory mapping** — no cartridge-style memory is exposed. In-game
  settings and mod data persist normally through the engine's own config/write path.
- **Rumble.**

## Building

The core builds with the standard libretro Makefile. Pick a target with the
`platform=` variable:

```
make platform=unix      # Linux (.so)
make platform=osx       # macOS (.dylib)
make platform=win       # Windows (.dll)
make platform=ios-arm64 # iOS (ios9 for ARMv7)
make platform=tvos-arm64 # tvOS
make platform=libnx     # Nintendo Switch
make platform=libounce  # Nintendo Switch 2
make platform=webos     # LG webOS
make platform=vita      # PS Vita
make platform=emscripten
ndk-build -C jni        # Android
```

Omitting `platform=` auto-detects the host (Linux/macOS/Windows). Nothing but a
compiler and, on Linux, the OpenGL library is needed: the headers of Vulkan and
deko3d, and the compiled shaders, are in the tree.

| Variable | |
|---|---|
| `HAVE_VULKAN=0`, `HAVE_D3D9=0`, `HAVE_D3D11=0`, `HAVE_D3D12=0` | leave a backend out |
| `HAVE_DEKO3D=0` | on the Switch and Switch 2, leave the deko3d backend out. With it, a RetroArch without deko3d gets OpenGL |
| `HAVE_GLES=1` | the OpenGL ES renderer, as on Android |
| `RENDERER_GL2=1` | the same renderer on desktop OpenGL 3.2 |
| `DEBUG=1` | a debug build |
| `SANITIZER=address,undefined` | a build that checks itself |

Run `make clean` before building with another renderer.

## Tests

`make -C tests` builds and runs the unit tests. The scripts in `tests` play a built
core without a window, on Mesa's software renderers or, for a Windows build, under
Wine: what is drawn and heard, savestates, run-ahead, Restart, the menus from a gamepad, Link
Play and Wolfenstein. The first lines of each say what it takes. Most need OpenArena's
data, `wolf.sh` that of Wolfenstein's demo.

## Content setup

1. Create a game directory (`baseq3`, `baseoa`, etc.) and place its `.pk3` files inside.
2. For Quake III: Arena / Team Arena, copy the retail id paks (`pak0.pk3` … `pak8.pk3`)
   into `baseq3` (and `missionpack` for Team Arena).
3. Load any `.pk3` from the target game directory in your frontend.

Data is read from the directory the loaded pak sits in; the core does not ship
game assets.

## Credits & licensing

vitaQuakeIII is by Rinnegatamante, built on ioquake3, which derives from id
Software's Quake III: Arena GPL source release. The core and all bundled engine
sources are distributed under the **GPL-2.0** license (or later); see
`COPYING.txt`. The parts for Return to Castle Wolfenstein are under the
**GPL-3.0** (or later) with id Software's additional terms, and so is the core
as a whole, which has them in: `code/wolf/README.md`. Retail
Quake III game data is not included and must be supplied by the user. OpenArena
and Q3 Rally provide their own freely distributable data.
