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

#include "tr_local.h"

int			r_firstSceneDrawSurf;

int			r_numdlights;
int			r_firstSceneDlight;
int r_numcoronas;
int r_firstSceneCorona;

int			r_numentities;
int			r_firstSceneEntity;

int			r_numpolys;
int			r_firstScenePoly;

int			r_numpolyverts;
int skyboxportal;
int drawskyboxportal;


/*
====================
R_InitNextFrame

====================
*/
void R_InitNextFrame( void ) {
	backEndData->commands.used = 0;

	r_firstSceneDrawSurf = 0;

	r_numdlights = 0;
	r_firstSceneDlight = 0;
	r_numcoronas = 0;
	r_firstSceneCorona = 0;

	r_numentities = 0;
	r_firstSceneEntity = 0;

	r_numpolys = 0;
	r_firstScenePoly = 0;

	r_numpolyverts = 0;
}


/*
====================
RE_ClearScene

====================
*/
void RE_ClearScene( void ) {
	r_firstSceneDlight = r_numdlights;
	r_firstSceneCorona = r_numcoronas;
	r_firstSceneEntity = r_numentities;
	r_firstScenePoly = r_numpolys;
}

/*
===========================================================================

DISCRETE POLYS

===========================================================================
*/

/*
=====================
R_AddPolygonSurfaces

Adds all the scene's polys into this view's drawsurf list
=====================
*/
void R_AddPolygonSurfaces( void ) {
	int			i;
	shader_t	*sh;
	srfPoly_t	*poly;

	tr.currentEntityNum = REFENTITYNUM_WORLD;
	tr.shiftedEntityNum = tr.currentEntityNum << QSORT_REFENTITYNUM_SHIFT;

	for ( i = 0, poly = tr.refdef.polys; i < tr.refdef.numPolys ; i++, poly++ ) {
		sh = R_GetShaderByHandle( poly->hShader );
		R_AddDrawSurf( ( void * )poly, sh, poly->fogIndex, qfalse );
	}
}

/*
=====================
RE_AddPolyToScene

=====================
*/
void RE_AddPolyToScene( qhandle_t hShader, int numVerts, const polyVert_t *verts, int numPolys ) {
	srfPoly_t	*poly;
	int			i, j;
	int			fogIndex;
	fog_t		*fog;
	vec3_t		bounds[2];

	if ( !tr.registered ) {
		return;
	}

	if ( !hShader ) {
		ri.Printf( PRINT_WARNING, "WARNING: RE_AddPolyToScene: NULL poly shader\n");
		return;
	}

	for ( j = 0; j < numPolys; j++ ) {
		// (Wolfenstein leaves the last one's room)
		if ( r_numpolyverts + numVerts > max_polyverts - ( com_wolf ? 1 : 0 ) || r_numpolys >= max_polys ) {
      /*
      NOTE TTimo this was initially a PRINT_WARNING
      but it happens a lot with high fighting scenes and particles
      since we don't plan on changing the const and making for room for those effects
      simply cut this message to developer only
      */
			ri.Printf( PRINT_DEVELOPER, "WARNING: RE_AddPolyToScene: r_max_polys or r_max_polyverts reached\n");
			return;
		}

		poly = &backEndData->polys[r_numpolys];
		poly->surfaceType = SF_POLY;
		poly->hShader = hShader;
		poly->numVerts = numVerts;
		poly->verts = &backEndData->polyVerts[r_numpolyverts];
		
		Com_Memcpy( poly->verts, &verts[numVerts*j], numVerts * sizeof( *verts ) );

		if ( glConfig.hardwareType == GLHW_RAGEPRO ) {
			poly->verts->modulate[0] = 255;
			poly->verts->modulate[1] = 255;
			poly->verts->modulate[2] = 255;
			poly->verts->modulate[3] = 255;
		}
		// done.
		r_numpolys++;
		r_numpolyverts += numVerts;

		// if no world is loaded
		if ( tr.world == NULL ) {
			fogIndex = 0;
		}
		// see if it is in a fog volume
		else if ( tr.world->numfogs == 1 ) {
			fogIndex = 0;
		} else {
			// find which fog volume the poly is in
			VectorCopy( poly->verts[0].xyz, bounds[0] );
			VectorCopy( poly->verts[0].xyz, bounds[1] );
			for ( i = 1 ; i < poly->numVerts ; i++ ) {
				AddPointToBounds( poly->verts[i].xyz, bounds[0], bounds[1] );
			}
			for ( fogIndex = 1 ; fogIndex < tr.world->numfogs ; fogIndex++ ) {
				fog = &tr.world->fogs[fogIndex]; 
				if ( bounds[1][0] >= fog->bounds[0][0]
					&& bounds[1][1] >= fog->bounds[0][1]
					&& bounds[1][2] >= fog->bounds[0][2]
					&& bounds[0][0] <= fog->bounds[1][0]
					&& bounds[0][1] <= fog->bounds[1][1]
					&& bounds[0][2] <= fog->bounds[1][2] ) {
					break;
				}
			}
			if ( fogIndex == tr.world->numfogs ) {
				fogIndex = 0;
			}
		}
		poly->fogIndex = fogIndex;
	}
}


