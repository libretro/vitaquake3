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
// sv_game.c -- interface to the game dll

#include "server.h"


int		sv_gameShared;	// server.h

// these functions must be used instead of pointer arithmetic, because
// the game allocates gentities with private information after the server shared part
int	SV_NumForGentity( sharedEntity_t *ent ) {
	int		num;

	num = ( (byte *)ent - (byte *)sv.gentities ) / sv.gentitySize;

	return num;
}

sharedEntity_t *SV_GentityNum( int num ) {
	sharedEntity_t *ent;

	ent = (sharedEntity_t *)((byte *)sv.gentities + sv.gentitySize*(num));

	return ent;
}

// for reading only, and only until the next call
playerState_t *SV_GameClientNum( int num ) {
	playerState_t	*ps;

	ps = (playerState_t *)((byte *)sv.gameClients + sv.gameClientSize*(num));

	if ( com_stef ) {
		static playerState_t converted;

		STEF_PlayerStateFromVM( &converted, (const stefPlayerState_t *)ps );
		return &converted;
	}

	return ps;
}

void SV_SetGameClientPing( int num, int ping ) {
	byte	*ps = (byte *)sv.gameClients + sv.gameClientSize*(num);

	if ( com_stef ) {
		( (stefPlayerState_t *)ps )->ping = ping;
	} else {
		GAME_PS( (playerState_t *)ps, ping ) = ping;
	}
}

// Elite Force's game has something else after its shorter entityState_t
void SV_CopyEntityState( entityState_t *to, const sharedEntity_t *from ) {
	Com_Memcpy( to, &from->s, com_stef ? offsetof( entityState_t, wolfRoom ) : GAME_ENTITYSTATE_SIZE );
	if ( com_stef ) {
		to->generic1 = 0;
	}
}

svEntity_t	*SV_SvEntityForGentity( sharedEntity_t *gEnt ) {
	if ( !gEnt || gEnt->s.number < 0 || gEnt->s.number >= MAX_GENTITIES ) {
		Com_Error( ERR_DROP, "SV_SvEntityForGentity: bad gEnt" );
	}
	return &sv.svEntities[ gEnt->s.number ];
}

sharedEntity_t *SV_GEntityForSvEntity( svEntity_t *svEnt ) {
	int		num;

	num = svEnt - sv.svEntities;
	return SV_GentityNum( num );
}

/*
===============
SV_GameSendServerCommand

Sends a command string to a client
===============
*/
void SV_GameSendServerCommand( int clientNum, const char *text ) {
	if ( com_wolf ) {
		SV_StateCommand( text );
	}
	if ( clientNum == -1 ) {
		SV_SendServerCommand( NULL, "%s", text );
	} else {
		if ( clientNum < 0 || clientNum >= sv_maxclients->integer ) {
			return;
		}
		SV_SendServerCommand( svs.clients + clientNum, "%s", text );	
	}
}


/*
===============
SV_GameDropClient

Disconnects the client with a message
===============
*/
void SV_GameDropClient( int clientNum, const char *reason ) {
	if ( clientNum < 0 || clientNum >= sv_maxclients->integer ) {
		return;
	}
	SV_DropClient( svs.clients + clientNum, reason );	
}


/*
=================
SV_SetBrushModel

sets mins and maxs for inline bmodels
=================
*/
void SV_SetBrushModel( sharedEntity_t *ent, const char *name ) {
	clipHandle_t	h;
	vec3_t			mins, maxs;

	if (!name) {
		Com_Error( ERR_DROP, "SV_SetBrushModel: NULL" );
	}

	if (name[0] != '*') {
		Com_Error( ERR_DROP, "SV_SetBrushModel: %s isn't a brush model", name );
	}


	GAME_ES( &ent->s, modelindex ) = atoi( name + 1 );

	h = CM_InlineModel( GAME_ES( &ent->s, modelindex ) );
	CM_ModelBounds( h, mins, maxs );
	VectorCopy (mins, SV_R( ent )->mins);
	VectorCopy (maxs, SV_R( ent )->maxs);
	SV_R( ent )->bmodel = qtrue;

	SV_R( ent )->contents = -1;		// we don't know exactly what is in the brushes

	SV_LinkEntity( ent );		// FIXME: remove
}



