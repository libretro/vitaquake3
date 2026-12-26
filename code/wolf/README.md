# Return to Castle Wolfenstein

The engine of Return to Castle Wolfenstein's single player is Quake III's with
a good deal added. Here it is the same engine, in the core once for all the
games: where they differ it asks `com_wolf`. What Quake III has no counterpart
for is in this folder:

| | |
|---|---|
| `wolf_engine.*` | the players' and entities' states and the system calls as this game's code has them; the engine keeps them as they are, without converting anything |
| `botlib/` | the soldiers' part of the bot library: movement and routing. What the bots of a deathmatch have, their characters, chats, goals and weapons, is not there: the game has no files for them, and never set it up |
| `names.h`, `names.sh` | a name of its own for each global of that library, so that both games' fit into one core; run the script when a global is added |
| `cl_camera.c` | the camera of the cutscenes |
| `tr_mds.c` | the characters' skeletal models |
| `tr_cmesh.c`, `tr_mdcmdv.c` | compressed models, for renderergl1 and for the GLSL renderer (OpenGL ES) |
| `tr_glfog.c`, `tr_zombie.c` | the fog, and the effects of the undead |
| `embedded_wolf_qvm.*` | the game code, compiled; the script rebuilds it |

Every build of the core has it. Which game runs is up to the content, when it is
loaded (`code/libretro/wolf_core.h`): the folder is `main`, or there are
paks in it that only this game has, or the pak has this game's files.
`#ifdef WOLF` is no option of a build: it is defined for the bot library here and
for the copy of `server/sv_bot.c` that goes with it.

Both renderers have it: `renderergl1` with its OpenGL, Vulkan, Direct3D and
deko3d, and `renderergl2` for OpenGL ES (Android, webOS, iOS, Switch). They are
to look the same, so the GLSL one has its tone mapping off (`r_hdr`) for this
game. Its shaders are in `renderergl2/glsl`, and once more as C in `glsl_c`,
where `#ifdef WOLF` around some of their lines is the C compiler's.

It comes from [iortcw](https://github.com/iortcw/iortcw) (revision `438e7d4`),
which comes from id Software's release of the source. This folder, the parts
of the engine that are for it and the game code are under the GNU General Public License,
**version 3** or later, with the additional terms of `COPYING.txt` here, and
with them the core as a whole.
