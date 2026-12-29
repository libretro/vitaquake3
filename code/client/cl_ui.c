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

#include "client.h"

#include "../botlib/botlib.h"

/* botlib/l_precomp.c, which both games' bot libraries have */
int PC_AddGlobalDefine( char *string );
int PC_LoadSourceHandle( const char *filename );
int PC_FreeSourceHandle( int handle );
int PC_ReadTokenHandle( int handle, pc_token_t *pc_token );
int PC_SourceFileAndLine( int handle, char *filename, int *line );

vm_t *uivm;

/*
====================
GetClientState
====================
*/
static void GetClientState( uiClientState_t *state ) {
	state->connectPacketCount = clc.connectPacketCount;
	state->connState = clc.state;
	Q_strncpyz( state->servername, clc.servername, sizeof( state->servername ) );
	Q_strncpyz( state->updateInfoString, cls.updateInfoString, sizeof( state->updateInfoString ) );
	Q_strncpyz( state->messageString, clc.serverMessage, sizeof( state->messageString ) );
	state->clientNum = GAME_PS( &cl.snap.ps, clientNum );
}

/*
====================
LAN_LoadCachedServers
====================
*/
void LAN_LoadCachedServers( void ) {
	int size;
	fileHandle_t fileIn;
	cls.numglobalservers = cls.numfavoriteservers = 0;
	cls.numGlobalServerAddresses = 0;
	if (FS_SV_FOpenFileRead("servercache.dat", &fileIn)) {
		FS_Read(&cls.numglobalservers, sizeof(int), fileIn);
		FS_Read(&cls.numfavoriteservers, sizeof(int), fileIn);
		FS_Read(&size, sizeof(int), fileIn);
		if (size == sizeof(cls.globalServers) + sizeof(cls.favoriteServers)) {
			FS_Read(&cls.globalServers, sizeof(cls.globalServers), fileIn);
			FS_Read(&cls.favoriteServers, sizeof(cls.favoriteServers), fileIn);
		} else {
			cls.numglobalservers = cls.numfavoriteservers = 0;
			cls.numGlobalServerAddresses = 0;
		}
		FS_FCloseFile(fileIn);
	}
}

/*
====================
LAN_SaveServersToCache
====================
*/
void LAN_SaveServersToCache( void ) {
	int size;
	fileHandle_t fileOut = FS_SV_FOpenFileWrite("servercache.dat");
	FS_Write(&cls.numglobalservers, sizeof(int), fileOut);
	FS_Write(&cls.numfavoriteservers, sizeof(int), fileOut);
	size = sizeof(cls.globalServers) + sizeof(cls.favoriteServers);
	FS_Write(&size, sizeof(int), fileOut);
	FS_Write(&cls.globalServers, sizeof(cls.globalServers), fileOut);
	FS_Write(&cls.favoriteServers, sizeof(cls.favoriteServers), fileOut);
	FS_FCloseFile(fileOut);
}


/*
====================
LAN_ResetPings
====================
*/
static void LAN_ResetPings(int source) {
	int count,i;
	serverInfo_t *servers = NULL;
	count = 0;

	switch (source) {
		case AS_LOCAL :
			servers = &cls.localServers[0];
			count = MAX_OTHER_SERVERS;
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			servers = &cls.globalServers[0];
			count = GAME_MAX_GLOBAL_SERVERS;
			break;
		case AS_FAVORITES :
			servers = &cls.favoriteServers[0];
			count = MAX_OTHER_SERVERS;
			break;
	}
	if (servers) {
		for (i = 0; i < count; i++) {
			servers[i].ping = -1;
		}
	}
}

/*
====================
LAN_AddServer
====================
*/
static int LAN_AddServer(int source, const char *name, const char *address) {
	int max, *count, i;
	netadr_t adr;
	serverInfo_t *servers = NULL;
	byte *visible = NULL;
	max = MAX_OTHER_SERVERS;
	count = NULL;

	switch (source) {
		case AS_LOCAL :
			count = &cls.numlocalservers;
			servers = &cls.localServers[0];
			visible = cls.localVisible;
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			max = GAME_MAX_GLOBAL_SERVERS;
			count = &cls.numglobalservers;
			servers = &cls.globalServers[0];
			visible = cls.globalVisible;
			break;
		case AS_FAVORITES :
			count = &cls.numfavoriteservers;
			servers = &cls.favoriteServers[0];
			visible = cls.favoriteVisible;
			break;
	}
	if (servers && *count < max) {
		NET_StringToAdr( address, &adr, NA_UNSPEC );
		for ( i = 0; i < *count; i++ ) {
			if (NET_CompareAdr(servers[i].adr, adr)) {
				break;
			}
		}
		if (i >= *count) {
			servers[*count].adr = adr;
			Q_strncpyz(servers[*count].hostName, name, sizeof(servers[*count].hostName));
			visible[*count] = qtrue;
			(*count)++;
			return 1;
		}
		return 0;
	}
	return -1;
}

