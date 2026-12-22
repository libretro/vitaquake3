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
/* stef.h -- Star Trek: Voyager - Elite Force Holomatch.
 *
 * Holomatch is a Quake III engine game from before the 1.17 point release,
 * with changes of Raven's own: its QVMs number the system calls another way
 * and share other structure layouts with the engine, and its network
 * protocol is another one. com_stef says, from the time the content is
 * loaded, that this is the game that runs; it is never changed after.
 *
 * The engine keeps to its own structures. They are translated here, at the
 * QVMs' border. Elite Force's player state has eight words Quake III's does
 * not, and the other way round: those share storage (see STEF_PS_* below),
 * so playerState_t has the size and layout it always had. */

#ifndef __STEF_H
#define __STEF_H

#include "q_shared.h"

/* What reads and writes the network protocols is declared in qcommon.h. */

#define STEF_BASEGAME				"baseEF"
#define STEF_CONFIG_CFG				"hmconfig.cfg"
#define STEF_PROTOCOL_VERSION		26
#define STEF_PROTOCOL_LEGACY_VERSION	24
#define STEF_MASTER_SERVER_NAME		"master.stef1.ravensoft.com"
#define STEF_MASTER2_SERVER_NAME	"efmaster.tjps.eu"
#define STEF_PORT_MASTER			27953
#define STEF_DEMOEXT				"efdemo"
#define STEF_NUM_PAKS				4

/* Where the words only Elite Force's player state has are kept: in those
 * only Quake III's has. An int kept in a vec3_t is reached as an int. */
#define STEF_PS_VECWORD(ps, field)	(((floatint_t *)&(ps)->field)->i)
#define STEF_PS_EVENTS2(ps)			STEF_PS_VECWORD(ps, grapplePoint[0])
#define STEF_PS_EVENTS3(ps)			STEF_PS_VECWORD(ps, grapplePoint[1])
#define STEF_PS_EVENTPARMS2(ps)		STEF_PS_VECWORD(ps, grapplePoint[2])
#define STEF_PS_EVENTPARMS3(ps)		((ps)->generic1)
#define STEF_PS_RECHARGETIME(ps)	((ps)->loopSound)
#define STEF_PS_USETIME(ps)			((ps)->jumppad_ent)
#define STEF_PS_INTROTIME(ps)		((ps)->pmove_framecount)
#define STEF_PS_SHIELDCOUNT(ps)		((ps)->jumppad_frame)

/* The structures as Elite Force's QVMs have them */
typedef struct {
	int			serverTime;
	byte		buttons;
	byte		weapon;
	int			angles[3];
	signed char	forwardmove, rightmove, upmove;
} stefUsercmd_t;

typedef struct {
	int			commandTime;
	int			pm_type;
	int			bobCycle;
	int			pm_flags;
	int			pm_time;
	vec3_t		origin;
	vec3_t		velocity;
	int			weaponTime;
	int			rechargeTime;	/* for the phaser */
	short		useTime;		/* use debounce */
	int			introTime;		/* for the holodoor */
	int			gravity;
	int			speed;
	int			delta_angles[3];
	int			groundEntityNum;
	int			legsTimer;
	int			legsAnim;
	int			torsoTimer;
	int			torsoAnim;
	int			movementDir;
	int			eFlags;
	int			eventSequence;
	int			events[4];
	int			eventParms[4];
	int			externalEvent;
	int			externalEventParm;
	int			externalEventTime;
	int			clientNum;
	int			weapon;
	int			weaponstate;
	vec3_t		viewangles;
	int			viewheight;
	int			damageEvent;
	int			damageYaw;
	int			damagePitch;
	int			damageCount;
	int			damageShieldCount;
	int			stats[MAX_STATS];
	int			persistant[MAX_PERSISTANT];
	int			powerups[MAX_POWERUPS];
	int			ammo[MAX_WEAPONS];
	int			ping;
	int			entityEventSequence;
} stefPlayerState_t;

