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
/* net_link.c -- the game's network over a frontend's link bus: net_link.h
 *
 * What goes over the bus is what would go over UDP, one packet a message
 * (RetroArch's libretro-common/link/PROTOCOLS.md, "quake3-net"). The game looks
 * at its packets once a frame, so a frame is all the time there is to this
 * console: what it sends in one is stamped at that frame's end, and what lands
 * before a frame's end is what that frame sees. Every console thus knows a
 * frame ahead that nothing will come from another, and none waits for another
 * that runs at the same rate. A packet takes one frame.
 *
 * All of it is part of the savestates but the port itself, which stays attached
 * through them. */

#include "../client/client.h"
#include "net_link.h"

#define NETLINK_FRAME_TICKS	1000		/* of the port's clock */
#define NETLINK_STATIONS	8			/* whose names are kept */
#define NETLINK_SAY_MSEC	500			/* how often a console says what it is up to */
#define NETLINK_HEARD_MSEC	1800		/* and for how long that holds */
#define NETLINK_GONE_MSEC	3000		/* silent since somebody left: it was that one */
#define NETLINK_LATE_MSEC	100			/* until all that was sent before that has landed */
#define NETLINK_YIELD_MSEC	5000		/* after starting a match in which another's goes first */
#define NETLINK_SINGLE_PLAYER	2		/* g_gametype */

/* link_lobby, which the Link Play menu sets */
#define NETLINK_LOBBY_OUT	0
#define NETLINK_LOBBY_IN	1
#define NETLINK_LOBBY_HOST	2			/* it has started a match */

typedef struct {
	char	name[MAX_NAME_LENGTH];
	char	map[MAX_QPATH];				/* of the match it runs, or "" */
	int		heard;						/* com_frameTime + 1; 0: never */
} netlinkStation_t;

static struct retro_link_interface	s_netlink;
static retro_link_port_t			*s_netlinkPort;		/* NULL: no link bus */
static qboolean						s_netlinkInRun;		/* the bus takes packets now */
static int							s_netlinkBrowse;	/* the browsers are set: 1 for a link, -1 for none */

static struct {
	uint64_t			tick;			/* where this console stands on its port's clock */
	int					self;			/* its number on the bus, or -1 */
	int					others;
	int					said;			/* com_frameTime when it last said what it is up to */
	int					changed;		/* com_frameTime + 1 when the numbers on the bus did; 0:
										 * that is dealt with */
	qboolean			hostHeard;		/* and has the server been heard since */
	int					hosted;			/* com_frameTime when the lobby started a match */
	int					lobby;
	netlinkStation_t	stations[NETLINK_STATIONS];
} s_netlinkState;

SS_REGIONS( SS_NetLink ) {
	SS_VAR( s_netlinkState );
}

typedef struct {
	uint64_t	tick;
	int			self, others;
} netlinkKeep_t;

void NETLINK_Keep( ssStream_t *s, qboolean load )
{
	netlinkKeep_t	k;

	k.tick = s_netlinkState.tick;
	k.self = s_netlinkState.self;
	k.others = s_netlinkState.others;
	SS_Keep( s, load, &k, sizeof( k ) );
	if ( !load || s->failed )
		return;
	Com_Memset( &s_netlinkState, 0, sizeof( s_netlinkState ) );
	s_netlinkState.tick = k.tick;
	s_netlinkState.self = k.self;
	s_netlinkState.others = k.others;
}

void NETLINK_KeepSkip( ssStream_t *s )
{
	netlinkKeep_t	k;

	SS_Read( s, &k, sizeof( k ) );
}

/*
=============================================================================

the port

=============================================================================
*/

void NETLINK_Load( retro_environment_t environ_cb, int framerate )
{
	struct retro_link_port_info			port;
	const struct retro_link_port_info	*ports[2];

	NETLINK_Unload();
	if ( framerate <= 0 )
		return;

	Com_Memset( &port, 0, sizeof( port ) );
	port.protocol_id = RETRO_LINK_PROTOCOL_QUAKE3_NET;
	port.desc = "Network";
	port.clock_rate = (uint64_t)framerate * NETLINK_FRAME_TICKS;
	port.flags = RETRO_LINK_PORT_SHARED_MEDIUM;		/* no cable to plug: they are all on it */
	ports[0] = &port;
	ports[1] = NULL;

	Com_Memset( &s_netlink, 0, sizeof( s_netlink ) );
	s_netlink.interface_version = RETRO_LINK_INTERFACE_VERSION;
	s_netlink.ports = ports;
	if ( !environ_cb( RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &s_netlink ) )
		return;
	s_netlink.ports = NULL;
	s_netlinkPort = s_netlink.attach( port.port, port.protocol_id, port.clock_rate );
}