/*
====================
LAN_RemoveServer
====================
*/
static void LAN_RemoveServer(int source, const char *addr) {
	int *count, i;
	serverInfo_t *servers = NULL;
	count = NULL;
	switch (source) {
		case AS_LOCAL :
			count = &cls.numlocalservers;
			servers = &cls.localServers[0];
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			count = &cls.numglobalservers;
			servers = &cls.globalServers[0];
			break;
		case AS_FAVORITES :
			count = &cls.numfavoriteservers;
			servers = &cls.favoriteServers[0];
			break;
	}
	if (servers) {
		netadr_t comp;
		NET_StringToAdr( addr, &comp, NA_UNSPEC );
		for (i = 0; i < *count; i++) {
			if (NET_CompareAdr( comp, servers[i].adr)) {
				int j = i;
				while (j < *count - 1) {
					Com_Memcpy(&servers[j], &servers[j+1], sizeof(servers[j]));
					j++;
				}
				(*count)--;
				break;
			}
		}
	}
}


/*
====================
LAN_GetServerCount
====================
*/
static int LAN_GetServerCount( int source ) {
	switch (source) {
		case AS_LOCAL :
			return cls.numlocalservers;
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			return cls.numglobalservers;
			break;
		case AS_FAVORITES :
			return cls.numfavoriteservers;
			break;
	}
	return 0;
}

/*
====================
LAN_GetLocalServerAddressString
====================
*/
static void LAN_GetServerAddressString( int source, int n, char *buf, int buflen ) {
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				Q_strncpyz(buf, NET_AdrToStringwPort( cls.localServers[n].adr) , buflen );
				return;
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < GAME_MAX_GLOBAL_SERVERS) {
				Q_strncpyz(buf, NET_AdrToStringwPort( cls.globalServers[n].adr) , buflen );
				return;
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				Q_strncpyz(buf, NET_AdrToStringwPort( cls.favoriteServers[n].adr) , buflen );
				return;
			}
			break;
	}
	buf[0] = '\0';
}

/*
====================
LAN_GetServerInfo
====================
*/
static void LAN_GetServerInfo( int source, int n, char *buf, int buflen ) {
	char info[MAX_STRING_CHARS];
	serverInfo_t *server = NULL;
	info[0] = '\0';
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.localServers[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < GAME_MAX_GLOBAL_SERVERS) {
				server = &cls.globalServers[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.favoriteServers[n];
			}
			break;
	}
	if (server && buf) {
		buf[0] = '\0';
		Info_SetValueForKey( info, "hostname", server->hostName);
		Info_SetValueForKey( info, "mapname", server->mapName);
		Info_SetValueForKey( info, "clients", va("%i",server->clients));
		Info_SetValueForKey( info, "sv_maxclients", va("%i",server->maxClients));
		Info_SetValueForKey( info, "ping", va("%i",server->ping));
		Info_SetValueForKey( info, "minping", va("%i",server->minPing));
		Info_SetValueForKey( info, "maxping", va("%i",server->maxPing));
		Info_SetValueForKey( info, "game", server->game);
		Info_SetValueForKey( info, "gametype", va("%i",server->gameType));
		Info_SetValueForKey( info, "nettype", va("%i",server->netType));
		Info_SetValueForKey( info, "addr", NET_AdrToStringwPort(server->adr));
		if ( com_wolf )
			Info_SetValueForKey( info, "sv_allowAnonymous", va("%i", server->allowAnonymous));
		else
			Info_SetValueForKey( info, "punkbuster", va("%i", server->punkbuster));
		Info_SetValueForKey( info, "g_needpass", va("%i", server->g_needpass));
		Info_SetValueForKey( info, "g_humanplayers", va("%i", server->g_humanplayers));
		Q_strncpyz(buf, info, buflen);
	} else {
		if (buf) {
			buf[0] = '\0';
		}
	}
}

/*
====================
LAN_GetServerPing
====================
*/
static int LAN_GetServerPing( int source, int n ) {
	serverInfo_t *server = NULL;
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.localServers[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < GAME_MAX_GLOBAL_SERVERS) {
				server = &cls.globalServers[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.favoriteServers[n];
			}
			break;
	}
	if (server) {
		return server->ping;
	}
	return -1;
}

/*
====================
LAN_GetServerPtr
====================
*/
static serverInfo_t *LAN_GetServerPtr( int source, int n ) {
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return &cls.localServers[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < GAME_MAX_GLOBAL_SERVERS) {
				return &cls.globalServers[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return &cls.favoriteServers[n];
			}
			break;
	}
	return NULL;
}

