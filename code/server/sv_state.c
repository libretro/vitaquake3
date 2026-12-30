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
/* sv_state.c -- what of a savestate means something to another run
 *
 * A state is an image of this run's memory (qcommon/savestate.c), and good for
 * nothing after another map or in another run of the core. This is the part of
 * it that then does: which map it is and what the game was told, the memory of
 * the game's virtual machine, which has no address of ours in it, and what the
 * server and the bot library know that the game has only numbers of.
 *
 * To load it, the map is started as if from a menu, and once the game is up it
 * gets its memory back. The clients then connect as to any new map, but each
 * takes the seat that it had, and the game is not told: to it nobody was gone.
 * Until they are back it stands still.
 *
 * Return to Castle Wolfenstein has more to it: the briefing, a cutscene, the
 * music and the fog, which its cgame is told of once, and the saved game that a
 * mission starts again from. */

#include "server.h"
#include "sv_bot.h"
#include "../qcommon/vm_local.h"
#include "../libretro/net_link.h"

#define KEEP_MAX_CVARS		1024
#define KEEP_MAX_FILES		16
#define KEEP_WAIT_MSEC		10000		/* for the other consoles */
#define KEEP_CAMERA_BLACK	1500		/* msec */
#define KEEP_CS_SCREENFADE	28			/* Wolfenstein's CS_SCREENFADE */
#define KEEP_CS_FOGVARS		29			/* and CS_FOGVARS */

typedef enum {
	KEEP_NOTHING,
	KEEP_MENU,
	KEEP_MATCH,			/* that this console runs */
	KEEP_JOINED			/* that another console on the link runs */
} keepKind_t;

typedef enum {
	SEAT_FREE,
	SEAT_BOT,
	SEAT_LOCAL,			/* who plays at this console */
	SEAT_LINK			/* at another on the link */
} seatKind_t;

/* where the game has the handle of a file */
typedef struct {
	int				where;
	fileHandle_t	file;
} keepFile_t;

/* what must be the same for the game's memory to fit */
typedef struct {
	int		mapChecksum;
	int		instructionCount, dataAlloc, stackBottom;
	int		gentities, gentitySize, gameClients, gameClientSize, shared;
	int		maxclients;
} keepFit_t;

typedef struct {
	keepFit_t	fit;
	int			num_entities;
	int			time, svsTime, timeResidual, restartTime;
	int			heapAlloc, heapAllocTop;	/* of the game's VM */
} keepServer_t;

/* in the images too */
static struct {
	int			numCvars;
	int			cvars[KEEP_MAX_CVARS];		/* where the game has its vmCvar_t's */
	int			numFiles;
	keepFile_t	files[KEEP_MAX_FILES];
	char		seats[MOST_CLIENTS];		/* seatKind_t of those that are awaited */
	byte		links[MOST_CLIENTS];		/* their numbers on the link */
	int			waited;						/* msec for those on the link */
	/* Wolfenstein: what its cgame was told, and will be again */
	qboolean	briefing;					/* the menu before the mission is up */
	char		camera[MAX_QPATH];			/* the command that started a cutscene, */
	int			cameraTime;					/* and sv.time when it did */
	char		music[MAX_QPATH];			/* after a load: what to play */
} sv_keep;

/* a state that is about to be loaded */
static struct {
	ssStream_t	stream;
	byte		*data;
	byte		*memory;					/* the game's */
	size_t		memorySize;
	qboolean	begun, spawning;
} sv_kept;

SS_REGIONS( SS_SvState ) {
	SS_VAR( sv_keep );
}

/*
=============================================================================

what the game has only numbers of

=============================================================================
*/

void SV_StateNewGame( void ) {
	Com_Memset( &sv_keep, 0, sizeof( sv_keep ) );
}