/*
=================
SV_inPVS

Also checks portalareas so that doors block sight
=================
*/
qboolean SV_inPVS (const vec3_t p1, const vec3_t p2)
{
	int		leafnum;
	int		cluster;
	int		area1, area2;
	byte	*mask;

	leafnum = CM_PointLeafnum (p1);
	cluster = CM_LeafCluster (leafnum);
	area1 = CM_LeafArea (leafnum);
	mask = CM_ClusterPVS (cluster);

	leafnum = CM_PointLeafnum (p2);
	cluster = CM_LeafCluster (leafnum);
	area2 = CM_LeafArea (leafnum);
	if ( mask && (!(mask[cluster>>3] & (1<<(cluster&7)) ) ) )
		return qfalse;
	if (!CM_AreasConnected (area1, area2))
		return qfalse;		// a door blocks sight
	return qtrue;
}


/*
=================
SV_inPVSIgnorePortals

Does NOT check portalareas
=================
*/
qboolean SV_inPVSIgnorePortals( const vec3_t p1, const vec3_t p2)
{
	int		leafnum;
	int		cluster;
	byte	*mask;

	leafnum = CM_PointLeafnum (p1);
	cluster = CM_LeafCluster (leafnum);
	mask = CM_ClusterPVS (cluster);

	leafnum = CM_PointLeafnum (p2);
	cluster = CM_LeafCluster (leafnum);

	if ( mask && (!(mask[cluster>>3] & (1<<(cluster&7)) ) ) )
		return qfalse;

	return qtrue;
}


/*
========================
SV_AdjustAreaPortalState
========================
*/
void SV_AdjustAreaPortalState( sharedEntity_t *ent, qboolean open ) {
	svEntity_t	*svEnt;

	svEnt = SV_SvEntityForGentity( ent );
	if ( svEnt->areanum2 == -1 ) {
		return;
	}
	CM_AdjustAreaPortalState( svEnt->areanum, svEnt->areanum2, open );
}


/*
==================
SV_EntityContact
==================
*/
qboolean	SV_EntityContact( const vec3_t mins, const vec3_t maxs, const sharedEntity_t *gEnt, int capsule ) {
	const float	*origin, *angles;
	clipHandle_t	ch;
	trace_t			trace;

	// check for exact collision
	origin = SV_R( gEnt )->currentOrigin;
	angles = SV_R( gEnt )->currentAngles;

	ch = SV_ClipHandleForEntity( gEnt );
	CM_TransformedBoxTrace ( &trace, vec3_origin, vec3_origin, mins, maxs,
		ch, -1, origin, angles, capsule );

	return trace.startsolid;
}


/*
===============
SV_GetServerinfo

===============
*/
void SV_GetServerinfo( char *buffer, int bufferSize ) {
	if ( bufferSize < 1 ) {
		Com_Error( ERR_DROP, "SV_GetServerinfo: bufferSize == %i", bufferSize );
	}
	Q_strncpyz( buffer, Cvar_InfoString( CVAR_SERVERINFO ), bufferSize );
}

/*
===============
SV_SetGameShared
===============
*/
void SV_SetGameShared( void ) {
	// Elite Force's has no spare entityState_t, nor a generic1 in its own
	sv_gameShared = com_stef ? STEF_ENTITYSTATE_SIZE : 2 * GAME_ENTITYSTATE_SIZE;
}

/*
===============
SV_LocateGameData

===============
*/
void SV_LocateGameData( sharedEntity_t *gEnts, int numGEntities, int sizeofGEntity_t,
					   playerState_t *clients, int sizeofGameClient ) {
	sv.gentities = gEnts;
	sv.gentitySize = sizeofGEntity_t;
	sv.num_entities = numGEntities;

	sv.gameClients = clients;
	sv.gameClientSize = sizeofGameClient;
}


/*
===============
SV_GetUsercmd

===============
*/
void SV_GetUsercmd( int clientNum, usercmd_t *cmd ) {
	if ( clientNum < 0 || clientNum >= sv_maxclients->integer ) {
		Com_Error( ERR_DROP, "SV_GetUsercmd: bad clientNum:%i", clientNum );
	}
	*cmd = svs.clients[clientNum].lastUsercmd;
}

