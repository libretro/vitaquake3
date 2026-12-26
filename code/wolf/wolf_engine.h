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
/* wolf_engine.h -- Return to Castle Wolfenstein's QVMs as the engine sees them,
 * which is in the core once for all the games. Quake III's own headers have its
 * types and the numbers of its system calls; this has what is another in
 * Wolfenstein, as stef.h has for Elite Force.
 *
 * The engine has a player's and an entity's state (playerState_t and
 * entityState_t) as the game that runs has it, in room for the larger one:
 * GAME_PS and GAME_ES reach a field that is not at the same place in both. */

#ifndef WOLF_ENGINE_H
#define WOLF_ENGINE_H

#define WOLF_MAX_WEAPONS		64
#define WOLF_MAX_HOLDABLE		16
#define WOLF_MAX_EVENTS			4		/* per frame before we drop events */

typedef struct {
	int			commandTime;	// cmd->serverTime of last executed command
	int			pm_type;
	int			bobCycle;		// for view bobbing and footstep generation
	int			pm_flags;		// ducked, jump_held, etc
	int			pm_time;

	vec3_t		origin;
	vec3_t		velocity;
	int			weaponTime;
	int weaponDelay;            // for weapons that don't fire immediately when 'fire' is hit (grenades, venom, ...)
	int grenadeTimeLeft;            // for delayed grenade throwing.  this is set to a #define for grenade
	int			gravity;
	float leanf;                // amount of 'lean' when player is looking around corner //----(SA)	added
	int			speed;
	int			delta_angles[3];	// add to command angles to get view direction
									// changed by spawns, rotating objects, and teleporters

	int			groundEntityNum;// ENTITYNUM_NONE = in air

	int			legsTimer;		// don't change low priority animations until this runs out
	int			legsAnim;		// mask off ANIM_TOGGLEBIT

	int			torsoTimer;		// don't change low priority animations until this runs out
	int			torsoAnim;		// mask off ANIM_TOGGLEBIT

	int			movementDir;	// a number 0 to 7 that represents the relative angle
								// of movement to the view angle (axial and diagonals)
								// when at rest, the value will remain unchanged
								// used to twist the legs during strafing


	int			eFlags;			// copied to entityState_t->eFlags

	int			eventSequence;	// pmove generated events
	int events[WOLF_MAX_EVENTS];
	int eventParms[WOLF_MAX_EVENTS];
	int oldEventSequence;           // so we can see which events have been added since we last converted to entityState_t

	int			externalEvent;	// events set on player from another source
	int			externalEventParm;
	int			externalEventTime;

	int			clientNum;		// ranges from 0 to MAX_CLIENTS-1
	int			weapon;			// copied to entityState_t->weapon
	int			weaponstate;
	int item;

	vec3_t		viewangles;		// for fixed views
	int			viewheight;

	// damage feedback
	int			damageEvent;	// when it changes, latch the other parms
	int			damageYaw;
	int			damagePitch;
	int			damageCount;

	int			stats[MAX_STATS];
	int			persistant[MAX_PERSISTANT];	// stats that aren't cleared on death
	int			powerups[MAX_POWERUPS];	// level.time that the powerup runs out
	int			ammo[WOLF_MAX_WEAPONS];

	int ammoclip[WOLF_MAX_WEAPONS];          // ammo in clip
	int holdable[WOLF_MAX_HOLDABLE];
	int holding;                        // the current item in holdable[] that is selected (held)
	int weapons[WOLF_MAX_WEAPONS / ( sizeof( int ) * 8 )];   // 64 bits for weapons held

	// Ridah, allow for individual bounding boxes
	vec3_t mins, maxs;
	float crouchMaxZ;
	float crouchViewHeight, standViewHeight, deadViewHeight;
	// variable movement speed
	float runSpeedScale, sprintSpeedScale, crouchSpeedScale;
	// done.

	// Ridah, view locking for mg42
	int viewlocked;
	int viewlocked_entNum;

	// Ridah, need this to fix friction problems with slow zombie's whereby
	// the friction prevents them from accelerating to their full potential
	float friction;

	// Ridah, AI character id is used for weapon association
	int aiChar;
	int teamNum;

	// Rafael
	int gunfx;

	// RF, burning effect is required for view blending effect
	int onFireStart;

	int serverCursorHint;               // what type of cursor hint the server is dictating
	int serverCursorHintVal;            // a value (0-255) associated with the above

	trace_t serverCursorHintTrace;      // not communicated over net, but used to store the current server-side cursorhint trace

	// not communicated over the net at all
	int			ping;			// server to game info for scoreboard
	int			pmove_framecount;

	int			entityEventSequence;
	int sprintTime;
	int sprintExertTime;

	// JPW NERVE -- value for all multiplayer classes with regenerating "class weapons" -- ie LT artillery, medic medpack, engineer build points, etc
	int classWeaponTime;
	int jumpTime;         // used in SP/MP to prevent jump accel
	// jpw

	int weapAnimTimer;              // don't change low priority animations until this runs out
	int weapAnim;               // mask off ANIM_TOGGLEBIT

	qboolean releasedFire;

	float aimSpreadScaleFloat;          // (SA) the server-side aimspreadscale that lets it track finer changes but still only
										// transmit the 8bit int to the client
	int aimSpreadScale;         // 0 - 255 increases with angular movement
	int lastFireTime;           // used by server to hold last firing frame briefly when randomly releasing trigger (AI)

	int quickGrenTime;

	int leanStopDebounceTime;

	int weapHeat[WOLF_MAX_WEAPONS];          // some weapons can overheat.  this tracks (server-side) how hot each weapon currently is.
	int curWeapHeat;                    // value for the currently selected weapon (for transmission to client)

	int venomTime;

//----(SA)	added
	int accShowBits;            // RF (changed from short), these should all be 32 bit
	int accHideBits;
//----(SA)	end

	int aiState;

	float footstepCount;
} wolfPlayerState_t;