void SV_StateCvar( int where ) {
	int		i;

	for ( i = 0; i < sv_keep.numCvars; i++ ) {
		if ( sv_keep.cvars[i] == where ) {
			return;
		}
	}
	if ( where && i < KEEP_MAX_CVARS ) {
		sv_keep.cvars[sv_keep.numCvars++] = where;
	}
}

void SV_StateFile( int where, fileHandle_t file ) {
	int		i;

	for ( i = 0; i < sv_keep.numFiles && sv_keep.files[i].where != where; i++ ) {
		continue;
	}
	if ( !where || i == KEEP_MAX_FILES ) {
		return;
	}
	if ( i == sv_keep.numFiles ) {
		sv_keep.numFiles++;
	}
	sv_keep.files[i].where = where;
	sv_keep.files[i].file = file;
}

void SV_StateFileClosed( fileHandle_t file ) {
	int		i;

	for ( i = 0; file && i < sv_keep.numFiles; i++ ) {
		if ( sv_keep.files[i].file == file ) {
			sv_keep.files[i] = sv_keep.files[--sv_keep.numFiles];
			return;
		}
	}
}

qboolean SV_StateSpawning( void ) {
	return sv_kept.spawning;
}

/* The int at where in the game's memory, or NULL */
static int *SV_StateInt( byte *memory, int where ) {
	if ( where <= 0 || ( where & 3 ) || where > gvm->dataAlloc - (int)sizeof( vmCvar_t ) ) {
		return NULL;
	}
	return (int *)( memory + where );
}

/*
=============================================================================

Return to Castle Wolfenstein's mission

=============================================================================
*/

/* What the game has in files: the saved game that the level starts from again
 * when the player is dead, and on the way to the next level, what is taken along
 * there. Each is read once for all states until there is another. */
static struct {
	const char	*const name;
	byte		*data;
	int			size;
	qboolean	known;
} sv_saved[2] = {
	{ "save/current.svg", NULL, 0, qfalse },
	{ "save/current.psw", NULL, 0, qfalse }
};

#define KEEP_SAVED_MAX	( 8 << 20 )

static void SV_StateFreeSaved( int i ) {
	free( sv_saved[i].data );
	sv_saved[i].data = NULL;
	sv_saved[i].size = 0;
	sv_saved[i].known = qfalse;
}

void SV_StateSaved( void ) {
	SV_StateFreeSaved( 0 );
	SV_StateFreeSaved( 1 );
}

static void SV_StateReadSaved( int i ) {
	byte	*file;
	int		size;

	if ( sv_saved[i].known ) {
		return;
	}
	sv_saved[i].known = qtrue;
	size = FS_ReadFile( sv_saved[i].name, (void **)&file );
	if ( size <= 0 || !file ) {
		return;
	}
	if ( size <= KEEP_SAVED_MAX && ( sv_saved[i].data = malloc( size ) ) != NULL ) {
		Com_Memcpy( sv_saved[i].data, file, size );
		sv_saved[i].size = size;
	}
	FS_FreeFile( file );
}

static void SV_StateKeepSaved( ssStream_t *s, qboolean load, int i, qboolean wanted ) {
	int		size = 0;

	if ( !load && wanted ) {
		SV_StateReadSaved( i );
		size = sv_saved[i].size;
	}
	SS_Keep( s, load, &size, sizeof( size ) );
	if ( s->failed || size < 0 || size > KEEP_SAVED_MAX
		|| ( load && (size_t)size > s->size - s->pos ) ) {
		s->failed = qtrue;
		return;
	}
	if ( !size ) {
		return;
	}
	if ( !load ) {
		SS_Write( s, sv_saved[i].data, size );
		return;
	}
	SV_StateFreeSaved( i );
	if ( ( sv_saved[i].data = malloc( size ) ) == NULL ) {
		s->failed = qtrue;
		return;
	}
	SS_Read( s, sv_saved[i].data, size );
	if ( !s->failed ) {
		sv_saved[i].size = size;
		sv_saved[i].known = qtrue;
		FS_WriteFile( sv_saved[i].name, sv_saved[i].data, size );
	}
}

