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
// tr_shade.c

#include "tr_local.h" 

/*

  THIS ENTIRE FILE IS BACK END

  This file deals with applying shaders to surface data in the tess struct.
*/

/*
==================
R_DrawElements

Optionally performs our own glDrawElements that looks for strip conditions
instead of using the single glDrawElements call that may be inefficient
without compiled vertex arrays.
==================
*/
/* GL: a batch draws its indexes once per stage, fog and light pass, and
 * the driver copies arrays in client memory again for every draw. The
 * batch's indexes, and a multi-pass batch's positions, go once into a
 * buffer object instead, which every draw of the batch reads. Each buffer
 * is filled from the front; when one is full it gets a new store, so no
 * write waits for a draw still reading the old one. */
#define RB_STREAM_INDEX_BYTES	( 1024 * 1024 )
#define RB_STREAM_XYZ_BYTES	( 2 * 1024 * 1024 )

static struct {
	int indexHead;		/* next free byte in tr.streamIndexBuffer */
	int xyzHead;		/* and in tr.streamXyzBuffer */
	int batchIndexOfs;	/* where this batch's indexes went, or -1 */
} rbStream = { 0, 0, -1 };

static int RB_StreamWrite( GLenum target, GLuint *buffer, int *head, int capacity,
		const void *data, int size, int align ) {
	int ofs = ( *head + align - 1 ) & ~( align - 1 );

	if ( !*buffer ) {
		qglGenBuffers( 1, buffer );
		qglBindBuffer( target, *buffer );
		qglBufferData( target, capacity, NULL, GL_STREAM_DRAW );
		ofs = 0;
	} else {
		qglBindBuffer( target, *buffer );
		if ( ofs + size > capacity ) {
			qglBufferData( target, capacity, NULL, GL_STREAM_DRAW );
			ofs = 0;
		}
	}
	qglBufferSubData( target, ofs, size, data );
	*head = ofs + size;
	return ofs;
}

void RB_FreeStreamBuffers( void ) {
	if ( tr.streamIndexBuffer )
		qglDeleteBuffers( 1, &tr.streamIndexBuffer );
	if ( tr.streamXyzBuffer )
		qglDeleteBuffers( 1, &tr.streamXyzBuffer );
	tr.streamIndexBuffer = tr.streamXyzBuffer = 0;
	rbStream.indexHead = rbStream.xyzHead = 0;
	rbStream.batchIndexOfs = -1;
}

/* GL: the positions of a batch that draws more than once */
static void RB_StreamXyzPointer( const shaderCommands_t *input ) {
	int size = input->numVertexes * (int)sizeof( input->xyz[0] );
	int ofs;

	if ( size <= 0 || size > RB_STREAM_XYZ_BYTES ) {
		qglVertexPointer( 3, GL_FLOAT, 16, input->xyz );
		return;
	}
	ofs = RB_StreamWrite( GL_ARRAY_BUFFER, &tr.streamXyzBuffer, &rbStream.xyzHead,
		RB_STREAM_XYZ_BYTES, input->xyz, size, 16 );
	qglVertexPointer( 3, GL_FLOAT, 16, (const void *)(intptr_t)ofs );
	qglBindBuffer( GL_ARRAY_BUFFER, 0 );
}

static void R_DrawElements( int numIndexes, const glIndex_t *indexes ) {
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_DrawElements( numIndexes, indexes );
		return;
	}
#endif
	if ( indexes == tess.indexes && numIndexes == tess.numIndexes && numIndexes > 0
		&& numIndexes * (int)sizeof( glIndex_t ) <= RB_STREAM_INDEX_BYTES ) {
		if ( rbStream.batchIndexOfs < 0 )
			rbStream.batchIndexOfs = RB_StreamWrite( GL_ELEMENT_ARRAY_BUFFER,
				&tr.streamIndexBuffer, &rbStream.indexHead, RB_STREAM_INDEX_BYTES,
				indexes, numIndexes * (int)sizeof( glIndex_t ), 4 );
		else
			qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, tr.streamIndexBuffer );
		qglDrawElements( GL_TRIANGLES, numIndexes, GL_UNSIGNED_INT,
			(const void *)(intptr_t)rbStream.batchIndexOfs );
		/* other draws take their indexes from client memory */
		qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, 0 );
		return;
	}
	qglDrawElements(GL_TRIANGLES, numIndexes, GL_UNSIGNED_INT, indexes);
}

#ifdef HAVE_HWR
static const byte vkr_white[4] = { 255, 255, 255, 255 };
#endif

/*
==================
RB_StreamStageVars

With a non-GL backend, the next pass's colours and texture coordinates
(bundle 0) are computed straight into the memory the GPU draws them from;
otherwise, or with no room there, into tess's own storage. Every pass
that computes them starts here.
==================
*/
static void RB_StreamStageVars( qboolean colors, qboolean texcoords ) {
	tess.svars.colors = tess.svarsStorage.colors;
	tess.svars.texcoords[0] = tess.svarsStorage.texcoords[0];
	tess.svars.texcoords[1] = tess.svarsStorage.texcoords[1];
#ifdef HAVE_HWR
	if ( hwr_active ) {
		color4ub_t *c = colors ? (color4ub_t *)HWR_StreamColors( tess.numVertexes ) : NULL;
		vec2_t *st = texcoords ? (vec2_t *)HWR_StreamTexCoords( tess.numVertexes ) : NULL;

		if ( c )
			tess.svars.colors = c;
		if ( st )
			tess.svars.texcoords[0] = st;
	}
#endif
}


/*
=============================================================

SURFACE SHADERS

=============================================================
*/

shaderCommands_t	tess = { tess.indexStorage, { 0 }, tess.xyzStorage };

/*
=================
R_BindAnimatedImage

=================
*/
static void R_BindAnimatedImage( textureBundle_t *bundle ) {
#ifdef WOLF
	/* the snooper scope sees without any light */
	if ( bundle->isLightmap && ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) ) {
		GL_Bind( tr.whiteImage );
		return;
	}
#endif
	int64_t index;

	if ( bundle->isVideoMap ) {
		ri.CIN_RunCinematic(bundle->videoMapHandle);
		ri.CIN_UploadCinematic(bundle->videoMapHandle);
		return;
	}

	if ( bundle->numImageAnimations <= 1 ) {
		GL_Bind( bundle->image[0] );
		return;
	}

	// it is necessary to do this messy calc to make sure animations line up
	// exactly with waveforms of the same frequency
	index = tess.shaderTime * bundle->imageAnimationSpeed * FUNCTABLE_SIZE;
	index >>= FUNCTABLE_SIZE2;

	if ( index < 0 ) {
		index = 0;	// may happen with shader time offsets
	}

	while ( index >= bundle->numImageAnimations ) {
		index -= bundle->numImageAnimations;
	}

	GL_Bind( bundle->image[ index ] );
}

/*
================
DrawTris

Draws triangle outlines for debugging
================
*/
static void DrawTris (shaderCommands_t *input) {
	GL_Bind( tr.whiteImage );
#ifdef HAVE_HWR
	if ( hwr_active ) {
		GL_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE );
		RB_SetDepthRange( 0, 0 );
		HWR_ArrayXyz( input->xyz[0], 16, input->numVertexes );
		HWR_ArrayColorConst( vkr_white, input->numVertexes );
		HWR_ArrayTexCoordConst( input->numVertexes );
		HWR_DrawTriangleEdges( input->numIndexes, input->indexes );
		RB_SetDepthRange( 0, 1 );
		return;
	}
#endif
	qglColor4f (1,1,1, 1);

	GL_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE );
	qglDepthRange( 0, 0 );

	qglDisableClientState (GL_COLOR_ARRAY);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);

	qglVertexPointer(3, GL_FLOAT, 16, input->xyz);

	R_DrawElements( input->numIndexes, input->indexes );

	//->if (qglUnlockArraysEXT) {
	//->	qglUnlockArraysEXT();
	//->	GLimp_LogComment( "glUnlockArraysEXT\n" );
	//->}
	qglDepthRange( 0, 1 );
}


/*
================
DrawNormals

Draws vertex normals for debugging
================
*/
static void DrawNormals (shaderCommands_t *input) {
	int		i;
	vec3_t	temp;

	GL_Bind( tr.whiteImage );
#ifdef HAVE_HWR
	if ( hwr_active ) {
		vec3_t lines[64][2];
		int    n = 0;

		RB_SetDepthRange( 0, 0 );	// never occluded
		GL_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE );
		for (i = 0 ; i < input->numVertexes ; i++) {
			VectorCopy(input->xyz[i], lines[n][0]);
			VectorMA(input->xyz[i], 2, input->normal[i], temp);
			VectorCopy(temp, lines[n][1]);
			if (++n == 64 || i == input->numVertexes - 1) {
				HWR_ArrayXyz( lines[0][0], 12, n * 2 );
				HWR_ArrayColorConst( vkr_white, n * 2 );
				HWR_ArrayTexCoordConst( n * 2 );
				HWR_DrawLines( n * 2, NULL );
				n = 0;
			}
		}
		RB_SetDepthRange( 0, 1 );
		return;
	}