typedef struct {
	int		number;			// entity index
	int		eType;			// entityType_t
	int		eFlags;

	trajectory_t	pos;	// for calculating position
	trajectory_t	apos;	// for calculating angles

	int		time;
	int		time2;

	vec3_t	origin;
	vec3_t	origin2;

	vec3_t	angles;
	vec3_t	angles2;

	int		otherEntityNum;	// shotgun sources, etc
	int		otherEntityNum2;

	int		groundEntityNum;	// ENTITYNUM_NONE = in air

	int		constantLight;	// r + (g<<8) + (b<<16) + (intensity<<24)
	int dl_intensity;       // used for coronas
	int		loopSound;		// constantly loop this sound

	int		modelindex;
	int		modelindex2;
	int		clientNum;		// 0 to (MAX_CLIENTS - 1), for players and corpses
	int		frame;

	int		solid;			// for client side prediction, trap_linkentity sets this properly

	int		event;			// impulse events -- muzzle flashes, footsteps, etc
	int		eventParm;
	int eventSequence;      // pmove generated events
	int events[WOLF_MAX_EVENTS];
	int eventParms[WOLF_MAX_EVENTS];

	// for players
	int		powerups;		// bit flags
	int		weapon;			// determines weapon and flash model, etc
	int		legsAnim;		// mask off ANIM_TOGGLEBIT
	int		torsoAnim;		// mask off ANIM_TOGGLEBIT

	int density;            // for particle effects

	int dmgFlags;           // to pass along additional information for damage effects for players/ Also used for cursorhints for non-player entities

	// Ridah
	int onFireStart, onFireEnd;

	int aiChar, teamNum;

	int effect1Time, effect2Time, effect3Time;

	int aiState;

	int animMovetype;       // clients can't derive movetype of other clients for anim scripting system
} wolfEntityState_t;

