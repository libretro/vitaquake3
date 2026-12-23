// The "Link Play" menu, compiled into the core's own ui.qvm of Quake III and of
// OpenArena (embedded_ui_qvm_build.sh, which defines UI_LINK_OPENARENA for the
// latter) and not into the core itself: a match against the other consoles on the
// frontend's link bus (the core's code/libretro/net_link.c). It is the same
// on each of them. Whoever presses FIGHT runs the match with what he has set
// here, and everybody else with this menu up is taken along.
//
#include "ui_local.h"


#ifdef UI_LINK_OPENARENA
#define LINK_ART				"menu/art_blueish/"
#else
#define LINK_ART				"menu/art/"
#endif
#define LINK_BACK0				LINK_ART "back_0"
#define LINK_BACK1				LINK_ART "back_1"
#define LINK_FIGHT0				LINK_ART "fight_0"
#define LINK_FIGHT1				LINK_ART "fight_1"
#define LINK_FRAMEL				LINK_ART "frame2_l"
#define LINK_FRAMER				LINK_ART "frame1_r"
#define LINK_UNKNOWNMAP			"menu/art/unknownmap"

#define LINK_MAX_MAPS			128
#define LINK_X					452
#define LINK_PIC_X				56
#define LINK_PIC_Y				112
#define LINK_PIC_W				192
#define LINK_PIC_H				144

#define ID_LINK_GAMETYPE		10
#define ID_LINK_MAP				11
#define ID_LINK_BACK			12
#define ID_LINK_FIGHT			13

typedef struct {
	menuframework_s	menu;

	menutext_s		banner;
	menubitmap_s	framel;
	menubitmap_s	framer;

	menulist_s		gametype;
	menulist_s		map;
	menulist_s		fraglimit;
	menulist_s		capturelimit;
	menulist_s		timelimit;
	menulist_s		players;
	menulist_s		skill;
	menubitmap_s	back;
	menubitmap_s	fight;

	int				gametypeOfMaps;
	const char		*maps[LINK_MAX_MAPS + 1];
	char			mapNames[LINK_MAX_MAPS][16];
	qhandle_t		picture;
	int				pictureOf;
	int				joining;		// uis.realtime when it was asked for
} linkmenu_t;

static linkmenu_t	s_link;

static const char *link_gametypes[] = {
	"Free For All",
	"Tournament",
	"Team Deathmatch",
	"Capture the Flag",
#ifdef UI_LINK_OPENARENA
	"One Flag Capture",
	"Overload",
	"Harvester",
	"Elimination",
	"CTF Elimination",
	"Last Man Standing",
	"Double Domination",
	"Domination",
#endif
	NULL
};
static int link_gametypeValues[] = {
	GT_FFA, GT_TOURNAMENT, GT_TEAM, GT_CTF
#ifdef UI_LINK_OPENARENA
	, GT_1FCTF, GT_OBELISK, GT_HARVESTER, GT_ELIMINATION, GT_CTF_ELIMINATION, GT_LMS, GT_DOUBLE_D, GT_DOMINATION
#endif
};
// what an arena says that it is for
static const char *link_gametypeTokens[] = {
	"ffa", "tourney", "team", "ctf"
#ifdef UI_LINK_OPENARENA
	, "oneflag", "overload", "harvester", "elimination", "ctfelimination", "lms", "dd", "dom"
#endif
};

static const char *link_fraglimits[] = { "None", "5", "10", "15", "20", "30", "50", NULL };
static const char *link_capturelimits[] = { "None", "3", "5", "8", "10", NULL };
static const char *link_timelimits[] = { "None", "5 minutes", "10 minutes", "15 minutes", "20 minutes", "30 minutes", NULL };
static const char *link_players[] = { "None", "Up to 4 players", "Up to 6 players", "Up to 8 players", NULL };
static const char *link_skills[] = { "I Can Win", "Bring It On", "Hurt Me Plenty", "Hardcore", "Nightmare!", NULL };

// what is kept, with the menu item that it is in
typedef struct {
	const char	*cvar;
	const char	*value;
	menulist_s	*item;
} linksetting_t;

static linksetting_t link_settings[] = {
	{ "ui_link_gametype",		"0",	&s_link.gametype },
	{ "ui_link_fraglimit",		"2",	&s_link.fraglimit },
	{ "ui_link_capturelimit",	"2",	&s_link.capturelimit },
	{ "ui_link_timelimit",		"2",	&s_link.timelimit },
	{ "ui_link_bots",			"0",	&s_link.players },
	{ "ui_link_skill",			"1",	&s_link.skill }
};