/* What the game tells its cgame that has no other trace: a cgame that starts
 * anew has to hear it again. */
void SV_StateCommand( const char *text ) {
	if ( !strncmp( text, "rockandroll", 11 ) ) {
		sv_keep.briefing = qtrue;
	} else if ( !strncmp( text, "startCam ", 9 ) ) {
		Q_strncpyz( sv_keep.camera, text, sizeof( sv_keep.camera ) );
		sv_keep.cameraTime = sv.time;
	}
}

/* the mission is shown: the player has left the briefing */
void SV_StateShown( void ) {
	sv_keep.briefing = qfalse;
}

static void SV_StateMission( ssStream_t *s, qboolean load ) {
	char	music[MAX_QPATH] = "";
	int		camera = -1;

	if ( !load ) {
		Cvar_VariableStringBuffer( "s_currentMusic", music, sizeof( music ) );
		if ( CL_StateCamera() ) {
			camera = sv.time - sv_keep.cameraTime;
		}
	}
	SS_KeepString( s, load, music, sizeof( music ) );
	SS_Keep( s, load, &sv_keep.briefing, sizeof( sv_keep.briefing ) );
	SS_KeepString( s, load, sv_keep.camera, sizeof( sv_keep.camera ) );
	SS_Keep( s, load, &camera, sizeof( camera ) );
	if ( load ) {
		Q_strncpyz( sv_keep.music, music, sizeof( sv_keep.music ) );
		sv_keep.cameraTime = sv.time - camera;
		if ( camera < 0 ) {
			sv_keep.camera[0] = '\0';
		}
	}
	SV_StateKeepSaved( s, load, 0, qtrue );
	/* (persid says that there is something, which only the next level reads) */
	SV_StateKeepSaved( s, load, 1, Cvar_VariableIntegerValue( "persid" ) != 0 );
}

/* The player is back, with a cgame that knows nothing. */
static void SV_StateTell( client_t *cl ) {
	const char	*fog = sv.configstrings[KEEP_CS_FOGVARS];

	/* as the game does for a saved game of its own; the last number is how
	 * long the change takes */
	if ( strlen( fog ) > 1 ) {
		char	now[MAX_QPATH], *last;

		Q_strncpyz( now, fog, sizeof( now ) );
		last = strrchr( now, ' ' );
		if ( last && last[1] ) {
			last[1] = '0';
			last[2] = '\0';
		}
		Cvar_Set( "r_savegameFogColor", now );
	} else if ( fog[0] ) {
		Cvar_Set( "r_savegameFogColor", "none" );
	}
	if ( sv_keep.music[0] && Q_stricmp( sv_keep.music, Cvar_VariableString( "s_currentMusic" ) ) ) {
		SV_SendServerCommand( cl, "mu_start %s 1000\n", sv_keep.music );
	}
	/* the picture as dark as it was, which a new cgame does not look for */
	if ( sv.configstrings[KEEP_CS_SCREENFADE][0] ) {
		SV_SendServerCommand( cl, "cs %i \"%s\"\n", KEEP_CS_SCREENFADE, sv.configstrings[KEEP_CS_SCREENFADE] );
	}
	if ( !Cvar_VariableIntegerValue( "g_reloading" ) ) {
		SV_SendServerCommand( cl, "snd_fade 1 1000" );
	}
	if ( sv_keep.briefing && Cvar_VariableIntegerValue( "cg_norender" ) ) {
		SV_SendServerCommand( cl, "rockandroll\n" );
	}
	if ( sv_keep.camera[0] ) {
		const int	since = sv.time - sv_keep.cameraTime;
		char		*black = strrchr( sv_keep.camera, ' ' );

		/* "startCam name 1": from black, which takes that long */
		if ( since > KEEP_CAMERA_BLACK && !strcmp( black, " 1" ) ) {
			black[1] = '0';
		}
		Cam_Skip( since );
		SV_SendServerCommand( cl, "%s", sv_keep.camera );
	}
}

