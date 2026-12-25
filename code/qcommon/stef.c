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
/* stef.c -- Star Trek: Voyager - Elite Force Holomatch: system call numbers
 * and structures at the border to its QVMs (see stef.h) */

#include "stef.h"
#include "../cgame/cg_public.h"
#include "../ui/ui_public.h"
#include "../game/g_public.h"
#ifdef WOLF
#include "../wolf/botlib/botlib.h"
#else
#include "../botlib/botlib.h"
#endif

int com_stef;
int com_wolf;

/*
=============================================================================

system calls

=============================================================================
*/

int STEF_CgameTrap( int trap )
{
	/* the same up to CG_MEMORY_REMAINING, and the library calls */
	if ( trap <= CG_MEMORY_REMAINING || ( trap >= CG_MEMSET && trap != CG_ACOS ) )
		return trap;
	if ( trap == CG_MEMORY_REMAINING + 1 )
		return STEF_CG_R_REGISTERSHADER3D;
	return STEF_TRAP_NONE;	/* trap_Cvar_Set_No_Modify */
}

int STEF_UiTrap( int trap )
{
	/* from the first number Quake III's differs at */
	static const int map[] = {
		STEF_UI_LAN_GETLOCALSERVERCOUNT,
		STEF_UI_LAN_GETLOCALSERVERADDRESSSTRING,
		STEF_UI_LAN_GETGLOBALSERVERCOUNT,
		STEF_UI_LAN_GETGLOBALSERVERADDRESSSTRING,
		UI_LAN_GETPINGQUEUECOUNT,
		UI_LAN_CLEARPING,
		UI_LAN_GETPING,
		UI_LAN_GETPINGINFO,
		UI_CVAR_REGISTER,
		UI_CVAR_UPDATE,
		UI_MEMORY_REMAINING,
		UI_SET_CDKEY,
		UI_R_MODELBOUNDS
	};
	const int first = UI_GETCONFIGSTRING + 1;

	if ( trap < first || trap >= UI_MEMSET )
		return trap;
	if ( trap - first < (int)ARRAY_LEN( map ) )
		return map[trap - first];
	return -1;
}

int STEF_GameTrap( int trap )
{
	/* the bots' elementary actions, from BOTLIB_EA_SAY */
	static const int map[] = {
		BOTLIB_EA_SAY,
		BOTLIB_EA_SAY_TEAM,
		STEF_BOTLIB_EA_USE_ITEM,
		STEF_BOTLIB_EA_DROP_ITEM,
		STEF_BOTLIB_EA_USE_INV,
		STEF_BOTLIB_EA_DROP_INV,
		BOTLIB_EA_GESTURE,
		BOTLIB_EA_COMMAND,
		BOTLIB_EA_SELECT_WEAPON,
		BOTLIB_EA_TALK,
		BOTLIB_EA_ATTACK,
		BOTLIB_EA_USE,
		BOTLIB_EA_RESPAWN,
		BOTLIB_EA_JUMP,
		BOTLIB_EA_DELAYED_JUMP,
		BOTLIB_EA_CROUCH,
		BOTLIB_EA_MOVE_UP,
		BOTLIB_EA_MOVE_DOWN,
		BOTLIB_EA_MOVE_FORWARD,
		BOTLIB_EA_MOVE_BACK,
		BOTLIB_EA_MOVE_LEFT,
		BOTLIB_EA_MOVE_RIGHT,
		BOTLIB_EA_MOVE,
		BOTLIB_EA_VIEW,
		BOTLIB_EA_END_REGULAR,
		BOTLIB_EA_GET_INPUT,
		BOTLIB_EA_RESET_INPUT,
		STEF_BOTLIB_EA_ALT_ATTACK
	};

	if ( trap >= BOTLIB_EA_SAY && trap < BOTLIB_AI_LOAD_CHARACTER )
		return trap - BOTLIB_EA_SAY < (int)ARRAY_LEN( map ) ? map[trap - BOTLIB_EA_SAY] : -1;
	/* three calls about entities' visibility that were never finished */
	if ( trap >= BOTLIB_AAS_ENABLE_ROUTING_AREA && trap <= BOTLIB_AAS_AREA_INFO )
		return STEF_TRAP_NONE;
	return trap;
}