typedef struct {
	int				serverTime;
	byte buttons;
	byte wbuttons;
	byte			weapon;           // weapon
	byte holdable;          //----(SA)	added
	int angles[3];
	signed char	forwardmove, rightmove, upmove;
	signed char wolfkick;       // RF, we should move this over to a wbutton, this is a huge waste of bandwidth

	unsigned short cld;         // NERVE - SMF - send client damage in usercmd instead of as a server command
} wolfUsercmd_t;

/* What of these a QVM has, of the engine's larger ones */
#define GAME_PLAYERSTATE_SIZE	( com_wolf ? sizeof( wolfPlayerState_t ) : offsetof( playerState_t, wolfRoom ) )
#define GAME_ENTITYSTATE_SIZE	( com_wolf ? sizeof( wolfEntityState_t ) : com_stef ? STEF_ENTITYSTATE_SIZE : offsetof( entityState_t, wolfRoom ) )

#define GAME_PS( ps, field )	( *( com_wolf ? &( (wolfPlayerState_t *)( ps ) )->field : &( ps )->field ) )
#define GAME_ES( es, field )	( *( com_wolf ? &( (wolfEntityState_t *)( es ) )->field : &( es )->field ) )

/* a usercmd_t has Wolfenstein's own after what it is for Quake III's QVMs */
#define GAME_USERCMD_SIZE		offsetof( usercmd_t, wbuttons )

void WOLF_UsercmdToVM( wolfUsercmd_t *to, const usercmd_t *from );
void WOLF_UsercmdFromVM( usercmd_t *to, const wolfUsercmd_t *from );

/* what the engine knows of its game: bg_public.h, g_public.h */
#define WOLF_ET_PLAYER				1
#define WOLF_ET_PROP				32
#define WOLF_EF_DEAD				0x00000001
#define WOLF_EF_NODRAW				0x00000080
#define WOLF_EF_VIEWING_CAMERA		0x00040000
#define WOLF_PERS_HWEAPON_USE		14
#define WOLF_UI_API_VERSION			4

#define WOLF_SVF_VISDUMMY			0x00000004	/* this ent is a "visibility dummy" and needs its master to be sent to clients that can see it even if they can't see the master ent */
#define WOLF_SVF_CASTAI				0x00000010
#define WOLF_SVF_VISDUMMY_MULTIPLE	0x00000400	/* so that one vis dummy can add to snapshot multiple speakers */

#define WOLF_BUTTON_ACTIVATE		64
#define WOLF_BUTTON_ANY				128			/* any key whatsoever */
#define WOLF_WBUTTON_LEANLEFT		16
#define WOLF_WBUTTON_LEANRIGHT		32

/* what the engine calls, but for what is Quake III's with the same number */
enum {
	WOLF_UI_GET_ACTIVE_MENU = 8,
	WOLF_UI_CONSOLE_COMMAND, WOLF_UI_DRAW_CONNECT_SCREEN, WOLF_UI_HASUNIQUECDKEY
};
enum {
	WOLF_UIMENU_NONE, WOLF_UIMENU_MAIN, WOLF_UIMENU_INGAME, WOLF_UIMENU_NEED_CD,
	WOLF_UIMENU_ENDGAME, WOLF_UIMENU_BAD_CD_KEY, WOLF_UIMENU_TEAM, WOLF_UIMENU_PREGAME,
	WOLF_UIMENU_POSTGAME, WOLF_UIMENU_NOTEBOOK, WOLF_UIMENU_CLIPBOARD, WOLF_UIMENU_HELP,
	WOLF_UIMENU_BOOK1, WOLF_UIMENU_BOOK2, WOLF_UIMENU_BOOK3, WOLF_UIMENU_WM_PICKTEAM,
	WOLF_UIMENU_WM_PICKPLAYER, WOLF_UIMENU_WM_QUICKMESSAGE, WOLF_UIMENU_WM_LIMBO,
	WOLF_UIMENU_BRIEFING
};
#define WOLF_CG_GET_TAG				9
enum {
	WOLF_AICAST_VISIBLEFROMPOS = 11, WOLF_AICAST_CHECKATTACKATPOS,
	WOLF_GAME_RETRIEVE_MOVESPEEDS_FROM_CLIENT, WOLF_GAME_GETMODELINFO
};