/*
=============================================================================

written

=============================================================================
*/

static void SV_StateFit( keepFit_t *fit ) {
	Com_Memset( fit, 0, sizeof( *fit ) );
	fit->mapChecksum = Cvar_VariableIntegerValue( "sv_mapChecksum" );
	fit->instructionCount = gvm->instructionCount;
	fit->dataAlloc = gvm->dataAlloc;
	fit->stackBottom = gvm->stackBottom;
	fit->gentities = (byte *)sv.gentities - gvm->dataBase;
	fit->gentitySize = sv.gentitySize;
	fit->gameClients = (byte *)sv.gameClients - gvm->dataBase;
	fit->gameClientSize = sv.gameClientSize;
	fit->shared = sv_gameShared;
	fit->maxclients = sv_maxclients->integer;
}

static keepKind_t SV_StateKind( void ) {
	int		i;

	if ( !com_sv_running->integer ) {
		i = CL_StateHost();
		return i == -1 ? KEEP_MENU : i >= 0 ? KEEP_JOINED : KEEP_NOTHING;
	}
	if ( sv.state != SS_GAME || !gvm || VM_IsNative( gvm ) || !Hunk_BelowMarks( gvm->dataBase ) ) {
		return KEEP_NOTHING;
	}
	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		const client_t	*cl = &svs.clients[i];

		if ( cl->state >= CS_CONNECTED && cl->netchan.remoteAddress.type != NA_BOT
			&& cl->netchan.remoteAddress.type != NA_LOOPBACK
			&& cl->netchan.remoteAddress.type != NA_LINK ) {
			return KEEP_NOTHING;	/* it could not come back */
		}
	}
	return KEEP_MATCH;
}

static void SV_StateGame( ssStream_t *s ) {
	char	name[MAX_QPATH];

	Q_strncpyz( name, BASEGAME ? BASEGAME : "", sizeof( name ) );
	SS_KeepString( s, qfalse, name, sizeof( name ) );
	Cvar_VariableStringBuffer( "fs_game", name, sizeof( name ) );
	SS_KeepString( s, qfalse, name, sizeof( name ) );
}

