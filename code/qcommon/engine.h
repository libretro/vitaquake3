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
/* engine.h -- what is in the core once, calling what is there twice
 *
 * The client, the server and what else goes by the games' own structures is
 * compiled for Quake III and Elite Force, and again for Return to Castle
 * Wolfenstein (Makefile.common). The files that both have in common call them
 * through here, by their usual names: each of the two has a table of its
 * functions (engine_calls.c), and engine is the one of the game that runs.
 * None of these is called often in a frame. */

#ifndef ENGINE_H
#define ENGINE_H

#include "qcommon.h"

/* A function that these files come to need goes in here, and nowhere else. */
#define ENGINE_CALLS( CALL ) \
	CALL( void, CL_ConsolePrint, ( char *text ) ) \
	CALL( void, CL_Init, ( void ) ) \
	CALL( void, CL_Frame, ( int msec ) ) \
	CALL( void, CL_Shutdown, ( char *finalmsg, qboolean disconnect, qboolean quit ) ) \
	CALL( void, CL_ShutdownCGame, ( void ) ) \
	CALL( void, CL_ShutdownUI, ( void ) ) \
	CALL( void, CL_StartHunkUsers, ( qboolean rendererOnly ) ) \
	CALL( void, CL_Disconnect, ( qboolean showMainMenu ) ) \
	CALL( void, CL_FlushMemory, ( void ) ) \
	CALL( void, CL_CDDialog, ( void ) ) \
	CALL( qboolean, CL_CDKeyValidate, ( const char *key, const char *checksum ) ) \
	CALL( void, CL_ForwardCommandToServer, ( const char *string ) ) \
	CALL( void, CL_PacketEvent, ( netadr_t from, msg_t *msg ) ) \
	CALL( void, CL_InitKeyCommands, ( void ) ) \
	CALL( void, CL_KeyEvent, ( int key, qboolean down, unsigned time ) ) \
	CALL( void, CL_CharEvent, ( int key ) ) \
	CALL( void, CL_MouseEvent, ( int dx, int dy, int time ) ) \
	CALL( void, CL_JoystickEvent, ( int axis, int value, int time ) ) \
	CALL( void, Key_KeynameCompletion, ( void(*callback)(const char *s) ) ) \
	CALL( void, Key_WriteBindings, ( fileHandle_t f ) ) \
	CALL( qboolean, CL_GameCommand, ( void ) ) \
	CALL( qboolean, UI_GameCommand, ( void ) ) \
	CALL( qboolean, SV_GameCommand, ( void ) ) \
	CALL( qboolean, UI_usesUniqueCDKey, ( void ) ) \
	CALL( void, SV_Init, ( void ) ) \
	CALL( void, SV_Shutdown, ( char *finalmsg ) ) \
	CALL( void, SV_Frame, ( int msec ) ) \
	CALL( void, SV_PacketEvent, ( netadr_t from, msg_t *msg ) ) \
	CALL( int, SV_SendQueuedPackets, ( void ) ) \
	CALL( void, SV_ShutdownGameProgs, ( void ) ) \
	CALL( void, SV_BotFreeMemory, ( void ) ) \
	CALL( void, BotDrawDebugPolygons, ( void (*drawPoly)(int color, int numPoints, float *points), int value ) ) \
	CALL( void, MSG_Init, ( msg_t *buf, byte *data, int length ) ) \
	CALL( void, NET_Poll, ( void ) ) \
	CALL( void, NET_Restart_f, ( void ) ) \
	CALL( void, SS_Clear, ( void ) ) \
	CALL( qboolean, SS_Read, ( ssStream_t *s, void *dst, size_t len ) ) \
	CALL( qboolean, SS_Skip, ( ssStream_t *s, size_t len ) ) \
	CALL( void, SS_Write, ( ssStream_t *s, const void *src, size_t len ) ) \
	CALL( int, CL_ScaledMilliseconds, ( void ) ) \
	CALL( void, Con_Close, ( void ) ) \
	CALL( void, SCR_AdjustFrom640, ( float *x, float *y, float *w, float *h ) ) \
	CALL( void, SCR_FillRect, ( float x, float y, float width, float height, const float *color ) ) \
	CALL( void, SCR_DrawStringExt, ( int x, int y, float size, const char *string, float *setColor, qboolean forceColor, qboolean noColorEscape ) ) \
	CALL( void, MSG_InitOOB, ( msg_t *buf, byte *data, int length ) ) \
	CALL( void, MSG_BeginReadingOOB, (msg_t *sb) ) \
	CALL( int, MSG_ReadShort, (msg_t *sb) ) \
	CALL( int, MSG_ReadLong, (msg_t *sb) ) \
	CALL( void, MSG_WriteShort, (msg_t *sb, int c) ) \
	CALL( void, MSG_WriteLong, (msg_t *sb, int c) ) \
	CALL( void, MSG_WriteData, (msg_t *buf, const void *data, int length) ) \
	CALL( qboolean, NETLINK_OnLink, ( void ) ) \
	CALL( void, NETLINK_SendPacket, ( int length, const void *data, netadr_t to ) ) \
	CALL( qboolean, NETLINK_StringToAdr, ( const char *s, netadr_t *adr ) ) \
	CALL( const char	*, NET_AdrToString, (netadr_t a) ) \
	CALL( void, Sys_SendPacket, ( int length, const void *data, netadr_t to ) ) \
	CALL( qboolean, Sys_StringToAdr, ( const char *s, netadr_t *a, netadrtype_t family ) ) \
	CALL( void, Sys_UnloadDll, ( void *dllHandle ) ) \
	CALL( void, IN_Frame, ( void ) ) \
	CALL( void, Retro_ShowFrame, ( void ) ) \
	CALL( void *, Retro_GetProcAddress, ( const char *name ) ) \
	CALL( unsigned, Retro_DefaultFramebuffer, ( void ) ) \
	CALL( void, gp_layout_apply, ( void ) ) \
	CALL( void, Sys_Init, ( void ) ) \
	CALL( void, Sys_Print, ( const char *msg ) ) \
	CALL( char *, Sys_ConsoleInput, ( void ) ) \
	CALL( char *, Sys_DefaultHomePath, ( void ) ) \
	CALL( char *, Sys_DefaultInstallPath, ( void ) ) \
	CALL( char *, Sys_SteamPath, ( void ) ) \
	CALL( char *, Sys_GogPath, ( void ) ) \
	CALL( qboolean, Sys_DllExtension, ( const char *name ) ) \
	CALL( Q_FILE *, Sys_FOpen, ( const char *ospath, const char *mode ) ) \
	CALL( Q_FILE *, Sys_Mkfifo, ( const char *ospath ) ) \
	CALL( qboolean, Sys_Mkdir, ( const char *path ) ) \
	CALL( char **, Sys_ListFiles, ( const char *directory, const char *extension, char *filter, int *numfiles, qboolean wantsubs ) ) \
	CALL( void, Sys_FreeFileList, ( char **list ) ) \
	CALL( void, Sys_InitPIDFile, ( const char *gamedir ) ) \
	CALL( void, Sys_RemovePIDFile, ( const char *gamedir ) ) \
	CALL( char *, Sys_GetCurrentUser, ( void ) ) \
	CALL( cpuFeatures_t, Sys_GetProcessorFeatures, ( void ) ) \
	CALL( qboolean, Sys_RandomBytes, ( byte *string, int len ) ) \
	CALL( void, Sys_SetEnv, ( const char *name, const char *value ) )