void NETLINK_Unload( void )
{
	if ( s_netlinkPort )
		s_netlink.detach( s_netlinkPort );
	s_netlinkPort = NULL;
	s_netlinkInRun = qfalse;
	s_netlinkBrowse = 0;
	Com_Memset( &s_netlinkState, 0, sizeof( s_netlinkState ) );
	s_netlinkState.self = -1;
}

void NETLINK_BeginRun( void )
{
	const uint64_t	end = s_netlinkState.tick + NETLINK_FRAME_TICKS;
	unsigned		count = 0;
	int				self, others;

	if ( !s_netlinkPort )
		return;
	s_netlink.advance( s_netlinkPort, s_netlinkState.tick, end, end, NULL );
	self = s_netlink.peers( s_netlinkPort, &count );
	others = count ? (int)count - 1 : 0;
	if ( self != s_netlinkState.self || others != s_netlinkState.others ) {
		s_netlinkState.self = self;
		s_netlinkState.others = others;
		s_netlinkState.changed = com_frameTime + 1;
		s_netlinkState.hostHeard = qfalse;
	}
	s_netlinkInRun = qtrue;
}

void NETLINK_EndRun( qboolean leave )
{
	if ( !s_netlinkPort )
		return;
	s_netlinkInRun = qfalse;
	s_netlinkState.tick += NETLINK_FRAME_TICKS;
	/* nothing before the end of the next frame either */
	s_netlink.advance( s_netlinkPort, s_netlinkState.tick,
		s_netlinkState.tick + NETLINK_FRAME_TICKS, s_netlinkState.tick, NULL );
	if ( leave ) {
		s_netlink.detach( s_netlinkPort );
		s_netlinkPort = NULL;
	}
}

void NETLINK_SendPacket( int length, const void *data, netadr_t to )
{
	/* Somebody has come or gone, and the server's number may be another. It
	 * knows its clients by their qports, so they tell everyone until they hear
	 * where it is. */
	if ( s_netlinkState.changed && !s_netlinkState.hostHeard && !com_sv_running->integer
		&& clc.state >= CA_CONNECTING && clc.serverAddress.type == NA_LINK
		&& to.ip[0] == clc.serverAddress.ip[0] )
		to.ip[0] = NETLINK_EVERYONE;

	/* one that is too long, or for a number that nobody has, is lost, as it
	 * would be on a network */
	if ( s_netlinkInRun && s_netlinkState.others )
		s_netlink.send_msg( s_netlinkPort, s_netlinkState.tick + NETLINK_FRAME_TICKS,
			to.ip[0] == NETLINK_EVERYONE ? RETRO_LINK_BROADCAST : to.ip[0], data, length );
}

qboolean NETLINK_StringToAdr( const char *s, netadr_t *adr )
{
	int number;

	if ( Q_stricmpn( s, "link", 4 ) || s[4] < '0' || s[4] > '9' )
		return qfalse;
	number = atoi( s + 4 );
	if ( number >= NETLINK_EVERYONE )
		return qfalse;
	Com_Memset( adr, 0, sizeof( *adr ) );
	adr->type = NA_LINK;
	adr->ip[0] = number;
	adr->port = BigShort( PORT_SERVER );
	return qtrue;
}

void NETLINK_HostHeard( void )
{
	/* (what it sent before it went is still on its way for a frame) */
	if ( !s_netlinkState.changed || com_frameTime - s_netlinkState.changed > NETLINK_LATE_MSEC )
		s_netlinkState.hostHeard = qtrue;
}

qboolean NETLINK_OnLink( void )
{
	return clc.state >= CA_CONNECTING && clc.serverAddress.type == NA_LINK;
}

qboolean NETLINK_Others( void )
{
	return s_netlinkInRun && s_netlinkState.others;
}

qboolean NETLINK_MayBe( netadr_t from, netadr_t known )
{
	return from.type == NA_LINK && known.type == NA_LINK;
}

int NETLINK_Qport( int qport )
{
	return ( qport & 0xFF00 ) | ( s_netlinkState.self & 0xFF );
}

/*
=============================================================================

who is there

=============================================================================
*/

