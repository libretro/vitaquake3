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
/* tr_api.h -- renderergl1 as tr_api.c has it, which is compiled for each of the
 * two engines. A type that is not the same for both is void here: an entity, a
 * view (refdef_t) and glconfig_t come as the engine has them. */

#ifndef TR_API_H
#define TR_API_H

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "../renderercommon/tr_public.h"

void		R_SetImports( const refimport_t *imports );
void		R_GetConfig( void *client );

void		RE_Shutdown( qboolean destroyWindow );
void		RE_BeginRegistration( void *glconfig );
qhandle_t	RE_RegisterModel( const char *name );
qhandle_t	RE_RegisterSkin( const char *name );
qhandle_t	RE_RegisterShader( const char *name );
qhandle_t	RE_RegisterShaderNoMip( const char *name );
qhandle_t	RE_RegisterShader3D( const char *name );
void		RE_AddStefRefEntityToScene( const void *vmEntity );
void		RE_LoadWorldMap( const char *mapname );
void		RE_SetWorldVisData( const byte *vis );
void		RE_EndRegistration( void );
void		RE_BeginFrame( stereoFrame_t stereoFrame );
void		RE_EndFrame( int *frontEndMsec, int *backEndMsec );

int			R_MarkFragments( int numPoints, const vec3_t *points, const vec3_t projection,
				int maxPoints, vec3_t pointBuffer, int maxFragments, markFragment_t *fragmentBuffer );
int			R_WolfMarkFragments( int orientation, const vec3_t *points, const vec3_t projection,
				int maxPoints, vec3_t pointBuffer, int maxFragments, markFragment_t *fragmentBuffer );
/* -1 without it */
int			RE_LerpTag( orientation_t *tag, qhandle_t handle, int startFrame, int endFrame,
				float frac, const char *tagName );
int			RE_LerpEntityTag( orientation_t *tag, const void *wolfEntity, const char *tagName, int startIndex );
void		R_ModelBounds( qhandle_t handle, vec3_t mins, vec3_t maxs );

void		RE_ClearScene( void );
void		RE_AddRefEntityToScene( const void *vmEntity );
void		RE_AddPolyToScene( qhandle_t hShader, int numVerts, const polyVert_t *verts, int num );
int			R_LightForPoint( vec3_t point, vec3_t ambientLight, vec3_t directedLight, vec3_t lightDir );
void		RE_AddLightToScene( const vec3_t org, float intensity, float r, float g, float b );
void		RE_AddAdditiveLightToScene( const vec3_t org, float intensity, float r, float g, float b );
void		RE_AddWolfLightToScene( const vec3_t org, float intensity, float r, float g, float b, int overdraw );
void		RE_AddCoronaToScene( const vec3_t org, float r, float g, float b, float scale, int id, int flags );
void		RE_RenderScene( const void *vmRefdef );

void		RE_SetColor( const float *rgba );
void		RE_StretchPic( float x, float y, float w, float h, float s1, float t1, float s2, float t2, qhandle_t hShader );
void		RE_StretchPicGradient( float x, float y, float w, float h, float s1, float t1, float s2, float t2,
				qhandle_t hShader, const float *gradientColor, int gradientType );
void		RE_StretchRaw( int x, int y, int w, int h, int cols, int rows, const byte *data, int client, qboolean dirty );
void		RE_UploadCinematic( int w, int h, int cols, int rows, const byte *data, int client, qboolean dirty );

void		RE_RegisterFont( const char *fontName, int pointSize, fontInfo_t *font );
void		R_RemapShader( const char *oldShader, const char *newShader, const char *offsetTime );
qboolean	R_GetEntityToken( char *buffer, int size );
qboolean	R_inPVS( const vec3_t p1, const vec3_t p2 );
void		RE_TakeVideoFrame( int width, int height, byte *captureBuffer, byte *encodeBuffer, qboolean motionJpeg );

qboolean	RE_GetSkinModel( qhandle_t skinid, const char *type, char *name );
qhandle_t	RE_GetShaderFromModel( qhandle_t modelid, int surfnum, int withlightmap );
void		R_SetFog( int fogvar, int var1, int var2, float r, float g, float b, float density );
void		RB_ZombieFXAddNewHit( int entityNum, const vec3_t hitPos, const vec3_t hitDir );

#endif
