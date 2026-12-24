# Return to Castle Wolfenstein

The engine of Return to Castle Wolfenstein's single player is Quake III's with
a good deal added. Here it is the same source as Quake III's: what differs is
between `#ifdef WOLF` and `#endif` in the engine's files, which are compiled a
second time with `WOLF` defined, and what Quake III has no counterpart for is
in this folder:

| | |
|---|---|
| `names.h`, `names.sh` | a name of its own for each global of the second engine, so that both fit into one core; run the script when a global is added |
| `*_public.h`, `bg_public.h` | what the engine and the game code tell each other |
| `botlib/` | the bot library, which became the AI's |
| `cl_camera.c` | the camera of the cutscenes |
| `tr_mds.c` | the characters' skeletal models |
| `tr_cmesh.c`, `tr_mdcmdv.c` | compressed models, for renderergl1 and for the GLSL renderer (OpenGL ES) |
| `tr_glfog.c`, `tr_zombie.c` | the fog, and the effects of the undead |
| `embedded_wolf_qvm.*` | the game code, compiled; the script rebuilds it |

Which of the two engines runs is up to the content (`code/libretro/wolf_core.h`).
`make HAVE_WOLF=0` leaves this one out.

Both renderers have it: `renderergl1` with its OpenGL, Vulkan, Direct3D and
deko3d, and `renderergl2` for OpenGL ES (Android, webOS, iOS, Switch). They are
to look the same, so the GLSL one has its tone mapping off (`r_hdr`) for this
game. Its shaders are in `renderergl2/glsl`, and once more as C in `glsl_c`,
where `#ifdef WOLF` around some of their lines is the C compiler's.

It comes from [iortcw](https://github.com/iortcw/iortcw) (revision `438e7d4`),
which comes from id Software's release of the source. This folder, the parts
under `#ifdef WOLF` and the game code are under the GNU General Public License,
**version 3** or later, with the additional terms of `COPYING.txt` here. A core
built with them is as a whole under that; one built with `HAVE_WOLF=0` stays
under version 2 or later.