static void SV_StateWriteMatch( ssStream_t *s ) {
	static byte		registered[MAX_CVARS];
	keepServer_t	k;
	char			map[MAX_QPATH];
	int				i, n, *handle;

	Com_Memset( &k, 0, sizeof( k ) );
	SV_StateFit( &k.fit );
	k.num_entities = sv.num_entities;
	k.time = sv.time;
	k.svsTime = svs.time;
	k.timeResidual = sv.timeResidual;
	k.restartTime = sv.restartTime;
	k.heapAlloc = gvm->heapAlloc;
	k.heapAllocTop = gvm->heapAllocTop;
	Cvar_VariableStringBuffer( "mapname", map, sizeof( map ) );
	SS_KeepString( s, qfalse, map, sizeof( map ) );

	Com_Memset( registered, 0, sizeof( registered ) );
	for ( i = 0; i < sv_keep.numCvars; i++ ) {
		handle = SV_StateInt( gvm->dataBase, sv_keep.cvars[i] );
		if ( handle && (unsigned)*handle < MAX_CVARS ) {
			registered[*handle] = 1;
		}
	}
	Cvar_KeepMatch( s, qfalse, registered );
	SS_Write( s, &k, sizeof( k ) );

	for ( i = 0; i < sv_keep.numCvars; i++ ) {
		handle = SV_StateInt( gvm->dataBase, sv_keep.cvars[i] );
		if ( handle && Cvar_NameOf( *handle ) ) {
			char	name[MAX_CVAR_VALUE_STRING];

			SS_Write( s, &sv_keep.cvars[i], sizeof( sv_keep.cvars[i] ) );
			Q_strncpyz( name, Cvar_NameOf( *handle ), sizeof( name ) );
			SS_KeepString( s, qfalse, name, sizeof( name ) );
		}
	}
	n = 0;
	SS_Write( s, &n, sizeof( n ) );

	for ( i = 0; i < GAME_MAX_CONFIGSTRINGS; i++ ) {
		if ( sv.configstrings[i] && sv.configstrings[i][0] ) {
			SS_Write( s, &i, sizeof( i ) );
			SS_KeepString( s, qfalse, sv.configstrings[i], BIG_INFO_STRING );
		}
	}
	n = -1;
	SS_Write( s, &n, sizeof( n ) );

	CM_KeepAreaPortals( s, qfalse );
	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		client_t	*cl = &svs.clients[i];
		char		seat = sv_keep.seats[i];
		byte		link = sv_keep.links[i];

		if ( cl->state >= CS_CONNECTED ) {
			seat = cl->netchan.remoteAddress.type == NA_BOT ? SEAT_BOT
				: cl->netchan.remoteAddress.type == NA_LINK ? SEAT_LINK : SEAT_LOCAL;
			link = seat == SEAT_LINK ? cl->netchan.remoteAddress.ip[0] : 0;
		}
		SS_Write( s, &seat, sizeof( seat ) );
		if ( seat != SEAT_FREE ) {
			SS_Write( s, &link, sizeof( link ) );
			SS_KeepString( s, qfalse, cl->userinfo, sizeof( cl->userinfo ) );
			SS_Write( s, &cl->lastUsercmd, sizeof( cl->lastUsercmd ) );
		}
	}
	SV_BOTS->KeepStates( s, qfalse );
	if ( com_wolf ) {
		SV_StateMission( s, qfalse );
	}
}

void SV_StateWrite( ssStream_t *s ) {
	const int	kind = SV_StateKind();
	const int	host = CL_StateHost();

	SS_Write( s, &kind, sizeof( kind ) );
	SV_StateGame( s );
	NETLINK_Keep( s, qfalse );
	if ( kind == KEEP_JOINED ) {
		SS_Write( s, &host, sizeof( host ) );
	} else if ( kind == KEEP_MATCH ) {
		SV_StateWriteMatch( s );
	}
}

/*
=============================================================================

loaded

=============================================================================
*/

void SV_StateForget( void ) {
	free( sv_kept.data );
	free( sv_kept.memory );
	Com_Memset( &sv_kept, 0, sizeof( sv_kept ) );
}

qboolean SV_StatePending( void ) {
	return sv_kept.data != NULL;
}

/* The state is taken over here, and loaded in the next frame: that is for the
 * engine to do in its own time. memory is the game's, or NULL, and is ours from
 * now on. */
qboolean SV_StateTake( const byte *data, size_t size, byte *memory, size_t memorySize ) {
	ssStream_t	s;
	char		game[MAX_QPATH], mod[MAX_QPATH], map[MAX_QPATH];
	int			kind = KEEP_NOTHING;

	Com_Memset( &s, 0, sizeof( s ) );
	s.data = (byte *)data;
	s.size = size;
	SS_Read( &s, &kind, sizeof( kind ) );
	SS_KeepString( &s, qtrue, game, sizeof( game ) );
	SS_KeepString( &s, qtrue, mod, sizeof( mod ) );
	if ( s.failed || kind <= KEEP_NOTHING || kind > KEEP_JOINED
		|| Q_stricmp( game, BASEGAME ? BASEGAME : "" )
		|| ( com_fullyInitialized && Q_stricmp( mod, Cvar_VariableString( "fs_game" ) ) )
		|| ( kind == KEEP_MATCH && !memory ) ) {
		free( memory );
		return qfalse;
	}
	if ( kind == KEEP_MATCH && com_fullyInitialized ) {
		ssStream_t	look = s;

		NETLINK_KeepSkip( &look );
		SS_KeepString( &look, qtrue, map, sizeof( map ) );
		if ( look.failed || FS_ReadFile( va( "maps/%s.bsp", map ), NULL ) <= 0 ) {
			free( memory );
			return qfalse;
		}
	}

	SV_StateForget();
	sv_kept.data = malloc( size );
	if ( !sv_kept.data ) {
		free( memory );
		return qfalse;
	}
	Com_Memcpy( sv_kept.data, data, size );
	s.data = sv_kept.data;
	sv_kept.memory = memory;
	sv_kept.memorySize = memorySize;
	/* the bus is loaded along with this, and goes on from where it was */
	NETLINK_Keep( &s, qtrue );
	sv_kept.stream = s;
	return qtrue;
}