/*
=================
UI_LinkPresent

Whether the frontend has a link bus at all
=================
*/
qboolean UI_LinkPresent( void ) {
	return trap_Cvar_VariableValue( "link_present" ) != 0;
}


/*
=================
Link_IsTeamGame
=================
*/
static qboolean Link_IsTeamGame( int gametype ) {
#ifdef UI_LINK_OPENARENA
	if ( gametype == GT_LMS ) {
		return qfalse;
	}
#endif
	return gametype >= GT_TEAM;
}


/*
=================
Link_HasCaptures

Whether capturelimit ends it, and not fraglimit
=================
*/
static qboolean Link_HasCaptures( int gametype ) {
	return Link_IsTeamGame( gametype ) && gametype >= GT_CTF;
}


/*
=================
Link_FillMaps
=================
*/
static void Link_FillMaps( void ) {
	char		wanted[16];
	const char	*info;
	char		*type;
	char		*token;
	int			count;
	int			i;
	int			n;
	qboolean	fits;

	if ( s_link.map.numitems ) {
		Q_strncpyz( wanted, s_link.mapNames[s_link.map.curvalue], sizeof( wanted ) );
	} else {
		trap_Cvar_VariableStringBuffer( "ui_link_map", wanted, sizeof( wanted ) );
	}

	s_link.gametypeOfMaps = s_link.gametype.curvalue;
	s_link.map.curvalue = 0;
	count = 0;
	n = UI_GetNumArenas();
	for ( i = 0; i < n && count < LINK_MAX_MAPS; i++ ) {
		info = UI_GetArenaInfoByNumber( i );
		if ( !info ) {
			continue;
		}
		// one that does not say is for a free for all
		type = Info_ValueForKey( info, "type" );
		fits = !type[0] && link_gametypeValues[s_link.gametypeOfMaps] == GT_FFA;
		while ( !fits ) {
			token = COM_ParseExt( &type, qfalse );
			if ( !token[0] ) {
				break;
			}
			// any level will do for a duel
			fits = !Q_stricmp( token, link_gametypeTokens[s_link.gametypeOfMaps] )
				|| ( link_gametypeValues[s_link.gametypeOfMaps] == GT_TOURNAMENT && !Q_stricmp( token, "ffa" ) );
		}
		if ( !fits ) {
			continue;
		}
		Q_strncpyz( s_link.mapNames[count], Info_ValueForKey( info, "map" ), sizeof( s_link.mapNames[0] ) );
		Q_strupr( s_link.mapNames[count] );
		s_link.maps[count] = s_link.mapNames[count];
		if ( !Q_stricmp( s_link.mapNames[count], wanted ) ) {
			s_link.map.curvalue = count;
		}
		count++;
	}
	s_link.maps[count] = NULL;
	s_link.map.numitems = count;
	s_link.pictureOf = -1;

	if ( count ) {
		s_link.fight.generic.flags &= ~( QMF_GRAYED | QMF_INACTIVE );
		s_link.map.generic.flags &= ~( QMF_GRAYED | QMF_INACTIVE );
	} else {
		s_link.fight.generic.flags |= QMF_GRAYED | QMF_INACTIVE;
		s_link.map.generic.flags |= QMF_GRAYED | QMF_INACTIVE;
	}

	// a duel has no bots
	s_link.fraglimit.generic.flags &= ~( QMF_HIDDEN | QMF_INACTIVE );
	s_link.capturelimit.generic.flags &= ~( QMF_HIDDEN | QMF_INACTIVE );
	if ( Link_HasCaptures( link_gametypeValues[s_link.gametypeOfMaps] ) ) {
		s_link.fraglimit.generic.flags |= QMF_HIDDEN | QMF_INACTIVE;
	} else {
		s_link.capturelimit.generic.flags |= QMF_HIDDEN | QMF_INACTIVE;
	}
	if ( link_gametypeValues[s_link.gametypeOfMaps] == GT_TOURNAMENT ) {
		s_link.players.generic.flags |= QMF_GRAYED;
		s_link.skill.generic.flags |= QMF_GRAYED;
	} else {
		s_link.players.generic.flags &= ~QMF_GRAYED;
		s_link.skill.generic.flags &= ~QMF_GRAYED;
	}
}