#define ENGINE_MEMBER( result, name, arguments )	result (*name) arguments;

typedef struct {
	ENGINE_CALLS( ENGINE_MEMBER )
	void	(QDECL *Sys_Error)( const char *error, ... ) __attribute__ ((noreturn, format (printf, 1, 2)));
	void	(*Sys_Quit)( void ) __attribute__ ((noreturn));
	void	(*CL_EndgameMenu)( void );	/* NULL but for Wolfenstein */
	void	*(QDECL *Sys_LoadGameDll)( const char *name, intptr_t (QDECL **entryPoint)( int, ... ),
				intptr_t (QDECL *systemcalls)( intptr_t, ... ) );
	int		maxMsgLen;

	/* and what they look at, or set, where the engine has it */
	int			*connState;			/* a connstate_t */
	const int	*vidHeight, *maxTextureSize, *hardwareType;
	const int	*screenWidth, *screenHeight, *frameRate;
	int			*contextCount;		/* glimp_context_count */
	const int	*frontendContext;	/* glimp_frontend_context */
	const qhandle_t	*whiteShader;
	cvar_t		**inGameVideo;
	vm_t		**uivm;
	int			uiSetActiveMenu;
	const void	*botImport;			/* botlib/l_engine.h */
	const float	*botTime;
	void	(**SetColor)( const float *rgba );
	void	(**DrawStretchPic)( float x, float y, float w, float h, float s1, float t1, float s2, float t2, qhandle_t hShader );
	void	(**DrawStretchRaw)( int x, int y, int w, int h, int cols, int rows, const byte *data, int client, qboolean dirty );
	void	(**UploadCinematic)( int w, int h, int cols, int rows, const byte *data, int client, qboolean dirty );
} engineCalls_t;

/* (names.h calls the other's the latter) */
extern const engineCalls_t	engine_calls, wolf_engine_calls;
extern const engineCalls_t	*engine;

/* Which game it is, before anything of its engine is called */
void Engine_Select( qboolean wolf );

