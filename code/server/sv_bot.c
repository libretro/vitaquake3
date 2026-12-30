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
// sv_bot.c

#define SV_BOT_C
#include "server.h"
#ifdef WOLF
#include "../wolf/botlib/botlib.h"
#include "../wolf/botlib/be_interface.h"
#else
#include "../botlib/botlib.h"
#include "../botlib/be_ai_chat.h"
#include "../botlib/be_interface.h"
#endif
#ifdef WOLF
#include "../wolf/botlib/botai.h"

#endif

typedef struct bot_debugpoly_s
{
	int inuse;
	int color;
	int numPoints;
	vec3_t points[128];
} bot_debugpoly_t;

static bot_debugpoly_t *debugpolygons;
int bot_maxdebugpolys;

static botlib_export_t	*botlib_export;
static int	bot_enable;


/*
==================
SV_BotAllocateClient
==================
*/
int SV_BotAllocateClient(void) {
	int			i;
	client_t	*cl;

	// find a client slot
	for ( i = 0, cl = svs.clients; i < sv_maxclients->integer; i++, cl++ ) {
#ifdef WOLF
		if ( i < 1 ) {
			continue;
		}
#endif
		if ( cl->state == CS_FREE ) {
			break;
		}
	}

	if ( i == sv_maxclients->integer ) {
		return -1;
	}

	cl->gentity = SV_GentityNum( i );
	cl->gentity->s.number = i;
	cl->state = CS_ACTIVE;
	cl->lastPacketTime = svs.time;
	cl->netchan.remoteAddress.type = NA_BOT;
	cl->rate = 16384;

	return i;
}

/*
==================
SV_BotFreeClient
==================
*/
void SV_BotFreeClient( int clientNum ) {
	client_t	*cl;

	if ( clientNum < 0 || clientNum >= sv_maxclients->integer ) {
		Com_Error( ERR_DROP, "SV_BotFreeClient: bad clientNum: %i", clientNum );
	}
	cl = &svs.clients[clientNum];
	cl->state = CS_FREE;
	cl->name[0] = 0;
	if ( cl->gentity ) {
		SV_R( cl->gentity )->svFlags &= ~SVF_BOT;
	}
}

/*
==================
BotDrawDebugPolygons
==================
*/
void BotDrawDebugPolygons(void (*drawPoly)(int color, int numPoints, float *points), int value) {
	static cvar_t *bot_debug, *bot_groundonly, *bot_reachability, *bot_highlightarea;
	bot_debugpoly_t *poly;
	int i, parm0;

	if (!debugpolygons)
		return;
	//bot debugging
	if (!bot_debug) bot_debug = Cvar_Get("bot_debug", "0", 0);
	//
	if (bot_enable && bot_debug->integer) {
		//show reachabilities
		if (!bot_reachability) bot_reachability = Cvar_Get("bot_reachability", "0", 0);
		//show ground faces only
		if (!bot_groundonly) bot_groundonly = Cvar_Get("bot_groundonly", "1", 0);
		//get the hightlight area
		if (!bot_highlightarea) bot_highlightarea = Cvar_Get("bot_highlightarea", "0", 0);
		//
		parm0 = 0;
		if (svs.clients[0].lastUsercmd.buttons & BUTTON_ATTACK) parm0 |= 1;
		if (bot_reachability->integer) parm0 |= 2;
		if (bot_groundonly->integer) parm0 |= 4;
		botlib_export->BotLibVarSet("bot_highlightarea", bot_highlightarea->string);
		botlib_export->Test(parm0, NULL, SV_R( svs.clients[0].gentity )->currentOrigin, 
			SV_R( svs.clients[0].gentity )->currentAngles);
	} //end if
	//draw all debug polys
	for (i = 0; i < bot_maxdebugpolys; i++) {
		poly = &debugpolygons[i];
		if (!poly->inuse) continue;
		drawPoly(poly->color, poly->numPoints, (float *) poly->points);
		//Com_Printf("poly %i, numpoints = %d\n", i, poly->numPoints);
	}
}

/*
==================
BotImport_Print
==================
*/
static __attribute__ ((format (printf, 2, 3))) void QDECL BotImport_Print(int type, char *fmt, ...)
{
	char str[2048];
	va_list ap;

	va_start(ap, fmt);
	Q_vsnprintf(str, sizeof(str), fmt, ap);
	va_end(ap);

	switch(type) {
		case PRT_MESSAGE: {
			Com_Printf("%s", str);
			break;
		}
		case PRT_WARNING: {
			Com_Printf(S_COLOR_YELLOW "Warning: %s", str);
			break;
		}
		case PRT_ERROR: {
			Com_Printf(S_COLOR_RED "Error: %s", str);
			break;
		}
		case PRT_FATAL: {
			Com_Printf(S_COLOR_RED "Fatal: %s", str);
			break;
		}
		case PRT_EXIT: {
			Com_Error(ERR_DROP, S_COLOR_RED "Exit: %s", str);
			break;
		}
		default: {
			Com_Printf("unknown print type\n");
			break;
		}
	}
}

/*
==================
BotImport_Trace
==================
*/
static void BotImport_Trace(bsp_trace_t *bsptrace, vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int passent, int contentmask) {
	trace_t trace;

	SV_Trace(&trace, start, mins, maxs, end, passent, contentmask, qfalse);
	//copy the trace information
	bsptrace->allsolid = trace.allsolid;
	bsptrace->startsolid = trace.startsolid;
	bsptrace->fraction = trace.fraction;
	VectorCopy(trace.endpos, bsptrace->endpos);
	bsptrace->plane.dist = trace.plane.dist;
	VectorCopy(trace.plane.normal, bsptrace->plane.normal);
	bsptrace->plane.signbits = trace.plane.signbits;
	bsptrace->plane.type = trace.plane.type;
	bsptrace->surface.value = 0;
	bsptrace->surface.flags = trace.surfaceFlags;
	bsptrace->ent = trace.entityNum;
	bsptrace->exp_dist = 0;
	bsptrace->sidenum = 0;
	bsptrace->contents = 0;
}

/*
==================
BotImport_EntityTrace
==================
*/
static void BotImport_EntityTrace(bsp_trace_t *bsptrace, vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int entnum, int contentmask) {
	trace_t trace;

	SV_ClipToEntity(&trace, start, mins, maxs, end, entnum, contentmask, qfalse);
	//copy the trace information
	bsptrace->allsolid = trace.allsolid;
	bsptrace->startsolid = trace.startsolid;
	bsptrace->fraction = trace.fraction;
	VectorCopy(trace.endpos, bsptrace->endpos);
	bsptrace->plane.dist = trace.plane.dist;
	VectorCopy(trace.plane.normal, bsptrace->plane.normal);
	bsptrace->plane.signbits = trace.plane.signbits;
	bsptrace->plane.type = trace.plane.type;
	bsptrace->surface.value = 0;
	bsptrace->surface.flags = trace.surfaceFlags;
	bsptrace->ent = trace.entityNum;
	bsptrace->exp_dist = 0;
	bsptrace->sidenum = 0;
	bsptrace->contents = 0;
}


/*
==================
BotImport_PointContents
==================
*/
static int BotImport_PointContents(vec3_t point) {
	return SV_PointContents(point, -1);
}

/*
==================
BotImport_inPVS
==================
*/
static int BotImport_inPVS(vec3_t p1, vec3_t p2) {
	return SV_inPVS (p1, p2);
}

/*
==================
BotImport_BSPEntityData
==================
*/
static char *BotImport_BSPEntityData(void) {
	return CM_EntityString();
}

