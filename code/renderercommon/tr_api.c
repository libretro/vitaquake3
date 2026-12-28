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
/* tr_api.c -- a renderer's functions for the engine, which are the same for both
 * renderers */

#include "tr_local.h"

void		RE_EndRegistration( void );

static int API_LerpTag( orientation_t *tag, qhandle_t handle, int startFrame, int endFrame,
		float frac, const char *tagName ) {
	return R_LerpTag( tag, handle, startFrame, endFrame, frac, tagName, 0, NULL ) >= 0;
}

/* its place in the model, or -1 */
static int API_LerpEntityTag( orientation_t *tag, const void *wolfEntity, const char *tagName, int startIndex ) {
	const refEntity_t	*refent = (const refEntity_t *)wolfEntity;

	return R_LerpTag( tag, refent->hModel, refent->oldframe, refent->frame, 1.0 - refent->backlerp,
		tagName, startIndex, refent );
}

/*
@@@@@@@@@@@@@@@@@@@@@
GetRefAPI

@@@@@@@@@@@@@@@@@@@@@
*/
refexport_t *GetRefAPI( int apiVersion, refimport_t *rimp ) {
	static refexport_t	re;

	ri = *rimp;

	Com_Memset( &re, 0, sizeof( re ) );

	if ( apiVersion != REF_API_VERSION ) {
		rimp->Printf( PRINT_ALL, "Mismatched REF_API_VERSION: expected %i, got %i\n",
			REF_API_VERSION, apiVersion );
		return NULL;
	}

	// the RE_ functions are Renderer Entry points

	re.Shutdown = RE_Shutdown;

	re.BeginRegistration = RE_BeginRegistration;
	re.RegisterModel = RE_RegisterModel;
	re.RegisterSkin = RE_RegisterSkin;
	re.RegisterShader = RE_RegisterShader;
	re.RegisterShaderNoMip = RE_RegisterShaderNoMip;
	re.LoadWorld = RE_LoadWorldMap;
	re.SetWorldVisData = RE_SetWorldVisData;
	re.EndRegistration = RE_EndRegistration;

	re.BeginFrame = RE_BeginFrame;
	re.EndFrame = RE_EndFrame;

	re.LerpTag = API_LerpTag;
	re.LerpEntityTag = API_LerpEntityTag;
	re.ModelBounds = R_ModelBounds;

	re.ClearScene = RE_ClearScene;
	re.AddRefEntityToScene = RE_AddRefEntityToScene;
	re.LightForPoint = R_LightForPoint;
	re.RenderScene = RE_RenderScene;
	re.GetConfig = R_GetConfig;

	re.SetColor = RE_SetColor;
	re.DrawStretchPic = RE_StretchPic;
	re.DrawStretchRaw = RE_StretchRaw;
	re.UploadCinematic = RE_UploadCinematic;

	re.RegisterFont = RE_RegisterFont;
	re.RemapShader = R_RemapShader;
	re.GetEntityToken = R_GetEntityToken;
	re.TakeVideoFrame = RE_TakeVideoFrame;

	re.AddPolyToScene = RE_AddPolyToScene;
	re.AddLightToScene = RE_AddLightToScene;
	re.AddAdditiveLightToScene = RE_AddAdditiveLightToScene;
	re.inPVS = R_inPVS;
	re.CullWorldBox = R_CullWorldBox;
	re.CullPointAndRadius = R_CullPointAndRadius;
	re.GetFrustum = R_GetFrustum;

	// Elite Force
	re.RegisterShader3D = RE_RegisterShader3D;
	re.AddStefRefEntityToScene = RE_AddStefRefEntityToScene;

	// Wolfenstein
	re.MarkFragments = com_wolf ? R_WolfMarkFragments : R_MarkFragments;
	re.AddWolfLightToScene = RE_AddWolfLightToScene;
	re.AddCoronaToScene = RE_AddCoronaToScene;
	re.GetSkinModel = RE_GetSkinModel;
	re.GetShaderFromModel = RE_GetShaderFromModel;
	re.SetFog = R_SetFog;
	re.ZombieFXAddNewHit = RB_ZombieFXAddNewHit;
	re.DrawStretchPicGradient = RE_StretchPicGradient;

	return &re;
}
