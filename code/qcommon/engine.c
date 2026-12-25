/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
/* engine.c -- which of the engines in the core runs, and what both know of it */

#define ENGINE_NO_NAMES
#include "q_shared.h"
#include "engine.h"

const engineCalls_t	*engine = &engine_calls;

int		com_wolf;			/* Return to Castle Wolfenstein */
char	*BASEGAME;			/* the folder its paks are in */
char	is_oa;				/* OpenArena */
char	is_standalone;		/* no CD key, and none of Quake III's paks */

void Engine_Select( qboolean wolf ) {
	com_wolf = wolf;
	engine = wolf ? &wolf_engine_calls : &engine_calls;
}