/*
==================
BotImport_BSPModelMinsMaxsOrigin
==================
*/
static void BotImport_BSPModelMinsMaxsOrigin(int modelnum, vec3_t angles, vec3_t outmins, vec3_t outmaxs, vec3_t origin) {
	clipHandle_t h;
	vec3_t mins, maxs;
	float max;
	int	i;

	h = CM_InlineModel(modelnum);
	CM_ModelBounds(h, mins, maxs);
	//if the model is rotated
	if ((angles[0] || angles[1] || angles[2])) {
		// expand for rotation

		max = RadiusFromBounds(mins, maxs);
		for (i = 0; i < 3; i++) {
			mins[i] = -max;
			maxs[i] = max;
		}
	}
	if (outmins) VectorCopy(mins, outmins);
	if (outmaxs) VectorCopy(maxs, outmaxs);
	if (origin) VectorClear(origin);
}

/*
==================
BotImport_GetMemory
==================
*/
static void *BotImport_GetMemory(int size) {
	void *ptr;

	ptr = Z_TagMalloc( size, TAG_BOTLIB );
	return ptr;
}

/*
==================
BotImport_FreeMemory
==================
*/
static void BotImport_FreeMemory(void *ptr) {
	Z_Free(ptr);
}

/*
=================
BotImport_HunkAlloc
=================
*/
static void *BotImport_HunkAlloc( int size ) {
	if( Hunk_CheckMark() ) {
		Com_Error( ERR_DROP, "SV_Bot_HunkAlloc: Alloc with marks already set" );
	}
	return Hunk_Alloc( size, h_high );
}

/*
==================
BotImport_DebugPolygonCreate
==================
*/
int BotImport_DebugPolygonCreate(int color, int numPoints, vec3_t *points) {
	bot_debugpoly_t *poly;
	int i;

	if (!debugpolygons || numPoints < 0 || numPoints > (int)ARRAY_LEN(debugpolygons->points))
		return 0;

	for (i = 1; i < bot_maxdebugpolys; i++) 	{
		if (!debugpolygons[i].inuse)
			break;
	}
	if (i >= bot_maxdebugpolys)
		return 0;
	poly = &debugpolygons[i];
	poly->inuse = qtrue;
	poly->color = color;
	poly->numPoints = numPoints;
	Com_Memcpy(poly->points, points, numPoints * sizeof(vec3_t));
	//
	return i;
}

/*
==================
BotImport_DebugPolygonShow
==================
*/
static void BotImport_DebugPolygonShow(int id, int color, int numPoints, vec3_t *points) {
	bot_debugpoly_t *poly;

	if (!debugpolygons) return;
	poly = &debugpolygons[id];
	poly->inuse = qtrue;
	poly->color = color;
	poly->numPoints = numPoints;
	Com_Memcpy(poly->points, points, numPoints * sizeof(vec3_t));
}

/*
==================
BotImport_DebugPolygonDelete
==================
*/
void BotImport_DebugPolygonDelete(int id)
{
	if (!debugpolygons || id < 0 || id >= bot_maxdebugpolys) return;
	debugpolygons[id].inuse = qfalse;
}

/*
==================
BotImport_DebugLineCreate
==================
*/
static int BotImport_DebugLineCreate(void) {
	vec3_t points[1];
	return BotImport_DebugPolygonCreate(0, 0, points);
}

/*
==================
BotImport_DebugLineDelete
==================
*/
static void BotImport_DebugLineDelete(int line) {
	BotImport_DebugPolygonDelete(line);
}

/*
==================
BotImport_DebugLineShow
==================
*/
static void BotImport_DebugLineShow(int line, vec3_t start, vec3_t end, int color) {
	vec3_t points[4], dir, cross, up = {0, 0, 1};
	float dot;

	VectorCopy(start, points[0]);
	VectorCopy(start, points[1]);
	//points[1][2] -= 2;
	VectorCopy(end, points[2]);
	//points[2][2] -= 2;
	VectorCopy(end, points[3]);


	VectorSubtract(end, start, dir);
	VectorNormalize(dir);
	dot = DotProduct(dir, up);
	if (dot > 0.99 || dot < -0.99) VectorSet(cross, 1, 0, 0);
	else CrossProduct(dir, up, cross);

	VectorNormalize(cross);

	VectorMA(points[0], 2, cross, points[0]);
	VectorMA(points[1], -2, cross, points[1]);
	VectorMA(points[2], -2, cross, points[2]);
	VectorMA(points[3], 2, cross, points[3]);

	BotImport_DebugPolygonShow(line, color, 4, points);
}

/*
==================
SV_BotClientCommand
==================
*/
static void BotClientCommand( int client, char *command ) {
	if ( client < 0 || client >= sv_maxclients->integer ) {
		return;
	}
	SV_ExecuteClientCommand( &svs.clients[client], command, qtrue );
}

/*
==================
SV_BotFrame
==================
*/
void SV_BotFrame( int time ) {
	if (!bot_enable) return;
	//NOTE: maybe the game is already shutdown
	if (!gvm) return;
	VM_Call( gvm, 1, BOTAI_START_FRAME, time );
}

/*
===============
SV_BotLibSetup
===============
*/
static int SV_BotLibSetup( void ) {
	if (!bot_enable) {
		return 0;
	}

	if ( !botlib_export ) {
		Com_Printf( S_COLOR_RED "Error: SV_BotLibSetup without SV_BotInitBotLib\n" );
		return -1;
	}

	botlib_export->BotLibVarSet( "basegame", com_basegame->string );

	return botlib_export->BotLibSetup();
}

/*
===============
SV_ShutdownBotLib

Called when either the entire server is being killed, or
it is changing to a different game directory.
===============
*/
static int SV_BotLibShutdown( void ) {

	if ( !botlib_export ) {
		return -1;
	}

	return botlib_export->BotLibShutdown();
}

/*
==================
SV_BotInitCvars
==================
*/
void SV_BotInitCvars(void) {

	Cvar_Get("bot_enable", "1", 0);						//enable the bot
#ifdef WOLF
	Cvar_Get( "bot_developer", "0", 0 );            //bot developer mode
	Cvar_Get( "bot_debug", "0", 0 );                //enable bot debugging
	Cvar_Get("bot_groundonly", "1", 0);					//only show ground faces of areas
	Cvar_Get("bot_reachability", "0", 0);				//show all reachabilities to other areas
	Cvar_Get( "bot_thinktime", "100", 0 );      //msec the bots thinks
#else
	Cvar_Get("bot_developer", "0", CVAR_CHEAT);			//bot developer mode
	Cvar_Get("bot_debug", "0", CVAR_CHEAT);				//enable bot debugging
	Cvar_Get("bot_maxdebugpolys", "2", 0);				//maximum number of debug polys
	Cvar_Get("bot_groundonly", "1", 0);					//only show ground faces of areas
	Cvar_Get("bot_reachability", "0", 0);				//show all reachabilities to other areas
	Cvar_Get("bot_visualizejumppads", "0", CVAR_CHEAT);	//show jumppads
	Cvar_Get("bot_forceclustering", "0", 0);			//force cluster calculations
	Cvar_Get("bot_forcereachability", "0", 0);			//force reachability calculations
	Cvar_Get("bot_forcewrite", "0", 0);					//force writing aas file
	Cvar_Get("bot_aasoptimize", "0", 0);				//no aas file optimisation
	Cvar_Get("bot_saveroutingcache", "0", 0);			//save routing cache
	Cvar_Get("bot_thinktime", "100", CVAR_CHEAT);		//msec the bots thinks
#endif
	Cvar_Get("bot_reloadcharacters", "0", 0);			//reload the bot characters each time
	Cvar_Get("bot_testichat", "0", 0);					//test ichats
	Cvar_Get("bot_testrchat", "0", 0);					//test rchats
#ifdef WOLF

	Cvar_Get("bot_fastchat", "0", 0);					//fast chatting bots
	Cvar_Get("bot_nochat", "0", 0);						//disable chats

	Cvar_Get("bot_grapple", "0", 0);					//enable grapple
	Cvar_Get("bot_rocketjump", "1", 0);					//enable rocket jumping

	Cvar_Get("bot_minplayers", "0", 0);					//minimum players in a team or the game
}