static void SV_StateFail( void ) {
	SV_StateForget();
	Com_Error( ERR_DROP, "The save state does not fit this game" );
}

/* The game is up, on the map of the state: what it had becomes what it has. */
static void SV_StateRestore( ssStream_t *s, const keepServer_t *k ) {
	keepFit_t		fit;
	keepFile_t		files[KEEP_MAX_FILES];
	char			text[BIG_INFO_STRING];
	int				i, linked, *value;
	sharedEntity_t	*ent;

	SV_StateFit( &fit );
	if ( memcmp( &fit, &k->fit, sizeof( fit ) ) || k->num_entities < 0
		|| k->num_entities > MAX_GENTITIES
		|| k->heapAlloc < gvm->heapLength || k->heapAllocTop < k->heapAlloc
		|| k->heapAllocTop > gvm->stackBottom
		|| sv_kept.memorySize != (size_t)gvm->dataAlloc ) {
		SV_StateFail();
	}

	/* the files that the new one has open, such as its log */
	Com_Memcpy( files, sv_keep.files, sizeof( files ) );
	Com_Memcpy( gvm->dataBase, sv_kept.memory, sv_kept.memorySize );
	gvm->heapAlloc = k->heapAlloc;
	gvm->heapAllocTop = k->heapAllocTop;
	for ( i = 0; i < sv_keep.numFiles; i++ ) {
		value = SV_StateInt( gvm->dataBase, files[i].where );
		if ( value ) {
			*value = files[i].file;
		}
	}

	/* a cvar's number is another in each run */
	sv_keep.numCvars = 0;
	for ( ;; ) {
		int		where = 0;

		SS_Read( s, &where, sizeof( where ) );
		if ( !where || s->failed ) {
			break;
		}
		SS_KeepString( s, qtrue, text, MAX_CVAR_VALUE_STRING );
		value = SV_StateInt( gvm->dataBase, where );
		if ( value && text[0] ) {
			vmCvar_t	*cvar = (vmCvar_t *)value;

			cvar->handle = Cvar_HandleFor( text, cvar->modificationCount );
			SV_StateCvar( where );
		}
	}

	for ( i = 0; i < GAME_MAX_CONFIGSTRINGS; i++ ) {
		if ( i != CS_SYSTEMINFO && sv.configstrings[i][0] ) {
			Z_Free( sv.configstrings[i] );
			sv.configstrings[i] = CopyString( "" );
		}
	}
	for ( ;; ) {
		i = -1;
		SS_Read( s, &i, sizeof( i ) );
		if ( i < 0 || i >= GAME_MAX_CONFIGSTRINGS || s->failed ) {
			break;
		}
		SS_KeepString( s, qtrue, text, sizeof( text ) );
		if ( i != CS_SYSTEMINFO ) {
			Z_Free( sv.configstrings[i] );
			sv.configstrings[i] = CopyString( text );
		}
	}

	sv.num_entities = k->num_entities;
	sv.time = k->time;
	sv.timeResidual = k->timeResidual;
	sv.restartTime = k->restartTime;
	svs.time = k->svsTime;

	CM_KeepAreaPortals( s, qtrue );
	SV_ClearWorld();
	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		Com_Memset( &sv.svEntities[i], 0, sizeof( sv.svEntities[i] ) );
	}
	for ( i = 0; i < sv.num_entities; i++ ) {
		ent = SV_GentityNum( i );
		if ( SV_R( ent )->linked ) {
			linked = SV_R( ent )->linkcount;
			SV_LinkEntity( ent );
			SV_R( ent )->linkcount = linked;
		}
	}
	SV_CreateBaseline();
}