/*
=================
Link_Leave
=================
*/
static void Link_Leave( void ) {
	int		i;

	for ( i = 0; i < sizeof( link_settings ) / sizeof( link_settings[0] ); i++ ) {
		trap_Cvar_SetValue( link_settings[i].cvar, link_settings[i].item->curvalue );
	}
	if ( s_link.map.numitems ) {
		trap_Cvar_Set( "ui_link_map", s_link.mapNames[s_link.map.curvalue] );
	}
	trap_Cvar_Set( "link_lobby", "0" );
}


/*
=================
Link_Fight
=================
*/
static void Link_Fight( void ) {
	int		gametype;
	int		bots;

	if ( !s_link.map.numitems ) {
		return;
	}
	Link_Leave();

	gametype = link_gametypeValues[s_link.gametype.curvalue];
	bots = 0;
	if ( gametype != GT_TOURNAMENT && s_link.players.curvalue ) {
		bots = 2 + 2 * s_link.players.curvalue;
		if ( Link_IsTeamGame( gametype ) ) {
			bots /= 2;		// on each side
		}
	}

	trap_Cvar_SetValue( "g_gametype", gametype );
	trap_Cvar_SetValue( "sv_maxclients", 8 );
	trap_Cvar_SetValue( "dedicated", 0 );
	trap_Cvar_SetValue( "ui_singlePlayerActive", 0 );
	trap_Cvar_SetValue( "fraglimit", Link_HasCaptures( gametype ) ? 0 : atoi( link_fraglimits[s_link.fraglimit.curvalue] ) );
	trap_Cvar_SetValue( "capturelimit", Link_HasCaptures( gametype ) ? atoi( link_capturelimits[s_link.capturelimit.curvalue] ) : 0 );
	trap_Cvar_SetValue( "timelimit", atoi( link_timelimits[s_link.timelimit.curvalue] ) );
	trap_Cvar_SetValue( "g_spSkill", s_link.skill.curvalue + 1 );
	trap_Cvar_SetValue( "bot_minplayers", bots );
	if ( Link_IsTeamGame( gametype ) ) {
		// nobody has to find the menu for it
		trap_Cvar_Set( "g_teamAutoJoin", "1" );
	}

	// a match of the other console's that starts right now goes first
	trap_Cvar_Set( "link_lobby", "2" );
	trap_Cmd_ExecuteText( EXEC_APPEND, va( "wait ; wait ; map %s\n", s_link.mapNames[s_link.map.curvalue] ) );
}


/*
=================
Link_Event
=================
*/
static void Link_Event( void *ptr, int event ) {
	if ( event != QM_ACTIVATED ) {
		return;
	}

	switch ( ((menucommon_s *)ptr)->id ) {
	case ID_LINK_GAMETYPE:
		Link_FillMaps();
		break;

	case ID_LINK_BACK:
		Link_Leave();
		UI_PopMenu();
		break;

	case ID_LINK_FIGHT:
		Link_Fight();
		break;
	}
}


/*
=================
Link_Key
=================
*/
static sfxHandle_t Link_Key( int key ) {
	if ( key == K_ESCAPE || key == K_MOUSE2 ) {
		Link_Leave();
	}
	return Menu_DefaultKey( &s_link.menu, key );
}


/*
=================
Link_DrawPlayers

Who is there: the consoles on the link, and those of them that wait here too
=================
*/
static void Link_DrawPlayers( void ) {
	char		names[256];
	char		*name;
	char		*end;
	int			others;
	int			y;
	int			here;

	y = LINK_PIC_Y + LINK_PIC_H + 44;
	others = (int)trap_Cvar_VariableValue( "link_others" );
	if ( others < 1 ) {
		UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, y, "NO OTHER CONSOLE", UI_CENTER|UI_SMALLFONT, color_red );
		UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, y + 18, "IS ON THE LINK", UI_CENTER|UI_SMALLFONT, color_red );
		return;
	}

	UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, y, others == 1 ? "LINKED TO 1 CONSOLE" : va( "LINKED TO %i CONSOLES", others ),
		UI_CENTER|UI_SMALLFONT, color_yellow );
	y += 22;

	here = 0;
	trap_Cvar_VariableStringBuffer( "link_players", names, sizeof( names ) );
	for ( name = names; *name; name = end ) {
		end = name;
		while ( *end && *end != '\n' ) {
			end++;
		}
		if ( *end ) {
			*end++ = 0;
		}
		UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, y, va( "%s^7 is ready", name ), UI_CENTER|UI_SMALLFONT, color_white );
		y += 18;
		here++;
	}
	if ( !here ) {
		UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, y, "waiting for a player", UI_CENTER|UI_SMALLFONT|UI_PULSE, color_white );
	}
}