#endif
	qglColor4f (1,1,1, 1);
	qglDepthRange( 0, 0 );	// never occluded
	GL_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE );

	/* Debug only: line pairs built in small batches on the stack. */
	{
		vec3_t	lines[64][2];
		int		n = 0;

		qglVertexPointer(3, GL_FLOAT, 0, lines);
		for (i = 0 ; i < input->numVertexes ; i++) {
			VectorCopy(input->xyz[i], lines[n][0]);
			VectorMA(input->xyz[i], 2, input->normal[i], temp);
			VectorCopy(temp, lines[n][1]);
			if (++n == 64 || i == input->numVertexes - 1) {
				qglDrawArrays(GL_LINES, 0, n * 2);
				n = 0;
			}
		}
		qglVertexPointer(3, GL_FLOAT, 16, input->xyz);
	}

	qglDepthRange( 0, 1 );
}

/*
==============
RB_BeginSurface

We must set some things up before beginning any tesselation,
because a surface may be forced to perform a RB_End due
to overflow.
==============
*/
void RB_BeginSurface( shader_t *shader, int fogNum ) {

	shader_t *state = (shader->remappedShader) ? shader->remappedShader : shader;

	tess.numIndexes = 0;
	tess.numVertexes = 0;
	tess.xyz = tess.xyzStorage;
	tess.indexes = tess.indexStorage;
	rbStream.batchIndexOfs = -1;
#ifdef HAVE_HWR
	if ( hwr_active ) {
		/* the surfaces write their vertexes and indexes where the GPU
		 * reads them */
		vec4_t *xyz = (vec4_t *)HWR_ReserveXyz();
		glIndex_t *indexes = HWR_ReserveIndexes();

		if ( xyz ) {
			tess.xyz = xyz;
			tess.xyz[SHADER_MAX_VERTEXES-1][0] = 0;	/* RB_EndSurface's overflow mark */
		}
		if ( indexes ) {
			tess.indexes = indexes;
			tess.indexes[SHADER_MAX_INDEXES-1] = 0;
		}
		HWR_NewBatch();
	}
#endif
	tess.shader = state;
	tess.fogNum = fogNum;
	tess.dlightBits = 0;		// will be OR'd in by surface functions
	tess.xstages = state->stages;
	tess.numPasses = state->numUnfoggedPasses;
	tess.currentStageIteratorFunc = state->optimalStageIteratorFunc;

	/* Debug views and greyscale need the CPU vertexes, and so does fog where
	 * it fades what is blended. */
	tess.vboMode = qfalse;
	tess.spritesBaked = qfalse;
#ifdef WOLF
	RB_GlFogBegin();
	tess.glFogged = RB_GlFogOnShader( state );
	tess.vboAllowed = ( !tess.glFogged || state->fogPass ) && tr.worldVbo &&
		!( backEnd.currentEntity && backEnd.currentEntity->e.fadeStartTime ) &&
		!( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) && !backEnd.projection2D &&
	 ( fogNum ? tr.worldVboFog && state->staticVboFog : state->staticVbo ) && state != tr.shadowShader &&
#else
	tess.vboAllowed = tr.worldVbo && ( fogNum ? tr.worldVboFog && state->staticVboFog : state->staticVbo ) && state != tr.shadowShader &&
#endif
		!r_showtris->integer && !r_shownormals->integer && !r_lightmap->integer && !r_greyscale->value;
	/* a light that is only on what faces it needs the normals */
	tess.vboDlights = tr.worldVboXyz && r_dlightBacks->integer;

	tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;
	if (tess.shader->clampTime && tess.shaderTime >= tess.shader->clampTime) {
		tess.shaderTime = tess.shader->clampTime;
	}


}

/*
===================
DrawMultitextured

output = t0 * t1 or t0 + t1

t0 = most upstream according to spec
t1 = most downstream according to spec
===================
*/
static void DrawMultitextured( shaderCommands_t *input, shaderStage_t *pStage ) {
	GL_State( pStage->stateBits );

	// this is an ugly hack to work around a GeForce driver
	// bug with multitexture and clip planes
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayTexCoords( input->svars.texcoords[0][0], 8, input->numVertexes );
		R_BindAnimatedImage( &pStage->bundle[0] );
		R_DrawElements( input->numIndexes, input->indexes );
		HWR_ArrayTexCoords( input->svars.texcoords[1][0], 8, input->numVertexes );
		R_BindAnimatedImage( &pStage->bundle[1] );
		R_DrawElements( input->numIndexes, input->indexes );
		return;
	}
#endif
	if ( backEnd.viewParms.isPortal ) {
		qglPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
	}

	//
	// base
	//
	GL_SelectTexture( 0 );
	qglTexCoordPointer(2, GL_FLOAT, 0, input->svars.texcoords[0]);

	R_BindAnimatedImage( &pStage->bundle[0] );
	R_DrawElements( input->numIndexes, input->indexes );
	
	//
	// lightmap/secondary pass
	//
	GL_SelectTexture( 1 );
	//->qglEnable( GL_TEXTURE_2D );
	//->qglEnableClientState( GL_TEXTURE_COORD_ARRAY );

	//->if ( r_lightmap->integer ) {
	//->	GL_TexEnv( GL_REPLACE );
	//->} else {
	//->	GL_TexEnv( tess.shader->multitextureEnv );
	//->}

	qglTexCoordPointer(2, GL_FLOAT, 0, input->svars.texcoords[1]);
	R_BindAnimatedImage( &pStage->bundle[1] );
	R_DrawElements( input->numIndexes, input->indexes );

	//
	// disable texturing on TEXTURE1, then select TEXTURE0
	//
	//qglDisableClientState( GL_TEXTURE_COORD_ARRAY );
	//->qglDisable( GL_TEXTURE_2D );

	GL_SelectTexture( 0 );
}