static void SV_StateSeats( ssStream_t *s ) {
	int		i;

	Com_Memset( sv_keep.seats, 0, sizeof( sv_keep.seats ) );
	sv_keep.waited = 0;
	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		client_t	*cl = &svs.clients[i];
		char		seat = SEAT_FREE;

		SV_FreeClient( cl );
		Com_Memset( cl, 0, sizeof( *cl ) );
		SV_SetReliableCommands( cl );
		SS_Read( s, &seat, sizeof( seat ) );
		if ( seat == SEAT_FREE || s->failed ) {
			continue;
		}
		SS_Read( s, &sv_keep.links[i], sizeof( sv_keep.links[i] ) );
		SS_KeepString( s, qtrue, cl->userinfo, sizeof( cl->userinfo ) );
		SS_Read( s, &cl->lastUsercmd, sizeof( cl->lastUsercmd ) );
		Q_strncpyz( cl->name, Info_ValueForKey( cl->userinfo, "name" ), sizeof( cl->name ) );
		if ( seat != SEAT_BOT ) {
			sv_keep.seats[i] = seat;
			continue;
		}
		/* as in SV_BotAllocateClient */
		cl->gentity = SV_GentityNum( i );
		cl->state = CS_ACTIVE;
		cl->lastPacketTime = svs.time;
		cl->netchan.remoteAddress.type = NA_BOT;
		cl->rate = 16384;
		cl->deltaMessage = -1;
	}
}

static void SV_StateLoadMatch( ssStream_t *s ) {
	keepServer_t	k;
	ssStream_t		cvars;
	char			map[MAX_QPATH];

	SS_KeepString( s, qtrue, map, sizeof( map ) );
	if ( s->failed || FS_ReadFile( va( "maps/%s.bsp", map ), NULL ) <= 0 ) {
		SV_StateFail();
	}

	/* the menu's music, a film, another match: all of it goes */
	SV_Shutdown( "Loading a save state" );
	CL_Disconnect( qtrue );

	cvars = *s;
	Cvar_KeepMatch( s, qtrue, NULL );
	SS_Read( s, &k, sizeof( k ) );
	if ( s->failed ) {
		SV_StateFail();
	}
	sv_kept.spawning = qtrue;
	SV_SpawnServer( map, qtrue );
	sv_kept.spawning = qfalse;
	Cvar_KeepMatch( &cvars, qtrue, NULL );
	SV_StateRestore( s, &k );
	SV_StateSeats( s );
	SV_BOTS->KeepStates( s, qtrue );
	if ( com_wolf ) {
		SV_StateMission( s, qtrue );
	}
	if ( s->failed ) {
		SV_StateFail();
	}
}