/*
====================
LAN_CompareServers
====================
*/
static int LAN_CompareServers( int source, int sortKey, int sortDir, int s1, int s2 ) {
	int res;
	serverInfo_t *server1, *server2;
	int clients1, clients2;

	server1 = LAN_GetServerPtr(source, s1);
	server2 = LAN_GetServerPtr(source, s2);
	if (!server1 || !server2) {
		return 0;
	}

	res = 0;
	switch( sortKey ) {
		case SORT_HOST:
			res = Q_stricmp( server1->hostName, server2->hostName );
			break;

		case SORT_MAP:
			res = Q_stricmp( server1->mapName, server2->mapName );
			break;
		case SORT_CLIENTS:
			// sub sort by max clients
			if ( server1->clients == server2->clients ) {
				clients1 = server1->maxClients;
				clients2 = server2->maxClients;
			} else {
				clients1 = server1->clients;
				clients2 = server2->clients;
			}

			if (clients1 < clients2) {
				res = -1;
			}
			else if (clients1 > clients2) {
				res = 1;
			}
			else {
				res = 0;
			}
			break;
		case SORT_GAME:
			if (server1->gameType < server2->gameType) {
				res = -1;
			}
			else if (server1->gameType > server2->gameType) {
				res = 1;
			}
			else {
				res = 0;
			}
			break;
		case SORT_PING:
			if (server1->ping < server2->ping) {
				res = -1;
			}
			else if (server1->ping > server2->ping) {
				res = 1;
			}
			else {
				res = 0;
			}
			break;
	}

	if (sortDir) {
		if (res < 0)
			return 1;
		if (res > 0)
			return -1;
		return 0;
	}
	return res;
}

/*
====================
LAN_GetPingQueueCount
====================
*/
static int LAN_GetPingQueueCount( void ) {
	return (CL_GetPingQueueCount());
}

/*
====================
LAN_ClearPing
====================
*/
static void LAN_ClearPing( int n ) {
	CL_ClearPing( n );
}

/*
====================
LAN_GetPing
====================
*/
static void LAN_GetPing( int n, char *buf, int buflen, int *pingtime ) {
	CL_GetPing( n, buf, buflen, pingtime );
}

/*
====================
LAN_GetPingInfo
====================
*/
static void LAN_GetPingInfo( int n, char *buf, int buflen ) {
	CL_GetPingInfo( n, buf, buflen );
}

/*
====================
LAN_MarkServerVisible
====================
*/
static void LAN_MarkServerVisible(int source, int n, qboolean visible ) {
	if (n == -1) {
		int count = MAX_OTHER_SERVERS;
		byte *marks = NULL;
		switch (source) {
			case AS_LOCAL :
				marks = cls.localVisible;
				break;
			case AS_MPLAYER:
			case AS_GLOBAL :
				marks = cls.globalVisible;
				count = GAME_MAX_GLOBAL_SERVERS;
				break;
			case AS_FAVORITES :
				marks = cls.favoriteVisible;
				break;
		}
		if (marks) {
			Com_Memset( marks, visible ? 1 : 0, count );
		}

	} else {
		switch (source) {
			case AS_LOCAL :
				if (n >= 0 && n < MAX_OTHER_SERVERS) {
					cls.localVisible[n] = visible ? 1 : 0;
				}
				break;
			case AS_MPLAYER:
			case AS_GLOBAL :
				if (n >= 0 && n < GAME_MAX_GLOBAL_SERVERS) {
					cls.globalVisible[n] = visible ? 1 : 0;
				}
				break;
			case AS_FAVORITES :
				if (n >= 0 && n < MAX_OTHER_SERVERS) {
					cls.favoriteVisible[n] = visible ? 1 : 0;
				}
				break;
		}
	}
}


/*
=======================
LAN_ServerIsVisible
=======================
*/
static int LAN_ServerIsVisible(int source, int n ) {
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return cls.localVisible[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < GAME_MAX_GLOBAL_SERVERS) {
				return cls.globalVisible[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return cls.favoriteVisible[n];
			}
			break;
	}
	return qfalse;
}

/*
=======================
LAN_UpdateVisiblePings
=======================
*/
qboolean LAN_UpdateVisiblePings(int source ) {
	return CL_UpdateVisiblePings_f(source);
}

/*
====================
LAN_GetServerStatus
====================
*/
int LAN_GetServerStatus( char *serverAddress, char *serverStatus, int maxLen ) {
	return CL_ServerStatus( serverAddress, serverStatus, maxLen );
}

/*
====================
CL_GetClipboardData
====================
*/
static void CL_GetClipboardData( char *buf, int buflen ) {
	char	*cbd;

	cbd = Sys_GetClipboardData();

	if ( !cbd ) {
		*buf = 0;
		return;
	}

	Q_strncpyz( buf, cbd, buflen );

	Z_Free( cbd );
}

/*
====================
Key_KeynumToStringBuf
====================
*/
static void Key_KeynumToStringBuf( int keynum, char *buf, int buflen ) {
	Q_strncpyz( buf, Key_KeynumToString( keynum, qtrue ), buflen );
}