int STEF_BotActions( int actions )
{
	static const struct {
		int from, to;
	} map[] = {
		{ ACTION_ATTACK, STEF_ACTION_ATTACK },
		{ ACTION_USE, STEF_ACTION_USE },
		{ ACTION_RESPAWN, STEF_ACTION_RESPAWN },
		{ ACTION_JUMP | ACTION_MOVEUP, STEF_ACTION_JUMP },
		{ ACTION_CROUCH | ACTION_MOVEDOWN, STEF_ACTION_CROUCH },
		{ ACTION_MOVEFORWARD, STEF_ACTION_MOVEFORWARD },
		{ ACTION_MOVEBACK, STEF_ACTION_MOVEBACK },
		{ ACTION_MOVELEFT, STEF_ACTION_MOVELEFT },
		{ ACTION_MOVERIGHT, STEF_ACTION_MOVERIGHT },
		{ ACTION_DELAYEDJUMP, STEF_ACTION_DELAYEDJUMP },
		{ ACTION_TALK, STEF_ACTION_TALK },
		{ ACTION_GESTURE, STEF_ACTION_GESTURE },
		{ ACTION_WALK, STEF_ACTION_WALK },
		{ ACTION_ALT_ATTACK, STEF_ACTION_ALT_ATTACK }
	};
	int i, out = 0;

	for ( i = 0; i < (int)ARRAY_LEN( map ); i++ )
		if ( actions & map[i].from )
			out |= map[i].to;
	return out;
}

/*
=============================================================================

structures

=============================================================================
*/

void STEF_PlayerStateToVM( stefPlayerState_t *to, const playerState_t *from )
{
	to->commandTime = from->commandTime;
	to->pm_type = from->pm_type;
	to->bobCycle = from->bobCycle;
	to->pm_flags = from->pm_flags;
	to->pm_time = from->pm_time;
	VectorCopy( from->origin, to->origin );
	VectorCopy( from->velocity, to->velocity );
	to->weaponTime = from->weaponTime;
	to->rechargeTime = STEF_PS_RECHARGETIME( from );
	to->useTime = (short)STEF_PS_USETIME( from );
	to->introTime = STEF_PS_INTROTIME( from );
	to->gravity = from->gravity;
	to->speed = from->speed;
	VectorCopy( from->delta_angles, to->delta_angles );
	to->groundEntityNum = from->groundEntityNum;
	to->legsTimer = from->legsTimer;
	to->legsAnim = from->legsAnim;
	to->torsoTimer = from->torsoTimer;
	to->torsoAnim = from->torsoAnim;
	to->movementDir = from->movementDir;
	to->eFlags = from->eFlags;
	to->eventSequence = from->eventSequence;
	to->events[0] = from->events[0];
	to->events[1] = from->events[1];
	to->events[2] = STEF_PS_EVENTS2( from );
	to->events[3] = STEF_PS_EVENTS3( from );
	to->eventParms[0] = from->eventParms[0];
	to->eventParms[1] = from->eventParms[1];
	to->eventParms[2] = STEF_PS_EVENTPARMS2( from );
	to->eventParms[3] = STEF_PS_EVENTPARMS3( from );
	to->externalEvent = from->externalEvent;
	to->externalEventParm = from->externalEventParm;
	to->externalEventTime = from->externalEventTime;
	to->clientNum = from->clientNum;
	to->weapon = from->weapon;
	to->weaponstate = from->weaponstate;
	VectorCopy( from->viewangles, to->viewangles );
	to->viewheight = from->viewheight;
	to->damageEvent = from->damageEvent;
	to->damageYaw = from->damageYaw;
	to->damagePitch = from->damagePitch;
	to->damageCount = from->damageCount;
	to->damageShieldCount = STEF_PS_SHIELDCOUNT( from );
	Com_Memcpy( to->stats, from->stats, sizeof( to->stats ) );
	Com_Memcpy( to->persistant, from->persistant, sizeof( to->persistant ) );
	Com_Memcpy( to->powerups, from->powerups, sizeof( to->powerups ) );
	Com_Memcpy( to->ammo, from->ammo, sizeof( to->ammo ) );
	to->ping = from->ping;
	to->entityEventSequence = from->entityEventSequence;
}