/* In a frame of the engine, before the server's */
void SV_StateResume( void ) {
	ssStream_t	s;
	int			kind = KEEP_NOTHING, host = -1;
	char		name[MAX_QPATH];

	if ( !sv_kept.data ) {
		return;
	}
	Com_AheadHold();
	if ( sv_kept.begun ) {
		SV_StateForget();			/* an error put an end to it */
		return;
	}
	sv_kept.begun = qtrue;
	s = sv_kept.stream;
	s.pos = 0;
	SS_Read( &s, &kind, sizeof( kind ) );
	SS_KeepString( &s, qtrue, name, sizeof( name ) );
	SS_KeepString( &s, qtrue, name, sizeof( name ) );
	NETLINK_KeepSkip( &s );
	if ( Q_stricmp( name, Cvar_VariableString( "fs_game" ) ) ) {
		SV_StateFail();
	}
	if ( kind == KEEP_MATCH ) {
		SV_StateLoadMatch( &s );
	} else if ( kind == KEEP_JOINED ) {
		SS_Read( &s, &host, sizeof( host ) );
		if ( host >= 0 && host < NETLINK_EVERYONE ) {
			Cbuf_AddText( va( "connect link%i\n", host ) );
		}
	} else {
		/* (which a film ends with too, and the menu does not mind) */
		Cvar_Set( "nextmap", "" );
		Cbuf_AddText( "disconnect\n" );
	}
	SV_StateForget();
}

/*
=============================================================================

back in their seats

=============================================================================
*/

/* The slot of the client that asks to connect, if it has one, or -1 */
int SV_StateSeat( netadr_t from ) {
	const char	kind = from.type == NA_LOOPBACK ? SEAT_LOCAL : from.type == NA_LINK ? SEAT_LINK : SEAT_FREE;
	int			i, any = -1;

	for ( i = 0; kind != SEAT_FREE && i < sv_maxclients->integer; i++ ) {
		if ( sv_keep.seats[i] == kind && svs.clients[i].state == CS_FREE ) {
			if ( kind == SEAT_LOCAL || sv_keep.links[i] == from.ip[0] ) {
				return i;
			}
			any = any < 0 ? i : any;
		}
	}
	return any;
}

/* Whether one that is not here now has this slot */
qboolean SV_StateSeatKept( int num ) {
	return sv_keep.seats[num] != SEAT_FREE;
}

/* A client begins to play. If the game takes it that it always has, it goes on
 * from where it looked. */
qboolean SV_StateBegin( int num, const usercmd_t *cmd ) {
	byte	*ps = (byte *)sv.gameClients + sv.gameClientSize * num;
	int		i, *delta;
	float	*angles;

	if ( sv_keep.seats[num] == SEAT_FREE ) {
		return qfalse;
	}
	sv_keep.seats[num] = SEAT_FREE;
	if ( com_stef ) {
		delta = ( (stefPlayerState_t *)ps )->delta_angles;
		angles = ( (stefPlayerState_t *)ps )->viewangles;
	} else {
		delta = &GAME_PS( (playerState_t *)ps, delta_angles[0] );
		angles = &GAME_PS( (playerState_t *)ps, viewangles[0] );
	}
	for ( i = 0; i < 3; i++ ) {
		delta[i] = ANGLE2SHORT( angles[i] ) - ( cmd ? cmd->angles[i] : 0 );
	}
	if ( com_wolf ) {
		SV_StateTell( &svs.clients[num] );
	}
	return qtrue;
}

qboolean SV_StateWaits( void ) {
	int		i;

	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		if ( sv_keep.seats[i] != SEAT_FREE ) {
			return qtrue;
		}
	}
	return qfalse;
}

/* A frame in which the game stands still. Who is not back by the end of the
 * time there is for it has left. */
void SV_StateWait( int msec ) {
	int		i;

	svs.time += msec;
	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		if ( sv_keep.seats[i] == SEAT_LOCAL ) {
			return;
		}
	}
	sv_keep.waited += msec;
	if ( sv_keep.waited < KEEP_WAIT_MSEC && NETLINK_Others() ) {
		return;
	}
	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		if ( sv_keep.seats[i] == SEAT_FREE ) {
			continue;
		}
		sv_keep.seats[i] = SEAT_FREE;
		if ( svs.clients[i].state >= CS_CONNECTED ) {
			SV_DropClient( &svs.clients[i], "timed out" );
		} else {
			VM_Call( gvm, 1, GAME_CLIENT_DISCONNECT, i );
			SV_SetUserinfo( i, "" );
		}
	}
}