// Ridah, Cast AI
/*
===============
BotImport_AICast_VisibleFromPos
===============
*/
qboolean BotImport_AICast_VisibleFromPos(   vec3_t srcpos, int srcnum,
											vec3_t destpos, int destnum, qboolean updateVisPos ) {
	if ( VM_IsNative( gvm ) ) {
		return VM_Call( gvm, 5, WOLF_AICAST_VISIBLEFROMPOS, srcpos, srcnum, destpos, destnum, updateVisPos );
	} else {
		qboolean ret;
		unsigned gSrcPos;
		unsigned gDestPos;

		gSrcPos = VM_GetTempMemory( gvm, sizeof(vec3_t), srcpos );
		gDestPos = VM_GetTempMemory( gvm, sizeof(vec3_t), destpos );

		ret = VM_Call( gvm, 5, WOLF_AICAST_VISIBLEFROMPOS, gSrcPos, srcnum, gDestPos, destnum, updateVisPos );

		VM_FreeTempMemory( gvm, gDestPos, sizeof(vec3_t), destpos );
		VM_FreeTempMemory( gvm, gSrcPos, sizeof(vec3_t), srcpos );

		return ret;
	}
}

/*
===============
BotImport_AICast_CheckAttackAtPos
===============
*/
qboolean BotImport_AICast_CheckAttackAtPos( int entnum, int enemy, vec3_t pos, qboolean ducking, qboolean allowHitWorld ) {
	if ( VM_IsNative( gvm ) ) {
		return VM_Call( gvm, 5, WOLF_AICAST_CHECKATTACKATPOS, entnum, enemy, pos, ducking, allowHitWorld );
	} else {
		qboolean ret;
		unsigned gPos;

		gPos = VM_GetTempMemory( gvm, sizeof(vec3_t), pos );

		ret = VM_Call( gvm, 5, WOLF_AICAST_CHECKATTACKATPOS, entnum, enemy, gPos, ducking, allowHitWorld );

		VM_FreeTempMemory( gvm, gPos, sizeof(vec3_t), pos );

		return ret;
	}
#else
	Cvar_Get("bot_testsolid", "0", CVAR_CHEAT);			//test for solid areas
	Cvar_Get("bot_testclusters", "0", CVAR_CHEAT);		//test the AAS clusters
	Cvar_Get("bot_fastchat", "0", 0);					//fast chatting bots
	Cvar_Get("bot_nochat", "0", 0);						//disable chats
	Cvar_Get("bot_pause", "0", CVAR_CHEAT);				//pause the bots thinking
	Cvar_Get("bot_report", "0", CVAR_CHEAT);			//get a full report in ctf
	Cvar_Get("bot_grapple", "0", 0);					//enable grapple
	Cvar_Get("bot_rocketjump", "1", 0);					//enable rocket jumping
	Cvar_Get("bot_challenge", "0", 0);					//challenging bot
	Cvar_Get("bot_minplayers", "0", 0);					//minimum players in a team or the game
	Cvar_Get("bot_interbreedchar", "", CVAR_CHEAT);		//bot character used for interbreeding
	Cvar_Get("bot_interbreedbots", "10", CVAR_CHEAT);	//number of bots used for interbreeding
	Cvar_Get("bot_interbreedcycle", "20", CVAR_CHEAT);	//bot interbreeding cycle
	Cvar_Get("bot_interbreedwrite", "", CVAR_CHEAT);	//write interbreeded bots to this file
#endif
}

/*
==================
SV_BotFreeMemory
==================
*/
void SV_BotFreeMemory( void ) {
	if ( debugpolygons ) {
		Z_Free( debugpolygons );
	}
	debugpolygons = NULL;
}

/*
==================
SV_BotInitBotLib
==================
*/
void SV_BotInitBotLib(void) {
	botlib_import_t	botlib_import;

#ifdef WOLF
	Com_Printf( "Bypassing CD checks\n" );
#else
	if (debugpolygons) Z_Free(debugpolygons);
	bot_maxdebugpolys = Cvar_VariableIntegerValue("bot_maxdebugpolys");
	debugpolygons = Z_Malloc(sizeof(bot_debugpoly_t) * bot_maxdebugpolys);
#endif

	botlib_import.Print = BotImport_Print;
	botlib_import.Trace = BotImport_Trace;
	botlib_import.EntityTrace = BotImport_EntityTrace;
	botlib_import.PointContents = BotImport_PointContents;
	botlib_import.inPVS = BotImport_inPVS;
	botlib_import.BSPEntityData = BotImport_BSPEntityData;
	botlib_import.BSPModelMinsMaxsOrigin = BotImport_BSPModelMinsMaxsOrigin;
	botlib_import.BotClientCommand = BotClientCommand;

	//memory management
	botlib_import.GetMemory = BotImport_GetMemory;
	botlib_import.FreeMemory = BotImport_FreeMemory;
	botlib_import.AvailableMemory = Z_AvailableMemory;
	botlib_import.HunkAlloc = BotImport_HunkAlloc;

	// file system access
	botlib_import.FS_FOpenFile = FS_FOpenFileByMode;
	botlib_import.FS_Read = FS_Read;
	botlib_import.FS_Write = FS_Write;
	botlib_import.FS_FCloseFile = FS_FCloseFile;
	botlib_import.FS_Seek = FS_Seek;

	//debug lines
	botlib_import.DebugLineCreate = BotImport_DebugLineCreate;
	botlib_import.DebugLineDelete = BotImport_DebugLineDelete;
	botlib_import.DebugLineShow = BotImport_DebugLineShow;

	//debug polygons
	botlib_import.DebugPolygonCreate = BotImport_DebugPolygonCreate;
	botlib_import.DebugPolygonDelete = BotImport_DebugPolygonDelete;
#ifdef WOLF
	botlib_import.AICast_VisibleFromPos = BotImport_AICast_VisibleFromPos;
	botlib_import.AICast_CheckAttackAtPos = BotImport_AICast_CheckAttackAtPos;
#endif

	botlib_export = (botlib_export_t *)GetBotLibAPI( BOTLIB_API_VERSION, &botlib_import );
	assert(botlib_export); 	// somehow we end up with a zero import.
}


//
//  * * * BOT AI CODE IS BELOW THIS POINT * * *
//