void STEF_PlayerStateFromVM( playerState_t *to, const stefPlayerState_t *from )
{
	to->commandTime = from->commandTime;
	to->pm_type = from->pm_type;
	to->bobCycle = from->bobCycle;
	to->pm_flags = from->pm_flags;
	to->pm_time = from->pm_time;
	VectorCopy( from->origin, to->origin );
	VectorCopy( from->velocity, to->velocity );
	to->weaponTime = from->weaponTime;
	STEF_PS_RECHARGETIME( to ) = from->rechargeTime;
	STEF_PS_USETIME( to ) = from->useTime;
	STEF_PS_INTROTIME( to ) = from->introTime;
	to->gravity = from->gravity;
	to->speed = from->speed;
	VectorCopy( from->delta_angles, to->delta_angles );
	to->groundEntityNum = from->groundEntityNum;
	to->legsTimer = from->legsTimer;
	to->legsAnim = from->legsAnim;
	to->torsoTimer = from->torsoTimer;
	to->torsoAnim = from->torsoAnim;
	to->movementDir = from->movementDir;
	to->eFlags = from->eFlags;
	to->eventSequence = from->eventSequence;
	to->events[0] = from->events[0];
	to->events[1] = from->events[1];
	STEF_PS_EVENTS2( to ) = from->events[2];
	STEF_PS_EVENTS3( to ) = from->events[3];
	to->eventParms[0] = from->eventParms[0];
	to->eventParms[1] = from->eventParms[1];
	STEF_PS_EVENTPARMS2( to ) = from->eventParms[2];
	STEF_PS_EVENTPARMS3( to ) = from->eventParms[3];
	to->externalEvent = from->externalEvent;
	to->externalEventParm = from->externalEventParm;
	to->externalEventTime = from->externalEventTime;
	to->clientNum = from->clientNum;
	to->weapon = from->weapon;
	to->weaponstate = from->weaponstate;
	VectorCopy( from->viewangles, to->viewangles );
	to->viewheight = from->viewheight;
	to->damageEvent = from->damageEvent;
	to->damageYaw = from->damageYaw;
	to->damagePitch = from->damagePitch;
	to->damageCount = from->damageCount;
	STEF_PS_SHIELDCOUNT( to ) = from->damageShieldCount;
	Com_Memcpy( to->stats, from->stats, sizeof( to->stats ) );
	Com_Memcpy( to->persistant, from->persistant, sizeof( to->persistant ) );
	Com_Memcpy( to->powerups, from->powerups, sizeof( to->powerups ) );
	Com_Memcpy( to->ammo, from->ammo, sizeof( to->ammo ) );
	to->ping = from->ping;
	to->entityEventSequence = from->entityEventSequence;
}

void STEF_UsercmdToVM( stefUsercmd_t *to, const usercmd_t *from )
{
	Com_Memset( to, 0, sizeof( *to ) );	/* and the padding */
	to->serverTime = from->serverTime;
	to->buttons = (byte)from->buttons;
	to->weapon = from->weapon;
	VectorCopy( from->angles, to->angles );
	to->forwardmove = from->forwardmove;
	to->rightmove = from->rightmove;
	to->upmove = from->upmove;
}

void STEF_UsercmdFromVM( usercmd_t *to, const stefUsercmd_t *from )
{
	to->serverTime = from->serverTime;
	to->buttons = from->buttons;
	to->weapon = from->weapon;
	VectorCopy( from->angles, to->angles );
	to->forwardmove = from->forwardmove;
	to->rightmove = from->rightmove;
	to->upmove = from->upmove;
}
