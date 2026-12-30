/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2006-2012 Thilo Schulz, Zack Middleton (ioEF, Lilium Voyager)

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
/* sv_bot.h -- the bots of the game that runs. Quake III and Wolfenstein have a
 * bot library each, and sv_bot.c between the server and it is compiled for both:
 * everything else in the engine is there once, and goes through this. */

#ifndef SV_BOT_H
#define SV_BOT_H

#include "../qcommon/qcommon.h"

/* The bot library's states whose numbers the game has, for a state that is
 * loaded into another run: sv_state.c */
void	BotKeepCharacters( ssStream_t *s, qboolean load );
void	BotKeepChatStates( ssStream_t *s, qboolean load );
void	BotKeepGoalStates( ssStream_t *s, qboolean load );
void	BotKeepWeaponStates( ssStream_t *s, qboolean load );
void	BotKeepMoveStates( ssStream_t *s, qboolean load );
void	AAS_KeepBlockedAreas( ssStream_t *s, qboolean load );

typedef struct {
	int	(*SV_BotAllocateClient)( void );
	void	(*SV_BotFreeClient)( int clientNum );
	void	(*SV_BotFrame)( int time );
	void	(*SV_BotEnable)( int enable );
	void	(*SV_BotInitCvars)( void );
	void	(*SV_BotInitBotLib)( void );
	void	(*SV_BotFreeMemory)( void );
	intptr_t	(*SV_BotSystemCall)( int trap, intptr_t *args );
	int	(*BotImport_DebugPolygonCreate)( int color, int numPoints, vec3_t *points );
	void	(*BotImport_DebugPolygonDelete)( int id );
	void	(*BotDrawDebugPolygons)( void (*drawPoly)( int color, int numPoints, float *points ), int value );
	void	(*SaveRegions)( ssVisit_t visit, void *ctx );		/* qcommon/savestate.c */
	void	(*StaticRegions)( ssVisit_t visit, void *ctx );
	void	(*KeepStates)( ssStream_t *s, qboolean load );		/* sv_state.c */
	const void	*import;		/* the bot library's botlib_import_t */
	const float	*time;			/* and its botlibglobals.time */
} svBots_t;

#ifndef SV_BOT_C
extern const svBots_t	sv_bots, wolf_sv_bots;

#define SV_BOTS		( com_wolf ? &wolf_sv_bots : &sv_bots )

#define SV_BotAllocateClient		SV_BOTS->SV_BotAllocateClient
#define SV_BotFreeClient		SV_BOTS->SV_BotFreeClient
#define SV_BotFrame		SV_BOTS->SV_BotFrame
#define SV_BotEnable		SV_BOTS->SV_BotEnable
#define SV_BotInitCvars		SV_BOTS->SV_BotInitCvars
#define SV_BotInitBotLib		SV_BOTS->SV_BotInitBotLib
#define SV_BotFreeMemory		SV_BOTS->SV_BotFreeMemory
#define SV_BotSystemCall		SV_BOTS->SV_BotSystemCall
#define BotImport_DebugPolygonCreate		SV_BOTS->BotImport_DebugPolygonCreate
#define BotImport_DebugPolygonDelete		SV_BOTS->BotImport_DebugPolygonDelete
#define BotDrawDebugPolygons		SV_BOTS->BotDrawDebugPolygons
#endif

#endif
