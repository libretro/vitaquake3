/*
 * This file is distributed under the terms of the GNU General Public License,
 * version 2 or later. It is the same in vitaquake3 and boom3.
 */

/* A game played from the images of its discs, or out of an archive: what lies
 * on them is found as "disc:/baseq3/pak0.pk3", by everything that opens a file
 * of the core's. Nothing is unpacked to the disk. */

#ifndef DISC_H
#define DISC_H

#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISC_ROOT "disc:"

/* Is that what is loaded here (by its name) */
bool Disc_IsImage(const char *path);

/* Finds the games in it.  "x.iso#missionpack" asks for one of
 * them. The game's other discs are looked for beside it (or are in an .m3u).
 * False: there is none, for Disc_Problem. frontend: its files, or NULL */
bool Disc_Mount(const char *path, const struct retro_vfs_interface_info *frontend, retro_log_printf_t log);
/* Before it: a directory that is there, for what is unpacked from an installer
 * to stay in. Without one it is unpacked each time */
void Disc_SetKeep(const char *path);
/* After the last of its files was closed */
void Disc_Unmount(void);

/* The pack the game that was found is known by: "disc:/baseq3/pak0.pk3" */
const char *Disc_Pack(void);

/* The directory the image is in. A directory of the game's name in it goes
 * before what is on the disc */
const char *Disc_Beside(void);
/* What the game writes goes there, in place of its own directory */
void Disc_SetHome(const char *path);

/* All of it as a VFS, for a core that puts it somewhere itself */
struct retro_vfs_interface *Disc_Files(void);

/* What was wrong last */
const char *Disc_Problem(void);

#ifdef __cplusplus
}
#endif

#endif
