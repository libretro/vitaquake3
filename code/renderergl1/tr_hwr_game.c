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
/* tr_hwr_game.c -- what the backends other than OpenGL, and what they have in
 * common, are told of the renderer that draws (tr_hwr.h). They are in the core
 * once; this is compiled for each of the games. */

#include "tr_local.h"

#ifdef HAVE_HWR

static int HWR_GameDefaultTexnum( void )
{
	return tr.defaultImage ? tr.defaultImage->texnum : 0;
}

static int HWR_GameWhiteTexnum( void )
{
	return tr.whiteImage ? tr.whiteImage->texnum : 0;
}

static const hwr_game_t hwr_thisGame =
{
	glConfig.renderer_string, glConfig.vendor_string, glConfig.version_string,
	&glConfig.maxTextureSize,
	&tess.xyz, tess.xyzStorage, &tess.indexes, tess.indexStorage,
	SHADER_MAX_VERTEXES, SHADER_MAX_INDEXES,
	HWR_GameDefaultTexnum, HWR_GameWhiteTexnum,
	&glimp_context_count
};

/* Whether shaders get the pipelines for models that bones move as well: from
 * the first such model on (HWR_PrecreateBones) */
static qboolean hwr_bonesPrecreated;

static unsigned long HWR_FogBits( const shader_t *shader )
{
	return GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
		( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 );
}

static void HWR_PrecreateBonesOf( const shader_t *shader )
{
	int i;

	if ( !shader->modelGpu || shader->lightmapIndex != LIGHTMAP_NONE )
		return;
	for ( i = 0; i < MAX_SHADER_STAGES && shader->stages[i] && shader->stages[i]->active; i++ )
		HWR_PrecreateBits( shader->stages[i]->stateBits, shader->cullType, shader->polygonOffset,
			HWR_LAYOUT_MODEL | HWR_LAYOUT_BONES );
	if ( shader->fogPass )
	{
#ifdef WOLF
		HWR_PrecreateBits( HWR_FogBits( shader ), shader->cullType, shader->polygonOffset,
			HWR_LAYOUT_MODEL | HWR_LAYOUT_BONES );
#endif
		HWR_PrecreateBits( HWR_FogBits( shader ), shader->cullType, shader->polygonOffset,
			HWR_LAYOUT_MODEL | HWR_LAYOUT_BONES | HWR_LAYOUT_FOG );
	}
}

void HWR_PrecreateBones( void )
{
	int i;

	if ( hwr_bonesPrecreated || !hwr_active || !hwr_backend || !hwr_backend->CreateModelVbo )
		return;
	hwr_bonesPrecreated = qtrue;
	/* any of them can be a skin of it */
	for ( i = 0; i < tr.numShaders; i++ )
		HWR_PrecreateBonesOf( tr.shaders[i] );
}

void HWR_PrecreatePipelines( const shader_t *shader )
{
	int i;

	if ( !hwr_active || !hwr_backend || !shader )
		return;

	if ( shader->optimalStageIteratorFunc == RB_StageIteratorLightmappedMultitexture )
	{
		HWR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse, HWR_LAYOUT_STREAM );
		if ( shader->staticVbo )
		{
			HWR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse, HWR_LAYOUT_WORLD_CONST );
			HWR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse,
				HWR_LAYOUT_WORLD_CONST | HWR_LAYOUT_TC_LIGHTMAP );
		}
	}

	for ( i = 0; i < MAX_SHADER_STAGES; i++ )
	{
		const shaderStage_t *stage = shader->stages[i];

		if ( !stage || !stage->active )
			break;
		HWR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
		if ( shader->lightmappedPair && i < 2 )
		{
			/* RB_VboLightmapped draws both */
			if ( i == 0 )
				HWR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_LIGHTMAPPED |
					( stage->vboVertexColor || shader->stages[1]->vboVertexColor ? HWR_LAYOUT_WORLD : HWR_LAYOUT_WORLD_CONST ) );
		}
		else if ( shader->staticVbo )
		{
			int layout = stage->vboVertexColor ? HWR_LAYOUT_WORLD : HWR_LAYOUT_WORLD_CONST;
			int b;

			/* each bundle drawn reads its own coordinates */
			for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ )
				if ( b == 0 || stage->bundle[b].image[0] )
					HWR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset,
						layout | ( stage->bundle[b].tcGen == TCGEN_LIGHTMAP ? HWR_LAYOUT_TC_LIGHTMAP : 0 ) );
		}
	}

	/* the models that have it: those of the world have lightmaps */
	if ( shader->modelGpu && shader->lightmapIndex == LIGHTMAP_NONE && hwr_backend->CreateModelVbo )
	{
		for ( i = 0; i < MAX_SHADER_STAGES && shader->stages[i] && shader->stages[i]->active; i++ )
			HWR_PrecreateBits( shader->stages[i]->stateBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_MODEL );
		if ( shader->fogPass )
		{
			const unsigned long fogBits = HWR_FogBits( shader );

#ifdef WOLF
			HWR_PrecreateBits( fogBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_MODEL );
#endif
			HWR_PrecreateBits( fogBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_MODEL | HWR_LAYOUT_FOG );
		}
		if ( hwr_bonesPrecreated )
			HWR_PrecreateBonesOf( shader );
	}

	/* the dynamic light and fog passes drawn over it */
	if ( shader->sort <= SS_OPAQUE )
	{
		HWR_PrecreateBits( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
		HWR_PrecreateBits( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
		if ( shader->staticVbo )
		{
			HWR_PrecreateBits( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
				shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_LIGHT );
			HWR_PrecreateBits( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
				shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_LIGHT );
		}
	}
	if ( shader->fogPass )
		HWR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
	if ( shader->fogPass && shader->staticVboFog )
		HWR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_CONST | HWR_LAYOUT_FOG );
#ifdef WOLF
	if ( shader->fogPass && shader->staticVbo )
		HWR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_CONST );
