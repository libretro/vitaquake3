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
	CALL( void, CIN_CloseAllVideos, ( void ) ) \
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
	CALL( void, VM_Init, ( void ) ) \
	CALL( void, VM_Clear, ( void ) ) \
	CALL( void, VM_Forced_Unload_Start, ( void ) ) \
	CALL( void, VM_Forced_Unload_Done, ( void ) ) \
	CALL( void, MSG_Init, ( msg_t *buf, byte *data, int length ) ) \
	CALL( void, Netchan_Init, ( int qport ) ) \
	CALL( void, NET_FlushPacketQueue, ( void ) ) \
	CALL( qboolean, NET_GetLoopPacket, ( netsrc_t sock, netadr_t *net_from, msg_t *net_message ) ) \
	CALL( void, NET_Poll, ( void ) ) \
	CALL( void, NET_Restart_f, ( void ) ) \
	CALL( void, SS_Clear, ( void ) ) \
	CALL( qboolean, SS_Read, ( ssStream_t *s, void *dst, size_t len ) ) \
	CALL( qboolean, SS_Skip, ( ssStream_t *s, size_t len ) ) \
	CALL( void, SS_Write, ( ssStream_t *s, const void *src, size_t len ) ) \
	CALL( void, IN_Frame, ( void ) ) \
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
	int		maxMsgLen;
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
#define CIN_CloseAllVideos		engine->CIN_CloseAllVideos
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
#define VM_Init					engine->VM_Init
#define VM_Clear					engine->VM_Clear
#define VM_Forced_Unload_Start	engine->VM_Forced_Unload_Start
#define VM_Forced_Unload_Done	engine->VM_Forced_Unload_Done
#define MSG_Init					engine->MSG_Init
#define Netchan_Init				engine->Netchan_Init
#define NET_FlushPacketQueue		engine->NET_FlushPacketQueue
#define NET_GetLoopPacket		engine->NET_GetLoopPacket
#define NET_Poll					engine->NET_Poll
#define NET_Restart_f			engine->NET_Restart_f
#define SS_Clear					engine->SS_Clear
#define SS_Read					engine->SS_Read
#define SS_Skip					engine->SS_Skip
#define SS_Write					engine->SS_Write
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