/*
===================
ProjectDlightTexture

Perform dynamic lighting with another rendering pass
===================
*/
static void ProjectDlightTexture_scalar( void ) {
	int		i, l;
	vec3_t	origin;
	float	*texCoords;
	byte	*colors;
	byte	clipBits[SHADER_MAX_VERTEXES];
	float	texCoordsStorage[SHADER_MAX_VERTEXES][2];
	byte	colorStorage[SHADER_MAX_VERTEXES][4];
	float	(*texCoordsArray)[2];
	byte	(*colorArray)[4];
	glIndex_t	hitStorage[SHADER_MAX_INDEXES];
	glIndex_t	*hitIndexes;
	int		numIndexes;
	float	scale;
	float	radius;
	vec3_t	floatColor;
	float	modulate = 0.0f;

	if ( !backEnd.refdef.num_dlights ) {
		return;
	}

	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {
		dlight_t	*dl;

		if ( !( tess.dlightBits & ( 1 << l ) ) ) {
			continue;	// this surface definitely doesn't have any of this light
		}
		texCoordsArray = texCoordsStorage;
		colorArray = colorStorage;
#ifdef HAVE_HWR
		/* computed where the GPU reads them, as RB_StreamStageVars */
		if ( hwr_active ) {
			float (*st)[2] = (float (*)[2])HWR_StreamTexCoords( tess.numVertexes );
			byte (*c)[4] = (byte (*)[4])HWR_StreamColors( tess.numVertexes );

			if ( st && c ) {
				texCoordsArray = st;
				colorArray = c;
			}
		}
#endif
		texCoords = texCoordsArray[0];
		colors = colorArray[0];

		dl = &backEnd.refdef.dlights[l];
		VectorCopy( dl->transformed, origin );
		radius = dl->radius;
		scale = 1.0f / radius;

		if(r_greyscale->integer)
		{
			float luminance;

			luminance = LUMA(dl->color[0], dl->color[1], dl->color[2]) * 255.0f;
			floatColor[0] = floatColor[1] = floatColor[2] = luminance;
		}
		else if(r_greyscale->value)
		{
			float luminance;
			
			luminance = LUMA(dl->color[0], dl->color[1], dl->color[2]) * 255.0f;
			floatColor[0] = LERP(dl->color[0] * 255.0f, luminance, r_greyscale->value);
			floatColor[1] = LERP(dl->color[1] * 255.0f, luminance, r_greyscale->value);
			floatColor[2] = LERP(dl->color[2] * 255.0f, luminance, r_greyscale->value);
		}
		else
		{
			floatColor[0] = dl->color[0] * 255.0f;
			floatColor[1] = dl->color[1] * 255.0f;
			floatColor[2] = dl->color[2] * 255.0f;
		}

		for ( i = 0 ; i < tess.numVertexes ; i++, texCoords += 2, colors += 4 ) {
			int		clip = 0;
			vec3_t	dist;
			
			VectorSubtract( origin, tess.xyz[i], dist );

			backEnd.pc.c_dlightVertexes++;

			texCoords[0] = 0.5f + dist[0] * scale;
			texCoords[1] = 0.5f + dist[1] * scale;

			if( !r_dlightBacks->integer &&
					// dist . tess.normal[i]
					( dist[0] * tess.normal[i][0] +
					dist[1] * tess.normal[i][1] +
					dist[2] * tess.normal[i][2] ) < 0.0f ) {
				clip = 63;
			} else {
				if ( texCoords[0] < 0.0f ) {
					clip |= 1;
				} else if ( texCoords[0] > 1.0f ) {
					clip |= 2;
				}
				if ( texCoords[1] < 0.0f ) {
					clip |= 4;
				} else if ( texCoords[1] > 1.0f ) {
					clip |= 8;
				}
				texCoords[0] = texCoords[0];
				texCoords[1] = texCoords[1];

				// modulate the strength based on the height and color
				if ( dist[2] > radius ) {
					clip |= 16;
					modulate = 0.0f;
				} else if ( dist[2] < -radius ) {
					clip |= 32;
					modulate = 0.0f;
				} else {
					dist[2] = Q_fabs(dist[2]);
					if ( dist[2] < radius * 0.5f ) {
						modulate = 1.0f;
					} else {
						modulate = 2.0f * (radius - dist[2]) * scale;
					}
				}
			}
			clipBits[i] = clip;
			colors[0] = Q_ftol(floatColor[0] * modulate);
			colors[1] = Q_ftol(floatColor[1] * modulate);
			colors[2] = Q_ftol(floatColor[2] * modulate);
			colors[3] = 255;
		}

		// build a list of triangles that need light
		numIndexes = 0;
		hitIndexes = hitStorage;
#ifdef HAVE_HWR
		/* straight into the memory the GPU reads it from */
		if ( hwr_active ) {
			glIndex_t *room = HWR_ScratchIndexes( tess.numIndexes );

			if ( room )
				hitIndexes = room;
		}
#endif
		for ( i = 0 ; i < tess.numIndexes ; i += 3 ) {
			int		a, b, c;

			a = tess.indexes[i];
			b = tess.indexes[i+1];
			c = tess.indexes[i+2];
			if ( clipBits[a] & clipBits[b] & clipBits[c] ) {
				continue;	// not lighted
			}
			hitIndexes[numIndexes] = a;
			hitIndexes[numIndexes+1] = b;
			hitIndexes[numIndexes+2] = c;
			numIndexes += 3;
		}

		if ( !numIndexes ) {
			continue;
		}
		
#ifdef HAVE_HWR
		if ( hwr_active ) {
			HWR_ArrayXyz( tess.xyz[0], 16, tess.numVertexes );
			HWR_ArrayColors( colorArray[0], tess.numVertexes );
			HWR_ArrayTexCoords( texCoordsArray[0], 8, tess.numVertexes );
		} else
#endif
		{
		qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
		qglEnableClientState( GL_COLOR_ARRAY );

		qglVertexPointer(3, GL_FLOAT, 16, tess.xyz);
		qglColorPointer(4, GL_UNSIGNED_BYTE, 0, colorArray);
		qglTexCoordPointer(2, GL_FLOAT, 0, texCoordsArray);
		}

		GL_Bind( tr.dlightImage );
		// include GLS_DEPTHFUNC_EQUAL so alpha tested surfaces don't add light
		// where they aren't rendered
#ifdef WOLF
		if ( dl->dlshader ) {
			/* it is not just a light: a negative one, or of a flame */
			for ( i = 0 ; i < dl->dlshader->numUnfoggedPasses ; i++ ) {
				shaderStage_t *stage = dl->dlshader->stages[i];

				R_BindAnimatedImage( &stage->bundle[0] );
				GL_State( stage->stateBits | GLS_DEPTHFUNC_EQUAL );
				R_DrawElements( numIndexes, hitIndexes );
				backEnd.pc.c_totalIndexes += numIndexes;
				backEnd.pc.c_dlightIndexes += numIndexes;
			}
			continue;
		}
		GL_State( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
		/* the same several times instead of several lights */
		for ( i = 0 ; i < dl->overdraw ; i++ ) {
			R_DrawElements( numIndexes, hitIndexes );
			backEnd.pc.c_totalIndexes += numIndexes;
			backEnd.pc.c_dlightIndexes += numIndexes;
#else
		if ( dl->additive ) {
			GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
		}
		else {
			GL_State( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
#endif
		}
		R_DrawElements( numIndexes, hitIndexes );
		backEnd.pc.c_totalIndexes += numIndexes;
		backEnd.pc.c_dlightIndexes += numIndexes;
	}
}

static void ProjectDlightTexture( void ) {
#ifdef WOLF
	if ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
		return;
#endif
	ProjectDlightTexture_scalar();
}

/*
===================
RB_FogPass

Blends a fog texture on top of everything else
===================
*/
static void RB_FogPass( void ) {
	fog_t		*fog;
	int			i;

#ifdef WOLF
	if ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
		return;
#endif
#ifdef HAVE_HWR
	if ( !hwr_active )
#endif
	{
	qglEnableClientState( GL_COLOR_ARRAY );
	qglEnableClientState( GL_TEXTURE_COORD_ARRAY);
	}

	fog = tr.world->fogs + tess.fogNum;

	RB_StreamStageVars( qtrue, qtrue );
	for ( i = 0; i < tess.numVertexes; i++ ) {
		* ( int * )&tess.svars.colors[i] = fog->colorInt;
	}

	RB_CalcFogTexCoords( ( float * ) tess.svars.texcoords[0] );

	GL_Bind( tr.fogImage );

	if ( tess.shader->fogPass == FP_EQUAL ) {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
	} else {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
	}

#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayXyz( tess.xyz[0], 16, tess.numVertexes );
		HWR_ArrayColors( tess.svars.colors[0], tess.numVertexes );
		HWR_ArrayTexCoords( tess.svars.texcoords[0][0], 8, tess.numVertexes );
	} else
#endif
	{
	qglVertexPointer(3, GL_FLOAT, 16, tess.xyz);
	qglColorPointer(4, GL_UNSIGNED_BYTE, 0, tess.svars.colors);
	qglTexCoordPointer(2, GL_FLOAT, 0, tess.svars.texcoords[0]);
	}

	R_DrawElements( tess.numIndexes, tess.indexes );
}

#ifdef WOLF
/*
===================
RB_GlFogPass

The same for the fog that is everywhere: tr_glfog.c
===================
*/
static void RB_GlFogPass( void ) {
#ifdef HAVE_HWR
	if ( !hwr_active )
#endif
	{
	qglEnableClientState( GL_COLOR_ARRAY );
	qglEnableClientState( GL_TEXTURE_COORD_ARRAY);
	}

	RB_StreamStageVars( qtrue, qtrue );
	RB_GlFogTexCoords( ( float * ) tess.svars.texcoords[0], ( byte * ) tess.svars.colors );

	GL_Bind( tr.glfogImage );

	if ( tess.shader->fogPass == FP_EQUAL ) {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
	} else {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
	}

#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayXyz( tess.xyz[0], 16, tess.numVertexes );
		HWR_ArrayColors( tess.svars.colors[0], tess.numVertexes );
		HWR_ArrayTexCoords( tess.svars.texcoords[0][0], 8, tess.numVertexes );
	} else
#endif
	{
	qglVertexPointer(3, GL_FLOAT, 16, tess.xyz);
	qglColorPointer(4, GL_UNSIGNED_BYTE, 0, tess.svars.colors);
	qglTexCoordPointer(2, GL_FLOAT, 0, tess.svars.texcoords[0]);
	}

	R_DrawElements( tess.numIndexes, tess.indexes );
}

#endif
/*
===============
ComputeColors
===============
*/
static void ComputeColors( shaderStage_t *pStage )
{
	int		i;

	//
	// rgbGen
	//
	switch ( pStage->rgbGen )
	{
		case CGEN_IDENTITY:
			Com_Memset( tess.svars.colors, 0xff, tess.numVertexes * 4 );
			break;
		default:
		case CGEN_IDENTITY_LIGHTING:
			Com_Memset( tess.svars.colors, tr.identityLightByte, tess.numVertexes * 4 );
			break;
		case CGEN_LIGHTING_DIFFUSE:
			RB_CalcDiffuseColor( ( unsigned char * ) tess.svars.colors );
			break;
		case CGEN_EXACT_VERTEX:
			Com_Memcpy( tess.svars.colors, tess.vertexColors, tess.numVertexes * sizeof( tess.vertexColors[0] ) );
			break;
		case CGEN_CONST:
			for ( i = 0; i < tess.numVertexes; i++ ) {
				*(int *)tess.svars.colors[i] = *(int *)pStage->constantColor;
			}
			break;
		case CGEN_VERTEX:
			if ( tr.identityLight == 1 )
			{
				Com_Memcpy( tess.svars.colors, tess.vertexColors, tess.numVertexes * sizeof( tess.vertexColors[0] ) );
			}
			else
			{
				for ( i = 0; i < tess.numVertexes; i++ )
				{
					tess.svars.colors[i][0] = tess.vertexColors[i][0] * tr.identityLight;
					tess.svars.colors[i][1] = tess.vertexColors[i][1] * tr.identityLight;
					tess.svars.colors[i][2] = tess.vertexColors[i][2] * tr.identityLight;
					tess.svars.colors[i][3] = tess.vertexColors[i][3];
				}
			}
			break;
		case CGEN_ONE_MINUS_VERTEX:
			if ( tr.identityLight == 1 )
			{
				for ( i = 0; i < tess.numVertexes; i++ )
				{
					tess.svars.colors[i][0] = 255 - tess.vertexColors[i][0];
					tess.svars.colors[i][1] = 255 - tess.vertexColors[i][1];
					tess.svars.colors[i][2] = 255 - tess.vertexColors[i][2];
				}
			}
			else
			{
				for ( i = 0; i < tess.numVertexes; i++ )
				{
					tess.svars.colors[i][0] = ( 255 - tess.vertexColors[i][0] ) * tr.identityLight;
					tess.svars.colors[i][1] = ( 255 - tess.vertexColors[i][1] ) * tr.identityLight;
					tess.svars.colors[i][2] = ( 255 - tess.vertexColors[i][2] ) * tr.identityLight;
				}
			}
			break;
		case CGEN_FOG:
			{
				fog_t		*fog;

				fog = tr.world->fogs + tess.fogNum;

				for ( i = 0; i < tess.numVertexes; i++ ) {
					* ( int * )&tess.svars.colors[i] = fog->colorInt;
				}
			}
			break;
		case CGEN_WAVEFORM:
			RB_CalcWaveColor( &pStage->rgbWave, ( unsigned char * ) tess.svars.colors );
			break;
		case CGEN_ENTITY:
			RB_CalcColorFromEntity( ( unsigned char * ) tess.svars.colors );
			break;
		case CGEN_ONE_MINUS_ENTITY:
			RB_CalcColorFromOneMinusEntity( ( unsigned char * ) tess.svars.colors );
			break;
	}

	//
	// alphaGen
	//
	switch ( pStage->alphaGen )
	{
	case AGEN_SKIP:
		break;
	case AGEN_IDENTITY:
		if ( pStage->rgbGen != CGEN_IDENTITY ) {
			if ( ( pStage->rgbGen == CGEN_VERTEX && tr.identityLight != 1 ) ||
				 pStage->rgbGen != CGEN_VERTEX ) {
				for ( i = 0; i < tess.numVertexes; i++ ) {
					tess.svars.colors[i][3] = 0xff;
				}
			}
		}
		break;
	case AGEN_CONST:
		if ( pStage->rgbGen != CGEN_CONST ) {
			for ( i = 0; i < tess.numVertexes; i++ ) {
				tess.svars.colors[i][3] = pStage->constantColor[3];
			}
		}
		break;
	case AGEN_WAVEFORM:
		RB_CalcWaveAlpha( &pStage->alphaWave, ( unsigned char * ) tess.svars.colors );
		break;
	case AGEN_LIGHTING_SPECULAR:
		RB_CalcSpecularAlpha( ( unsigned char * ) tess.svars.colors );
		break;
	case AGEN_ENTITY:
		RB_CalcAlphaFromEntity( ( unsigned char * ) tess.svars.colors );
		break;
	case AGEN_ONE_MINUS_ENTITY:
		RB_CalcAlphaFromOneMinusEntity( ( unsigned char * ) tess.svars.colors );
		break;
    case AGEN_VERTEX:
		if ( pStage->rgbGen != CGEN_VERTEX ) {
			for ( i = 0; i < tess.numVertexes; i++ ) {
				tess.svars.colors[i][3] = tess.vertexColors[i][3];
			}
		}
        break;
    case AGEN_ONE_MINUS_VERTEX:
        for ( i = 0; i < tess.numVertexes; i++ )
        {
			tess.svars.colors[i][3] = 255 - tess.vertexColors[i][3];
        }
        break;
	case AGEN_PORTAL:
		{
			unsigned char alpha;

			for ( i = 0; i < tess.numVertexes; i++ )
			{
				float len;
				vec3_t v;

				VectorSubtract( tess.xyz[i], backEnd.viewParms.or.origin, v );
				len = VectorLength( v );

				len /= tess.shader->portalRange;

				if ( len < 0 )
				{
					alpha = 0;
				}
				else if ( len > 1 )
				{
					alpha = 0xff;
				}
				else
				{
					alpha = len * 0xff;
				}

				tess.svars.colors[i][3] = alpha;
			}
		}
		break;
#ifdef WOLF
	case AGEN_NORMALZFADE:
		RB_CalcNormalZFade( pStage, ( unsigned char * ) tess.svars.colors );
		break;
	}

	if ( tess.glFogged && !tess.shader->fogPass && ( !tess.shader->noFog || pStage->isFogged ) )
		RB_GlFogModulate( ( byte * ) tess.svars.colors, pStage->adjustColorsForFog );

#else
	}

#endif
	//
	// fog adjustment for colors to fade out as fog increases
	//
	if ( tess.fogNum )
	{
		switch ( pStage->adjustColorsForFog )
		{
		case ACFF_MODULATE_RGB:
			RB_CalcModulateColorsByFog( ( unsigned char * ) tess.svars.colors );
			break;
		case ACFF_MODULATE_ALPHA:
			RB_CalcModulateAlphasByFog( ( unsigned char * ) tess.svars.colors );
			break;
		case ACFF_MODULATE_RGBA:
			RB_CalcModulateRGBAsByFog( ( unsigned char * ) tess.svars.colors );
			break;
		case ACFF_NONE:
			break;
		}
	}
	
	// if in greyscale rendering mode turn all color values into greyscale.
	if(r_greyscale->integer)
	{
		int scale;
		for(i = 0; i < tess.numVertexes; i++)
		{
			scale = LUMA(tess.svars.colors[i][0], tess.svars.colors[i][1], tess.svars.colors[i][2]);
 			tess.svars.colors[i][0] = tess.svars.colors[i][1] = tess.svars.colors[i][2] = scale;
		}
	}
	else if(r_greyscale->value)
	{
		float scale;
		
		for(i = 0; i < tess.numVertexes; i++)
		{
			scale = LUMA(tess.svars.colors[i][0], tess.svars.colors[i][1], tess.svars.colors[i][2]);
			tess.svars.colors[i][0] = LERP(tess.svars.colors[i][0], scale, r_greyscale->value);
			tess.svars.colors[i][1] = LERP(tess.svars.colors[i][1], scale, r_greyscale->value);
			tess.svars.colors[i][2] = LERP(tess.svars.colors[i][2], scale, r_greyscale->value);
		}
	}
}