/* What this console is up to, for the others' menus:
 *   linkHere "game" protocol "player"			its Link Play menu is up
 *   linkHost "game" protocol "player" "map"	it runs a match to join */
static void NETLINK_Say( const char *map )
{
	netadr_t	everyone;
	char		name[MAX_NAME_LENGTH];

	Com_Memset( &everyone, 0, sizeof( everyone ) );
	everyone.type = NA_LINK;
	everyone.ip[0] = NETLINK_EVERYONE;
	Cvar_VariableStringBuffer( "name", name, sizeof( name ) );
	NET_OutOfBandPrint( NS_CLIENT, everyone, "%s \"%s\" %i \"%s\" \"%s\"", map ? "linkHost" : "linkHere",
		com_gamename->string, com_protocol->integer, name, map ? map : "" );
}

/* A game's own list of the local servers is of those that were there when it was
 * opened. One that has started since then is asked for what it is, and its
 * answer puts it in the list. */
static void NETLINK_List( int from )
{
	netadr_t	server;
	int			i;

	if ( clc.state != CA_DISCONNECTED || com_sv_running->integer || cls.pingUpdateSource != AS_LOCAL )
		return;
	NETLINK_StringToAdr( va( "link%i", from ), &server );
	for ( i = 0; i < cls.numlocalservers; i++ )
		if ( NET_CompareAdr( server, cls.localServers[i].adr ) )
			return;
	NET_OutOfBandPrint( NS_CLIENT, server, "getinfo xxx" );
}

static void NETLINK_Hear( int from, const char *text )
{
	netlinkStation_t *station;

	Cmd_TokenizeString( text );
	if ( from >= NETLINK_STATIONS || strcmp( Cmd_Argv( 1 ), com_gamename->string )
		|| atoi( Cmd_Argv( 2 ) ) != com_protocol->integer )
		return;

	station = &s_netlinkState.stations[from];
	Q_strncpyz( station->name, Cmd_Argv( 3 ), sizeof( station->name ) );
	Q_strncpyz( station->map, Cmd_Argv( 4 ), sizeof( station->map ) );
	station->heard = com_frameTime + 1;
	if ( station->map[0] )
		NETLINK_List( from );

	/* Two have started a match at the same time: the first console's goes
	 * ahead, if nobody has joined the other yet. */
	if ( station->map[0] && from < s_netlinkState.self && s_netlinkState.lobby == NETLINK_LOBBY_HOST
		&& com_sv_running->integer && !SV_LinkClients( NULL, 0 ) ) {
		s_netlinkState.lobby = NETLINK_LOBBY_OUT;
		Cvar_Set( "link_lobby", "0" );
		Cbuf_AddText( va( "connect link%i\n", from ) );
	}
}

qboolean NETLINK_GetPacket( netadr_t *from, msg_t *msg )
{
	unsigned	sender;
	size_t		length;

	if ( !s_netlinkInRun )
		return qfalse;
	while ( length = msg->maxsize - 1,
		s_netlink.recv_msg( s_netlinkPort, NULL, &sender, msg->data, &length ) ) {
		if ( length > 8 && !memcmp( msg->data, "\377\377\377\377link", 8 ) ) {
			msg->data[length] = '\0';
			NETLINK_Hear( (int)sender, (const char *)msg->data + 4 );
			continue;
		}
		Com_Memset( from, 0, sizeof( *from ) );
		from->type = NA_LINK;
		from->ip[0] = sender;
		from->port = BigShort( PORT_SERVER );
		msg->readcount = 0;
		msg->cursize = (int)length;
		return qtrue;
	}
	return qfalse;
}

static void NETLINK_SetCvar( const char *name, const char *value )
{
	if ( strcmp( Cvar_VariableString( name ), value ) )
		Cvar_Set( name, value );
}

/* What the Link Play menu shows, in cvars:
 *   link_others	the consoles on the bus beside this one
 *   link_players	the names of those whose menu is up, one a line
 *   link_host		the address of one that runs a match, and
 *   link_hostName	whose it is */
static void NETLINK_Tell( void )
{
	char	players[NETLINK_STATIONS * ( MAX_NAME_LENGTH + 1 )];
	int		host = -1, i;

	players[0] = '\0';
	for ( i = 0; i < NETLINK_STATIONS; i++ ) {
		netlinkStation_t *station = &s_netlinkState.stations[i];

		if ( !station->heard )
			continue;
		if ( !s_netlinkState.others || com_frameTime - station->heard > NETLINK_HEARD_MSEC ) {
			station->heard = 0;
		} else if ( !station->map[0] ) {
			Q_strcat( players, sizeof( players ), station->name );
			Q_strcat( players, sizeof( players ), "\n" );
		} else if ( host < 0 ) {
			host = i;
		}
	}
	NETLINK_SetCvar( "link_players", players );
	NETLINK_SetCvar( "link_host", host < 0 ? "" : va( "link%i", host ) );
	NETLINK_SetCvar( "link_hostName", host < 0 ? "" : s_netlinkState.stations[host].name );
}