/* glconfig_t, whose list of extensions is a shorter one */
typedef struct {
	char		renderer_string[MAX_STRING_CHARS];
	char		vendor_string[MAX_STRING_CHARS];
	char		version_string[MAX_STRING_CHARS];
	char		extensions_string[2*MAX_STRING_CHARS];
	int			maxTextureSize;
	int			maxActiveTextures;
	int			colorBits, depthBits, stencilBits;
	int			driverType;
	int			hardwareType;
	qboolean	deviceSupportsGamma;
	int			textureCompression;
	qboolean	textureEnvAddAvailable;
	qboolean	textureFilterAnisotropicAvailable;
	int			vidWidth, vidHeight;
	float		windowAspect;
	int			displayFrequency;
	qboolean	isFullscreen;
	qboolean	stereoEnabled;
	qboolean	smpActive;
} stefGlconfig_t;

/* Elite Force's entityState_t is Quake III's without the last word,
 * generic1 */
#define STEF_ENTITYSTATE_SIZE		( sizeof( entityState_t ) - sizeof( int ) )

/* and its game's shared entity has no spare entityState_t in it, so what
 * the server shares starts that much earlier: this many bytes from where
 * sharedEntity_t has it */
#define STEF_ENTSHARED_SHIFT		( -(int)sizeof( int ) - (int)sizeof( entityState_t ) )

/* server flags of entities that are numbered differently */
#define STEF_SVF_SHIELD_BBOX		0x00000002
#define STEF_SVF_CLIENTMASK			0x00000004

/* The bots' actions, as Elite Force's game numbers them */
#define STEF_ACTION_ATTACK			0x0001
#define STEF_ACTION_USE				0x0002
#define STEF_ACTION_RESPAWN			0x0004
#define STEF_ACTION_JUMP			0x0008	/* and up */
#define STEF_ACTION_CROUCH			0x0010	/* and down */
#define STEF_ACTION_MOVEFORWARD		0x0020
#define STEF_ACTION_MOVEBACK		0x0040
#define STEF_ACTION_MOVELEFT		0x0080
#define STEF_ACTION_MOVERIGHT		0x0100
#define STEF_ACTION_DELAYEDJUMP		0x0200
#define STEF_ACTION_TALK			0x0400
#define STEF_ACTION_GESTURE			0x0800
#define STEF_ACTION_WALK			0x1000
#define STEF_ACTION_ALT_ATTACK		0x2000

#define STEF_BUTTON_ANY				128		/* the highest of its buttons */

/* a forcefield's solid is packed another way, along x or along y */
#define STEF_EFLAG_SHIELD_BOX_X		0x00000800
#define STEF_EFLAG_SHIELD_BOX_Y		0x00400000

#define STEF_CONTENTS_SHOTCLIP		0x00040000

/* System calls only Elite Force has, numbered clear of the engine's; the
 * STEF_*Trap functions turn a QVM's number into the engine's or these. */
enum {
	STEF_TRAP_NONE = 10000,		/* does nothing, returns 0 */
	STEF_CG_R_REGISTERSHADER3D,
	STEF_UI_LAN_GETLOCALSERVERCOUNT,
	STEF_UI_LAN_GETLOCALSERVERADDRESSSTRING,
	STEF_UI_LAN_GETGLOBALSERVERCOUNT,
	STEF_UI_LAN_GETGLOBALSERVERADDRESSSTRING,
	STEF_BOTLIB_EA_USE_ITEM,
	STEF_BOTLIB_EA_DROP_ITEM,
	STEF_BOTLIB_EA_USE_INV,
	STEF_BOTLIB_EA_DROP_INV,
	STEF_BOTLIB_EA_ALT_ATTACK
};

int  STEF_CgameTrap( int trap );
int  STEF_UiTrap( int trap );
int  STEF_GameTrap( int trap );

int  STEF_BotActions( int actions );	/* botlib.h's to STEF_ACTION_* */

void STEF_PlayerStateToVM( stefPlayerState_t *to, const playerState_t *from );
void STEF_PlayerStateFromVM( playerState_t *to, const stefPlayerState_t *from );
void STEF_UsercmdToVM( stefUsercmd_t *to, const usercmd_t *from );
void STEF_UsercmdFromVM( usercmd_t *to, const stefUsercmd_t *from );

#endif