//==============================================

static int	FloatAsInt( float f ) {
	floatint_t fi;
	fi.f = f;
	return fi.i;
}

/*
====================
SV_GameSystemCalls

The module is making a system call
====================
*/
intptr_t SV_GameSystemCalls( intptr_t *args ) {
	const int trap = com_wolf ? WOLF_GameTrap( (int)args[0] ) : com_stef ? STEF_GameTrap( (int)args[0] ) : (int)args[0];

	switch( trap ) {
	case G_PRINT:
		Com_Printf( "%s", (const char*)VMR(1) );
		return 0;
	case G_ERROR:
		Com_Error( ERR_DROP, "%s", (const char*)VMR(1) );
		return 0;
	case WOLF_G_ENDGAME:
		Com_Error( ERR_ENDGAME, "endgame" );  // no message, no error print
		return 0;
	case G_MILLISECONDS:
		return com_frameTime;
	case G_CVAR_REGISTER:
		Cvar_Register( VMA(1), VMR(2), VMR(3), args[4] ); 
		SV_StateCvar( args[1] );
		return 0;
	case G_CVAR_UPDATE:
		Cvar_Update( VMR(1) );
		return 0;
	case G_CVAR_SET:
		Cvar_SetSafe( (const char *)VMR(1), (const char *)VMA(2) );
		if ( com_wolf && !strcmp( VMR(1), "cg_norender" ) && !Cvar_VariableIntegerValue( "cg_norender" ) ) {
			SV_StateShown();
		}
		return 0;
	case G_CVAR_VARIABLE_INTEGER_VALUE:
		return Cvar_VariableIntegerValue( (const char *)VMR(1) );
	case G_CVAR_VARIABLE_STRING_BUFFER:
		VM_CheckBuffer( args[2], args[3] );
		Cvar_VariableStringBuffer( VMR(1), VMR(2), args[3] );
		return 0;
	case G_ARGC:
		return Cmd_Argc();
	case G_ARGV:
		VM_CheckBuffer( args[2], args[3] );
		Cmd_ArgvBuffer( args[1], VMR(2), args[3] );
		return 0;
	case G_SEND_CONSOLE_COMMAND:
		// (for a savestate the game is started to be told what it was at:
		// the bots that it would add are there)
		if ( !SV_StateSpawning() ) {
			Cbuf_ExecuteText( args[1], VMA(2) );
		}
		return 0;

	case G_FS_FOPEN_FILE:
		{
			fileHandle_t	*file = VMA(2);
			int				length = FS_FOpenFileByMode( VMR(1), file, args[3] );

			if ( file ) {
				SV_StateFile( args[2], *file );
			}
			return length;
		}
	case G_FS_READ:
		VM_CheckRange( args[1], args[3] && args[2] > 0 ? args[2] : 0 );
		FS_Read( VMR(1), args[2], args[3] );
		return 0;
	case G_FS_WRITE:
		VM_CheckRange( args[1], args[3] && args[2] > 0 ? args[2] : 0 );
		{
			int written = FS_Write( VMR(1), args[2], args[3] );

			return com_wolf ? written : 0;
		}
	case WOLF_G_FS_RENAME:
		FS_Rename( VMR( 1 ), VMR( 2 ) );
		SV_StateSaved();
		return 0;
	case G_FS_FCLOSE_FILE:
		SV_StateFileClosed( args[1] );
		FS_FCloseFile( args[1] );
		return 0;
	case WOLF_G_FS_COPY_FILE:
		FS_CopyFileOS( VMR( 1 ), VMR( 2 ) );    //DAJ
		SV_StateSaved();
		return 0;
	case G_FS_GETFILELIST:
		VM_CheckBuffer( args[3], args[4] );
		return FS_GetFileList( VMA(1), VMR(2), VMR(3), args[4] );
	case G_FS_SEEK:
		return FS_Seek( args[1], args[2], args[3] );

	case G_WOP_GLOBALMESSAGE:
		return 0;

	case G_LOCATE_GAME_DATA:
		/* the engine goes by the number of an entity or a client, of which the
		 * game has them all from the start */
		if ( args[2] < 0 || args[2] > MAX_GENTITIES || args[3] <= 0 || args[5] <= 0
				|| ( ( args[3] | args[5] ) & 3 ) ) {
			Com_Error( ERR_DROP, "SV_LocateGameData: %i entities of %i bytes, clients of %i",
				(int)args[2], (int)args[3], (int)args[5] );
		}
		VM_CheckArray( args[1], MAX_GENTITIES, args[3] );
		VM_CheckArray( args[4], sv_maxclients->integer, args[5] );
		SV_LocateGameData( VMR(1), args[2], args[3], VMR(4), args[5] );
		return 0;
	case G_DROP_CLIENT:
		SV_GameDropClient( args[1], VMR(2) );
		return 0;
	case G_SEND_SERVER_COMMAND:
		SV_GameSendServerCommand( args[1], VMR(2) );
		return 0;
	case G_LINKENTITY:
		SV_LinkEntity( VMR(1) );
		return 0;
	case G_UNLINKENTITY:
		SV_UnlinkEntity( VMR(1) );
		return 0;
	case G_ENTITIES_IN_BOX:
		VM_CheckArray( args[3], args[4], sizeof( int ) );
		return SV_AreaEntities( VMR(1), VMR(2), VMR(3), args[4] );
	case G_ENTITY_CONTACT:
		return SV_EntityContact( VMR(1), VMR(2), VMR(3), /*int capsule*/ qfalse );
	case G_ENTITY_CONTACTCAPSULE:
		return SV_EntityContact( VMR(1), VMR(2), VMR(3), /*int capsule*/ qtrue );
	case G_TRACE:
		SV_Trace( VMR(1), VMR(2), VMA(3), VMA(4), VMR(5), args[6], args[7], /*int capsule*/ qfalse );
		return 0;
	case G_TRACECAPSULE:
		SV_Trace( VMR(1), VMR(2), VMA(3), VMA(4), VMR(5), args[6], args[7], /*int capsule*/ qtrue );
		return 0;
	case G_POINT_CONTENTS:
		return SV_PointContents( VMR(1), args[2] );
	case G_SET_BRUSH_MODEL:
		SV_SetBrushModel( VMR(1), VMA(2) );
		return 0;
	case G_IN_PVS:
		return SV_inPVS( VMR(1), VMR(2) );
	case G_IN_PVS_IGNORE_PORTALS:
		return SV_inPVSIgnorePortals( VMR(1), VMR(2) );

	case G_SET_CONFIGSTRING:
		SV_SetConfigstring( args[1], VMA(2) );
		return 0;
	case G_GET_CONFIGSTRING:
		VM_CheckBuffer( args[2], args[3] );
		SV_GetConfigstring( args[1], VMR(2), args[3] );
		return 0;
	case G_SET_USERINFO:
		SV_SetUserinfo( args[1], VMA(2) );
		return 0;
	case G_GET_USERINFO:
		VM_CheckBuffer( args[2], args[3] );
		SV_GetUserinfo( args[1], VMR(2), args[3] );
		return 0;
	case G_GET_SERVERINFO:
		VM_CheckBuffer( args[1], args[2] );
		SV_GetServerinfo( VMR(1), args[2] );
		return 0;
	case G_ADJUST_AREA_PORTAL_STATE:
		SV_AdjustAreaPortalState( VMR(1), args[2] );
		return 0;
	case G_AREAS_CONNECTED:
		return CM_AreasConnected( args[1], args[2] );

	case G_BOT_ALLOCATE_CLIENT:
		return SV_BotAllocateClient();
	case G_BOT_FREE_CLIENT:
		SV_BotFreeClient( args[1] );
		return 0;

	case G_GET_USERCMD:
		if ( com_stef ) {
			usercmd_t cmd;

			SV_GetUsercmd( args[1], &cmd );
			STEF_UsercmdToVM( VMR(2), &cmd );
		} else {
			usercmd_t cmd;

			SV_GetUsercmd( args[1], &cmd );
			if ( com_wolf )
				WOLF_UsercmdToVM( VMR(2), &cmd );
			else
				Com_Memcpy( VMR(2), &cmd, GAME_USERCMD_SIZE );
		}
		return 0;
	case G_GET_ENTITY_TOKEN:
		{
			const char	*s;

			s = COM_Parse( &sv.entityParsePoint );
			VM_CheckBuffer( args[1], args[2] );
			Q_strncpyz( VMR(1), s, args[2] );
			if ( !sv.entityParsePoint && !s[0] ) {
				return qfalse;
			} else {
				return qtrue;
			}
		}

	case G_DEBUG_POLYGON_CREATE:
		VM_CheckArray( args[3], args[2], sizeof( vec3_t ) );
		return BotImport_DebugPolygonCreate( args[1], args[2], VMR(3) );
	case G_DEBUG_POLYGON_DELETE:
		BotImport_DebugPolygonDelete( args[1] );
		return 0;
	case G_REAL_TIME:
		return Com_RealTime( VMA(1) );
	case G_SNAPVECTOR:
		Q_SnapVector(VMR(1));
		return 0;
	case WOLF_G_GETTAG:
		return SV_GetTag( args[1], VMR( 2 ), VMR( 3 ) );


	case TRAP_MEMSET:
		VM_CheckRange( args[1], args[3] );
		Com_Memset( VMR(1), args[2], args[3] );
		return com_wolf ? args[1] : 0;

	case TRAP_MEMCPY:
		VM_CheckRange( args[1], args[3] );
		VM_CheckRange( args[2], args[3] );
		memmove( VMR(1), VMR(2), args[3] );
		return com_wolf ? args[1] : 0;

	case TRAP_STRNCPY:
		VM_CheckRange( args[1], args[3] );
		strncpy( VMR(1), VMR(2), args[3] );
		return args[1];

	case TRAP_SIN:
		return FloatAsInt( sin( VMF(1) ) );

	case TRAP_COS:
		return FloatAsInt( cos( VMF(1) ) );

	case TRAP_ATAN2:
		return FloatAsInt( atan2( VMF(1), VMF(2) ) );

	case TRAP_SQRT:
		return FloatAsInt( sqrt( VMF(1) ) );

	case TRAP_MATRIXMULTIPLY:
		MatrixMultiply( VMR(1), VMR(2), VMR(3) );
		return 0;

	case TRAP_ANGLEVECTORS:
		AngleVectors( VMR(1), VMA(2), VMA(3), VMA(4) );
		return 0;

	case TRAP_PERPENDICULARVECTOR:
		PerpendicularVector( VMR(1), VMR(2) );
		return 0;

	case TRAP_FLOOR:
		return FloatAsInt( floor( VMF(1) ) );

	case TRAP_CEIL:
		return FloatAsInt( ceil( VMF(1) ) );


	// Elite Force
	case STEF_TRAP_NONE:
		return 0;

	// Wolfenstein
	case WOLF_G_ALLOC:
		return VM_Alloc( args[1] );

	default:
		// the bots'
		return SV_BotSystemCall( trap, args );
	}
	return 0;
}

