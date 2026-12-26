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
/* l_engine.h -- the bot library's own library, and what reads a map's entities
 * (be_aas_bspq3.c), are in the core once, for the bots of Quake III and the
 * soldiers of Return to Castle Wolfenstein. What they ask of the engine is in the
 * one that runs: botlib_import_t is the same for both, up to what only
 * Wolfenstein's has after it. */

#ifndef L_ENGINE_H
#define L_ENGINE_H

#include "../server/sv_bot.h"

#define botimport	( *(const botlib_import_t *)SV_BOTS->import )

#endif
