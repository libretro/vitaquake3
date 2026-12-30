/* net_link.h -- the game's network over a frontend's link bus
 *
 * A libretro frontend can run several copies of this core side by side and
 * join them with a link bus (RETRO_ENVIRONMENT_GET_LINK_INTERFACE). To the
 * game that is a local network: another console on it has the address "link"
 * and its number on the bus (NA_LINK), can be a server or connect to one, and
 * is found by the server browsers as anything on the LAN is.
 *
 * Without a bus nothing here does anything. */

#ifndef NET_LINK_H
#define NET_LINK_H

#include <libretro.h>
#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

#define NETLINK_EVERYONE	0xFF	/* netadr_t.ip[0] of NA_LINK: every other console */

/* In retro_load_game, with the frame rate settled, and in retro_unload_game */
void		NETLINK_Load( retro_environment_t environ_cb, int framerate );
void		NETLINK_Unload( void );

/* Around all else in retro_run. leave: this console is done with the link. */
void		NETLINK_BeginRun( void );
void		NETLINK_EndRun( qboolean leave );

/* Once a frame, before the packets: who is there, and the Link Play menu */
void		NETLINK_Frame( void );

qboolean	NETLINK_GetPacket( netadr_t *from, msg_t *msg );
void		NETLINK_SendPacket( int length, const void *data, netadr_t to );

/* "link3" */
qboolean	NETLINK_StringToAdr( const char *s, netadr_t *adr );

/* Told apart by its qport, a console may have another number than it had: the
 * numbers go by who is on the bus. */
qboolean	NETLINK_MayBe( netadr_t from, netadr_t known );

/* The server that this console plays on has been heard. */
void		NETLINK_HostHeard( void );

/* Whether another console is there */
qboolean	NETLINK_Others( void );

/* Whether it is another console on the link bus */
qboolean	NETLINK_OnLink( void );

/* server/sv_main.c: how many clients are on the link bus and have been silent
 * for so long; with a reason, they are dropped for it. */
int			SV_LinkClients( const char *drop, int silent );

/* Where this console stands on its port's clock, for a savestate that is loaded
 * into another run (server/sv_state.c) */
void		NETLINK_Keep( ssStream_t *s, qboolean load );
void		NETLINK_KeepSkip( ssStream_t *s );

/* A qport like this one that no other console has */
int			NETLINK_Qport( int qport );

#endif