/*
====================
Key_GetBindingBuf
====================
*/
static void Key_GetBindingBuf( int keynum, char *buf, int buflen ) {
	char	*value;

	value = Key_GetBinding( keynum );
	if ( value ) {
		Q_strncpyz( buf, value, buflen );
	}
	else {
		*buf = 0;
	}
}

/*
====================
CLUI_GetCDKey
====================
*/
static void CLUI_GetCDKey( char *buf, int buflen ) {
	if (!is_standalone) {
		const char *gamedir;
		gamedir = Cvar_VariableString( "fs_game" );
		if (UI_usesUniqueCDKey() && gamedir[0] != 0) {
			Com_Memcpy( buf, &cl_cdkey[16], 16);
			buf[16] = 0;
		} else {
			Com_Memcpy( buf, cl_cdkey, 16);
			buf[16] = 0;
		}
	} else
		*buf = 0;
}


/*
====================
CLUI_SetCDKey
====================
*/
static void CLUI_SetCDKey( char *buf ) {
	const char *gamedir;
	gamedir = Cvar_VariableString( "fs_game" );
	if (UI_usesUniqueCDKey() && gamedir[0] != 0) {
		Com_Memcpy( &cl_cdkey[16], buf, 16 );
		cl_cdkey[32] = 0;
		// set the flag so the fle will be written at the next opportunity
		cvar_modifiedFlags |= CVAR_ARCHIVE;
	} else {
		Com_Memcpy( cl_cdkey, buf, 16 );
		// set the flag so the fle will be written at the next opportunity
		cvar_modifiedFlags |= CVAR_ARCHIVE;
	}
}

/*
====================
GetConfigString
====================
*/
static int GetConfigString(int index, char *buf, int size)
{
	int		offset;

	if (index < 0 || index >= GAME_MAX_CONFIGSTRINGS)
		return qfalse;

	offset = cl.gameState.stringOffsets[index];
	if (!offset) {
		if( size ) {
			buf[0] = 0;
		}
		return qfalse;
	}

	Q_strncpyz( buf, cl.gameState.stringData+offset, size);
 
	return qtrue;
}

/*
====================
FloatAsInt
====================
*/
static int FloatAsInt( float f ) {
	floatint_t fi;
	fi.f = f;
	return fi.i;
}

/*
The menus that are a game's own draw the mouse pointer all the time, so a
player on a gamepad has it sitting on the screen. As in the menus built
into the core, it shows only while the mouse is in use: hidden until the
mouse first moves, there for three seconds after it stops, then fading out.
*/
#define UI_POINTER_STAYS	3000
#define UI_POINTER_FADES	500

static qhandle_t	ui_pointerShader;
static int			ui_pointerMoved;	// cls.realtime, 0 if not yet

void CL_UIMouseMoved( void ) {
	ui_pointerMoved = cls.realtime ? cls.realtime : 1;
}

static qhandle_t CL_UIRegisterPic( const char *name ) {
	qhandle_t	shader = re.RegisterShaderNoMip( name );

	if ( !Q_stricmp( name, "menu/art/3_cursor2" ) || ( com_wop && !Q_stricmp( name, "menu/art/cursor" ) )
			|| ( com_sg && !Q_stricmpn( name, "ui/wq3_assets/cursor", 20 ) ) ) {
		ui_pointerShader = shader;
	}
	return shader;
}

/* qfalse where the picture is the pointer and is not to be seen */
static qboolean CL_UIPointerFade( qhandle_t shader, float *alpha ) {
	int		idle;

	*alpha = 1.0f;
	if ( !shader || shader != ui_pointerShader ) {
		return qtrue;
	}
	if ( !ui_pointerMoved ) {
		return qfalse;
	}
	idle = cls.realtime - ui_pointerMoved - UI_POINTER_STAYS;
	if ( idle >= UI_POINTER_FADES || idle < -UI_POINTER_STAYS ) {
		return qfalse;
	}
	if ( idle > 0 ) {
		*alpha = 1.0f - (float)idle / UI_POINTER_FADES;
	}
	return qtrue;
}