/*
===============
SV_ShutdownGameProgs

Called every time a map changes
===============
*/
void SV_ShutdownGameProgs( void ) {
	if ( !gvm ) {
		return;
	}
	VM_Shutdown( &gvm, GAME_SHUTDOWN );
}

/*
==================
SV_InitGameVM

Called for both a full init and a restart
==================
*/
static void SV_InitGameVM( qboolean restart ) {
	int		i;

	SV_StateNewGame();

	// start the entity parsing at the beginning
	sv.entityParsePoint = CM_EntityString();

	// clear all gentity pointers that might still be set from
	// a previous level
	// https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=522
	//   now done before GAME_INIT call
	for ( i = 0 ; i < sv_maxclients->integer ; i++ ) {
		svs.clients[i].gentity = NULL;
	}
	
	// use the current msec count for a random seed
	// init for this gamestate
	VM_Call (gvm, 3, GAME_INIT, sv.time, Com_Milliseconds(), restart);

	if ( !sv.gentities || !sv.gameClients ) {
		Com_Error( ERR_DROP, "The game has not said where its entities are" );
	}
}



/*
===================
SV_RestartGameProgs

Called on a map_restart, but not on a normal map change
===================
*/
void SV_RestartGameProgs( void ) {
	if ( !gvm ) {
		return;
	}
	VM_Call( gvm, 1, GAME_SHUTDOWN, qtrue );

	// do a restart instead of a free
	gvm = VM_Restart(gvm, qtrue);
	if ( !gvm ) {
		Com_Error( ERR_FATAL, "VM_Restart on game failed" );
	}

	SV_InitGameVM( qtrue );
}