/*
===============
RB_AlterTexCoords

A bundle's tcMods, for the tess.numVertexes coordinates at st
===============
*/
static void RB_AlterTexCoords( const textureBundle_t *bundle, float *st ) {
	int tm;

	for ( tm = 0; tm < bundle->numTexMods ; tm++ ) {
		switch ( bundle->texMods[tm].type )
		{
		case TMOD_NONE:
			tm = TR_MAX_TEXMODS;		// break out of for loop
			break;

#ifdef WOLF
		case TMOD_SWAP:
			RB_CalcSwapTexCoords( st );
			break;

#endif
		case TMOD_TURBULENT:
			RB_CalcTurbulentTexCoords( &bundle->texMods[tm].wave, 
					                 st );
			break;

		case TMOD_ENTITY_TRANSLATE:
			RB_CalcScrollTexCoords( backEnd.currentEntity->e.shaderTexCoord,
								 st );
			break;

		case TMOD_SCROLL:
			RB_CalcScrollTexCoords( bundle->texMods[tm].scroll,
									 st );
			break;

		case TMOD_SCALE:
			RB_CalcScaleTexCoords( bundle->texMods[tm].scale,
								 st );
			break;
		
		case TMOD_STRETCH:
			RB_CalcStretchTexCoords( &bundle->texMods[tm].wave, 
					               st );
			break;

		case TMOD_TRANSFORM:
			RB_CalcTransformTexCoords( &bundle->texMods[tm],
					                 st );
			break;

		case TMOD_ROTATE:
			RB_CalcRotateTexCoords( bundle->texMods[tm].rotateSpeed,
									st );
			break;

		default:
			ri.Error( ERR_DROP, "ERROR: unknown texmod '%d' in shader '%s'", bundle->texMods[tm].type, tess.shader->name );
			break;
		}
	}
}

/*
===============
ComputeTexCoords
===============
*/
static void ComputeTexCoords( shaderStage_t *pStage ) {
	int		i;
	int		b;

	for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ ) {
		//
		// generate the texture coordinates
		//
		switch ( pStage->bundle[b].tcGen )
		{
		case TCGEN_IDENTITY:
			Com_Memset( tess.svars.texcoords[b], 0, sizeof( float ) * 2 * tess.numVertexes );
			break;
		case TCGEN_TEXTURE:
			for ( i = 0 ; i < tess.numVertexes ; i++ ) {
				tess.svars.texcoords[b][i][0] = tess.texCoords[i][0][0];
				tess.svars.texcoords[b][i][1] = tess.texCoords[i][0][1];
			}
			break;
		case TCGEN_LIGHTMAP:
			for ( i = 0 ; i < tess.numVertexes ; i++ ) {
				tess.svars.texcoords[b][i][0] = tess.texCoords[i][1][0];
				tess.svars.texcoords[b][i][1] = tess.texCoords[i][1][1];
			}
			break;
		case TCGEN_VECTOR:
			for ( i = 0 ; i < tess.numVertexes ; i++ ) {
				tess.svars.texcoords[b][i][0] = DotProduct( tess.xyz[i], pStage->bundle[b].tcGenVectors[0] );
				tess.svars.texcoords[b][i][1] = DotProduct( tess.xyz[i], pStage->bundle[b].tcGenVectors[1] );
			}
			break;
		case TCGEN_FOG:
			RB_CalcFogTexCoords( ( float * ) tess.svars.texcoords[b] );
			break;
		case TCGEN_ENVIRONMENT_MAPPED:
			RB_CalcEnvironmentTexCoords( ( float * ) tess.svars.texcoords[b] );
			break;
#ifdef WOLF
		case TCGEN_FIRERISEENV_MAPPED:
			RB_CalcFireRiseEnvTexCoords( ( float * ) tess.svars.texcoords[b] );
			break;
#endif
		case TCGEN_BAD:
			return;
		}

		RB_AlterTexCoords( &pStage->bundle[b], ( float * ) tess.svars.texcoords[b] );
	}
}

#ifndef WOLF
/*
** RB_StefForceEntAlpha
**
** Elite Force's STEF_RF_FORCE_ENT_ALPHA: a copy of the stage that takes its
** alpha from the entity, and blends by it where the entity is not solid
*/
static shaderStage_t *RB_StefForceEntAlpha( const shaderStage_t *pStage, shaderStage_t *copy )
{
	*copy = *pStage;
	copy->alphaGen = AGEN_ENTITY;
	if ( backEnd.currentEntity->e.shaderRGBA[3] < 0xff && !( copy->stateBits & GLS_ATEST_BITS ) )
	{
		copy->stateBits = GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA;
	}
	return copy;
}
#endif