/*
====================
CL_UISystemCalls

The ui module is making a system call
====================
*/
intptr_t CL_UISystemCalls( intptr_t *args ) {
	const int trap = com_wolf ? WOLF_UiTrap( (int)args[0] ) : com_stef ? STEF_UiTrap( (int)args[0] ) : (int)args[0];
	float	alpha;

	switch( trap ) {
	case UI_ERROR:
		Com_Error( ERR_DROP, "%s", (const char*)VMR(1) );
		return 0;

	case UI_PRINT:
		Com_Printf( "%s", (const char*)VMR(1) );
		return 0;

	case UI_MILLISECONDS:
		return com_frameTime;

	case UI_CVAR_REGISTER:
		Cvar_Register( VMA(1), VMR(2), VMR(3), args[4] ); 
		return 0;

	case UI_CVAR_UPDATE:
		Cvar_Update( VMR(1) );
		return 0;

	case UI_CVAR_SET:
		Cvar_SetSafe( VMR(1), VMA(2) );
		return 0;

	case UI_CVAR_VARIABLEVALUE:
		return FloatAsInt( Cvar_VariableValue( VMR(1) ) );

	case UI_CVAR_VARIABLESTRINGBUFFER:
		VM_CheckBuffer( args[2], args[3] );
		Cvar_VariableStringBuffer( VMR(1), VMR(2), args[3] );
		return 0;

	case UI_CVAR_SETVALUE:
		Cvar_SetValueSafe( VMR(1), VMF(2) );
		return 0;

	case UI_CVAR_RESET:
		Cvar_Reset( VMR(1) );
		return 0;

	case UI_CVAR_CREATE:
		Cvar_Register( NULL, VMR(1), VMR(2), args[3] );
		return 0;

	case UI_CVAR_INFOSTRINGBUFFER:
		VM_CheckBuffer( args[2], args[3] );
		Cvar_InfoStringBuffer( args[1], VMR(2), args[3] );
		return 0;

	case UI_ARGC:
		return Cmd_Argc();

	case UI_ARGV:
		VM_CheckBuffer( args[2], args[3] );
		Cmd_ArgvBuffer( args[1], VMR(2), args[3] );
		return 0;

	case UI_CMD_EXECUTETEXT:
		if(args[1] == EXEC_NOW
		&& (!strncmp(VMR(2), "snd_restart", 11)
		|| !strncmp(VMR(2), "vid_restart", 11)
		|| !strncmp(VMR(2), "quit", 5)))
		{
			Com_Printf (S_COLOR_YELLOW "turning EXEC_NOW '%.11s' into EXEC_INSERT\n", (const char*)VMR(2));
			args[1] = EXEC_INSERT;
		}
		Cbuf_ExecuteText( args[1], VMA(2) );
		return 0;

	case UI_FS_FOPENFILE:
		return FS_FOpenFileByMode( VMR(1), VMA(2), args[3] );

	case UI_FS_READ:
		VM_CheckRange( args[1], args[3] && args[2] > 0 ? args[2] : 0 );
		FS_Read( VMR(1), args[2], args[3] );
		return 0;

	case UI_FS_WRITE:
		VM_CheckRange( args[1], args[3] && args[2] > 0 ? args[2] : 0 );
		FS_Write( VMR(1), args[2], args[3] );
		return 0;

	case UI_FS_FCLOSEFILE:
		FS_FCloseFile( args[1] );
		return 0;
	case WOLF_UI_FS_DELETEFILE:
		return FS_Delete( VMR( 1 ) );

	case UI_FS_GETFILELIST:
		VM_CheckBuffer( args[3], args[4] );
		return FS_GetFileList( VMA(1), VMR(2), VMR(3), args[4] );

	
	case UI_R_REGISTERMODEL:
		return re.RegisterModel( VMR(1) );

	case UI_R_REGISTERSKIN:
		return re.RegisterSkin( VMR(1) );

	case UI_R_REGISTERSHADERNOMIP:
		return CL_UIRegisterPic( VMR(1) );

	case UI_R_CLEARSCENE:
		re.ClearScene();
		return 0;

	case UI_R_ADDREFENTITYTOSCENE:
		if ( com_stef ) {
			re.AddStefRefEntityToScene( VMR(1) );
		} else {
			re.AddRefEntityToScene( VMR(1) );
		}
		return 0;

	case UI_R_ADDPOLYTOSCENE:
		VM_CheckArray( args[3], args[2], sizeof( polyVert_t ) );
		re.AddPolyToScene( args[1], args[2], VMR(3), 1 );
		return 0;
	case WOLF_UI_R_ADDPOLYSTOSCENE:
		VM_CheckArray( args[3], args[2], sizeof( polyVert_t ) );
		VM_CheckArray( args[3], args[4] > 0 ? args[4] : 0, args[2] * sizeof( polyVert_t ) );
		re.AddPolyToScene( args[1], args[2], VMR(3), args[4] );
		return 0;

	case UI_R_ADDLIGHTTOSCENE:
		if ( com_wolf )
			re.AddWolfLightToScene( VMR(1), VMF(2), VMF(3), VMF(4), VMF(5), args[6] );
		else
			re.AddLightToScene( VMR(1), VMF(2), VMF(3), VMF(4), VMF(5) );
		return 0;
	case WOLF_UI_R_ADDCORONATOSCENE:
		re.AddCoronaToScene( VMR(1), VMF(2), VMF(3), VMF(4), VMF(5), args[6], args[7] );
		return 0;

	case UI_R_RENDERSCENE:
		if ( com_stef ) {
			CL_RenderStefScene( VMR(1) );
		} else {
			re.RenderScene( VMR(1) );
		}
		return 0;

	case UI_R_SETCOLOR:
		re.SetColor( VMA(1) );
		return 0;

	case UI_R_DRAWSTRETCHPIC:
		if ( !CL_UIPointerFade( args[9], &alpha ) ) {
			return 0;
		}
		if ( alpha < 1.0f ) {
			vec4_t	faded;

			VectorSet( faded, 1.0f, 1.0f, 1.0f );
			faded[3] = alpha;
			re.SetColor( faded );
		}
		re.DrawStretchPic( VMF(1), VMF(2), VMF(3), VMF(4), VMF(5), VMF(6), VMF(7), VMF(8), args[9] );
		if ( alpha < 1.0f ) {
			re.SetColor( NULL );
		}
		return 0;

  case UI_R_MODELBOUNDS:
		re.ModelBounds( args[1], VMR(2), VMR(3) );
		return 0;

	case UI_UPDATESCREEN:
		SCR_UpdateScreen();
		return 0;

	case UI_CM_LERPTAG:
		if ( com_wolf )
			return re.LerpEntityTag( VMR(1), VMR(2), VMR(3), args[4] );
		re.LerpTag( VMR(1), args[2], args[3], args[4], VMF(5), VMR(6) );
		return 0;

	case UI_S_REGISTERSOUND:
		return S_RegisterSound( VMR(1), com_stef ? qfalse : args[2] );

	case UI_S_STARTLOCALSOUND:
		S_StartLocalSound( args[1], args[2] );
		return 0;
	case WOLF_UI_S_FADESTREAMINGSOUND:
		S_FadeBackgroundTrack( VMF( 1 ), args[2] );
		return 0;

	case WOLF_UI_S_FADEALLSOUNDS:
		S_FadeAllSounds( VMF( 1 ), args[2] );
		return 0;

	case UI_KEY_KEYNUMTOSTRINGBUF:
		VM_CheckBuffer( args[2], args[3] );
		Key_KeynumToStringBuf( args[1], VMR(2), args[3] );
		return 0;

	case UI_KEY_GETBINDINGBUF:
		VM_CheckBuffer( args[2], args[3] );
		Key_GetBindingBuf( args[1], VMR(2), args[3] );
		return 0;

	case UI_KEY_SETBINDING:
		Key_SetBinding( args[1], VMR(2) );
		return 0;

	case UI_KEY_ISDOWN:
		return Key_IsDown( args[1] );

	case UI_KEY_GETOVERSTRIKEMODE:
		return Key_GetOverstrikeMode();

	case UI_KEY_SETOVERSTRIKEMODE:
		Key_SetOverstrikeMode( args[1] );
		return 0;

	case UI_KEY_CLEARSTATES:
		Key_ClearStates();
		return 0;

	case UI_KEY_GETCATCHER:
		return Key_GetCatcher();

	case UI_KEY_SETCATCHER:
		// Don't allow the ui module to close the console
		Key_SetCatcher( args[1] | ( Key_GetCatcher( ) & KEYCATCH_CONSOLE ) );
		return 0;

	case UI_GETCLIPBOARDDATA:
		VM_CheckBuffer( args[1], args[2] );
		CL_GetClipboardData( VMR(1), args[2] );
		return 0;

	case UI_GETCLIENTSTATE:
		GetClientState( VMR(1) );
		return 0;		

	case UI_GETGLCONFIG:
		if ( com_stef ) {
			CL_GetStefGlconfig( VMR(1) );
		} else {
			re.GetConfig( VMR(1) );
		}
		return 0;

	case UI_GETCONFIGSTRING:
		VM_CheckBuffer( args[2], args[3] );
		return GetConfigString( args[1], VMR(2), args[3] );

	case UI_LAN_LOADCACHEDSERVERS:
		LAN_LoadCachedServers();
		return 0;

	case UI_LAN_SAVECACHEDSERVERS:
		LAN_SaveServersToCache();
		return 0;

	case UI_LAN_ADDSERVER:
		return LAN_AddServer(args[1], VMR(2), VMR(3));

	case UI_LAN_REMOVESERVER:
		LAN_RemoveServer(args[1], VMR(2));
		return 0;

	case UI_LAN_GETPINGQUEUECOUNT:
		return LAN_GetPingQueueCount();

	case UI_LAN_CLEARPING:
		LAN_ClearPing( args[1] );
		return 0;

	case UI_LAN_GETPING:
		VM_CheckBuffer( args[2], args[3] );
		LAN_GetPing( args[1], VMR(2), args[3], VMR(4) );
		return 0;

	case UI_LAN_GETPINGINFO:
		VM_CheckBuffer( args[2], args[3] );
		LAN_GetPingInfo( args[1], VMR(2), args[3] );
		return 0;

	case UI_LAN_GETSERVERCOUNT:
		return LAN_GetServerCount(args[1]);

	case UI_LAN_GETSERVERADDRESSSTRING:
		VM_CheckBuffer( args[3], args[4] );
		LAN_GetServerAddressString( args[1], args[2], VMR(3), args[4] );
		return 0;

	case UI_LAN_GETSERVERINFO:
		VM_CheckBuffer( args[3], args[4] );
		LAN_GetServerInfo( args[1], args[2], VMA(3), args[4] );
		return 0;

	case UI_LAN_GETSERVERPING:
		return LAN_GetServerPing( args[1], args[2] );

	case UI_LAN_MARKSERVERVISIBLE:
		LAN_MarkServerVisible( args[1], args[2], args[3] );
		return 0;

	case UI_LAN_SERVERISVISIBLE:
		return LAN_ServerIsVisible( args[1], args[2] );

	case UI_LAN_UPDATEVISIBLEPINGS:
		return LAN_UpdateVisiblePings( args[1] );

	case UI_LAN_RESETPINGS:
		LAN_ResetPings( args[1] );
		return 0;

	case UI_LAN_SERVERSTATUS:
		VM_CheckRange( args[2], args[2] ? args[3] : 0 );
		return LAN_GetServerStatus( VMA(1), VMA(2), args[3] );

	case UI_LAN_COMPARESERVERS:
		return LAN_CompareServers( args[1], args[2], args[3], args[4], args[5] );

	case UI_MEMORY_REMAINING:
		return Hunk_MemoryRemaining();

	case UI_GET_CDKEY:
		CLUI_GetCDKey( VMR(1), args[2] );
		return 0;

	case UI_SET_CDKEY:
		if (!is_standalone)
			CLUI_SetCDKey( VMR(1) );
		return com_stef;	// (Elite Force asks whether it is a good one)
	
	case UI_SET_PBCLSTATUS:
	case UI_WOP_GET_VOICEMUTECLIENT:	// (there is no voice chat)
	case UI_WOP_GET_VOICEMUTEALL:
	case UI_WOP_GET_VOICEGAIN:
		return 0;	

	case UI_R_REGISTERFONT:
		re.RegisterFont( VMA(1), args[2], VMR(3));
		return 0;

	case UI_MEMSET:
		VM_CheckRange( args[1], args[3] );
		Com_Memset( VMR(1), args[2], args[3] );
		return com_wolf ? args[1] : 0;

	case UI_MEMCPY:
		VM_CheckRange( args[1], args[3] );
		VM_CheckRange( args[2], args[3] );
		memmove( VMR(1), VMR(2), args[3] );
		return com_wolf ? args[1] : 0;

	case UI_STRNCPY:
		VM_CheckRange( args[1], args[3] );
		strncpy( VMR(1), VMR(2), args[3] );
		return args[1];

	case UI_SIN:
		return FloatAsInt( sin( VMF(1) ) );

	case UI_COS:
		return FloatAsInt( cos( VMF(1) ) );

	case UI_ATAN2:
		return FloatAsInt( atan2( VMF(1), VMF(2) ) );

	case UI_SQRT:
		return FloatAsInt( sqrt( VMF(1) ) );

	case UI_FLOOR:
		return FloatAsInt( floor( VMF(1) ) );

	case UI_CEIL:
		return FloatAsInt( ceil( VMF(1) ) );

	case UI_PC_ADD_GLOBAL_DEFINE:
		return PC_AddGlobalDefine( VMR(1) );
	case UI_PC_LOAD_SOURCE:
		return PC_LoadSourceHandle( VMR(1) );
	case UI_PC_FREE_SOURCE:
		return PC_FreeSourceHandle( args[1] );
	case UI_PC_READ_TOKEN:
		return PC_ReadTokenHandle( args[1], VMR(2) );
	case UI_PC_SOURCE_FILE_AND_LINE:
		return PC_SourceFileAndLine( args[1], VMR(2), VMR(3) );

	case UI_S_STOPBACKGROUNDTRACK:
		S_StopBackgroundTrack();
		return 0;
	case UI_S_STARTBACKGROUNDTRACK:
		if ( com_wolf )
			S_FadeInBackgroundTrack( VMA(1), VMA(2), args[3] );
		else
			S_StartBackgroundTrack( VMA(1), VMA(2));
		return 0;

	case UI_REAL_TIME:
		return Com_RealTime( VMA(1) );

	case UI_CIN_PLAYCINEMATIC:
	  Com_DPrintf("UI_CIN_PlayCinematic\n");
	  return CIN_PlayCinematic(VMR(1), args[2], args[3], args[4], args[5], args[6]);

	case UI_CIN_STOPCINEMATIC:
	  return CIN_StopCinematic(args[1]);

	case UI_CIN_RUNCINEMATIC:
	  return CIN_RunCinematic(args[1]);

	case UI_CIN_DRAWCINEMATIC:
	  CIN_DrawCinematic(args[1]);
	  return 0;

	case UI_CIN_SETEXTENTS:
	  CIN_SetExtents(args[1], args[2], args[3], args[4], args[5]);
	  return 0;

	case UI_R_REMAP_SHADER:
		re.RemapShader( VMR(1), VMR(2), VMA(3) );
		return 0;

	case UI_VERIFY_CDKEY:
		return CL_CDKeyValidate(VMR(1), VMA(2));
		
	// Elite Force
	case STEF_UI_LAN_GETLOCALSERVERCOUNT:
		return LAN_GetServerCount( AS_LOCAL );
	case STEF_UI_LAN_GETLOCALSERVERADDRESSSTRING:
		VM_CheckBuffer( args[2], args[3] );
		LAN_GetServerAddressString( AS_LOCAL, args[1], VMR(2), args[3] );
		return 0;
	case STEF_UI_LAN_GETGLOBALSERVERCOUNT:
		return LAN_GetServerCount( AS_GLOBAL );
	case STEF_UI_LAN_GETGLOBALSERVERADDRESSSTRING:
		VM_CheckBuffer( args[2], args[3] );
		LAN_GetServerAddressString( AS_GLOBAL, args[1], VMR(2), args[3] );
		return 0;

	// Wolfenstein
	case WOLF_UI_CL_GETLIMBOSTRING:
		return CL_GetLimboString( args[1], VMR( 2 ) );
		// -NERVE - SMF

	// New in IORTCW
	case WOLF_UI_ALLOC:
		return VM_Alloc( args[1] );

	default:
		Com_Error( ERR_DROP, "Bad UI system trap: %ld", (long int) args[0] );

	}

	return 0;
}

