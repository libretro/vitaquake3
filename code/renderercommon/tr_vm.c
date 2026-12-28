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
/* tr_vm.c -- what the client and the QVMs of the game that runs have for types
 * of the renderer, which are not the same for Wolfenstein. Each renderer has
 * this. */

#include "tr_local.h"

/* glConfig as the QVMs of the game that runs have it */
void R_GetConfig( void *client ) {
	const int	first = (int)( offsetof( glconfig_t, textureEnvAddAvailable ) + sizeof( qboolean ) - offsetof( glconfig_t, maxTextureSize ) );
	const int	extra = (int)( offsetof( glconfig_t, vidWidth ) - offsetof( glconfig_t, anisotropicAvailable ) );
	const int	last = (int)( offsetof( glconfig_t, textureFilterAnisotropicAvailable ) - offsetof( glconfig_t, vidWidth ) );
	const int	extensions = com_wolf ? 4 * MAX_STRING_CHARS : BIG_INFO_STRING;
	byte		*to = (byte *)client;

	Com_Memcpy( to, &glConfig, offsetof( glconfig_t, extensions_string ) );
	to += offsetof( glconfig_t, extensions_string );
	Q_strncpyz( (char *)to, glConfig.extensions_string, extensions );
	to += extensions;
	Com_Memcpy( to, &glConfig.maxTextureSize, first );
	to += first;
	if ( com_wolf ) {
		Com_Memcpy( to, &glConfig.anisotropicAvailable, extra );
		to += extra;
	}
	Com_Memcpy( to, &glConfig.vidWidth, last );
	to += last;
	if ( com_wolf ) {
		Com_Memcpy( to, &glConfig.textureFilterAnisotropicAvailable, sizeof( qboolean ) );
		to += sizeof( qboolean );
	}
	if ( to - (byte *)client != ( com_wolf ? 7268 : 11332 ) ) {
		ri.Error( ERR_FATAL, "glconfig_t is %d bytes", (int)( to - (byte *)client ) );
	}
}

/*
=====================
R_WopEntity

World of Padman has a flag that takes an entity's alpha whatever the shader says,
as Elite Force has, but with the number of RF_CROSSHAIR. Its cross hair has
RF_DEPTHHACK too.
=====================
*/
void R_WopEntity( refEntity_t *ent, int *flags ) {
	if ( ( ent->renderfx & ( RF_CROSSHAIR | RF_DEPTHHACK ) ) == RF_CROSSHAIR ) {
		ent->renderfx &= ~RF_CROSSHAIR;
		*flags |= STEF_RF_FORCE_ENT_ALPHA;
	}
}

/*
=====================
R_VmEntity

A QVM's entity as the renderer has it: Wolfenstein's as it is
=====================
*/
void R_VmEntity( refEntity_t *to, const void *vmEntity ) {
	static const byte types[REFENTITYQ3_TYPES] = {
		RT_MODEL, RT_POLY, RT_SPRITE, RT_BEAM, RT_RAIL_CORE, RT_RAIL_RINGS, RT_LIGHTNING, RT_PORTALSURFACE
	};
	const refEntityQ3_t *from = (const refEntityQ3_t *)vmEntity;

	if ( com_wolf ) {
		*to = *(const refEntity_t *)vmEntity;
		return;
	}
	to->reType = (refEntityType_t)types[from->reType];
	to->renderfx = from->renderfx;
	to->hModel = from->hModel;
	VectorCopy( from->lightingOrigin, to->lightingOrigin );
	to->shadowPlane = from->shadowPlane;
	Com_Memcpy( to->axis, from->axis, sizeof( to->axis ) );
	Com_Memset( to->torsoAxis, 0, sizeof( to->torsoAxis ) );
	to->nonNormalizedAxes = from->nonNormalizedAxes;
	VectorCopy( from->origin, to->origin );
	to->frame = from->frame;
	to->torsoFrame = 0;
	VectorClear( to->scale );
	VectorCopy( from->oldorigin, to->oldorigin );
	to->oldframe = from->oldframe;
	to->oldTorsoFrame = 0;
	to->backlerp = from->backlerp;
	to->torsoBacklerp = 0;
	to->skinNum = from->skinNum;
	to->customSkin = from->customSkin;
	to->customShader = from->customShader;
	Com_Memcpy( to->shaderRGBA, from->shaderRGBA, sizeof( to->shaderRGBA ) );
	to->shaderTexCoord[0] = from->shaderTexCoord[0];
	to->shaderTexCoord[1] = from->shaderTexCoord[1];
	to->shaderTime = from->shaderTime;
	to->radius = from->radius;
	to->rotation = from->rotation;
	VectorClear( to->fireRiseDir );
	to->fadeStartTime = to->fadeEndTime = 0;
	to->hilightIntensity = 0;
	to->reFlags = 0;
	to->entityNum = 0;
}

/*
=====================
R_CullWorldBox, R_GetFrustum

Smokin' Guns leaves out effects that are not in view, by the view that was
drawn last.
=====================
*/
int R_CullWorldBox( vec3_t corners[8] ) {
	int		result = CULL_IN;
	int		i, j;

	if ( r_nocull->integer ) {
		return CULL_CLIP;
	}
	for ( i = 0 ; i < 4 ; i++ ) {
		const cplane_t	*plane = &tr.viewParms.frustum[i];
		int				inside = 0;

		for ( j = 0 ; j < 8 ; j++ ) {
			inside += DotProduct( corners[j], plane->normal ) > plane->dist;
		}
		if ( !inside ) {
			return CULL_OUT;
		}
		if ( inside < 8 ) {
			result = CULL_CLIP;
		}
	}
	return result;
}

void R_GetFrustum( cplane_t frustum[4] ) {
	Com_Memcpy( frustum, tr.viewParms.frustum, 4 * sizeof( cplane_t ) );
}