/*
===============
RB_SpritesMergable

Whether a's sprite and b's can be in one batch of this shader
===============
*/
qboolean RB_SpritesMergable( const shader_t *shader, const trRefEntity_t *a, const trRefEntity_t *b ) {
	if ( !shader->spriteBake || a->e.reType != RT_SPRITE || b->e.reType != RT_SPRITE ||
		( ( a->e.renderfx ^ b->e.renderfx ) & ( RF_DEPTHHACK | RF_CROSSHAIR ) ) ) {
		return qfalse;
	}
#ifdef WOLF
	return !a->e.fadeStartTime && !b->e.fadeStartTime;
#else
	return !( ( a->stefFlags | b->stefFlags ) & STEF_RF_FORCE_ENT_ALPHA );
#endif
}

/*
===============
RB_BakeSprite

Gives the four vertexes added last the colours and texture coordinates that the
shader's stage (R_ShaderSpriteBake) has for them by the current entity and its
time. What is left for the batch is to draw it as it is.
===============
*/
void RB_BakeSprite( void ) {
	const shaderStage_t	*pStage = tess.xstages[0];
	const int			numVertexes = tess.numVertexes;
	const int			first = numVertexes - 4;
	float				st[4][2];
	byte				one[4];
	int					i;

	for ( i = 0 ; i < 4 ; i++ ) {
		st[i][0] = tess.texCoords[first + i][0][0];
		st[i][1] = tess.texCoords[first + i][0][1];
	}
	tess.numVertexes = 4;
	RB_AlterTexCoords( &pStage->bundle[0], st[0] );
	tess.numVertexes = numVertexes;

	RB_CalcStageColor( pStage, one );
	for ( i = 0 ; i < 4 ; i++ ) {
		byte	*color = tess.vertexColors[first + i];
		const byte	alpha = color[3];

		tess.texCoords[first + i][0][0] = st[i][0];
		tess.texCoords[first + i][0][1] = st[i][1];
		if ( pStage->rgbGen == CGEN_VERTEX ) {
			if ( tr.identityLight != 1 ) {
				color[0] = color[0] * tr.identityLight;
				color[1] = color[1] * tr.identityLight;
				color[2] = color[2] * tr.identityLight;
			}
		} else if ( pStage->rgbGen != CGEN_EXACT_VERTEX ) {
			Com_Memcpy( color, one, 4 );
		}
		switch ( pStage->alphaGen ) {
		case AGEN_SKIP:
			break;
		case AGEN_IDENTITY:
			/* (as ComputeColors, which leaves that of CGEN_VERTEX) */
			if ( pStage->rgbGen != CGEN_VERTEX || tr.identityLight != 1 )
				color[3] = 255;
			break;
		case AGEN_VERTEX:
			color[3] = alpha;
			break;
		default:
			color[3] = one[3];
			break;
		}
	}
	tess.spritesBaked = qtrue;
}

/*
** RB_IterateStagesGeneric
*/
static void RB_IterateStagesGeneric( shaderCommands_t *input )
{
	int stage;
	shaderStage_t bakedStage;
#ifdef WOLF
	float fade = 1.0f;

	if ( backEnd.currentEntity->e.fadeStartTime && tr.refdef.time >= backEnd.currentEntity->e.fadeStartTime )
	{
		const refEntity_t *ent = &backEnd.currentEntity->e;

		if ( ent->fadeEndTime <= tr.refdef.time )
			return;		// nothing is left of it
		fade = (float)( ent->fadeEndTime - tr.refdef.time ) / ( ent->fadeEndTime - ent->fadeStartTime );
	}
#else
	shaderStage_t stefStage;
#endif

	for ( stage = 0; stage < MAX_SHADER_STAGES; stage++ )
	{
		shaderStage_t *pStage = tess.xstages[stage];

		if ( !pStage )
		{
			break;
		}
		if ( tess.spritesBaked )
		{
			/* the vertexes have it all, but what fog does to it */
			bakedStage = *pStage;
			bakedStage.rgbGen = CGEN_EXACT_VERTEX;
			bakedStage.alphaGen = AGEN_SKIP;
			bakedStage.bundle[0].numTexMods = 0;
			pStage = &bakedStage;
		}

#ifndef WOLF
		if ( backEnd.currentEntity && ( backEnd.currentEntity->stefFlags & STEF_RF_FORCE_ENT_ALPHA ) )
		{
			pStage = RB_StefForceEntAlpha( pStage, &stefStage );
		}
#endif

		RB_StreamStageVars( qtrue, qtrue );
		ComputeColors( pStage );
#ifdef WOLF
		if ( fade < 1.0f )
		{
			byte *c = ( byte * ) tess.svars.colors;
			int i;

			for ( i = 0; i < tess.numVertexes * 4; i++ )
				c[i] *= fade;
		}
#endif
		ComputeTexCoords( pStage );

#ifdef HAVE_HWR
		if ( hwr_active )
			HWR_ArrayColors( input->svars.colors[0], input->numVertexes );
		else
#endif
		{
			qglEnableClientState( GL_COLOR_ARRAY );
			qglColorPointer(4, GL_UNSIGNED_BYTE, 0, input->svars.colors);
		}

		//
		// do multitexture
		//
		if ( pStage->bundle[1].image[0] != 0 )
		{
			DrawMultitextured( input, pStage );
		}
		else
		{
#ifdef HAVE_HWR
			if ( hwr_active )
				HWR_ArrayTexCoords( input->svars.texcoords[0][0], 8, input->numVertexes );
			else
#endif
				qglTexCoordPointer(2, GL_FLOAT, 0, input->svars.texcoords[0]);

			//
			// set state
			//
			R_BindAnimatedImage( &pStage->bundle[0] );

#ifdef WOLF
			if ( fade < 1.0f )
			{
				GL_State( ( pStage->stateBits & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_DEPTHMASK_TRUE ) )
					| GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
				GL_Cull( CT_FRONT_SIDED );
			}
			else
#endif
			GL_State( pStage->stateBits );

			//
			// draw
			//
			R_DrawElements( input->numIndexes, input->indexes );
		}
		// allow skipping out to show just lightmaps during development
		if ( r_lightmap->integer && ( pStage->bundle[0].isLightmap || pStage->bundle[1].isLightmap ) )
		{
			break;
		}
	}
}

/*
** RB_StageIteratorGeneric
*/
void RB_StageIteratorGeneric( void )
{
	shaderCommands_t *input;
	shader_t		*shader;

	input = &tess;
	shader = input->shader;

	RB_DeformTessGeometry();
	//
	// log this call
	//
	if ( r_logFile->integer ) 
	{
		// don't just call LogComment, or we will get
		// a call to va() every frame!
		GLimp_LogComment( va("--- RB_StageIteratorGeneric( %s ) ---\n", tess.shader->name) );
	}

	//
	// set face culling appropriately
	//
	GL_Cull( shader->cullType );

#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_SetPolygonOffset( shader->polygonOffset, r_offsetFactor->value, r_offsetUnits->value );
		HWR_ArrayXyz( input->xyz[0], 16, input->numVertexes );
	} else
#endif
	{
	// set polygon offset if necessary
	if ( shader->polygonOffset )
	{
		qglEnable( GL_POLYGON_OFFSET_FILL );
		qglPolygonOffset( r_offsetFactor->value, r_offsetUnits->value );
	}

	//
	// lock XYZ
	//
	RB_StreamXyzPointer( input );
	}

	//->if (qglLockArraysEXT)
	//->{
	//->	qglLockArraysEXT(0, input->numVertexes);
	//->	GLimp_LogComment( "glLockArraysEXT\n" );
	//->}

	//
	// call shader function
	//
	RB_IterateStagesGeneric( input );

#ifdef WOLF
	if ( tess.glFogged && shader->fogPass )
		RB_GlFogPass();

#endif
	// 
	// now do any dynamic lighting needed
	//
	if ( tess.dlightBits && tess.shader->sort <= SS_OPAQUE
		&& !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY) ) ) {
		ProjectDlightTexture();
	}

	//
	// now do fog
	//
	if ( tess.fogNum && tess.shader->fogPass ) {
		RB_FogPass();
	}

	// 
	// unlock arrays
	//
	//->if (qglUnlockArraysEXT) 
	//->{
	//->	qglUnlockArraysEXT();
	//->	GLimp_LogComment( "glUnlockArraysEXT\n" );
	//->}

	//
	// reset polygon offset
	//
#ifdef HAVE_HWR
	if ( hwr_active )
		HWR_SetPolygonOffset( qfalse, 0, 0 );
	else
#endif
	if ( shader->polygonOffset )
	{
		qglDisable( GL_POLYGON_OFFSET_FILL );
	}
}


