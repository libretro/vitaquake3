/* disc_games.h -- what disc.c looks for: a directory of the name that a game
 * has where it is installed, with packs in it. The first that is there is
 * played, where none is asked for. */

#ifndef DISC_GAMES_H
#define DISC_GAMES_H

#define DISC_CORE	"vitaQuakeIII"
#define DISC_PACK	".pk3"

static const struct
{
	const char *dir;
	const char *need[2];	/* one of these has to be there */
	const char *with;	/* the game that it adds to */
	const char *mark;	/* what one of its packs has in it, and no other game's */
} disc_games[] =
{
	/* (it has a small baseq3 of its own) */
	{ "smokinguns", { "sg_pak0.pk3", NULL }, "baseq3", "maps/dm_dry.bsp" },
	{ "baseq3", { "pak0.pk3", NULL }, NULL, "maps/q3dm1.bsp" },
	{ "main", { "pak0.pk3", NULL }, NULL, "maps/escape1.bsp" },
	{ "baseef", { "pak0.pk3", NULL }, NULL, "maps/hm_borg" },
	{ "baseoa", { "pak0.pk3", NULL }, NULL, "maps/oa_dm1.bsp" },
	{ "wop", { NULL, NULL }, NULL, "maps/wop_padkitchen.bsp" },
	{ "baseq3r", { NULL, NULL }, NULL, NULL },
	{ "q3ut4", { NULL, NULL }, "baseq3", NULL },
	{ "missionpack", { "pak0.pk3", NULL }, "baseq3", NULL }
};

#endif
