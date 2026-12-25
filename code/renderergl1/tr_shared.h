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
/* tr_shared.h -- after tr_local.h in the files of renderergl1 that are in the
 * core once, for both games: these are not the same for both, and what is in
 * use of them comes from the caller, or from hwr_game (tr_hwr.h). */

#include "../qcommon/qcommon.h"

#undef tr
#define tr			is_not_the_same_for_both_games
#undef tess
#define tess		is_not_the_same_for_both_games
#undef backEnd
#define backEnd		is_not_the_same_for_both_games
#undef glConfig
#define glConfig	is_not_the_same_for_both_games
#undef glState
#define glState		is_not_the_same_for_both_games
#undef ri
#define ri			is_not_the_same_for_both_games