/*
=============================================================================

system calls: Wolfenstein's numbers for Quake III's, and new ones for those that
only it has. -1 is none.

=============================================================================
*/

enum {
	WOLF_CG_S_STARTSOUNDEX = 2000, WOLF_CG_S_GETVOICEAMPLITUDE, WOLF_CG_S_FADESTREAMINGSOUND,
	WOLF_CG_S_FADEALLSOUNDS, WOLF_CG_S_STARTSTREAMINGSOUND, WOLF_CG_R_GETSKINMODEL,
	WOLF_CG_R_GETMODELSHADER, WOLF_CG_RB_ZOMBIEFXADDNEWHIT, WOLF_CG_R_ADDCORONATOSCENE,
	WOLF_CG_R_SETFOG, WOLF_CG_R_DRAWSTRETCHPIC_GRADIENT, WOLF_CG_SENDMOVESPEEDSTOGAME,
	WOLF_CG_S_STOPSTREAMINGSOUND, WOLF_CG_LOADCAMERA, WOLF_CG_STARTCAMERA,
	WOLF_CG_STOPCAMERA, WOLF_CG_GETCAMERAINFO, WOLF_CG_INGAME_POPUP,
	WOLF_CG_INGAME_CLOSEPOPUP, WOLF_CG_LIMBOCHAT, WOLF_CG_GETMODELINFO,
	WOLF_CG_ALLOC,

	WOLF_UI_FS_DELETEFILE, WOLF_UI_R_ADDPOLYSTOSCENE, WOLF_UI_R_ADDCORONATOSCENE,
	WOLF_UI_S_FADESTREAMINGSOUND, WOLF_UI_S_FADEALLSOUNDS,

	WOLF_UI_CL_GETLIMBOSTRING, WOLF_UI_ALLOC,

	WOLF_G_ENDGAME, WOLF_G_FS_RENAME, WOLF_G_GETTAG,
	WOLF_BOTLIB_AAS_SETCURRENTWORLD, WOLF_BOTLIB_AAS_RT_SHOWROUTE, WOLF_BOTLIB_AAS_RT_GETHIDEPOS,
	WOLF_BOTLIB_AAS_FINDATTACKSPOTWITHINRANGE, WOLF_BOTLIB_AAS_GETROUTEFIRSTVISPOS, WOLF_BOTLIB_AAS_SETAASBLOCKINGENTITY,
	WOLF_BOTLIB_EA_USE_ITEM, WOLF_BOTLIB_EA_DROP_ITEM, WOLF_BOTLIB_EA_USE_INV,
	WOLF_BOTLIB_EA_DROP_INV, WOLF_BOTLIB_EA_RELOAD, WOLF_BOTLIB_AI_INIT_AVOID_REACH,
	WOLF_G_FS_COPY_FILE, WOLF_G_ALLOC
};

int WOLF_CgameTrap( int trap );
int WOLF_UiTrap( int trap );
int WOLF_GameTrap( int trap );

/* msg_wolf.c */
void WOLF_MSG_WriteDeltaUsercmdKey( msg_t *msg, int key, usercmd_t *from, usercmd_t *to );
void WOLF_MSG_ReadDeltaUsercmdKey( msg_t *msg, int key, usercmd_t *from, usercmd_t *to );
void WOLF_MSG_WriteDeltaEntity( msg_t *msg, wolfEntityState_t *from, wolfEntityState_t *to, qboolean force );
void WOLF_MSG_ReadDeltaEntity( msg_t *msg, wolfEntityState_t *from, wolfEntityState_t *to, int number );
void WOLF_MSG_WriteDeltaPlayerstate( msg_t *msg, wolfPlayerState_t *from, wolfPlayerState_t *to );
void WOLF_MSG_ReadDeltaPlayerstate( msg_t *msg, wolfPlayerState_t *from, wolfPlayerState_t *to );

#endif