//=================================================================================


/*
=====================
R_VmEntity

A QVM's entity as the renderer has it: Wolfenstein's as it is
=====================
*/
static void R_VmEntity( refEntity_t *to, const void *vmEntity ) {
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
RE_AddRefEntityToScene

=====================
*/
void RE_AddRefEntityToScene( const void *vmEntity ) {
	// (the first in both)
	const int	type = ( (const refEntityQ3_t *)vmEntity )->reType;
	const float	*origin = com_wolf ? ( (const refEntity_t *)vmEntity )->origin : ( (const refEntityQ3_t *)vmEntity )->origin;

	if ( !tr.registered ) {
		return;
	}
	if ( r_numentities >= MAX_REFENTITIES ) {
		ri.Printf(PRINT_DEVELOPER, "RE_AddRefEntityToScene: Dropping refEntity, reached MAX_REFENTITIES\n");
		return;
	}
	if ( Q_isnan(origin[0]) || Q_isnan(origin[1]) || Q_isnan(origin[2]) ) {
		static qboolean firstTime = qtrue;
		if (firstTime) {
			firstTime = qfalse;
			ri.Printf( PRINT_WARNING, "RE_AddRefEntityToScene passed a refEntity which has an origin with a NaN component\n");
		}
		return;
	}
	if ( type < 0 || type >= ( com_wolf ? RT_MAX_REF_ENTITY_TYPE : REFENTITYQ3_TYPES ) ) {
		ri.Error( ERR_DROP, "RE_AddRefEntityToScene: bad reType %i", type );
	}

	R_VmEntity( &backEndData->entities[r_numentities].e, vmEntity );
	backEndData->entities[r_numentities].lightingCalculated = qfalse;
	backEndData->entities[r_numentities].stefFlags = 0;

	r_numentities++;
}


/*
=====================
R_AddLight

=====================
*/
static dlight_t *R_AddLight( const vec3_t org, float radius, float r, float g, float b ) {
	dlight_t	*dl;

	if ( !tr.registered ) {
		return NULL;
	}
	if ( r_numdlights >= MAX_DLIGHTS ) {
		return NULL;
	}
	if ( radius <= 0 ) {
		return NULL;
	}
	// these cards don't have the correct blend mode
	if ( glConfig.hardwareType == GLHW_RIVA128 || glConfig.hardwareType == GLHW_PERMEDIA2 ) {
		return NULL;
	}
	dl = &backEndData->dlights[r_numdlights++];
	VectorCopy (org, dl->origin);
	dl->radius = radius;
	dl->color[0] = r;
	dl->color[1] = g;
	dl->color[2] = b;
	dl->dlshader = NULL;
	dl->overdraw = 0;
	dl->additive = qfalse;
	return dl;
}

/*
=====================
RE_AddLightToScene

=====================
*/
void RE_AddLightToScene( const vec3_t org, float intensity, float r, float g, float b ) {
	R_AddLight( org, intensity, r, g, b );
}

/*
=====================
RE_AddAdditiveLightToScene

=====================
*/
void RE_AddAdditiveLightToScene( const vec3_t org, float intensity, float r, float g, float b ) {
	dlight_t	*dl = R_AddLight( org, intensity, r, g, b );

	if ( dl ) {
		dl->additive = qtrue;
	}
}

/*
=====================
RE_AddWolfLightToScene

=====================
*/
void RE_AddWolfLightToScene( const vec3_t org, float intensity, float r, float g, float b, int overdraw ) {
	dlight_t	*dl;

	if ( !tr.registered || intensity <= 0 ) {
		return;
	}
	if ( !( overdraw & REF_FORCE_DLIGHT ) && ( r_dynamiclight->integer == 0 || r_dynamiclight->integer == 2 ) ) {
		return;
	}
	if ( r_dlightScale->value <= 0 ) { //----(SA)	added
		return;
	}
	dl = R_AddLight( org, intensity * r_dlightScale->value, r, g, b );
	if ( !dl ) {
		return;
	}

	overdraw &= ~REF_FORCE_DLIGHT;
	overdraw &= ~REF_JUNIOR_DLIGHT;
	if ( overdraw == 10 ) { // sorry, hijacking 10 for a quick hack (SA)
		dl->dlshader = R_GetShaderByHandle( RE_RegisterShader( "negdlightshader" ) );
	} else if ( overdraw == 11 ) { // 11 is flames
		dl->dlshader = R_GetShaderByHandle( RE_RegisterShader( "flamedlightshader" ) );
	} else {
		dl->overdraw = overdraw;
	}
}

/*
=====================
RE_AddCoronaToScene

=====================
*/
void RE_AddCoronaToScene( const vec3_t org, float r, float g, float b, float scale, int id, int flags ) {
	corona_t    *cor;

	if ( !tr.registered ) {
		return;
	}
	if ( r_numcoronas >= MAX_CORONAS ) {
		return;
	}

	cor = &backEndData->coronas[r_numcoronas++];
	VectorCopy( org, cor->origin );
	cor->color[0] = r;
	cor->color[1] = g;
	cor->color[2] = b;
	cor->scale = scale;
	cor->id = id;
	cor->flags = flags;
}

/*
@@@@@@@@@@@@@@@@@@@@@
RE_RenderScene

Draw a 3D view into a part of the window, then return
to 2D drawing.

Rendering a scene may require multiple views to be rendered
to handle mirrors,
@@@@@@@@@@@@@@@@@@@@@
*/
void RE_RenderScene( const void *vmRefdef ) {
	// (Quake III's has no fog at its end, which is not read here)
	const refdef_t	*fd = (const refdef_t *)vmRefdef;
	viewParms_t		parms;
	int				startTime;

	if ( !tr.registered ) {
		return;
	}
	GLimp_LogComment( "====== RE_RenderScene =====\n" );

	if ( r_norefresh->integer || com_frameUnseen ) {
		return;
	}

	startTime = ri.Milliseconds();

	if (!tr.world && !( fd->rdflags & RDF_NOWORLDMODEL ) ) {
		ri.Error (ERR_DROP, "R_RenderScene: NULL worldmodel");
	}

	Com_Memcpy( tr.refdef.text, fd->text, sizeof( tr.refdef.text ) );

	tr.refdef.x = fd->x;
	tr.refdef.y = fd->y;
	tr.refdef.width = fd->width;
	tr.refdef.height = fd->height;
	tr.refdef.fov_x = fd->fov_x;
	tr.refdef.fov_y = fd->fov_y;

	VectorCopy( fd->vieworg, tr.refdef.vieworg );
	VectorCopy( fd->viewaxis[0], tr.refdef.viewaxis[0] );
	VectorCopy( fd->viewaxis[1], tr.refdef.viewaxis[1] );
	VectorCopy( fd->viewaxis[2], tr.refdef.viewaxis[2] );

	tr.refdef.time = fd->time;
	tr.refdef.rdflags = fd->rdflags;
	if ( !com_wolf ) {
		tr.refdef.rdflags &= RDF_NOWORLDMODEL | RDF_HYPERSPACE;		// (all there are)
	} else {
		if ( fd->rdflags & RDF_SKYBOXPORTAL ) {
			skyboxportal = 1;
		}
		drawskyboxportal = ( fd->rdflags & RDF_DRAWSKYBOX ) != 0;
	}

	// copy the areamask data over and note if it has changed, which
	// will force a reset of the visible leafs even if the view hasn't moved
	tr.refdef.areamaskModified = qfalse;
	if ( ! (tr.refdef.rdflags & RDF_NOWORLDMODEL) ) {
		int		areaDiff;
		int		i;

		// compare the area bits
		areaDiff = 0;
		for (i = 0 ; i < MAX_MAP_AREA_BYTES/4 ; i++) {
			areaDiff |= ((int *)tr.refdef.areamask)[i] ^ ((int *)fd->areamask)[i];
			((int *)tr.refdef.areamask)[i] = ((int *)fd->areamask)[i];
		}

		if ( areaDiff ) {
			// a door just opened or something
			tr.refdef.areamaskModified = qtrue;
		}
	}


	// derived info

	tr.refdef.floatTime = tr.refdef.time * 0.001;

	tr.refdef.numDrawSurfs = r_firstSceneDrawSurf;
	tr.refdef.drawSurfs = backEndData->drawSurfs;

	tr.refdef.num_entities = r_numentities - r_firstSceneEntity;
	tr.refdef.entities = &backEndData->entities[r_firstSceneEntity];

	tr.refdef.num_dlights = r_numdlights - r_firstSceneDlight;
	tr.refdef.dlights = &backEndData->dlights[r_firstSceneDlight];
	tr.refdef.num_coronas = r_numcoronas - r_firstSceneCorona;
	tr.refdef.coronas = &backEndData->coronas[r_firstSceneCorona];

	tr.refdef.numPolys = r_numpolys - r_firstScenePoly;
	tr.refdef.polys = &backEndData->polys[r_firstScenePoly];

	// turn off dynamic lighting globally by clearing all the
	// dlights if it needs to be disabled or if vertex lighting is enabled
	if ( ( !com_wolf && r_dynamiclight->integer == 0 ) ||    // (what Wolfenstein has then is forced)
		 r_vertexLight->integer == 1 ||
		 glConfig.hardwareType == GLHW_PERMEDIA2 ) {
		tr.refdef.num_dlights = 0;
	}

	// a single frame may have multiple scenes draw inside it --
	// a 3D game view, 3D status bar renderings, 3D menus, etc.
	// They need to be distinguished by the light flare code, because
	// the visibility state for a given surface may be different in
	// each scene / view.
	tr.frameSceneNum++;
	tr.sceneCount++;

	// setup view parms for the initial view
	//
	// set up viewport
	// The refdef takes 0-at-the-top y coordinates, so
	// convert to GL's 0-at-the-bottom space
	//
	Com_Memset( &parms, 0, sizeof( parms ) );
	parms.viewportX = tr.refdef.x;
	parms.viewportY = glConfig.vidHeight - ( tr.refdef.y + tr.refdef.height );
	parms.viewportWidth = tr.refdef.width;
	parms.viewportHeight = tr.refdef.height;
	parms.isPortal = qfalse;

	parms.fovX = tr.refdef.fov_x;
	parms.fovY = tr.refdef.fov_y;

   	// leilei - widescreen
	// recalculate fov according to widescreen parameters
	if (!( fd->rdflags & RDF_NOWORLDMODEL ) && r_widescreen->integer) // don't affect interface refdefs
	{
		float zoomfov = tr.refdef.fov_x / 90;	// figure out our zoom or changed fov magnitiude from cg_fov and cg_zoomfov
		int thisisit = 0;

		// find aspect to immediately match our vidwidth for perfect match with resized screens...
		float erspact = tr.refdef.width / tr.refdef.height;
		float aspact = glConfig.vidWidth / glConfig.vidHeight;
		if (erspact == aspact) thisisit = 1;

		// try not to recalculate fov of ui and hud elements
		if (((tr.refdef.fov_x /  tr.refdef.fov_y) > 1.3) && (thisisit))

			{
			// undo vert-
			parms.fovY = parms.fovY * (73.739792 / tr.refdef.fov_y) * zoomfov;

			// recalculate the fov
			parms.fovX = (atan (glConfig.vidWidth / (glConfig.vidHeight / tan ((parms.fovY * M_PI) / 360.0f))) * 360.0f) / M_PI;
			parms.fovY = (atan (glConfig.vidHeight / (glConfig.vidWidth / tan ((parms.fovX * M_PI) / 360.0f))) * 360.0f) / M_PI;
			}
		else if (((tr.refdef.fov_x /  tr.refdef.fov_y) > 1.3) && (tr.refdef.width * 3 > glConfig.vidHeight * 4))
			{
			// one with bars above and below it: as much more at the sides, and
			// the height it has
			parms.fovX = (atan (tan ((parms.fovX * M_PI) / 360.0f) * tr.refdef.width * 3 / (glConfig.vidHeight * 4)) * 360.0f) / M_PI;
			parms.fovY = (atan (tan ((parms.fovX * M_PI) / 360.0f) * tr.refdef.height / tr.refdef.width) * 360.0f) / M_PI;
			}
	}

	// leilei - end
	
	parms.stereoFrame = tr.refdef.stereoFrame;

	VectorCopy( fd->vieworg, parms.or.origin );
	VectorCopy( fd->viewaxis[0], parms.or.axis[0] );
	VectorCopy( fd->viewaxis[1], parms.or.axis[1] );
	VectorCopy( fd->viewaxis[2], parms.or.axis[2] );

	VectorCopy( fd->vieworg, parms.pvsOrigin );

	R_RenderView( &parms );

	// the next scene rendered in this frame will tack on after this one
	r_firstSceneDrawSurf = tr.refdef.numDrawSurfs;
	r_firstSceneEntity = r_numentities;
	r_firstSceneDlight = r_numdlights;
	r_firstScenePoly = r_numpolys;

	tr.frontEndMsec += ri.Milliseconds() - startTime;
}