#ifndef ENGINE_NO_NAMES
#define CL_ConsolePrint			engine->CL_ConsolePrint
#define CL_Init					engine->CL_Init
#define CL_Frame					engine->CL_Frame
#define CL_Shutdown				engine->CL_Shutdown
#define CL_ShutdownCGame			engine->CL_ShutdownCGame
#define CL_ShutdownUI			engine->CL_ShutdownUI
#define CL_StartHunkUsers		engine->CL_StartHunkUsers
#define CL_Disconnect			engine->CL_Disconnect
#define CL_FlushMemory			engine->CL_FlushMemory
#define CL_CDDialog				engine->CL_CDDialog
#define CL_CDKeyValidate			engine->CL_CDKeyValidate
#define CL_ForwardCommandToServer	engine->CL_ForwardCommandToServer
#define CL_PacketEvent			engine->CL_PacketEvent
#define CL_InitKeyCommands		engine->CL_InitKeyCommands
#define CL_KeyEvent				engine->CL_KeyEvent
#define CL_CharEvent				engine->CL_CharEvent
#define CL_MouseEvent			engine->CL_MouseEvent
#define CL_JoystickEvent			engine->CL_JoystickEvent
#define Key_KeynameCompletion	engine->Key_KeynameCompletion
#define Key_WriteBindings		engine->Key_WriteBindings
#define CL_GameCommand			engine->CL_GameCommand
#define UI_GameCommand			engine->UI_GameCommand
#define SV_GameCommand			engine->SV_GameCommand
#define UI_usesUniqueCDKey		engine->UI_usesUniqueCDKey
#define SV_Init					engine->SV_Init
#define SV_Shutdown				engine->SV_Shutdown
#define SV_Frame					engine->SV_Frame
#define SV_PacketEvent			engine->SV_PacketEvent
#define SV_SendQueuedPackets		engine->SV_SendQueuedPackets
#define SV_ShutdownGameProgs		engine->SV_ShutdownGameProgs
#define SV_BotFreeMemory			engine->SV_BotFreeMemory
#define BotDrawDebugPolygons		engine->BotDrawDebugPolygons
#define MSG_Init					engine->MSG_Init
#define NET_Poll					engine->NET_Poll
#define NET_Restart_f			engine->NET_Restart_f
#define SS_Clear					engine->SS_Clear
#define SS_Read					engine->SS_Read
#define SS_Skip					engine->SS_Skip
#define SS_Write					engine->SS_Write
#define CL_ScaledMilliseconds	engine->CL_ScaledMilliseconds
#define Con_Close				engine->Con_Close
#define SCR_AdjustFrom640		engine->SCR_AdjustFrom640
#define SCR_FillRect				engine->SCR_FillRect
#define SCR_DrawStringExt		engine->SCR_DrawStringExt
#define MSG_InitOOB				engine->MSG_InitOOB
#define MSG_BeginReadingOOB		engine->MSG_BeginReadingOOB
#define MSG_ReadShort			engine->MSG_ReadShort
#define MSG_ReadLong				engine->MSG_ReadLong
#define MSG_WriteShort			engine->MSG_WriteShort
#define MSG_WriteLong			engine->MSG_WriteLong
#define MSG_WriteData			engine->MSG_WriteData
#define NETLINK_OnLink			engine->NETLINK_OnLink
#define NETLINK_SendPacket		engine->NETLINK_SendPacket
#define NETLINK_StringToAdr		engine->NETLINK_StringToAdr
#define NET_AdrToString			engine->NET_AdrToString
#define Sys_SendPacket			engine->Sys_SendPacket
#define Sys_StringToAdr			engine->Sys_StringToAdr
#define Sys_UnloadDll			engine->Sys_UnloadDll
#define Sys_LoadGameDll			engine->Sys_LoadGameDll
#define Retro_ShowFrame			engine->Retro_ShowFrame
#define Retro_GetProcAddress	engine->Retro_GetProcAddress
#define Retro_DefaultFramebuffer	engine->Retro_DefaultFramebuffer
#define IN_Frame					engine->IN_Frame
#define gp_layout_apply			engine->gp_layout_apply
#define Sys_Init					engine->Sys_Init
#define Sys_Print				engine->Sys_Print
#define Sys_ConsoleInput			engine->Sys_ConsoleInput
#define Sys_DefaultHomePath		engine->Sys_DefaultHomePath
#define Sys_DefaultInstallPath	engine->Sys_DefaultInstallPath
#define Sys_SteamPath			engine->Sys_SteamPath
#define Sys_GogPath				engine->Sys_GogPath
#define Sys_DllExtension			engine->Sys_DllExtension
#define Sys_FOpen				engine->Sys_FOpen
#define Sys_Mkfifo				engine->Sys_Mkfifo
#define Sys_Mkdir				engine->Sys_Mkdir
#define Sys_ListFiles			engine->Sys_ListFiles
#define Sys_FreeFileList			engine->Sys_FreeFileList
#define Sys_InitPIDFile			engine->Sys_InitPIDFile
#define Sys_RemovePIDFile		engine->Sys_RemovePIDFile
#define Sys_GetCurrentUser		engine->Sys_GetCurrentUser
#define Sys_GetProcessorFeatures	engine->Sys_GetProcessorFeatures
#define Sys_RandomBytes			engine->Sys_RandomBytes
#define Sys_SetEnv				engine->Sys_SetEnv
#define Sys_Error				engine->Sys_Error
#define Sys_Quit					engine->Sys_Quit
#define CL_EndgameMenu			engine->CL_EndgameMenu
#endif

#endif