/*
===============
SV_InitGameProgs

Called on a normal map change, not on a map_restart
===============
*/
void SV_InitGameProgs( void ) {
	cvar_t	*var;

	var = Cvar_Get( "bot_enable", "1", CVAR_LATCH );
	SV_BotEnable( var ? var->integer : 0 );

	// load the dll or bytecode
	gvm = VM_Create( "qagame", SV_GameSystemCalls, Cvar_VariableValue( "vm_game" ) );
	if ( !gvm ) {
		Com_Error( ERR_DROP, "VM_Create on game failed" );
	}

	SV_InitGameVM( qfalse );
}


/*
====================
SV_GameCommand

See if the current console command is claimed by the game
====================
*/
qboolean SV_GameCommand( void ) {
	if ( sv.state != SS_GAME ) {
		return qfalse;
	}

	return VM_Call( gvm, 0, GAME_CONSOLE_COMMAND );
}

/*
====================
SV_SendMoveSpeedsToGame
====================
*/
void SV_SendMoveSpeedsToGame( int entnum, char *text ) {
	if ( !gvm ) {
		return;
	}

	if ( VM_IsNative( gvm ) ) {
		VM_Call( gvm, 2, WOLF_GAME_RETRIEVE_MOVESPEEDS_FROM_CLIENT, entnum, text );
	} else {
		unsigned gText = 0;
		int	textLen = 0;

		if ( text && strlen( text ) ) {
			textLen = strlen( text ) + 1;

			// alloc data on game hunk and copy text to it
			gText = VM_GetTempMemory( gvm, textLen, text );

			if ( !gText ) {
				Com_Printf("WARNING: SV_SendMoveSpeedsToGame: Not enough game QVM memory (increase vm_minQvmHunkMegs cvar).\n");
				return;
			}
		}

		VM_Call( gvm, 2, WOLF_GAME_RETRIEVE_MOVESPEEDS_FROM_CLIENT, entnum, gText );

		// copy text back to cgame memory and free temp
		if ( gText ) {
			VM_FreeTempMemory( gvm, gText, textLen, text );
		}
	}
}