/*
====================
CL_ShutdownUI
====================
*/
void CL_ShutdownUI( void ) {
	Key_SetCatcher( Key_GetCatcher( ) & ~KEYCATCH_UI );
	cls.uiStarted = qfalse;
	if ( !uivm ) {
		return;
	}
	VM_Shutdown( &uivm, UI_SHUTDOWN );
}

/*
====================
CL_InitUI
====================
*/
#define UI_OLD_API_VERSION	4

void CL_InitUI( void ) {
	intptr_t	v = 0;
	int			expected;
	qboolean	started, fallBack;
	vmInterpret_t		interpret;

	ui_pointerShader = 0;
	// load the dll or bytecode
	interpret = Cvar_VariableValue("vm_ui");
	if(cl_connectedToPureServer && !com_wolf)
	{
		// if sv_pure is set we only allow qvms to be loaded
		if(interpret != VMI_COMPILED && interpret != VMI_BYTECODE)
			interpret = VMI_COMPILED;
	}

	uivm = VM_Create( "ui", CL_UISystemCalls, interpret );
	if ( !uivm ) {
		Com_Error( ERR_FATAL, "VM_Create on UI failed" );
	}

	if (com_stef) {
		// its menu is not to ask for a CD key: no server checks them now
		Cvar_SetValue( "ui_cdkeychecked2", 1 );
	}

	// sanity check, and init for this gamestate
	expected = com_wolf ? WOLF_UI_API_VERSION : UI_API_VERSION;
	started = VM_TryCall( uivm, &v, UI_GETAPIVERSION, 0 );
	if ( started && ( v == expected || ( v == UI_OLD_API_VERSION && !com_wolf ) )
			&& VM_TryCall( uivm, NULL, UI_INIT, clc.state >= CA_AUTHORIZING && clc.state < CA_ACTIVE ) ) {
		return;
	}

	// Free uivm now, so UI_SHUTDOWN doesn't get called later.
	fallBack = VM_FallBackUI( uivm );
	VM_Free( uivm );
	uivm = NULL;
	if ( fallBack ) {
		CL_InitUI();
	} else if ( started && v != expected ) {
		Com_Error( ERR_DROP, "User Interface is version %d, expected %d", (int)v, expected );
	} else {
		Com_Error( ERR_FATAL, "The menus do not work" );
	}
}

qboolean UI_usesUniqueCDKey( void ) {
	if (uivm && !com_stef) {
		return (VM_Call( uivm, 0, com_wolf ? WOLF_UI_HASUNIQUECDKEY : UI_HASUNIQUECDKEY ) == qtrue);
	} else {
		return qfalse;
	}
}

/*
====================
UI_GameCommand

See if the current console command is claimed by the ui
====================
*/
qboolean UI_GameCommand( void ) {
	if ( !uivm ) {
		return qfalse;
	}

	return VM_Call( uivm, 1, com_wolf ? WOLF_UI_CONSOLE_COMMAND : UI_CONSOLE_COMMAND, cls.realtime );
}

SS_REGIONS( SS_ClUi ) {
	SS_VAR( uivm );
}
