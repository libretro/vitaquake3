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
/* engine_calls.c -- one engine's functions, for the files that both have in
 * common (engine.h). Compiled for each of them. */

#define ENGINE_NO_NAMES
#include "../client/client.h"
#include "engine.h"
#include "../libretro/net_link.h"
#ifdef WOLF
#include "../wolf/botlib/botlib.h"
#include "../wolf/botlib/be_interface.h"
#else
#include "../botlib/botlib.h"
#include "../botlib/be_interface.h"
#endif

void CL_ShutdownCGame( void );
void CL_ShutdownUI( void );
qboolean CL_CDKeyValidate( const char *key, const char *checksum );
int CL_ScaledMilliseconds( void );
void SV_ShutdownGameProgs( void );
void BotDrawDebugPolygons( void (*drawPoly)(int color, int numPoints, float *points), int value );
void gp_layout_apply( void );
void Retro_ShowFrame( void );
void *Retro_GetProcAddress( const char *name );
unsigned Retro_DefaultFramebuffer( void );

extern int scr_width, scr_height, framerate;	/* libretro.c */
extern int glimp_context_count, glimp_frontend_context;

#define ENGINE_FUNCTION( result, name, arguments )	name,

const engineCalls_t	engine_calls = {
	ENGINE_CALLS( ENGINE_FUNCTION )
	Sys_Error,
	Sys_Quit,
#ifdef WOLF
	CL_EndgameMenu,
#else
	NULL,
#endif
	Sys_LoadGameDll,
	MAX_MSGLEN,
	(int *)&clc.state,
	&cls.glconfig.vidHeight,
	&cls.glconfig.maxTextureSize,
	(const int *)&cls.glconfig.hardwareType,
	&scr_width,
	&scr_height,
	&framerate,
	&glimp_context_count,
	&glimp_frontend_context,
	&cls.whiteShader,
	&cl_inGameVideo,
	&uivm,
	UI_SET_ACTIVE_MENU,
	&botimport,
	&botlibglobals.time,
	&re.SetColor,
	&re.DrawStretchPic,
	&re.DrawStretchRaw,
	&re.UploadCinematic
};