/*
====================
SV_GetTag

  return qfalse if unable to retrieve tag information for this client
====================
*/
extern qboolean CL_GetTag( int clientNum, char *tagname, orientation_t *or );

qboolean SV_GetTag( int clientNum, char *tagname, orientation_t *or ) {
#ifndef DEDICATED // TTimo: dedicated only binary defines DEDICATED
	if ( com_dedicated->integer ) {
		return qfalse;
	}

	return CL_GetTag( clientNum, tagname, or );
#else
	return qfalse;
#endif
}

/*
===================
SV_GetModelInfo

  request this modelinfo from the game
===================
*/
qboolean SV_GetModelInfo( int clientNum, char *modelName, void *modelInfo ) {
	if ( !gvm ) {
		return qfalse;
	}

	if ( VM_IsNative( gvm ) ) {
		return VM_Call( gvm, 3, WOLF_GAME_GETMODELINFO, clientNum, modelName, modelInfo );
	} else {
		// Setting a pointer to Game QVM animModelInfo_t struct won't work
		// as it contains pointers (offset in QVM memory block) that will
		// have to be converted to a real pointers for CGame DLL to use it.
		// Additionally, there may be different struct alignment.
		//
		// That would require making a copy for CGame using VM_Alloc()
		// (and tracking modelinfo to reuse?) to fix pointers and alignment
		// issues. That would need means having to hard code animModelInfo_t.
		// Which is a lot of weird hard coding work and iortcw already added
		// a fall back for trap_GetModelInfo() in CGame to allow demo playback
		// so this is unnecessary.
		//
		// FIXME: It would be necessary for using Game QVM with vanilla CGame DLL.
		// --zturtleman
		return qfalse;
	}
}