/* Somebody has come or gone. A server or a client that is silent for a while
 * after that is who has gone. */
static void NETLINK_CheckGone( void )
{
	if ( !s_netlinkState.changed || com_frameTime - s_netlinkState.changed < NETLINK_GONE_MSEC )
		return;
	s_netlinkState.changed = 0;
	if ( com_sv_running->integer )
		SV_LinkClients( "left the link", NETLINK_GONE_MSEC / 2 );
	else if ( !s_netlinkState.hostHeard && clc.state >= CA_CONNECTING && !clc.demoplaying
		&& clc.serverAddress.type == NA_LINK )
		Com_Error( ERR_DROP, "The other console is not on the link any more" );
}

/* Where the games' own server browsers look: 0 are the local ones, which the
 * other consoles are among. A browser keeps its choice, so what it was is kept
 * too, and is put back when the game is next played without a link. */
static void NETLINK_Browse( qboolean link )
{
	static const char *const	sources[][2] = {
		{ "ui_netSource", "link_netSource" }, { "ui_browserMaster", "link_browserMaster" }
	};
	size_t						i;

	s_netlinkBrowse = link ? 1 : -1;
	for ( i = 0; i < ARRAY_LEN( sources ); i++ ) {
		char	was[MAX_CVAR_VALUE_STRING];

		Cvar_VariableStringBuffer( sources[i][link ? 0 : 1], was, sizeof( was ) );
		if ( !was[0] )
			continue;
		if ( link ) {
			if ( !atoi( was ) )
				continue;
			Cvar_Get( sources[i][1], "", CVAR_ARCHIVE );
			Cvar_Set( sources[i][1], was );
			Cvar_Set( sources[i][0], "0" );
		} else {
			if ( !Cvar_VariableIntegerValue( sources[i][0] ) )
				Cvar_Set( sources[i][0], was );
			Cvar_Set( sources[i][1], "" );
		}
	}
}

void NETLINK_Frame( void )
{
	int lobby;

	/* (the menus have their cvars once they are up) */
	if ( uivm && s_netlinkBrowse != ( s_netlinkInRun && s_netlinkState.others ? 1 : -1 )
		&& s_netlinkBrowse != 1 )
		NETLINK_Browse( s_netlinkInRun && s_netlinkState.others );
	if ( !s_netlinkInRun )
		return;

	NETLINK_SetCvar( "link_present", "1" );
	NETLINK_SetCvar( "link_others", va( "%i", s_netlinkState.others ) );
	NETLINK_CheckGone();

	lobby = Cvar_VariableIntegerValue( "link_lobby" );
	if ( lobby == NETLINK_LOBBY_HOST && s_netlinkState.lobby != lobby )
		s_netlinkState.hosted = com_frameTime;
	else if ( lobby == NETLINK_LOBBY_HOST && com_frameTime - s_netlinkState.hosted > NETLINK_YIELD_MSEC
		&& com_sv_running->integer )
		Cvar_Set( "link_lobby", va( "%i", lobby = NETLINK_LOBBY_OUT ) );
	s_netlinkState.lobby = lobby;
	if ( lobby == NETLINK_LOBBY_IN )
		NETLINK_Tell();

	if ( !s_netlinkState.others || com_frameTime - s_netlinkState.said < NETLINK_SAY_MSEC )
		return;
	s_netlinkState.said = com_frameTime;
	if ( com_sv_running->integer ) {
		/* not a level of the single player game */
		if ( Cvar_VariableIntegerValue( "sv_maxclients" ) > 1 && Cvar_VariableIntegerValue( "g_gametype" ) != NETLINK_SINGLE_PLAYER
			&& !Cvar_VariableIntegerValue( "ui_singlePlayerActive" ) )
			NETLINK_Say( Cvar_VariableString( "mapname" ) );
	} else if ( lobby == NETLINK_LOBBY_IN && clc.state == CA_DISCONNECTED ) {
		NETLINK_Say( NULL );
	}
}