/*
** RB_StageIteratorVertexLitTexture
*/
void RB_StageIteratorVertexLitTexture( void )
{
	shaderCommands_t *input;
	shader_t		*shader;

	input = &tess;
	shader = input->shader;

	//
	// compute colors
	//
	RB_StreamStageVars( qtrue, qfalse );
	RB_CalcDiffuseColor( ( unsigned char * ) tess.svars.colors );

	//
	// log this call
	//
	if ( r_logFile->integer ) 
	{
		// don't just call LogComment, or we will get
		// a call to va() every frame!
		GLimp_LogComment( va("--- RB_StageIteratorVertexLitTexturedUnfogged( %s ) ---\n", tess.shader->name) );
	}

	//
	// set face culling appropriately
	//
	GL_Cull( shader->cullType );

	//
	// set arrays and lock
	//
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayColors( tess.svars.colors[0], input->numVertexes );
		HWR_ArrayTexCoords( tess.texCoords[0][0], 16, input->numVertexes );
		HWR_ArrayXyz( input->xyz[0], 16, input->numVertexes );
	} else
#endif
	{
	qglEnableClientState( GL_COLOR_ARRAY);
	qglEnableClientState( GL_TEXTURE_COORD_ARRAY);

	qglColorPointer(4, GL_UNSIGNED_BYTE, 0, tess.svars.colors);
	qglTexCoordPointer(2, GL_FLOAT, 16, tess.texCoords[0][0]);
	qglVertexPointer(3, GL_FLOAT, 16, input->xyz);
	}

	//->if ( qglLockArraysEXT )
	//->{
	//->	qglLockArraysEXT(0, input->numVertexes);
	//->	GLimp_LogComment( "glLockArraysEXT\n" );
	//->}

	//
	// call special shade routine
	//
	R_BindAnimatedImage( &tess.xstages[0]->bundle[0] );
	GL_State( tess.xstages[0]->stateBits );
	R_DrawElements( input->numIndexes, input->indexes );

#ifdef WOLF
	if ( tess.glFogged && shader->fogPass )
		RB_GlFogPass();

#endif
	// 
	// now do any dynamic lighting needed
	//
	if ( tess.dlightBits && tess.shader->sort <= SS_OPAQUE ) {
		ProjectDlightTexture();
	}

	//
	// now do fog
	//
	if ( tess.fogNum && tess.shader->fogPass ) {
		RB_FogPass();
	}

	// 
	// unlock arrays
	//
	//->if (qglUnlockArraysEXT) 
	//->{
	//->	qglUnlockArraysEXT();
	//->	GLimp_LogComment( "glUnlockArraysEXT\n" );
	//->}
}

//define	REPLACE_MODE

void RB_StageIteratorLightmappedMultitexture( void ) {
	shaderCommands_t *input;
	shader_t		*shader;

	input = &tess;
	shader = input->shader;

	//
	// log this call
	//
	if ( r_logFile->integer ) {
		// don't just call LogComment, or we will get
		// a call to va() every frame!
		GLimp_LogComment( va("--- RB_StageIteratorLightmappedMultitexture( %s ) ---\n", tess.shader->name) );
	}

	//
	// set face culling appropriately
	//
	GL_Cull( shader->cullType );

	//
	// set color, pointers, and lock
	//
	GL_State( GLS_DEFAULT );
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayXyz( input->xyz[0], 16, input->numVertexes );
		HWR_ArrayColors( tess.constantColor255[0], input->numVertexes );
		HWR_ArrayTexCoords( tess.texCoords[0][0], 16, input->numVertexes );
		R_BindAnimatedImage( &tess.xstages[0]->bundle[0] );
		R_DrawElements( input->numIndexes, input->indexes );
		HWR_ArrayTexCoords( tess.texCoords[0][1], 16, input->numVertexes );
		R_BindAnimatedImage( &tess.xstages[0]->bundle[1] );
		R_DrawElements( input->numIndexes, input->indexes );
#ifdef WOLF
		if ( tess.glFogged && shader->fogPass )
			RB_GlFogPass();
#endif
		if ( tess.dlightBits && tess.shader->sort <= SS_OPAQUE ) {
			ProjectDlightTexture();
		}
		if ( tess.fogNum && tess.shader->fogPass ) {
			RB_FogPass();
		}
		return;
	}
#endif
	qglEnableClientState( GL_COLOR_ARRAY );
	qglVertexPointer(3, GL_FLOAT, 16, input->xyz);
	qglColorPointer(4, GL_UNSIGNED_BYTE, 0, tess.constantColor255);

	//
	// select base stage
	//
	GL_SelectTexture( 0 );

	qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
	R_BindAnimatedImage( &tess.xstages[0]->bundle[0] );
	
	qglTexCoordPointer(2, GL_FLOAT, 16, tess.texCoords[0][0]);
	R_DrawElements( input->numIndexes, input->indexes );
	
	//
	// configure second stage
	//
	GL_SelectTexture( 1 );
	//->qglEnable( GL_TEXTURE_2D );
	//->if ( r_lightmap->integer ) {
	//->	GL_TexEnv( GL_REPLACE );
	//->} else {
	//->	GL_TexEnv( GL_MODULATE );
	//->}
	R_BindAnimatedImage( &tess.xstages[0]->bundle[1] );
	qglTexCoordPointer(2, GL_FLOAT, 16, tess.texCoords[0][1]);

	//
	// lock arrays
	//
	//->if ( qglLockArraysEXT ) {
	//->	qglLockArraysEXT(0, input->numVertexes);
	//->	GLimp_LogComment( "glLockArraysEXT\n" );
	//->}

	R_DrawElements( input->numIndexes, input->indexes );

	//
	// disable texturing on TEXTURE1, then select TEXTURE0
	//
	//->qglDisable( GL_TEXTURE_2D );
	//->qglDisableClientState( GL_TEXTURE_COORD_ARRAY );

	GL_SelectTexture( 0 );
#ifdef REPLACE_MODE
	GL_TexEnv( GL_MODULATE );
	qglShadeModel( GL_SMOOTH );
#endif

#ifdef WOLF
	if ( tess.glFogged && shader->fogPass )
		RB_GlFogPass();

#endif
	// 
	// now do any dynamic lighting needed
	//
	if ( tess.dlightBits && tess.shader->sort <= SS_OPAQUE ) {
		ProjectDlightTexture();
	}

	//
	// now do fog
	//
	if ( tess.fogNum && tess.shader->fogPass ) {
		RB_FogPass();
	}

	//
	// unlock arrays
	//
	//->if ( qglUnlockArraysEXT ) {
	//->	qglUnlockArraysEXT();
	//->	GLimp_LogComment( "glUnlockArraysEXT\n" );
	//->}
}

/*
** RB_EndSurface
*/
void RB_EndSurface( void ) {
	shaderCommands_t *input;

	input = &tess;

	if (input->numIndexes == 0) {
		return;
	}

	if (input->indexes[SHADER_MAX_INDEXES-1] != 0) {
		ri.Error (ERR_DROP, "RB_EndSurface() - SHADER_MAX_INDEXES hit");
	}	
	if (input->xyz[SHADER_MAX_VERTEXES-1][0] != 0) {
		ri.Error (ERR_DROP, "RB_EndSurface() - SHADER_MAX_VERTEXES hit");
	}

	if ( tess.shader == tr.shadowShader ) {
		RB_ShadowTessEnd();
		return;
	}

#ifdef WOLF
	/* Where the sky is another place, the world's own is not to cover it, and
	 * of that place only its sky is drawn if it is not to be seen itself */
	if ( skyboxportal ) {
		const qboolean sky = tess.currentStageIteratorFunc == RB_StageIteratorSky;

		if ( ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL ) ? !drawskyboxportal && !sky : sky ) {
			tess.numIndexes = 0;
			return;
		}
	}

#endif
	// for debugging of sort order issues, stop rendering after a given sort value
	if ( r_debugSort->integer && r_debugSort->integer < tess.shader->sort ) {
		return;
	}

	//
	// update performance counters
	//
	backEnd.pc.c_shaders++;
	backEnd.pc.c_vertexes += tess.numVertexes;
	backEnd.pc.c_indexes += tess.numIndexes;
	backEnd.pc.c_totalIndexes += tess.numIndexes * tess.numPasses;

	//
	// call off to shader specific tess end function
	//
	if ( tess.vboMode ) {
		RB_StageIteratorStaticVbo();
	} else if ( tess.currentStageIteratorFunc == RB_StageIteratorVertexLitTexture
#ifdef WOLF
		&& backEnd.currentEntity && backEnd.currentEntity->e.fadeStartTime ) {
#else
		&& backEnd.currentEntity && ( backEnd.currentEntity->stefFlags & STEF_RF_FORCE_ENT_ALPHA ) ) {
#endif
		RB_StageIteratorGeneric();
	} else {
		tess.currentStageIteratorFunc();
	}

	//
	// draw debugging stuff
	//
	if ( r_showtris->integer ) {
		DrawTris (input);
	}
	if ( r_shownormals->integer ) {
		DrawNormals (input);
	}
	// clear shader so we can tell we don't have any unclosed surfaces
	tess.numIndexes = 0;

#ifdef HAVE_HWR
	/* What the batch did not use of its room in the frame's memory went
	 * back when it was drawn: a surface added to it without a new
	 * RB_BeginSurface, as 2D drawing does, goes to tess's own storage. */
	if ( hwr_active && ( tess.xyz != tess.xyzStorage || tess.indexes != tess.indexStorage ) ) {
		tess.xyz = tess.xyzStorage;
		tess.indexes = tess.indexStorage;
		tess.numVertexes = 0;
	}
#endif

	GLimp_LogComment( "----------\n" );
}


/*
===================
RB_StageIteratorStaticVbo

Draws a batch of world surfaces whose indexes point into tr.worldVbo. The
shader is one R_ShaderStaticVbo accepted, so this issues the same state,
binds and draws as RB_StageIteratorGeneric or
RB_StageIteratorLightmappedMultitexture, with attributes from the VBO.
===================
*/
#define WORLD_VERT_OFS(field) ((const void *)offsetof(worldVert_t, field))