/*
=================
Link_Draw
=================
*/
static void Link_Draw( void ) {
	char	host[32];
	char	name[MAX_NAME_LENGTH];

	if ( s_link.joining && uis.realtime - s_link.joining > 5000 ) {
		s_link.joining = 0;
	}
	trap_Cvar_VariableStringBuffer( "link_host", host, sizeof( host ) );
	if ( host[0] ) {
		trap_Cvar_VariableStringBuffer( "link_hostName", name, sizeof( name ) );
		UI_DrawProportionalString( 320, 200, "JOINING", UI_CENTER, color_red );
		UI_DrawString( 320, 240, va( "%s^7's match", name ), UI_CENTER|UI_BIGFONT, color_white );
		if ( !s_link.joining ) {
			s_link.joining = uis.realtime;
			Link_Leave();
			trap_Cmd_ExecuteText( EXEC_APPEND, va( "connect %s\n", host ) );
		}
		return;
	}

	if ( s_link.map.numitems && s_link.pictureOf != s_link.map.curvalue ) {
		s_link.pictureOf = s_link.map.curvalue;
		s_link.picture = trap_R_RegisterShaderNoMip( va( "levelshots/%s", s_link.mapNames[s_link.pictureOf] ) );
		if ( !s_link.picture ) {
			s_link.picture = trap_R_RegisterShaderNoMip( LINK_UNKNOWNMAP );
		}
	}
	UI_FillRect( LINK_PIC_X - 2, LINK_PIC_Y - 2, LINK_PIC_W + 4, LINK_PIC_H + 32, colorBlack );
	if ( s_link.map.numitems ) {
		UI_DrawHandlePic( LINK_PIC_X, LINK_PIC_Y, LINK_PIC_W, LINK_PIC_H, s_link.picture );
		UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, LINK_PIC_Y + LINK_PIC_H + 7, s_link.mapNames[s_link.map.curvalue],
			UI_CENTER|UI_SMALLFONT, color_orange );
	} else {
		UI_DrawString( LINK_PIC_X + LINK_PIC_W / 2, LINK_PIC_Y + LINK_PIC_H / 2, "NO MAPS FOUND", UI_CENTER|UI_SMALLFONT, color_orange );
	}
	Link_DrawPlayers();

	Menu_Draw( &s_link.menu );
}


/*
=================
Link_List
=================
*/
static void Link_List( menulist_s *item, const char *name, int y, const char **values, int id ) {
	item->generic.type		= MTYPE_SPINCONTROL;
	item->generic.name		= name;
	item->generic.flags		= QMF_PULSEIFFOCUS|QMF_SMALLFONT;
	item->generic.x			= LINK_X;
	item->generic.y			= y;
	item->generic.id		= id;
	item->generic.callback	= Link_Event;
	item->itemnames			= values;
}


/*
=================
Link_Cache
=================
*/
void Link_Cache( void ) {
	trap_R_RegisterShaderNoMip( LINK_BACK0 );
	trap_R_RegisterShaderNoMip( LINK_BACK1 );
	trap_R_RegisterShaderNoMip( LINK_FIGHT0 );
	trap_R_RegisterShaderNoMip( LINK_FIGHT1 );
	trap_R_RegisterShaderNoMip( LINK_FRAMEL );
	trap_R_RegisterShaderNoMip( LINK_FRAMER );
	trap_R_RegisterShaderNoMip( LINK_UNKNOWNMAP );
}