#endif
}

qboolean RB_InitHwr( void )
{
	if ( !HWR_Init( &hwr_thisGame, glConfig.vidWidth, glConfig.vidHeight ) )
		return qfalse;
	/* Wolfenstein's and Elite Force's have skeletons, nearly all; another
	 * game's when a mod brings one */
#ifdef WOLF
	hwr_bonesPrecreated = qtrue;
#else
	hwr_bonesPrecreated = com_stef != 0;
#endif
	return qtrue;
}

/*
===============================================================================
the main view, for the frontend's temporal upscaler
===============================================================================
*/

/* What it is matched by with one of the frame before */
static uint32_t RB_EntitySignature( const refEntity_t *e )
{
	uint32_t h = 2166136261u;
	uint32_t words[6];
	int i;

	words[0] = (uint32_t)e->reType;
	words[1] = (uint32_t)e->hModel;
	words[2] = (uint32_t)e->customShader;
	words[3] = (uint32_t)e->customSkin;
	words[4] = (uint32_t)( e->renderfx & ( RF_FIRST_PERSON | RF_THIRD_PERSON | RF_DEPTHHACK ) );
	words[5] = 0;
	for ( i = 0; i < 6; i++ )
	{
		h ^= words[i];
		h *= 16777619u;
	}
	return h;
}

void RB_BeginUpscalerView( void )
{
	const viewParms_t *vp = &backEnd.viewParms;
	hwr_entity_t *to;
	hwr_view_t view;
	int num = backEnd.refdef.num_entities;
	int i;

	if ( ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) || vp->isPortal || vp->isMirror )
		return;
#ifdef WOLF
	/* (the sky that is another place is drawn before the main view, from a
	 * camera of its own; the main view has nothing at its depth there, and so
	 * it turns with the camera as a sky does) */
	if ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL )
		return;
#endif

	view.modelview   = vp->world.modelMatrix;
	view.projection  = vp->projectionMatrix;
	view.origin      = vp->or.origin;
	view.viewport[0] = vp->viewportX;
	view.viewport[1] = vp->viewportY;
	view.viewport[2] = vp->viewportWidth;
	view.viewport[3] = vp->viewportHeight;
	view.time        = backEnd.refdef.time;
	view.world       = tr.world;
	view.entities    = backEnd.refdef.entities;
	view.entitySize  = sizeof( backEnd.refdef.entities[0] );
	view.current     = (const void *const *)&backEnd.currentEntity;

	if ( num > MAX_REFENTITIES )
		num = MAX_REFENTITIES;
	to = UPS_BeginView( &view, num );
	if ( !to )
		return;
	for ( i = 0; i < num; i++, to++ )
	{
		const refEntity_t *e = &backEnd.refdef.entities[i].e;

		to->signature = RB_EntitySignature( e );
		VectorCopy( e->origin, to->origin );
		VectorCopy( e->axis[0], to->axis[0] );
		VectorCopy( e->axis[1], to->axis[1] );
		VectorCopy( e->axis[2], to->axis[2] );
		to->frame    = e->frame;
		to->oldframe = e->oldframe;
		to->backlerp = e->backlerp;
	}
	UPS_ViewEntities();
}

#endif /* HAVE_HWR */