static qboolean vboTexMatrix;

static void RB_VboTexCoordPointer( const textureBundle_t *bundle ) {
	qglTexCoordPointer( 2, GL_FLOAT, sizeof( worldVert_t ),
		bundle->tcGen == TCGEN_LIGHTMAP ? WORLD_VERT_OFS( lightmap ) : WORLD_VERT_OFS( st ) );

	if ( bundle->numTexMods ) {
		float m[16] = { 0 }, scale[2], offset[2];

		RB_CalcVboTexCoords( bundle, scale, offset );
		m[0] = scale[0];
		m[5] = scale[1];
		m[12] = offset[0];
		m[13] = offset[1];
		m[10] = m[15] = 1;
		qglMatrixMode( GL_TEXTURE );
		qglLoadMatrixf( m );
		qglMatrixMode( GL_MODELVIEW );
		vboTexMatrix = qtrue;
	} else if ( vboTexMatrix ) {
		qglMatrixMode( GL_TEXTURE );
		qglLoadIdentity();
		qglMatrixMode( GL_MODELVIEW );
		vboTexMatrix = qfalse;
	}
}

#ifdef HAVE_HWR
static void RB_VkTexCoordScale( const textureBundle_t *bundle ) {
	if ( bundle->numTexMods ) {
		float scale[2], offset[2];

		RB_CalcVboTexCoords( bundle, scale, offset );
		HWR_SetTexCoordScaleOffset( scale, offset );
	} else
		HWR_SetTexCoordScale( 1, 1 );
}

/* As below, from the world VBO in device memory: nothing is copied. */
static void RB_VkVboBundle( const textureBundle_t *bundle, const byte *constColor ) {
	HWR_ArrayWorld( bundle->tcGen == TCGEN_LIGHTMAP, constColor );
	RB_VkTexCoordScale( bundle );
	R_BindAnimatedImage( (textureBundle_t *)bundle );
}

/*
===================
RB_VboDlights

ProjectDlightTexture for a batch from the world VBO: here only which of its
triangles a light is on, as there; the GPU does the rest, from the vertexes it
has.
===================
*/
static void RB_VboDlights( void ) {
	glIndex_t	hitStorage[SHADER_MAX_INDEXES];
	int			i, j, l;

#ifdef WOLF
	if ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
		return;
#endif
	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {
		const dlight_t	*dl = &backEnd.refdef.dlights[l];
		const float		*origin = dl->transformed;
		const float		half = dl->radius * 0.5f;
		glIndex_t		*hitIndexes = hitStorage;
		int				numIndexes = 0;

		if ( !( tess.dlightBits & ( 1 << l ) ) )
			continue;
#ifdef HAVE_HWR
		/* straight into the memory the GPU reads it from */
		if ( hwr_active ) {
			glIndex_t *room = HWR_ScratchIndexes( tess.numIndexes );

			if ( room )
				hitIndexes = room;
		}
#endif
		for ( i = 0 ; i < tess.numIndexes ; i += 3 ) {
			int clip = 63;

			for ( j = 0 ; clip && j < 3 ; j++ ) {
				const float	*v = tr.worldVboXyz[tess.indexes[i + j]];
				const float	x = origin[0] - v[0], y = origin[1] - v[1], z = origin[2] - v[2];

				clip &= ( x < -half ? 1 : x > half ? 2 : 0 ) | ( y < -half ? 4 : y > half ? 8 : 0 ) |
					( z > dl->radius ? 16 : z < -dl->radius ? 32 : 0 );
			}
			if ( clip )
				continue;	// not lighted
			hitIndexes[numIndexes] = tess.indexes[i];
			hitIndexes[numIndexes + 1] = tess.indexes[i + 1];
			hitIndexes[numIndexes + 2] = tess.indexes[i + 2];
			numIndexes += 3;
		}
		if ( !numIndexes )
			continue;

#ifdef HAVE_HWR
		if ( hwr_active )
			HWR_ArrayWorldLight( origin, dl->radius, dl->color );
		else
#endif
		{
			vec4_t	env[2];

			VectorCopy( origin, env[0] );
			env[0][3] = 1.0f / dl->radius;
			VectorScale( dl->color, 255.0f, env[1] );
			env[1][3] = 0;
			qglEnable( GL_VERTEX_PROGRAM_ARB );
			qglBindProgramARB( GL_VERTEX_PROGRAM_ARB, tr.dlightProgram );
			qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, 0, env[0] );
			qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, 1, env[1] );
		}

		GL_Bind( tr.dlightImage );
#ifdef WOLF
		if ( dl->dlshader ) {
			/* it is not just a light: a negative one, or of a flame */
			for ( i = 0 ; i < dl->dlshader->numUnfoggedPasses ; i++ ) {
				shaderStage_t *stage = dl->dlshader->stages[i];

				R_BindAnimatedImage( &stage->bundle[0] );
				GL_State( stage->stateBits | GLS_DEPTHFUNC_EQUAL );
				R_DrawElements( numIndexes, hitIndexes );
			}
		} else {
			GL_State( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
			/* the same several times instead of several lights */
			for ( i = 0 ; i <= dl->overdraw ; i++ )
				R_DrawElements( numIndexes, hitIndexes );
		}
#else
		GL_State( ( dl->additive ? GLS_SRCBLEND_ONE : GLS_SRCBLEND_DST_COLOR ) | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
		R_DrawElements( numIndexes, hitIndexes );
#endif
		backEnd.pc.c_totalIndexes += numIndexes;
		backEnd.pc.c_dlightIndexes += numIndexes;
#ifdef HAVE_HWR
		if ( !hwr_active )
#endif
			qglDisable( GL_VERTEX_PROGRAM_ARB );
	}
}

/*
===================
RB_VboLightmapped

The first two stages of a shader for a batch from the world VBO at once, a
texture and its lightmap (R_ShaderLightmappedPair)
===================
*/
static void RB_VboLightmapped( void ) {
	shaderStage_t	*first = tess.xstages[0], *second = tess.xstages[1];
	textureBundle_t	*lightmap = &first->bundle[0], *texture = &second->bundle[0];
	const qboolean	vertexColor = first->vboVertexColor || second->vboVertexColor;
	byte			color[4], other[4];
	int				i;

	if ( lightmap->tcGen != TCGEN_LIGHTMAP ) {
		lightmap = &second->bundle[0];
		texture = &first->bundle[0];
	}
	if ( !vertexColor ) {
		RB_CalcVboColor( first, color );
		RB_CalcVboColor( second, other );
		for ( i = 0 ; i < 4 ; i++ )
			color[i] = ( color[i] * other[i] + 127 ) / 255;
	}

#ifdef HAVE_HWR
	if ( hwr_active ) {
		R_BindAnimatedImage( lightmap );
		HWR_ArrayWorldLightmapped( vertexColor ? NULL : color );
		RB_VkTexCoordScale( texture );
		R_BindAnimatedImage( texture );
		GL_State( first->stateBits );
		R_DrawElements( tess.numIndexes, tess.indexes );
		return;
	}
#endif
	if ( vertexColor ) {
		qglEnableClientState( GL_COLOR_ARRAY );
		qglColorPointer( 4, GL_UNSIGNED_BYTE, sizeof( worldVert_t ), WORLD_VERT_OFS( color ) );
	} else {
		qglDisableClientState( GL_COLOR_ARRAY );
		qglColor4f( color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, color[3] / 255.0f );
	}
	if ( backEnd.viewParms.isPortal ) {
		qglPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
	}

	/* the lightmap on the second unit, whose environment is GL's own:
	 * GL_MODULATE; GL_SelectTexture knows of one unit alone */
	qglActiveTexture( GL_TEXTURE0 + 1 );
	qglClientActiveTexture( GL_TEXTURE0 + 1 );
	qglEnable( GL_TEXTURE_2D );
	qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
	qglTexCoordPointer( 2, GL_FLOAT, sizeof( worldVert_t ), WORLD_VERT_OFS( lightmap ) );
	glState.currenttextures[glState.currenttmu] = -1;
	R_BindAnimatedImage( lightmap );
	qglActiveTexture( GL_TEXTURE0 );
	qglClientActiveTexture( GL_TEXTURE0 );
	glState.currenttextures[glState.currenttmu] = -1;

	RB_VboTexCoordPointer( texture );
	R_BindAnimatedImage( texture );
	GL_State( first->stateBits );
	R_DrawElements( tess.numIndexes, tess.indexes );

	qglActiveTexture( GL_TEXTURE0 + 1 );
	qglClientActiveTexture( GL_TEXTURE0 + 1 );
	qglDisableClientState( GL_TEXTURE_COORD_ARRAY );
	qglBindTexture( GL_TEXTURE_2D, 0 );
	qglDisable( GL_TEXTURE_2D );
	qglActiveTexture( GL_TEXTURE0 );
	qglClientActiveTexture( GL_TEXTURE0 );
}

/*
===================
RB_VboFogPass

RB_FogPass for a batch from the world VBO: the GPU works the texture
coordinates out
===================
*/
static void RB_VboFogPass( void ) {
	const fog_t	*fog = tr.world->fogs + tess.fogNum;
	vec4_t		distance, depth, eye = { 0, 0, 0, 0 };

#ifdef WOLF
	if ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
		return;
#endif
	eye[0] = RB_CalcFogVectors( fog, distance, depth );
	eye[1] = eye[0] < 0;

	GL_Bind( tr.fogImage );
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
		( tess.shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ) );
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayWorldFog( distance, depth, eye[0], (const byte *)&fog->colorInt );
		R_DrawElements( tess.numIndexes, tess.indexes );
		return;
	}