/*
=================
UI_LinkMenu
=================
*/
void UI_LinkMenu( void ) {
	const int	step = BIGCHAR_HEIGHT + 8;
	int			y;
	int			i;

	memset( &s_link, 0, sizeof( s_link ) );
	Link_Cache();

	s_link.menu.wrapAround = qtrue;
	s_link.menu.fullscreen = qtrue;
	s_link.menu.draw = Link_Draw;
	s_link.menu.key = Link_Key;

	s_link.banner.generic.type			= MTYPE_BTEXT;
	s_link.banner.generic.x				= 320;
	s_link.banner.generic.y				= 16;
	s_link.banner.string				= "LINK PLAY";
	s_link.banner.color					= color_white;
	s_link.banner.style					= UI_CENTER;

	s_link.framel.generic.type			= MTYPE_BITMAP;
	s_link.framel.generic.name			= LINK_FRAMEL;
	s_link.framel.generic.flags			= QMF_INACTIVE;
	s_link.framel.generic.x				= 0;
	s_link.framel.generic.y				= 78;
	s_link.framel.width					= 256;
	s_link.framel.height				= 329;

	s_link.framer.generic.type			= MTYPE_BITMAP;
	s_link.framer.generic.name			= LINK_FRAMER;
	s_link.framer.generic.flags			= QMF_INACTIVE;
	s_link.framer.generic.x				= 376;
	s_link.framer.generic.y				= 76;
	s_link.framer.width					= 256;
	s_link.framer.height				= 334;

	y = 128;
	Link_List( &s_link.gametype, "Game Type:", y, link_gametypes, ID_LINK_GAMETYPE );
	y += step;
	Link_List( &s_link.map, "Map:", y, s_link.maps, ID_LINK_MAP );
	y += step;
	Link_List( &s_link.fraglimit, "Frag Limit:", y, link_fraglimits, 0 );
	Link_List( &s_link.capturelimit, "Capture Limit:", y, link_capturelimits, 0 );
	y += step;
	Link_List( &s_link.timelimit, "Time Limit:", y, link_timelimits, 0 );
	y += step;
	Link_List( &s_link.players, "Bots:", y, link_players, 0 );
	y += step;
	Link_List( &s_link.skill, "Bot Skill:", y, link_skills, 0 );

	s_link.back.generic.type			= MTYPE_BITMAP;
	s_link.back.generic.name			= LINK_BACK0;
	s_link.back.generic.flags			= QMF_LEFT_JUSTIFY|QMF_PULSEIFFOCUS;
	s_link.back.generic.id				= ID_LINK_BACK;
	s_link.back.generic.callback		= Link_Event;
	s_link.back.generic.x				= 0;
	s_link.back.generic.y				= 480-64;
	s_link.back.width					= 128;
	s_link.back.height					= 64;
	s_link.back.focuspic				= LINK_BACK1;

	s_link.fight.generic.type			= MTYPE_BITMAP;
	s_link.fight.generic.name			= LINK_FIGHT0;
	s_link.fight.generic.flags			= QMF_RIGHT_JUSTIFY|QMF_PULSEIFFOCUS;
	s_link.fight.generic.id				= ID_LINK_FIGHT;
	s_link.fight.generic.callback		= Link_Event;
	s_link.fight.generic.x				= 640;
	s_link.fight.generic.y				= 480-64;
	s_link.fight.width					= 128;
	s_link.fight.height					= 64;
	s_link.fight.focuspic				= LINK_FIGHT1;

	Menu_AddItem( &s_link.menu, &s_link.banner );
	Menu_AddItem( &s_link.menu, &s_link.framel );
	Menu_AddItem( &s_link.menu, &s_link.framer );
	Menu_AddItem( &s_link.menu, &s_link.gametype );
	Menu_AddItem( &s_link.menu, &s_link.map );
	Menu_AddItem( &s_link.menu, &s_link.fraglimit );
	Menu_AddItem( &s_link.menu, &s_link.capturelimit );
	Menu_AddItem( &s_link.menu, &s_link.timelimit );
	Menu_AddItem( &s_link.menu, &s_link.players );
	Menu_AddItem( &s_link.menu, &s_link.skill );
	Menu_AddItem( &s_link.menu, &s_link.back );
	Menu_AddItem( &s_link.menu, &s_link.fight );

	trap_Cvar_Register( NULL, "ui_link_map", "q3dm1", CVAR_ARCHIVE );
	for ( i = 0; i < sizeof( link_settings ) / sizeof( link_settings[0] ); i++ ) {
		trap_Cvar_Register( NULL, link_settings[i].cvar, link_settings[i].value, CVAR_ARCHIVE );
		link_settings[i].item->curvalue = (int)Com_Clamp( 0, link_settings[i].item->numitems - 1,
			trap_Cvar_VariableValue( link_settings[i].cvar ) );
	}
	Link_FillMaps();

	trap_Cvar_Set( "link_host", "" );
	trap_Cvar_Set( "link_players", "" );
	trap_Cvar_Set( "link_lobby", "1" );

	UI_PushMenu( &s_link.menu );
	Menu_SetCursorToItem( &s_link.menu, &s_link.fight );
}