/*
==================
SV_BotGetConsoleMessage
==================
*/
static int SV_BotGetConsoleMessage( int client, char *buf, int size )
{
	client_t	*cl;
	int			index;

	if ( client < 0 || client >= sv_maxclients->integer ) {
		return qfalse;
	}
	cl = &svs.clients[client];
	cl->lastPacketTime = svs.time;

	if ( cl->reliableAcknowledge == cl->reliableSequence ) {
		return qfalse;
	}

	cl->reliableAcknowledge++;
	index = cl->reliableAcknowledge & ( MAX_RELIABLE_COMMANDS - 1 );

#ifdef WOLF
	if ( !cl->reliableCommands || !cl->reliableCommands[index][0] ) {
#else
	if ( !cl->reliableCommands[index][0] ) {
#endif
		return qfalse;
	}

	Q_strncpyz( buf, cl->reliableCommands[index], size );
	return qtrue;
}

#if 0
/*
==================
EntityInPVS
==================
*/
int EntityInPVS( int client, int entityNum ) {
	client_t			*cl;
	clientSnapshot_t	*frame;
	int					i;

	cl = &svs.clients[client];
	frame = &cl->frames[cl->netchan.outgoingSequence & PACKET_MASK];
	for ( i = 0; i < frame->num_entities; i++ )	{
		if ( SV_SNAPSHOT_ENTITY( frame->first_entity + i )->number == entityNum ) {
			return qtrue;
		}
	}
	return qfalse;
}
#endif

/*
==================
SV_BotGetSnapshotEntity
==================
*/
static int SV_BotGetSnapshotEntity( int client, int sequence ) {
	client_t			*cl;
	clientSnapshot_t	*frame;

	if ( client < 0 || client >= sv_maxclients->integer ) {
		return -1;
	}
	cl = &svs.clients[client];
	frame = &cl->frames[cl->netchan.outgoingSequence & PACKET_MASK];
	if (sequence < 0 || sequence >= frame->num_entities) {
		return -1;
	}
	return SV_SNAPSHOT_ENTITY( frame->first_entity + sequence )->number;
}

/*
==================
SV_BotEnable
==================
*/
void SV_BotEnable( int enable ) {
	bot_enable = enable;
}

static int	FloatAsInt( float f ) {
	floatint_t fi;
	fi.f = f;
	return fi.i;
}

/*
==================
SV_BotSystemCall

The game's system calls that are its bots', from SV_GameSystemCalls
==================
*/
intptr_t SV_BotSystemCall( int trap, intptr_t *args ) {
	switch( trap ) {
	case BOTLIB_SETUP:
		return SV_BotLibSetup();
	case BOTLIB_SHUTDOWN:
		return SV_BotLibShutdown();
	case BOTLIB_LIBVAR_SET:
		return botlib_export->BotLibVarSet( VMR(1), VMR(2) );
	case BOTLIB_LIBVAR_GET:
		VM_CheckRange( args[2], args[3] < 1 ? -1 : args[3] );
		return botlib_export->BotLibVarGet( VMR(1), VMR(2), args[3] );

	case BOTLIB_PC_ADD_GLOBAL_DEFINE:
		return botlib_export->PC_AddGlobalDefine( VMR(1) );
	case BOTLIB_PC_LOAD_SOURCE:
		return botlib_export->PC_LoadSourceHandle( VMR(1) );
	case BOTLIB_PC_FREE_SOURCE:
		return botlib_export->PC_FreeSourceHandle( args[1] );
	case BOTLIB_PC_READ_TOKEN:
		return botlib_export->PC_ReadTokenHandle( args[1], VMR(2) );
	case BOTLIB_PC_SOURCE_FILE_AND_LINE:
		return botlib_export->PC_SourceFileAndLine( args[1], VMR(2), VMR(3) );
#ifndef WOLF
	case BOTLIB_WOP_AAS_BESTREACHABLEAREA:
		return botlib_export->aas.AAS_BestReachableArea( VMR(1), VMR(2), VMR(3), VMR(4) );
#endif

	case BOTLIB_START_FRAME:
		return botlib_export->BotLibStartFrame( VMF(1) );
	case BOTLIB_LOAD_MAP:
		return botlib_export->BotLibLoadMap( VMR(1) );
	case BOTLIB_UPDATENTITY:
		return botlib_export->BotLibUpdateEntity( args[1], VMA(2) );
	case BOTLIB_TEST:
		return botlib_export->Test( args[1], VMA(2), VMA(3), VMA(4) );

	case BOTLIB_GET_SNAPSHOT_ENTITY:
		return SV_BotGetSnapshotEntity( args[1], args[2] );
	case BOTLIB_GET_CONSOLE_MESSAGE:
		return SV_BotGetConsoleMessage( args[1], VMR(2), args[3] );
	case BOTLIB_USER_COMMAND:
		{
			int clientNum = args[1];

			if ( clientNum >= 0 && clientNum < sv_maxclients->integer ) {
				usercmd_t cmd;

#ifdef WOLF
				WOLF_UsercmdFromVM( &cmd, VMR(2) );
#else
				if ( com_stef ) {
					STEF_UsercmdFromVM( &cmd, VMR(2) );
				} else {
					Com_Memset( &cmd, 0, sizeof( cmd ) );
					Com_Memcpy( &cmd, VMR(2), GAME_USERCMD_SIZE );
				}
#endif
				SV_ClientThink( &svs.clients[clientNum], &cmd );
			}
		}
		return 0;

#ifndef WOLF
	case BOTLIB_AAS_BBOX_AREAS:
		VM_CheckArray( args[3], args[4], sizeof( int ) );
		return botlib_export->aas.AAS_BBoxAreas( VMR(1), VMR(2), VMR(3), args[4] );
	case BOTLIB_AAS_AREA_INFO:
		return botlib_export->aas.AAS_AreaInfo( args[1], VMA(2) );
	case BOTLIB_AAS_ALTERNATIVE_ROUTE_GOAL:
		VM_CheckArray( args[6], args[7], 24 );	/* aas_altroutegoal_t, which be_aas.h has */
		return botlib_export->aas.AAS_AlternativeRouteGoals( VMR(1), args[2], VMR(3), args[4], args[5], VMR(6), args[7], args[8] );
#endif
	case BOTLIB_AAS_ENTITY_INFO:
		botlib_export->aas.AAS_EntityInfo( args[1], VMR(2) );
		return 0;

	case BOTLIB_AAS_INITIALIZED:
		return botlib_export->aas.AAS_Initialized();
	case BOTLIB_AAS_PRESENCE_TYPE_BOUNDING_BOX:
		botlib_export->aas.AAS_PresenceTypeBoundingBox( args[1], VMR(2), VMR(3) );
		return 0;
	case BOTLIB_AAS_TIME:
		return FloatAsInt( botlib_export->aas.AAS_Time() );
#ifdef WOLF
	case WOLF_BOTLIB_AAS_SETCURRENTWORLD:
		botlib_export->aas.AAS_SetCurrentWorld( args[1] );
		return 0;
#endif

	case BOTLIB_AAS_POINT_AREA_NUM:
		return botlib_export->aas.AAS_PointAreaNum( VMR(1) );
#ifndef WOLF
	case BOTLIB_AAS_POINT_REACHABILITY_AREA_INDEX:
		return botlib_export->aas.AAS_PointReachabilityAreaIndex( VMA(1) );
#endif
	case BOTLIB_AAS_TRACE_AREAS:
		VM_CheckArray( args[3], args[5], sizeof( int ) );
		if ( args[4] )
			VM_CheckArray( args[4], args[5], sizeof( vec3_t ) );
		return botlib_export->aas.AAS_TraceAreas( VMR(1), VMR(2), VMR(3), VMA(4), args[5] );

	case BOTLIB_AAS_POINT_CONTENTS:
		return botlib_export->aas.AAS_PointContents( VMR(1) );
	case BOTLIB_AAS_NEXT_BSP_ENTITY:
		return botlib_export->aas.AAS_NextBSPEntity( args[1] );
	case BOTLIB_AAS_VALUE_FOR_BSP_EPAIR_KEY:
		VM_CheckRange( args[3], args[4] < 1 ? -1 : args[4] );
		return botlib_export->aas.AAS_ValueForBSPEpairKey( args[1], VMR(2), VMR(3), args[4] );
	case BOTLIB_AAS_VECTOR_FOR_BSP_EPAIR_KEY:
		return botlib_export->aas.AAS_VectorForBSPEpairKey( args[1], VMR(2), VMR(3) );
	case BOTLIB_AAS_FLOAT_FOR_BSP_EPAIR_KEY:
		return botlib_export->aas.AAS_FloatForBSPEpairKey( args[1], VMR(2), VMR(3) );
	case BOTLIB_AAS_INT_FOR_BSP_EPAIR_KEY:
		return botlib_export->aas.AAS_IntForBSPEpairKey( args[1], VMR(2), VMR(3) );

	case BOTLIB_AAS_AREA_REACHABILITY:
		return botlib_export->aas.AAS_AreaReachability( args[1] );

	case BOTLIB_AAS_AREA_TRAVEL_TIME_TO_GOAL_AREA:
		return botlib_export->aas.AAS_AreaTravelTimeToGoalArea( args[1], VMR(2), args[3], args[4] );
#ifndef WOLF
	case BOTLIB_AAS_ENABLE_ROUTING_AREA:
		return botlib_export->aas.AAS_EnableRoutingArea( args[1], args[2] );
	case BOTLIB_AAS_PREDICT_ROUTE:
		return botlib_export->aas.AAS_PredictRoute( VMR(1), args[2], VMR(3), args[4], args[5], args[6], args[7], args[8], args[9], args[10], args[11] );
#endif

	case BOTLIB_AAS_SWIMMING:
		return botlib_export->aas.AAS_Swimming( VMR(1) );
	case BOTLIB_AAS_PREDICT_CLIENT_MOVEMENT:
		return botlib_export->aas.AAS_PredictClientMovement( VMR(1), args[2], VMR(3), args[4], args[5],
			VMR(6), VMR(7), args[8], args[9], VMF(10), args[11], args[12], args[13] );
#ifdef WOLF
	case WOLF_BOTLIB_AAS_RT_SHOWROUTE:
		// drew the table of routes
		return 0;

	case WOLF_BOTLIB_AAS_RT_GETHIDEPOS:
		return botlib_export->aas.AAS_RT_GetHidePos( VMR( 1 ), args[2], args[3], VMR( 4 ), args[5], args[6], VMR( 7 ) );

	case WOLF_BOTLIB_AAS_FINDATTACKSPOTWITHINRANGE:
		return botlib_export->aas.AAS_FindAttackSpotWithinRange( args[1], args[2], args[3], VMF( 4 ), args[5], VMR( 6 ) );

	case WOLF_BOTLIB_AAS_GETROUTEFIRSTVISPOS:
		return botlib_export->aas.AAS_GetRouteFirstVisPos( VMR( 1 ), VMR( 2 ), args[3], VMR( 4 ) );

	case WOLF_BOTLIB_AAS_SETAASBLOCKINGENTITY:
		botlib_export->aas.AAS_SetAASBlockingEntity( VMR( 1 ), VMR( 2 ), args[3] );
		return 0;
#endif

	case BOTLIB_EA_SAY:
		botlib_export->ea.EA_Say( args[1], VMR(2) );
		return 0;
	case BOTLIB_EA_SAY_TEAM:
		botlib_export->ea.EA_SayTeam( args[1], VMR(2) );
		return 0;
#ifdef WOLF
	case WOLF_BOTLIB_EA_USE_ITEM:
		botlib_export->ea.EA_UseItem( args[1], VMR( 2 ) );
		return 0;

	case WOLF_BOTLIB_EA_DROP_ITEM:
		botlib_export->ea.EA_DropItem( args[1], VMR( 2 ) );
		return 0;
	case WOLF_BOTLIB_EA_USE_INV:
		botlib_export->ea.EA_UseInv( args[1], VMR( 2 ) );
		return 0;
	case WOLF_BOTLIB_EA_DROP_INV:
		botlib_export->ea.EA_DropInv( args[1], VMR( 2 ) );
		return 0;
	case BOTLIB_EA_GESTURE:
		botlib_export->ea.EA_Gesture( args[1] );
		return 0;
#endif
	case BOTLIB_EA_COMMAND:
		botlib_export->ea.EA_Command( args[1], VMR(2) );
		return 0;

#ifdef WOLF
	case BOTLIB_EA_SELECT_WEAPON:
		botlib_export->ea.EA_SelectWeapon( args[1], args[2] );
#else
	case BOTLIB_EA_ACTION:
		botlib_export->ea.EA_Action( args[1], args[2] );
		return 0;
	case BOTLIB_EA_GESTURE:
		botlib_export->ea.EA_Gesture( args[1] );
#endif
		return 0;
	case BOTLIB_EA_TALK:
		botlib_export->ea.EA_Talk( args[1] );
		return 0;
	case BOTLIB_EA_ATTACK:
		botlib_export->ea.EA_Attack( args[1] );
		return 0;
#ifdef WOLF
	case WOLF_BOTLIB_EA_RELOAD:
		botlib_export->ea.EA_Reload( args[1] );
		return 0;
#endif
	case BOTLIB_EA_USE:
		botlib_export->ea.EA_Use( args[1] );
		return 0;
	case BOTLIB_EA_RESPAWN:
		botlib_export->ea.EA_Respawn( args[1] );
		return 0;
#ifdef WOLF
	case BOTLIB_EA_JUMP:
		botlib_export->ea.EA_Jump( args[1] );
		return 0;
	case BOTLIB_EA_DELAYED_JUMP:
		botlib_export->ea.EA_DelayedJump( args[1] );
		return 0;
#endif
	case BOTLIB_EA_CROUCH:
		botlib_export->ea.EA_Crouch( args[1] );
		return 0;
	case BOTLIB_EA_MOVE_UP:
		botlib_export->ea.EA_MoveUp( args[1] );
		return 0;
	case BOTLIB_EA_MOVE_DOWN:
		botlib_export->ea.EA_MoveDown( args[1] );
		return 0;
	case BOTLIB_EA_MOVE_FORWARD:
		botlib_export->ea.EA_MoveForward( args[1] );
		return 0;
	case BOTLIB_EA_MOVE_BACK:
		botlib_export->ea.EA_MoveBack( args[1] );
		return 0;
	case BOTLIB_EA_MOVE_LEFT:
		botlib_export->ea.EA_MoveLeft( args[1] );
		return 0;
	case BOTLIB_EA_MOVE_RIGHT:
		botlib_export->ea.EA_MoveRight( args[1] );
		return 0;

#ifndef WOLF
	case BOTLIB_EA_SELECT_WEAPON:
		botlib_export->ea.EA_SelectWeapon( args[1], args[2] );
		return 0;
	case BOTLIB_EA_JUMP:
		botlib_export->ea.EA_Jump( args[1] );
		return 0;
	case BOTLIB_EA_DELAYED_JUMP:
		botlib_export->ea.EA_DelayedJump( args[1] );
		return 0;
#endif
	case BOTLIB_EA_MOVE:
		botlib_export->ea.EA_Move( args[1], VMR(2), VMF(3) );
		return 0;
	case BOTLIB_EA_VIEW:
		botlib_export->ea.EA_View( args[1], VMR(2) );
		return 0;

	case BOTLIB_EA_END_REGULAR:
		botlib_export->ea.EA_EndRegular( args[1], VMF(2) );
		return 0;
	case BOTLIB_EA_GET_INPUT:
		botlib_export->ea.EA_GetInput( args[1], VMF(2), VMR(3) );
		if ( com_stef ) {
			bot_input_t *input = VMR(3);

			input->actionflags = STEF_BotActions( input->actionflags );
		}
		return 0;
	case BOTLIB_EA_RESET_INPUT:
#ifdef WOLF
		botlib_export->ea.EA_ResetInput( args[1], VMR( 2 ) );
#else
		botlib_export->ea.EA_ResetInput( args[1] );
#endif
		return 0;

#ifdef WOLF
	// The bots of Quake III's deathmatch are in Wolfenstein's game code as well,
	// but nothing has files for them, and the library was never set up for their
	// characters, chats, goals and weapons. A soldier has a goal state all the
	// same, which it does nothing with.
	case BOTLIB_AI_ALLOC_GOAL_STATE:
		return args[1] + 1;
	case BOTLIB_AI_LOAD_CHARACTER:
	case BOTLIB_AI_FREE_CHARACTER:
	case BOTLIB_AI_CHARACTERISTIC_FLOAT:
	case BOTLIB_AI_CHARACTERISTIC_BFLOAT:
	case BOTLIB_AI_CHARACTERISTIC_INTEGER:
	case BOTLIB_AI_CHARACTERISTIC_BINTEGER:
	case BOTLIB_AI_CHARACTERISTIC_STRING:
	case BOTLIB_AI_ALLOC_CHAT_STATE:
	case BOTLIB_AI_FREE_CHAT_STATE:
	case BOTLIB_AI_QUEUE_CONSOLE_MESSAGE:
	case BOTLIB_AI_REMOVE_CONSOLE_MESSAGE:
	case BOTLIB_AI_NEXT_CONSOLE_MESSAGE:
	case BOTLIB_AI_NUM_CONSOLE_MESSAGE:
	case BOTLIB_AI_INITIAL_CHAT:
	case BOTLIB_AI_NUM_INITIAL_CHATS:
	case BOTLIB_AI_REPLY_CHAT:
	case BOTLIB_AI_CHAT_LENGTH:
	case BOTLIB_AI_ENTER_CHAT:
	case BOTLIB_AI_GET_CHAT_MESSAGE:
	case BOTLIB_AI_STRING_CONTAINS:
	case BOTLIB_AI_FIND_MATCH:
	case BOTLIB_AI_MATCH_VARIABLE:
	case BOTLIB_AI_UNIFY_WHITE_SPACES:
	case BOTLIB_AI_REPLACE_SYNONYMS:
	case BOTLIB_AI_LOAD_CHAT_FILE:
	case BOTLIB_AI_SET_CHAT_GENDER:
	case BOTLIB_AI_SET_CHAT_NAME:
	case BOTLIB_AI_RESET_GOAL_STATE:
	case BOTLIB_AI_RESET_AVOID_GOALS:
	case BOTLIB_AI_REMOVE_FROM_AVOID_GOALS:
	case BOTLIB_AI_PUSH_GOAL:
	case BOTLIB_AI_POP_GOAL:
	case BOTLIB_AI_EMPTY_GOAL_STACK:
	case BOTLIB_AI_DUMP_AVOID_GOALS:
	case BOTLIB_AI_DUMP_GOAL_STACK:
	case BOTLIB_AI_GOAL_NAME:
	case BOTLIB_AI_GET_TOP_GOAL:
	case BOTLIB_AI_GET_SECOND_GOAL:
	case BOTLIB_AI_CHOOSE_LTG_ITEM:
	case BOTLIB_AI_CHOOSE_NBG_ITEM:
	case BOTLIB_AI_TOUCHING_GOAL:
	case BOTLIB_AI_ITEM_GOAL_IN_VIS_BUT_NOT_VISIBLE:
	case BOTLIB_AI_GET_LEVEL_ITEM_GOAL:
	case BOTLIB_AI_GET_NEXT_CAMP_SPOT_GOAL:
	case BOTLIB_AI_GET_MAP_LOCATION_GOAL:
	case BOTLIB_AI_AVOID_GOAL_TIME:
	case BOTLIB_AI_INIT_LEVEL_ITEMS:
	case BOTLIB_AI_UPDATE_ENTITY_ITEMS:
	case BOTLIB_AI_LOAD_ITEM_WEIGHTS:
	case BOTLIB_AI_FREE_ITEM_WEIGHTS:
	case BOTLIB_AI_INTERBREED_GOAL_FUZZY_LOGIC:
	case BOTLIB_AI_SAVE_GOAL_FUZZY_LOGIC:
	case BOTLIB_AI_MUTATE_GOAL_FUZZY_LOGIC:
	case BOTLIB_AI_FREE_GOAL_STATE:
	case BOTLIB_AI_CHOOSE_BEST_FIGHT_WEAPON:
	case BOTLIB_AI_GET_WEAPON_INFO:
	case BOTLIB_AI_LOAD_WEAPON_WEIGHTS:
	case BOTLIB_AI_ALLOC_WEAPON_STATE:
	case BOTLIB_AI_FREE_WEAPON_STATE:
	case BOTLIB_AI_RESET_WEAPON_STATE:
	case BOTLIB_AI_GENETIC_PARENTS_AND_CHILD_SELECTION:
		return 0;
#else
	case BOTLIB_AI_LOAD_CHARACTER:
		// Elite Force's game has the skill as an integer
		return botlib_export->ai.BotLoadCharacter( VMR(1), com_stef ? (float)args[2] : VMF(2) );
	case BOTLIB_AI_FREE_CHARACTER:
		botlib_export->ai.BotFreeCharacter( args[1] );
		return 0;
	case BOTLIB_AI_CHARACTERISTIC_FLOAT:
		return FloatAsInt( botlib_export->ai.Characteristic_Float( args[1], args[2] ) );
	case BOTLIB_AI_CHARACTERISTIC_BFLOAT:
		return FloatAsInt( botlib_export->ai.Characteristic_BFloat( args[1], args[2], VMF(3), VMF(4) ) );
	case BOTLIB_AI_CHARACTERISTIC_INTEGER:
		return botlib_export->ai.Characteristic_Integer( args[1], args[2] );
	case BOTLIB_AI_CHARACTERISTIC_BINTEGER:
		return botlib_export->ai.Characteristic_BInteger( args[1], args[2], args[3], args[4] );
	case BOTLIB_AI_CHARACTERISTIC_STRING:
		VM_CheckRange( args[3], args[4] < 1 ? -1 : args[4] );
		botlib_export->ai.Characteristic_String( args[1], args[2], VMR(3), args[4] );
		return 0;

	case BOTLIB_AI_ALLOC_CHAT_STATE:
		return botlib_export->ai.BotAllocChatState();
	case BOTLIB_AI_FREE_CHAT_STATE:
		botlib_export->ai.BotFreeChatState( args[1] );
		return 0;
	case BOTLIB_AI_QUEUE_CONSOLE_MESSAGE:
		botlib_export->ai.BotQueueConsoleMessage( args[1], args[2], VMR(3) );
		return 0;
	case BOTLIB_AI_REMOVE_CONSOLE_MESSAGE:
		botlib_export->ai.BotRemoveConsoleMessage( args[1], args[2] );
		return 0;
	case BOTLIB_AI_NEXT_CONSOLE_MESSAGE:
		{
			/* VM memory is only 4-byte aligned and the VM's struct has 4-byte
			 * pointers: fill a native one and copy the fields both share. */
			bot_consolemessage_t cm;
			int ret = botlib_export->ai.BotNextConsoleMessage( args[1], &cm );

			if ( ret ) {
				Com_Memcpy( VMR(2), &cm, offsetof( bot_consolemessage_t, prev ) );
			}
			return ret;
		}
	case BOTLIB_AI_NUM_CONSOLE_MESSAGE:
		return botlib_export->ai.BotNumConsoleMessages( args[1] );
	case BOTLIB_AI_INITIAL_CHAT:
		botlib_export->ai.BotInitialChat( args[1], VMR(2), args[3], VMA(4), VMA(5), VMA(6), VMA(7), VMA(8), VMA(9), VMA(10), VMA(11) );
		return 0;
	case BOTLIB_AI_NUM_INITIAL_CHATS:
		return botlib_export->ai.BotNumInitialChats( args[1], VMR(2) );
	case BOTLIB_AI_REPLY_CHAT:
		return botlib_export->ai.BotReplyChat( args[1], VMR(2), args[3], args[4], VMA(5), VMA(6), VMA(7), VMA(8), VMA(9), VMA(10), VMA(11), VMA(12) );
	case BOTLIB_AI_CHAT_LENGTH:
		return botlib_export->ai.BotChatLength( args[1] );
	case BOTLIB_AI_ENTER_CHAT:
		// Elite Force's bot library is not told whose chat state it is
		// before now
		if ( com_stef ) {
			botlib_export->ai.BotSetChatClient( args[1], args[2] );
		}
		botlib_export->ai.BotEnterChat( args[1], args[2], args[3] );
		return 0;
	case BOTLIB_AI_GET_CHAT_MESSAGE:
		VM_CheckRange( args[2], args[3] < 1 ? -1 : args[3] );
		botlib_export->ai.BotGetChatMessage( args[1], VMR(2), args[3] );
		return 0;
	case BOTLIB_AI_STRING_CONTAINS:
		return botlib_export->ai.StringContains( VMA(1), VMA(2), args[3] );
	case BOTLIB_AI_FIND_MATCH:
		return botlib_export->ai.BotFindMatch( VMR(1), VMR(2), args[3] );
	case BOTLIB_AI_MATCH_VARIABLE:
		VM_CheckRange( args[3], args[4] < 1 ? -1 : args[4] );
		botlib_export->ai.BotMatchVariable( VMR(1), args[2], VMR(3), args[4] );
		return 0;
	case BOTLIB_AI_UNIFY_WHITE_SPACES:
		botlib_export->ai.UnifyWhiteSpaces( VMR(1) );
		return 0;
	case BOTLIB_AI_REPLACE_SYNONYMS:
		botlib_export->ai.BotReplaceSynonyms( VMR(1), args[2] );
		return 0;
	case BOTLIB_AI_LOAD_CHAT_FILE:
		return botlib_export->ai.BotLoadChatFile( args[1], VMR(2), VMR(3) );
	case BOTLIB_AI_SET_CHAT_GENDER:
		botlib_export->ai.BotSetChatGender( args[1], args[2] );
		return 0;
	case BOTLIB_AI_SET_CHAT_NAME:
		botlib_export->ai.BotSetChatName( args[1], VMR(2), com_stef ? -1 : args[3] );
		return 0;

	case BOTLIB_AI_RESET_GOAL_STATE:
		botlib_export->ai.BotResetGoalState( args[1] );
		return 0;
	case BOTLIB_AI_RESET_AVOID_GOALS:
		botlib_export->ai.BotResetAvoidGoals( args[1] );
		return 0;
	case BOTLIB_AI_REMOVE_FROM_AVOID_GOALS:
		botlib_export->ai.BotRemoveFromAvoidGoals( args[1], args[2] );
		return 0;
	case BOTLIB_AI_PUSH_GOAL:
		botlib_export->ai.BotPushGoal( args[1], VMR(2) );
		return 0;
	case BOTLIB_AI_POP_GOAL:
		botlib_export->ai.BotPopGoal( args[1] );
		return 0;
	case BOTLIB_AI_EMPTY_GOAL_STACK:
		botlib_export->ai.BotEmptyGoalStack( args[1] );
		return 0;
	case BOTLIB_AI_DUMP_AVOID_GOALS:
		botlib_export->ai.BotDumpAvoidGoals( args[1] );
		return 0;
	case BOTLIB_AI_DUMP_GOAL_STACK:
		botlib_export->ai.BotDumpGoalStack( args[1] );
		return 0;
	case BOTLIB_AI_GOAL_NAME:
		VM_CheckRange( args[2], args[3] < 1 ? -1 : args[3] );
		botlib_export->ai.BotGoalName( args[1], VMR(2), args[3] );
		return 0;
	case BOTLIB_AI_GET_TOP_GOAL:
		return botlib_export->ai.BotGetTopGoal( args[1], VMR(2) );
	case BOTLIB_AI_GET_SECOND_GOAL:
		return botlib_export->ai.BotGetSecondGoal( args[1], VMR(2) );
	case BOTLIB_AI_CHOOSE_LTG_ITEM:
		return botlib_export->ai.BotChooseLTGItem( args[1], VMR(2), VMR(3), args[4], com_stef ? args[5] : qfalse );
	case BOTLIB_AI_CHOOSE_NBG_ITEM:
		return botlib_export->ai.BotChooseNBGItem( args[1], VMR(2), VMR(3), args[4], VMA(5), VMF(6),
			com_stef ? args[7] : qfalse );
	case BOTLIB_AI_TOUCHING_GOAL:
		return botlib_export->ai.BotTouchingGoal( VMR(1), VMR(2) );
	case BOTLIB_AI_ITEM_GOAL_IN_VIS_BUT_NOT_VISIBLE:
		return botlib_export->ai.BotItemGoalInVisButNotVisible( args[1], VMR(2), VMR(3), VMR(4) );
	case BOTLIB_AI_GET_LEVEL_ITEM_GOAL:
		return botlib_export->ai.BotGetLevelItemGoal( args[1], VMR(2), VMR(3) );
	case BOTLIB_AI_GET_NEXT_CAMP_SPOT_GOAL:
		return botlib_export->ai.BotGetNextCampSpotGoal( args[1], VMR(2) );
	case BOTLIB_AI_GET_MAP_LOCATION_GOAL:
		return botlib_export->ai.BotGetMapLocationGoal( VMR(1), VMR(2) );
	case BOTLIB_AI_AVOID_GOAL_TIME:
		return FloatAsInt( botlib_export->ai.BotAvoidGoalTime( args[1], args[2] ) );
	case BOTLIB_AI_SET_AVOID_GOAL_TIME:
		botlib_export->ai.BotSetAvoidGoalTime( args[1], args[2], VMF(3));
		return 0;
	case BOTLIB_AI_INIT_LEVEL_ITEMS:
		botlib_export->ai.BotInitLevelItems();
		return 0;
	case BOTLIB_AI_UPDATE_ENTITY_ITEMS:
		botlib_export->ai.BotUpdateEntityItems();
		return 0;
	case BOTLIB_AI_LOAD_ITEM_WEIGHTS:
		return botlib_export->ai.BotLoadItemWeights( args[1], VMR(2) );
	case BOTLIB_AI_FREE_ITEM_WEIGHTS:
		botlib_export->ai.BotFreeItemWeights( args[1] );
		return 0;
	case BOTLIB_AI_INTERBREED_GOAL_FUZZY_LOGIC:
		botlib_export->ai.BotInterbreedGoalFuzzyLogic( args[1], args[2], args[3] );
		return 0;
	case BOTLIB_AI_SAVE_GOAL_FUZZY_LOGIC:
		botlib_export->ai.BotSaveGoalFuzzyLogic( args[1], VMR(2) );
		return 0;
	case BOTLIB_AI_MUTATE_GOAL_FUZZY_LOGIC:
		botlib_export->ai.BotMutateGoalFuzzyLogic( args[1], VMF(2) );
		return 0;
	case BOTLIB_AI_ALLOC_GOAL_STATE:
		return botlib_export->ai.BotAllocGoalState( args[1] );
	case BOTLIB_AI_FREE_GOAL_STATE:
		botlib_export->ai.BotFreeGoalState( args[1] );
		return 0;
#endif

	case BOTLIB_AI_RESET_MOVE_STATE:
		botlib_export->ai.BotResetMoveState( args[1] );
		return 0;
#ifndef WOLF
	case BOTLIB_AI_ADD_AVOID_SPOT:
		botlib_export->ai.BotAddAvoidSpot( args[1], VMR(2), VMF(3), args[4] );
		return 0;
#endif
	case BOTLIB_AI_MOVE_TO_GOAL:
		botlib_export->ai.BotMoveToGoal( VMR(1), args[2], VMA(3), args[4] );
		return 0;
	case BOTLIB_AI_MOVE_IN_DIRECTION:
		return botlib_export->ai.BotMoveInDirection( args[1], VMR(2), VMF(3), args[4] );
	case BOTLIB_AI_RESET_AVOID_REACH:
		botlib_export->ai.BotResetAvoidReach( args[1] );
		return 0;
	case BOTLIB_AI_RESET_LAST_AVOID_REACH:
		botlib_export->ai.BotResetLastAvoidReach( args[1] );
		return 0;
	case BOTLIB_AI_REACHABILITY_AREA:
		return botlib_export->ai.BotReachabilityArea( VMR(1), args[2] );
	case BOTLIB_AI_MOVEMENT_VIEW_TARGET:
		return botlib_export->ai.BotMovementViewTarget( args[1], VMA(2), args[3], VMF(4), VMR(5) );
	case BOTLIB_AI_PREDICT_VISIBLE_POSITION:
		return botlib_export->ai.BotPredictVisiblePosition( VMR(1), args[2], VMA(3), args[4], VMR(5) );
	case BOTLIB_AI_ALLOC_MOVE_STATE:
		return botlib_export->ai.BotAllocMoveState();
	case BOTLIB_AI_FREE_MOVE_STATE:
		botlib_export->ai.BotFreeMoveState( args[1] );
		return 0;
	case BOTLIB_AI_INIT_MOVE_STATE:
		botlib_export->ai.BotInitMoveState( args[1], VMR(2) );
		return 0;
#ifdef WOLF
	case WOLF_BOTLIB_AI_INIT_AVOID_REACH:
		botlib_export->ai.BotInitAvoidReach( args[1] );
		return 0;
#endif

#ifndef WOLF
	case BOTLIB_AI_CHOOSE_BEST_FIGHT_WEAPON:
		return botlib_export->ai.BotChooseBestFightWeapon( args[1], VMR(2) );
	case BOTLIB_AI_GET_WEAPON_INFO:
		botlib_export->ai.BotGetWeaponInfo( args[1], args[2], VMR(3) );
		return 0;
	case BOTLIB_AI_LOAD_WEAPON_WEIGHTS:
		return botlib_export->ai.BotLoadWeaponWeights( args[1], VMR(2) );
	case BOTLIB_AI_ALLOC_WEAPON_STATE:
		return botlib_export->ai.BotAllocWeaponState();
	case BOTLIB_AI_FREE_WEAPON_STATE:
		botlib_export->ai.BotFreeWeaponState( args[1] );
		return 0;
	case BOTLIB_AI_RESET_WEAPON_STATE:
		botlib_export->ai.BotResetWeaponState( args[1] );
		return 0;

	case BOTLIB_AI_GENETIC_PARENTS_AND_CHILD_SELECTION:
		return botlib_export->ai.GeneticParentsAndChildSelection(args[1], VMR(2), VMR(3), VMR(4), VMR(5));

	// Elite Force
	case STEF_BOTLIB_EA_USE_ITEM:
		botlib_export->ea.EA_Command( args[1], va( "use %s", (const char *)VMR(2) ) );
		return 0;
	case STEF_BOTLIB_EA_DROP_ITEM:
		botlib_export->ea.EA_Command( args[1], va( "drop %s", (const char *)VMR(2) ) );
		return 0;
	case STEF_BOTLIB_EA_USE_INV:
		botlib_export->ea.EA_Command( args[1], va( "invuse %s", (const char *)VMR(2) ) );
		return 0;
	case STEF_BOTLIB_EA_DROP_INV:
		botlib_export->ea.EA_Command( args[1], va( "invdrop %s", (const char *)VMR(2) ) );
		return 0;
	case STEF_BOTLIB_EA_ALT_ATTACK:
		botlib_export->ea.EA_Action( args[1], ACTION_ALT_ATTACK );
		return 0;
#endif

	default:
		Com_Error( ERR_DROP, "Bad game system trap: %ld", (long int) args[0] );
	}
	return 0;
}

/*
==================
SV_BotSaveRegions

What the bot library adds to a savestate
==================
*/
#ifndef WOLF
SS_REGIONS( SS_AiChar );
SS_REGIONS( SS_AiChat );
SS_REGIONS( SS_AiGoal );
SS_REGIONS( SS_AiWeap );
SS_REGIONS( SS_AiWeight );
#endif
SS_REGIONS( SS_AasMain );
SS_REGIONS( SS_AasMove );
SS_REGIONS( SS_AasRoute );
SS_REGIONS( SS_AasRoutealt );
SS_REGIONS( SS_AiMove );
SS_REGIONS( SS_Ea );
SS_REGIONS( SS_BotInterface );

static SS_REGIONS( SV_BotSaveRegions ) {
	static void ( * const regions[] )( ssVisit_t visit, void *ctx ) = {
#ifndef WOLF
		SS_AiChar, SS_AiChat, SS_AiGoal, SS_AiWeap, SS_AiWeight,
#endif
		SS_AasMain, SS_AasMove, SS_AasRoute, SS_AasRoutealt,
		SS_AiMove, SS_Ea, SS_BotInterface
	};
	int		i;

	for ( i = 0 ; i < ARRAY_LEN( regions ) ; i++ ) {
		regions[i]( visit, ctx );
	}
}

/* what the game has only numbers of: sv_state.c */
static void SV_BotKeepStates( ssStream_t *s, qboolean load ) {
#ifndef WOLF
	BotKeepCharacters( s, load );
	BotKeepChatStates( s, load );
	BotKeepGoalStates( s, load );
	BotKeepWeaponStates( s, load );
#endif
	BotKeepMoveStates( s, load );
	AAS_KeepBlockedAreas( s, load );
}

void AAS_StaticRegions( ssVisit_t visit, void *ctx );

extern const svBots_t	sv_bots;	// Wolfenstein's: wolf_sv_bots, wolf/names.h
const svBots_t	sv_bots = {
	SV_BotAllocateClient,
	SV_BotFreeClient,
	SV_BotFrame,
	SV_BotEnable,
	SV_BotInitCvars,
	SV_BotInitBotLib,
	SV_BotFreeMemory,
	SV_BotSystemCall,
	BotImport_DebugPolygonCreate,
	BotImport_DebugPolygonDelete,
	BotDrawDebugPolygons,
	SV_BotSaveRegions,
	AAS_StaticRegions,
	SV_BotKeepStates,
	&botimport,
	&botlibglobals.time
};