#endif
	{
		const byte *color = (const byte *)&fog->colorInt;

		qglDisableClientState( GL_COLOR_ARRAY );
		qglColor4f( color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, color[3] / 255.0f );
	}
	qglEnable( GL_VERTEX_PROGRAM_ARB );
	qglBindProgramARB( GL_VERTEX_PROGRAM_ARB, tr.fogProgram );
	qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, 0, distance );
	qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, 1, depth );
	qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, 2, eye );
	R_DrawElements( tess.numIndexes, tess.indexes );
	qglDisable( GL_VERTEX_PROGRAM_ARB );
}

#ifdef WOLF
/* RB_GlFogPass over world VBO batches */
static void RB_VkVboGlFogPass( void ) {
	vec4_t		plane;
	float		t;
	const byte	*color = RB_GlFogPlane( plane, &t );

	GL_Bind( tr.glfogImage );
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
		( tess.shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ) );
	HWR_ArrayWorld( qfalse, color );
	HWR_SetTexCoordPlane( plane, t );
	R_DrawElements( tess.numIndexes, tess.indexes );
}
#endif

static void RB_VkStageIteratorStaticVbo( void ) {
	shader_t *shader = tess.shader;
	int stage;

	GL_Cull( shader->cullType );

	if ( shader->optimalStageIteratorFunc == RB_StageIteratorLightmappedMultitexture ) {
		GL_State( GLS_DEFAULT );
		RB_VkVboBundle( &tess.xstages[0]->bundle[0], vkr_white );
		R_DrawElements( tess.numIndexes, tess.indexes );
		RB_VkVboBundle( &tess.xstages[0]->bundle[1], vkr_white );
		R_DrawElements( tess.numIndexes, tess.indexes );
#ifdef WOLF
		if ( tess.glFogged )
			RB_VkVboGlFogPass();
#endif
		if ( tess.dlightBits && shader->sort <= SS_OPAQUE )
			RB_VboDlights();
		if ( tess.fogNum && shader->fogPass )
			RB_VboFogPass();
	} else {
		HWR_SetPolygonOffset( shader->polygonOffset, r_offsetFactor->value, r_offsetUnits->value );

		for ( stage = 0; stage < MAX_SHADER_STAGES; stage++ ) {
			shaderStage_t *pStage = tess.xstages[stage];
			byte stageColor[4];
			const byte *color = NULL;

			if ( !pStage ) {
				break;
			}
			if ( stage == 0 && shader->lightmappedPair ) {
				RB_VboLightmapped();
				stage++;
				continue;
			}
			if ( !pStage->vboVertexColor ) {
				RB_CalcVboColor( pStage, stageColor );
				color = stageColor;
			}

			GL_State( pStage->stateBits );
			RB_VkVboBundle( &pStage->bundle[0], color );
			R_DrawElements( tess.numIndexes, tess.indexes );
			if ( pStage->bundle[1].image[0] != 0 ) {
				RB_VkVboBundle( &pStage->bundle[1], color );
				R_DrawElements( tess.numIndexes, tess.indexes );
			}
		}

#ifdef WOLF
		if ( tess.glFogged )
			RB_VkVboGlFogPass();
#endif
		if ( tess.dlightBits && shader->sort <= SS_OPAQUE && !( shader->surfaceFlags & ( SURF_NODLIGHT | SURF_SKY ) ) )
			RB_VboDlights();
		if ( tess.fogNum && shader->fogPass )
			RB_VboFogPass();
		HWR_SetPolygonOffset( qfalse, 0, 0 );
	}
	HWR_SetTexCoordScale( 1, 1 );
}
#endif

#ifdef WOLF
static void RB_VboGlFogPass( void ) {
	float		m[16] = { 0 };
	vec4_t		plane;
	float		t;
	const byte	*color = RB_GlFogPlane( plane, &t );

	qglDisableClientState( GL_COLOR_ARRAY );
	qglColor4f( color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, color[3] / 255.0f );
	m[0] = plane[0];
	m[4] = plane[1];
	m[8] = plane[2];
	m[12] = plane[3];
	m[13] = t;
	m[10] = m[15] = 1;
	qglTexCoordPointer( 3, GL_FLOAT, sizeof( worldVert_t ), WORLD_VERT_OFS( xyz ) );
	qglMatrixMode( GL_TEXTURE );
	qglLoadMatrixf( m );
	qglMatrixMode( GL_MODELVIEW );
	vboTexMatrix = qtrue;

	GL_Bind( tr.glfogImage );
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
		( tess.shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ) );
	R_DrawElements( tess.numIndexes, tess.indexes );
}
#endif

void RB_StageIteratorStaticVbo( void ) {
	shader_t *shader = tess.shader;
	int stage;

#ifdef HAVE_HWR
	if ( hwr_active ) {
		RB_VkStageIteratorStaticVbo();
		return;
	}
#endif
	qglBindBuffer( GL_ARRAY_BUFFER, tr.worldVbo );
	qglVertexPointer( 3, GL_FLOAT, sizeof( worldVert_t ), WORLD_VERT_OFS( xyz ) );

	GL_Cull( shader->cullType );

	if ( shader->optimalStageIteratorFunc == RB_StageIteratorLightmappedMultitexture ) {
		GL_State( GLS_DEFAULT );
		qglDisableClientState( GL_COLOR_ARRAY );
		qglColor4f( 1, 1, 1, 1 );

		GL_SelectTexture( 0 );
		qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
		R_BindAnimatedImage( &tess.xstages[0]->bundle[0] );
		qglTexCoordPointer( 2, GL_FLOAT, sizeof( worldVert_t ), WORLD_VERT_OFS( st ) );
		R_DrawElements( tess.numIndexes, tess.indexes );

		GL_SelectTexture( 1 );
		R_BindAnimatedImage( &tess.xstages[0]->bundle[1] );
		qglTexCoordPointer( 2, GL_FLOAT, sizeof( worldVert_t ), WORLD_VERT_OFS( lightmap ) );
		R_DrawElements( tess.numIndexes, tess.indexes );

		GL_SelectTexture( 0 );
#ifdef WOLF
		if ( tess.glFogged )
			RB_VboGlFogPass();
#endif
		if ( tess.dlightBits && shader->sort <= SS_OPAQUE )
			RB_VboDlights();
		if ( tess.fogNum && shader->fogPass )
			RB_VboFogPass();
	} else {
		if ( shader->polygonOffset ) {
			qglEnable( GL_POLYGON_OFFSET_FILL );
			qglPolygonOffset( r_offsetFactor->value, r_offsetUnits->value );
		}

		for ( stage = 0; stage < MAX_SHADER_STAGES; stage++ ) {
			shaderStage_t *pStage = tess.xstages[stage];

			if ( !pStage ) {
				break;
			}
			if ( stage == 0 && shader->lightmappedPair && tr.worldVboLightmaps ) {
				RB_VboLightmapped();
				stage++;
				continue;
			}

			if ( pStage->vboVertexColor ) {
				qglEnableClientState( GL_COLOR_ARRAY );
				qglColorPointer( 4, GL_UNSIGNED_BYTE, sizeof( worldVert_t ), WORLD_VERT_OFS( color ) );
			} else {
				byte color[4];

				RB_CalcVboColor( pStage, color );
				qglDisableClientState( GL_COLOR_ARRAY );
				qglColor4f( color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, color[3] / 255.0f );
			}

			if ( pStage->bundle[1].image[0] != 0 ) {
				/* As DrawMultitextured. */
				GL_State( pStage->stateBits );
				if ( backEnd.viewParms.isPortal ) {
					qglPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
				}
				GL_SelectTexture( 0 );
				RB_VboTexCoordPointer( &pStage->bundle[0] );
				R_BindAnimatedImage( &pStage->bundle[0] );
				R_DrawElements( tess.numIndexes, tess.indexes );

				GL_SelectTexture( 1 );
				RB_VboTexCoordPointer( &pStage->bundle[1] );
				R_BindAnimatedImage( &pStage->bundle[1] );
				R_DrawElements( tess.numIndexes, tess.indexes );
				GL_SelectTexture( 0 );
			} else {
				RB_VboTexCoordPointer( &pStage->bundle[0] );
				R_BindAnimatedImage( &pStage->bundle[0] );
				GL_State( pStage->stateBits );
				R_DrawElements( tess.numIndexes, tess.indexes );
			}
		}

#ifdef WOLF
		if ( tess.glFogged )
			RB_VboGlFogPass();
#endif
		if ( tess.dlightBits && shader->sort <= SS_OPAQUE && !( shader->surfaceFlags & ( SURF_NODLIGHT | SURF_SKY ) ) )
			RB_VboDlights();
		if ( tess.fogNum && shader->fogPass )
			RB_VboFogPass();
		if ( shader->polygonOffset ) {
			qglDisable( GL_POLYGON_OFFSET_FILL );
		}
	}

	if ( vboTexMatrix ) {
		qglMatrixMode( GL_TEXTURE );
		qglLoadIdentity();
		qglMatrixMode( GL_MODELVIEW );
		vboTexMatrix = qfalse;
	}
	qglEnableClientState( GL_COLOR_ARRAY );
	qglBindBuffer( GL_ARRAY_BUFFER, 0 );
}
