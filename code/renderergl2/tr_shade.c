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

==================
*/

void R_DrawElements( int numIndexes, int firstIndex )
{
	const vao_t *vao = glState.currentVao;
	const qboolean world = vao == tr.worldVao;

	firstIndex += vao->streamFirstIndex;
	qglDrawElements(GL_TRIANGLES, numIndexes, world ? glRefConfig.worldIndexType : GL_INDEX_TYPE,
		BUFFER_OFFSET(firstIndex * (world ? glRefConfig.worldIndexSize : sizeof(glIndex_t))));
}


/*
=============================================================

SURFACE SHADERS

=============================================================
*/

shaderCommands_t	tess;


/*
=================
R_BindAnimatedImageToTMU

=================
*/
static void R_BindAnimatedImageToTMU( textureBundle_t *bundle, int tmu ) {
	int64_t index;

	if ( bundle->isVideoMap ) {
		ri.CIN_RunCinematic(bundle->videoMapHandle);
		ri.CIN_UploadCinematic(bundle->videoMapHandle);
		GL_BindToTMU(tr.scratchImage[bundle->videoMapHandle], tmu);
		return;
	}

#ifdef WOLF
	/* the snooper scope sees without any light */
	if ( bundle->isLightmap && ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) ) {
		GL_BindToTMU( tr.whiteImage, tmu );
		return;
	}

#endif
	if ( bundle->numImageAnimations <= 1 ) {
		GL_BindToTMU( bundle->image[0], tmu);
		return;
	}

	// it is necessary to do this messy calc to make sure animations line up
	// exactly with waveforms of the same frequency
	index = tess.shaderTime * bundle->imageAnimationSpeed * FUNCTABLE_SIZE;
	index >>= FUNCTABLE_SIZE2;

	if ( index < 0 ) {
		index = 0;	// may happen with shader time offsets
	}

	// Windows x86 doesn't load renderer DLL with 64 bit modulus
	//index %= bundle->numImageAnimations;
	while ( index >= bundle->numImageAnimations ) {
		index -= bundle->numImageAnimations;
	}

	GL_BindToTMU( bundle->image[ index ], tmu );
}


/*
================
DrawTris

Draws triangle outlines for debugging
================
*/
static void DrawTris (shaderCommands_t *input) {
	GL_BindToTMU( tr.whiteImage, TB_COLORMAP );

	GL_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE );
	qglDepthRange( 0, 0 );

	{
		shaderProgram_t *sp = &tr.textureColorShader;
		vec4_t color;

		GLSL_BindProgram(sp);
		
		GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);
		VectorSet4(color, 1, 1, 1, 1);
		GLSL_SetUniformVec4(sp, UNIFORM_COLOR, color);
		GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

		R_DrawElements(input->numIndexes, input->firstIndex);
	}

	qglDepthRange( 0, 1 );
}


/*
================
DrawNormals

Draws vertex normals for debugging
================
*/
static void DrawNormals (shaderCommands_t *input) {
	if (!input) return;

	const int vertexCount = input->numVertexes;
	if (vertexCount <= 0) return;
	if (!input->shader || input->shader->isSky) return;   // do not draw over sky/clouds
	if (input->shader->numDeforms > 0) return;  // skip vertex-deformed surfaces

	// Skip animated entities that are interpolating; otherwise normals will appear to "swim".
	if (backEnd.currentEntity != &tr.worldEntity) {
		const trRefEntity_t* refEnt = backEnd.currentEntity;
		if (refEnt && refEnt->e.backlerp > 0) return;
	}

	const float       lineLength = 6.0f;

	// xyz is vec4_t (x,y,z,1)
	const float*      positionsXYZW   = (const float*)input->xyz;
	const int16_t*    packedNormals   = (const int16_t*)input->normal;
	const float*      floatNormals    = (const float*)input->normal;

	const vao_t*      boundVao        = glState.currentVao;
	qboolean          usePacked       = qfalse;

	if (boundVao) {
		const vaoAttrib_t* a = &boundVao->attribs[ATTR_INDEX_NORMAL];
		usePacked = (a->type == GL_SHORT && a->normalized);
	}
	else {
		const float sx = packedNormals[0] * (1.0f / 32767.0f);
		const float sy = packedNormals[1] * (1.0f / 32767.0f);
		const float sz = packedNormals[2] * (1.0f / 32767.0f);

		const float lp = sx * sx + sy * sy + sz * sz;
		const float lf = floatNormals[0] * floatNormals[0]
			+ floatNormals[1] * floatNormals[1]
			+ floatNormals[2] * floatNormals[2];

		usePacked = fabsf(lp - 1.0f) <= fabsf(lf - 1.0f);
	}

	const GLsizeiptr floatsPerVertex = 6;
	const GLsizeiptr maxFloatCount = floatsPerVertex * (GLsizeiptr)vertexCount;
	const GLsizeiptr maxByteCount = (GLsizeiptr)sizeof(float) * maxFloatCount;

	float* lineVertices = (float*)ri.Hunk_AllocateTempMemory((int)maxByteCount);
	float* writePtr = lineVertices;

	// Build the line list
	for (int i = 0; i < vertexCount; ++i, positionsXYZW += 4) {
		vec3_t n;

		if (usePacked) {
			R_VaoUnpackNormal(n, (int16_t*)packedNormals);
			packedNormals += 4;
		}
		else {
			n[0] = floatNormals[0];
			n[1] = floatNormals[1];
			n[2] = floatNormals[2];
			floatNormals += 4;
		}

		// endpoints in object/world space
		const float startX = positionsXYZW[0];
		const float startY = positionsXYZW[1];
		const float startZ = positionsXYZW[2];

		const float endX = startX + n[0] * lineLength;
		const float endY = startY + n[1] * lineLength;
		const float endZ = startZ + n[2] * lineLength;


		// emit line
		*writePtr++ = startX; *writePtr++ = startY; *writePtr++ = startZ;
		*writePtr++ = endX;   *writePtr++ = endY;   *writePtr++ = endZ;
	}

	const GLsizei numVerts = (GLsizei)((writePtr - lineVertices) / 3);
	if (numVerts == 0) {
		ri.Hunk_FreeTempMemory(lineVertices);
		return;
	}

	// save bindings
	GLint prevProg = 0, prevVao = 0, prevArrayBuf = 0;
	qglGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
	qglGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	qglGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);

	GL_BindToTMU(tr.whiteImage, TB_COLORMAP);
	GL_State(GLS_POLYMODE_LINE);
	GLboolean prevDepthMask;
	qglGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
	qglDepthMask(GL_FALSE);


	R_BindNullVao();

	// temp VAO/VBO
	GLuint vao = 0, vbo = 0;
	qglGenVertexArrays(1, &vao);
	qglBindVertexArray(vao);

	qglGenBuffers(1, &vbo);
	qglBindBuffer(GL_ARRAY_BUFFER, vbo);
	qglBufferData(GL_ARRAY_BUFFER, sizeof(float) * 3 * numVerts, lineVertices, GL_STREAM_DRAW);

	shaderProgram_t* program = &tr.textureColorShader;
	GLSL_BindProgram(program);
	GLSL_SetUniformMat4(program, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

	vec4_t white;
	VectorSet4(white, 1, 1, 1, 1);
	GLSL_SetUniformVec4(program, UNIFORM_COLOR, white);

	// position at location 0 in this backend
	qglEnableVertexAttribArray(ATTR_INDEX_POSITION);
	qglVertexAttribPointer(ATTR_INDEX_POSITION, 3, GL_FLOAT, GL_FALSE, 0, (const void*)0);

	qglDrawArrays(GL_LINES, 0, numVerts);

	qglDisableVertexAttribArray(ATTR_INDEX_POSITION);

	// restore
	qglDepthMask(prevDepthMask);
	qglBindBuffer(GL_ARRAY_BUFFER, prevArrayBuf);
	qglBindVertexArray(prevVao);
	qglDeleteBuffers(1, &vbo);
	qglDeleteVertexArrays(1, &vao);

	if (prevProg) qglUseProgram((GLuint)prevProg);
	else          qglUseProgram(0);

	ri.Hunk_FreeTempMemory(lineVertices);
}

/*
 * What goes over the opaque parts of the world itself after they are drawn: the
 * dynamic lights and the fog. That is not done batch by batch but once, when all
 * that is opaque is there (RB_DrawWorldPasses): each light on all the triangles
 * that it can reach, and each fog on all that is in it. So it does not cost a
 * draw or more for each texture that is in sight, with the state changes there
 * and back, and nothing is spent on what is behind something else.
 *
 * Surfaces that lie on one another in the same plane cannot wait, for the next
 * one is to cover the light and the fog too: they are the last of their batch,
 * and get theirs with it. The triangles to light of them are kept from the end
 * of the arrays.
 */
#define MAX_DLIGHT_TRIANGLES	4096
#define MAX_DLIGHT_INDEXES		( SHADER_MAX_INDEXES * 2 )

static unsigned int	dlightTriangles[MAX_DLIGHT_TRIANGLES][3];	/* vertexes of tr.worldVao */
static unsigned int	dlightTriangleBits[MAX_DLIGHT_TRIANGLES];	/* the lights of each */
static int			numDlightTriangles;			/* with those of this batch */
static int			numDlightTrianglesDrawn;	/* of the batches before it */
static int			numDlightTrianglesNow;		/* from the end, of this batch */
static int			numDlightIndexes;			/* no more are needed for all of these and their lights */
static int			numDlightIndexesDrawn;

#define MAX_FOG_RANGES	256

/* Of the index buffer of tr.worldVao, what waits for its fog */
static struct {
	int			first, count;
	int			fogNum;		/* the volume, if it is in one */
	qboolean	glFog;		/* Wolfenstein's, that is everywhere */
} fogRanges[MAX_FOG_RANGES];
static int			numFogRanges;

/* Which passes of fog this batch gets when it is drawn */
static qboolean RB_InFogVolume( const shader_t *shader, int fogNum ) {
#ifdef WOLF
	if ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
		return qfalse;
#endif
	return fogNum && shader->fogPass;
}

static qboolean RB_InGlFog( const shader_t *shader ) {
#ifdef WOLF
	return tess.glFogged && shader->fogPass;
#else
	return qfalse;
#endif
}

/*
===================
RB_BeginWorldPasses

What a batch of the world with this shader could do; RB_TakeWorldVao knows
whether it is one
===================
*/
static void RB_BeginWorldPasses( const shader_t *shader, int fogNum ) {
	const qboolean opaque = tess.worldVaoAllowed && shader->sort <= SS_OPAQUE
		&& !shader->numDeforms && !shader->entityMergable && !r_lightmap->integer
		&& !backEnd.depthFill && !( backEnd.viewParms.flags & VPF_SHADOWMAP );

	tess.numSharedIndexes = 0;
	tess.dlightsListed = opaque && backEnd.refdef.num_dlights
		&& !( shader->surfaceFlags & ( SURF_NODLIGHT | SURF_SKY ) )
#ifdef WOLF
		&& !( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
#endif
		&& !r_dlightMode->integer;
	tess.passesWait = opaque && shader->cullType == CT_FRONT_SIDED && !shader->polygonOffset
		&& shader->stages[0] && ( shader->stages[0]->stateBits & GLS_DEPTHMASK_TRUE )
		&& ( ( !RB_InFogVolume( shader, fogNum ) && !RB_InGlFog( shader ) )
			|| ( shader->fogPass == FP_EQUAL && glRefConfig.mapBufferRange ) );

	numDlightTriangles = numDlightTrianglesDrawn;
	numDlightTrianglesNow = 0;
	numDlightIndexes = numDlightIndexesDrawn;
}

/*
==============
RB_BeginSurface

We must set some things up before beginning any tesselation,
because a surface may be forced to perform a RB_End due
to overflow.
==============
*/
void RB_BeginSurface( shader_t *shader, int fogNum, int cubemapIndex ) {

	shader_t *state = (shader->remappedShader) ? shader->remappedShader : shader;

	tess.numIndexes = 0;
	tess.firstIndex = 0;
	tess.numVertexes = 0;
	tess.shader = state;
	tess.fogNum = fogNum;
	tess.cubemapIndex = cubemapIndex;
	tess.dlightBits = 0;		// will be OR'd in by surface functions
	tess.pshadowBits = 0;       // will be OR'd in by surface functions
	tess.xstages = state->stages;
	tess.numPasses = state->numUnfoggedPasses;
	tess.currentStageIteratorFunc = state->optimalStageIteratorFunc;
	tess.useInternalVao = qtrue;
	tess.useWorldVao = qfalse;
	/* (portals are looked at by the front end, with the vertexes; so are those
	 * that the CPU deforms, and the debug view of the normals) */
	tess.worldVaoAllowed = tr.worldVao && state->sort > SS_PORTAL && !state->isPortal && !state->isSky &&
		!ShaderRequiresCPUDeforms( state ) && !r_shownormals->integer;
	tess.spritesBaked = qfalse;
#ifdef WOLF
	RB_GlFogBegin();
	tess.glFogged = RB_GlFogOnShader( state );
#endif
	RB_BeginWorldPasses( state, fogNum );

	tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;
	if (tess.shader->clampTime && tess.shaderTime >= tess.shader->clampTime) {
		tess.shaderTime = tess.shader->clampTime;
	}

	if (backEnd.viewParms.flags & VPF_SHADOWMAP)
	{
		tess.currentStageIteratorFunc = RB_StageIteratorGeneric;
	}
}



extern float EvalWaveForm( const waveForm_t *wf );
extern float EvalWaveFormClamped( const waveForm_t *wf );


static void ComputeTexMods( shaderStage_t *pStage, int bundleNum, vec4_t outMatrix[8])
{
	int tm;
	float matrix[6];
	float tmpmatrix[6];
	float currentmatrix[6];
	float turb[2];
	textureBundle_t *bundle = &pStage->bundle[bundleNum];
	qboolean hasTurb = qfalse;

	currentmatrix[0] = 1.0f; currentmatrix[2] = 0.0f; currentmatrix[4] = 0.0f;
	currentmatrix[1] = 0.0f; currentmatrix[3] = 1.0f; currentmatrix[5] = 0.0f;

	for ( tm = 0; tm < bundle->numTexMods ; tm++ ) {
		switch ( bundle->texMods[tm].type )
		{
			
		case TMOD_NONE:
			matrix[0] = 1.0f; matrix[2] = 0.0f; matrix[4] = 0.0f;
			matrix[1] = 0.0f; matrix[3] = 1.0f; matrix[5] = 0.0f;
			break;

		case TMOD_TURBULENT:
			RB_CalcTurbulentFactors(&bundle->texMods[tm].wave, &turb[0], &turb[1]);
			break;

		case TMOD_ENTITY_TRANSLATE:
			RB_CalcScrollTexMatrix( backEnd.currentEntity->e.shaderTexCoord, matrix );
			break;

		case TMOD_SCROLL:
			RB_CalcScrollTexMatrix( bundle->texMods[tm].scroll,
									 matrix );
			break;

		case TMOD_SCALE:
			RB_CalcScaleTexMatrix( bundle->texMods[tm].scale,
								  matrix );
			break;
		
		case TMOD_STRETCH:
			RB_CalcStretchTexMatrix( &bundle->texMods[tm].wave, 
								   matrix );
			break;

		case TMOD_TRANSFORM:
			RB_CalcTransformTexMatrix( &bundle->texMods[tm],
									 matrix );
			break;

		case TMOD_ROTATE:
			RB_CalcRotateTexMatrix( bundle->texMods[tm].rotateSpeed,
									matrix );
			break;

#ifdef WOLF
		case TMOD_SWAP:
			// s = t, t = 1 - s
			matrix[0] = 0.0f; matrix[2] = 1.0f; matrix[4] = 0.0f;
			matrix[1] = -1.0f; matrix[3] = 0.0f; matrix[5] = 1.0f;
			break;

#endif
		default:
			ri.Error( ERR_DROP, "ERROR: unknown texmod '%d' in shader '%s'", bundle->texMods[tm].type, tess.shader->name );
			break;
		}

		switch ( bundle->texMods[tm].type )
		{	
		case TMOD_TURBULENT:
			outMatrix[tm*2+0][0] = 1; outMatrix[tm*2+0][1] = 0; outMatrix[tm*2+0][2] = 0;
			outMatrix[tm*2+1][0] = 0; outMatrix[tm*2+1][1] = 1; outMatrix[tm*2+1][2] = 0;

			outMatrix[tm*2+0][3] = turb[0];
			outMatrix[tm*2+1][3] = turb[1];

			hasTurb = qtrue;
			break;

		case TMOD_NONE:
		case TMOD_ENTITY_TRANSLATE:
		case TMOD_SCROLL:
		case TMOD_SCALE:
		case TMOD_STRETCH:
		case TMOD_TRANSFORM:
		case TMOD_ROTATE:
		default:
			outMatrix[tm*2+0][0] = matrix[0]; outMatrix[tm*2+0][1] = matrix[2]; outMatrix[tm*2+0][2] = matrix[4];
			outMatrix[tm*2+1][0] = matrix[1]; outMatrix[tm*2+1][1] = matrix[3]; outMatrix[tm*2+1][2] = matrix[5];

			outMatrix[tm*2+0][3] = 0;
			outMatrix[tm*2+1][3] = 0;

			tmpmatrix[0] = matrix[0] * currentmatrix[0] + matrix[2] * currentmatrix[1];
			tmpmatrix[1] = matrix[1] * currentmatrix[0] + matrix[3] * currentmatrix[1];

			tmpmatrix[2] = matrix[0] * currentmatrix[2] + matrix[2] * currentmatrix[3];
			tmpmatrix[3] = matrix[1] * currentmatrix[2] + matrix[3] * currentmatrix[3];

			tmpmatrix[4] = matrix[0] * currentmatrix[4] + matrix[2] * currentmatrix[5] + matrix[4];
			tmpmatrix[5] = matrix[1] * currentmatrix[4] + matrix[3] * currentmatrix[5] + matrix[5];

			currentmatrix[0] = tmpmatrix[0];
			currentmatrix[1] = tmpmatrix[1];
			currentmatrix[2] = tmpmatrix[2];
			currentmatrix[3] = tmpmatrix[3];
			currentmatrix[4] = tmpmatrix[4];
			currentmatrix[5] = tmpmatrix[5];
			break;
		}
	}

	// if turb isn't used, only one matrix is needed
	if ( !hasTurb ) {
		tm = 0;

		outMatrix[tm*2+0][0] = currentmatrix[0]; outMatrix[tm*2+0][1] = currentmatrix[2]; outMatrix[tm*2+0][2] = currentmatrix[4];
		outMatrix[tm*2+1][0] = currentmatrix[1]; outMatrix[tm*2+1][1] = currentmatrix[3]; outMatrix[tm*2+1][2] = currentmatrix[5];

		outMatrix[tm*2+0][3] = 0;
		outMatrix[tm*2+1][3] = 0;
		tm++;
	}

	for ( ; tm < TR_MAX_TEXMODS ; tm++ ) {
		outMatrix[tm*2+0][0] = 1; outMatrix[tm*2+0][1] = 0; outMatrix[tm*2+0][2] = 0;
		outMatrix[tm*2+1][0] = 0; outMatrix[tm*2+1][1] = 1; outMatrix[tm*2+1][2] = 0;

		outMatrix[tm*2+0][3] = 0;
		outMatrix[tm*2+1][3] = 0;
	}
}


static void ComputeDeformValues(int *deformGen, vec5_t deformParams)
{
	// u_DeformGen
	*deformGen = DGEN_NONE;
	if(!ShaderRequiresCPUDeforms(tess.shader))
	{
		deformStage_t  *ds;

		// only support the first one
		ds = &tess.shader->deforms[0];

		switch (ds->deformation)
		{
			case DEFORM_WAVE:
				*deformGen = ds->deformationWave.func;

				deformParams[0] = ds->deformationWave.base;
				deformParams[1] = ds->deformationWave.amplitude;
				deformParams[2] = ds->deformationWave.phase;
				deformParams[3] = ds->deformationWave.frequency;
				deformParams[4] = ds->deformationSpread;
				break;

			case DEFORM_BULGE:
				*deformGen = DGEN_BULGE;

				deformParams[0] = 0;
				deformParams[1] = ds->bulgeHeight; // amplitude
				deformParams[2] = ds->bulgeWidth;  // phase
				deformParams[3] = ds->bulgeSpeed;  // frequency
				deformParams[4] = 0;
				break;

			default:
				break;
		}
	}
}


/*
===================
RB_DrawDlight

Adds dynamic light l, which is at origin, to the numIndexes from firstIndex
===================
*/
static void RB_DrawDlight( int l, const vec3_t origin, int deformGen, const vec5_t deformParams, int firstIndex, int numIndexes ) {
	const dlight_t	*dl = &backEnd.refdef.dlights[l];
	shaderProgram_t	*sp = &tr.dlightShader[deformGen == DGEN_NONE ? 0 : 1];
	vec4_t			vector;
#ifdef WOLF
	int				i;
#endif

	backEnd.pc.c_dlightDraws++;

	GLSL_BindProgram(sp);

	GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

	GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

	GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
	if (deformGen != DGEN_NONE)
	{
		GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
		GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
	}

	VectorCopy( dl->color, vector );
	vector[3] = 1.0f;
	GLSL_SetUniformVec4(sp, UNIFORM_COLOR, vector);

	VectorCopy( origin, vector );
	vector[3] = 1.0f / dl->radius;
	GLSL_SetUniformVec4(sp, UNIFORM_DLIGHTINFO, vector);

	// include GLS_DEPTHFUNC_EQUAL so alpha tested surfaces don't add light
	// where they aren't rendered
	GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 1);

	backEnd.pc.c_dlightVertexes += tess.numVertexes;

#ifdef WOLF
	if ( dl->dlshader ) {
		/* it is not just a light: a negative one, or of a flame */
		for ( i = 0 ; i < dl->dlshader->numUnfoggedPasses ; i++ ) {
			shaderStage_t *stage = dl->dlshader->stages[i];

			R_BindAnimatedImageToTMU( &stage->bundle[0], TB_COLORMAP );
			GL_State( GLS_ATEST_GT_0 | ( stage->stateBits & ~GLS_ATEST_BITS ) | GLS_DEPTHFUNC_EQUAL );
			R_DrawElements(numIndexes, firstIndex);
			backEnd.pc.c_totalIndexes += numIndexes;
			backEnd.pc.c_dlightIndexes += numIndexes;
		}
		return;
	}
	GL_BindToTMU( tr.dlightImage, TB_COLORMAP );
	GL_State( GLS_ATEST_GT_0 | GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );

	/* the same several times instead of several lights */
	for ( i = 0 ; i < dl->overdraw ; i++ ) {
		R_DrawElements(numIndexes, firstIndex);
		backEnd.pc.c_totalIndexes += numIndexes;
		backEnd.pc.c_dlightIndexes += numIndexes;
	}
#else
	GL_BindToTMU( tr.dlightImage, TB_COLORMAP );
	if ( dl->additive ) {
		GL_State( GLS_ATEST_GT_0 | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
	}
	else {
		GL_State( GLS_ATEST_GT_0 | GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
	}
#endif
	R_DrawElements(numIndexes, firstIndex);

	backEnd.pc.c_totalIndexes += numIndexes;
	backEnd.pc.c_dlightIndexes += numIndexes;
}

/*
===================
ProjectDlightTexture

Perform dynamic lighting with another rendering pass
===================
*/
static void ProjectDlightTexture( void ) {
	int		l;
	int deformGen;
	vec5_t deformParams;

#ifdef WOLF
	if ( !backEnd.refdef.num_dlights || ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) ) {
#else
	if ( !backEnd.refdef.num_dlights ) {
#endif
		return;
	}

	ComputeDeformValues(&deformGen, deformParams);

	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {
		if ( tess.dlightBits & ( 1 << l ) )
			RB_DrawDlight( l, backEnd.refdef.dlights[l].transformed, deformGen, deformParams, tess.firstIndex, tess.numIndexes );
	}
}

/*
===================
RB_AddDlightTriangles

Of the triangles of srf that were just added to the batch, keeps the ones that
its lights can reach
===================
*/
void RB_AddDlightTriangles( const srfBspSurface_t *srf, const unsigned int *indexes, int numIndexes ) {
	const srfVert_t	*verts = srf->verts;
	const unsigned int first = srf->worldFirstVert;
	vec3_t			mins[32], maxs[32];
	unsigned int	lights[32];
	int				numLights = 0;
	int				i, j, l;

	if ( !tess.dlightsListed )
		return;

	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {
		const dlight_t *dl = &backEnd.refdef.dlights[l];

		if ( !( srf->dlightBits & ( 1 << l ) ) )
			continue;
		for ( j = 0 ; j < 3 ; j++ ) {
			mins[numLights][j] = dl->origin[j] - dl->radius;
			maxs[numLights][j] = dl->origin[j] + dl->radius;
		}
#ifdef WOLF
		if ( dl->dlshader ) {
			/* whose image may go on past its edges */
			mins[numLights][0] = mins[numLights][1] = -1e30f;
			maxs[numLights][0] = maxs[numLights][1] = 1e30f;
		}
#endif
		lights[numLights++] = 1u << l;
	}

	if ( numDlightTriangles + numDlightTrianglesNow + numIndexes / 3 > MAX_DLIGHT_TRIANGLES
		|| numDlightIndexes + numIndexes * numLights > MAX_DLIGHT_INDEXES ) {
		/* no room: all of the batch gets its lights, as if it was not the world */
		tess.dlightsListed = qfalse;
		return;
	}

	for ( i = 0 ; i < numIndexes ; i += 3, indexes += 3 ) {
		const float		*a = verts[indexes[0] - first].xyz;
		const float		*b = verts[indexes[1] - first].xyz;
		const float		*c = verts[indexes[2] - first].xyz;
		unsigned int	bits = 0;

		for ( l = 0 ; l < numLights ; l++ ) {
			for ( j = 0 ; j < 3 ; j++ ) {
				if ( ( a[j] > maxs[l][j] && b[j] > maxs[l][j] && c[j] > maxs[l][j] )
					|| ( a[j] < mins[l][j] && b[j] < mins[l][j] && c[j] < mins[l][j] ) )
					break;
			}
			if ( j == 3 ) {
				bits |= lights[l];
				numDlightIndexes += 3;
			}
		}
		if ( bits ) {
			const int		n = srf->sharesPlane ? MAX_DLIGHT_TRIANGLES - ++numDlightTrianglesNow : numDlightTriangles++;
			unsigned int	*out = dlightTriangles[n];

			out[0] = indexes[0];
			out[1] = indexes[1];
			out[2] = indexes[2];
			dlightTriangleBits[n] = bits;
		}
	}
}

/* The lights on so many triangles of the arrays */
static void RB_DrawDlightTriangles( int first, int count ) {
	static unsigned int	indexes[SHADER_MAX_INDEXES];
	const vec5_t	deformParams = {0, 0, 0, 0, 0};
	int				l, i, n;

	if ( !count )
		return;
	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {
		const float	*origin = backEnd.refdef.dlights[l].origin;

		n = 0;
		for ( i = first ; i < first + count ; i++ ) {
			if ( !( dlightTriangleBits[i] & ( 1u << l ) ) )
				continue;
			if ( n + 3 > SHADER_MAX_INDEXES ) {
				RB_UpdateWorldVao( indexes, n );
				RB_DrawDlight( l, origin, DGEN_NONE, deformParams, 0, n );
				n = 0;
			}
			indexes[n++] = dlightTriangles[i][0];
			indexes[n++] = dlightTriangles[i][1];
			indexes[n++] = dlightTriangles[i][2];
		}
		if ( n ) {
			RB_UpdateWorldVao( indexes, n );
			RB_DrawDlight( l, origin, DGEN_NONE, deformParams, 0, n );
		}
	}
}

/*
===================
RB_ForgetWorldPasses
===================
*/
void RB_ForgetWorldPasses( void ) {
	numDlightTriangles = numDlightTrianglesDrawn = numDlightTrianglesNow = 0;
	numDlightIndexes = numDlightIndexesDrawn = 0;
	numFogRanges = 0;
}

static qboolean RB_WorldPassesWait( void ) {
	return numDlightTrianglesDrawn || numFogRanges;
}

/*
===================
RB_WorldPassesBefore

Whether what waits has to be drawn before this shader is: one that does not
hide what it covers has the light and the fog under it
===================
*/
qboolean RB_WorldPassesBefore( const shader_t *shader ) {
	if ( !RB_WorldPassesWait() )
		return qfalse;
	if ( shader->remappedShader )
		shader = shader->remappedShader;
	return shader->sort > SS_OPAQUE || !shader->stages[0]
		|| !( shader->stages[0]->stateBits & GLS_DEPTHMASK_TRUE );
}


static void ComputeShaderColors( shaderStage_t *pStage, vec4_t baseColor, vec4_t vertColor, int blend )
{
	qboolean isBlend = ((blend & GLS_SRCBLEND_BITS) == GLS_SRCBLEND_DST_COLOR)
		|| ((blend & GLS_SRCBLEND_BITS) == GLS_SRCBLEND_ONE_MINUS_DST_COLOR)
		|| ((blend & GLS_DSTBLEND_BITS) == GLS_DSTBLEND_SRC_COLOR)
		|| ((blend & GLS_DSTBLEND_BITS) == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR);

	qboolean is2DDraw = backEnd.currentEntity == &backEnd.entity2D;

	float overbright = (isBlend || is2DDraw) ? 1.0f : (float)(1 << tr.overbrightBits);

	fog_t *fog;

	baseColor[0] = 
	baseColor[1] =
	baseColor[2] =
	baseColor[3] = 1.0f;

	vertColor[0] =
	vertColor[1] =
	vertColor[2] =
	vertColor[3] = 0.0f;

	//
	// rgbGen
	//
	switch ( pStage->rgbGen )
	{
		case CGEN_EXACT_VERTEX:
		case CGEN_EXACT_VERTEX_LIT:
			baseColor[0] = 
			baseColor[1] =
			baseColor[2] = 
			baseColor[3] = 0.0f;

			vertColor[0] =
			vertColor[1] =
			vertColor[2] = overbright;
			vertColor[3] = 1.0f;
			break;
		case CGEN_CONST:
			baseColor[0] = pStage->constantColor[0] / 255.0f;
			baseColor[1] = pStage->constantColor[1] / 255.0f;
			baseColor[2] = pStage->constantColor[2] / 255.0f;
			baseColor[3] = pStage->constantColor[3] / 255.0f;
			break;
		case CGEN_VERTEX:
		case CGEN_VERTEX_LIT:
			baseColor[0] =
			baseColor[1] =
			baseColor[2] =
			baseColor[3] = 0.0f;

			vertColor[0] =
			vertColor[1] =
			vertColor[2] =
			vertColor[3] = 1.0f;
			break;
		case CGEN_ONE_MINUS_VERTEX:
			baseColor[0] = 
			baseColor[1] =
			baseColor[2] = 1.0f;

			vertColor[0] =
			vertColor[1] =
			vertColor[2] = -1.0f;
			break;
		case CGEN_FOG:
			fog = tr.world->fogs + tess.fogNum;

			baseColor[0] = ((unsigned char *)(&fog->colorInt))[0] / 255.0f;
			baseColor[1] = ((unsigned char *)(&fog->colorInt))[1] / 255.0f;
			baseColor[2] = ((unsigned char *)(&fog->colorInt))[2] / 255.0f;
			baseColor[3] = ((unsigned char *)(&fog->colorInt))[3] / 255.0f;
			break;
		case CGEN_WAVEFORM:
			baseColor[0] = 
			baseColor[1] = 
			baseColor[2] = RB_CalcWaveColorSingle( &pStage->rgbWave );
			break;
		case CGEN_ENTITY:
			if (backEnd.currentEntity)
			{
				baseColor[0] = ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[0] / 255.0f;
				baseColor[1] = ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[1] / 255.0f;
				baseColor[2] = ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[2] / 255.0f;
				baseColor[3] = ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
			}
			break;
		case CGEN_ONE_MINUS_ENTITY:
			if (backEnd.currentEntity)
			{
				baseColor[0] = 1.0f - ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[0] / 255.0f;
				baseColor[1] = 1.0f - ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[1] / 255.0f;
				baseColor[2] = 1.0f - ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[2] / 255.0f;
				baseColor[3] = 1.0f - ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
			}
			break;
		case CGEN_IDENTITY:
		case CGEN_LIGHTING_DIFFUSE:
			baseColor[0] =
			baseColor[1] =
			baseColor[2] = overbright;
			break;
		case CGEN_IDENTITY_LIGHTING:
		case CGEN_BAD:
			break;
	}

	//
	// alphaGen
	//
	switch ( pStage->alphaGen )
	{
		case AGEN_SKIP:
#ifdef WOLF
			// the world has no light of an entity's: renderergl1 has nothing
			// there, not black, and some shaders look right because of that
			if ( pStage->rgbGen == CGEN_LIGHTING_DIFFUSE && backEnd.currentEntity == &tr.worldEntity ) {
				baseColor[3] = 0.0f;
				vertColor[3] = 0.0f;
			}
#endif
			break;
		case AGEN_CONST:
			baseColor[3] = pStage->constantColor[3] / 255.0f;
			vertColor[3] = 0.0f;
			break;
		case AGEN_WAVEFORM:
			baseColor[3] = RB_CalcWaveAlphaSingle( &pStage->alphaWave );
			vertColor[3] = 0.0f;
			break;
		case AGEN_ENTITY:
			if (backEnd.currentEntity)
			{
				baseColor[3] = ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
			}
			vertColor[3] = 0.0f;
			break;
		case AGEN_ONE_MINUS_ENTITY:
			if (backEnd.currentEntity)
			{
				baseColor[3] = 1.0f - ((unsigned char *)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
			}
			vertColor[3] = 0.0f;
			break;
		case AGEN_VERTEX:
			baseColor[3] = 0.0f;
			vertColor[3] = 1.0f;
			break;
		case AGEN_ONE_MINUS_VERTEX:
			baseColor[3] = 1.0f;
			vertColor[3] = -1.0f;
			break;
#ifdef WOLF
		case AGEN_NORMALZFADE:
			// how much of it, by the normals, in the vertex program
			baseColor[3] = pStage->constantColor[3] / 255.0f;
			if ( pStage->zFadeBounds[0] == -1000 || pStage->zFadeBounds[1] == -1000 ) {
				baseColor[3] = backEnd.currentEntity->e.shaderRGBA[3] / 255.0f;
			} else if ( backEnd.currentEntity->e.hModel ) {
				baseColor[3] *= backEnd.currentEntity->e.shaderRGBA[3] / 255.0f;
			}
			vertColor[3] = 0.0f;
			break;
#endif
		case AGEN_IDENTITY:
		case AGEN_LIGHTING_SPECULAR:
		case AGEN_PORTAL:
			// Done entirely in vertex program
			baseColor[3] = 1.0f;
			vertColor[3] = 0.0f;
			break;
	}

	if ( backEnd.currentEntity && ( backEnd.currentEntity->stefFlags & STEF_RF_FORCE_ENT_ALPHA ) )
	{
		// Elite Force: whatever the shader says
		baseColor[3] = backEnd.currentEntity->e.shaderRGBA[3] / 255.0f;
		vertColor[3] = 0.0f;
	}

}


static void ComputeFogValues(vec4_t fogDistanceVector, vec4_t fogDepthVector, float *eyeT)
{
	// from RB_CalcFogTexCoords()
	fog_t  *fog;
	vec3_t  local;

	if (!tess.fogNum)
		return;

	fog = tr.world->fogs + tess.fogNum;

	VectorSubtract( backEnd.or.origin, backEnd.viewParms.or.origin, local );
	fogDistanceVector[0] = -backEnd.or.modelMatrix[2];
	fogDistanceVector[1] = -backEnd.or.modelMatrix[6];
	fogDistanceVector[2] = -backEnd.or.modelMatrix[10];
	fogDistanceVector[3] = DotProduct( local, backEnd.viewParms.or.axis[0] );

	// scale the fog vectors based on the fog's thickness
	VectorScale4(fogDistanceVector, fog->tcScale, fogDistanceVector);

	// rotate the gradient vector for this orientation
	if ( fog->hasSurface ) {
		fogDepthVector[0] = fog->surface[0] * backEnd.or.axis[0][0] + 
			fog->surface[1] * backEnd.or.axis[0][1] + fog->surface[2] * backEnd.or.axis[0][2];
		fogDepthVector[1] = fog->surface[0] * backEnd.or.axis[1][0] + 
			fog->surface[1] * backEnd.or.axis[1][1] + fog->surface[2] * backEnd.or.axis[1][2];
		fogDepthVector[2] = fog->surface[0] * backEnd.or.axis[2][0] + 
			fog->surface[1] * backEnd.or.axis[2][1] + fog->surface[2] * backEnd.or.axis[2][2];
		fogDepthVector[3] = -fog->surface[3] + DotProduct( backEnd.or.origin, fog->surface );

		*eyeT = DotProduct( backEnd.or.viewOrigin, fogDepthVector ) + fogDepthVector[3];
	} else {
		*eyeT = 1;	// non-surface fog always has eye inside
	}
}


#ifdef WOLF
/* which way fire goes up, as the entity has it, and how much of that a deform
 * goes: not so far if sideways, since it must be moving */
static void RB_SetFireRise( shaderProgram_t *sp ) {
	refEntity_t	*ent = &backEnd.currentEntity->e;
	vec4_t		up;

	if ( VectorCompare( ent->fireRiseDir, vec3_origin ) ) {
		VectorSet( ent->fireRiseDir, 0, 0, 1 );
	}
	if ( ent->hModel ) {	// world surfaces dont have an axis
		VectorRotate( ent->fireRiseDir, ent->axis, up );
	} else {
		VectorCopy( ent->fireRiseDir, up );
	}
	up[3] = 0.4f + 0.6f * fabs( ent->fireRiseDir[2] );
	GLSL_SetUniformVec4(sp, UNIFORM_FIRERISEDIR, up);
}


#endif
static void ComputeFogColorMask( shaderStage_t *pStage, vec4_t fogColorMask )
{
	switch(pStage->adjustColorsForFog)
	{
		case ACFF_MODULATE_RGB:
			fogColorMask[0] =
			fogColorMask[1] =
			fogColorMask[2] = 1.0f;
			fogColorMask[3] = 0.0f;
			break;
		case ACFF_MODULATE_ALPHA:
			fogColorMask[0] =
			fogColorMask[1] =
			fogColorMask[2] = 0.0f;
			fogColorMask[3] = 1.0f;
			break;
		case ACFF_MODULATE_RGBA:
			fogColorMask[0] =
			fogColorMask[1] =
			fogColorMask[2] =
			fogColorMask[3] = 1.0f;
			break;
		default:
			fogColorMask[0] =
			fogColorMask[1] =
			fogColorMask[2] =
			fogColorMask[3] = 0.0f;
			break;
	}
}


static void ForwardDlight( void ) {
	int		l;
	//vec3_t	origin;
	//float	scale;
	float	radius;

	int deformGen;
	vec5_t deformParams;
	
	vec4_t fogDistanceVector, fogDepthVector = {0, 0, 0, 0};
	float eyeT = 0;

	shaderCommands_t *input = &tess;
	shaderStage_t *pStage = tess.xstages[0];

	if ( !backEnd.refdef.num_dlights ) {
		return;
	}
	
	ComputeDeformValues(&deformGen, deformParams);

	ComputeFogValues(fogDistanceVector, fogDepthVector, &eyeT);

	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {
		dlight_t	*dl;
		shaderProgram_t *sp;
		vec4_t vector;
		vec4_t texMatrix[8];

		if ( !( tess.dlightBits & ( 1 << l ) ) ) {
			continue;	// this surface definitely doesn't have any of this light
		}

		dl = &backEnd.refdef.dlights[l];
		//VectorCopy( dl->transformed, origin );
		radius = dl->radius;
		//scale = 1.0f / radius;

		//if (pStage->glslShaderGroup == tr.lightallShader)
		{
			int index = pStage->glslShaderIndex;

			index &= ~LIGHTDEF_LIGHTTYPE_MASK;
			index |= LIGHTDEF_USE_LIGHT_VECTOR;

			sp = &tr.lightallShader[index];
		}

		backEnd.pc.c_lightallDraws++;

		GLSL_BindProgram(sp);

		GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);
		GLSL_SetUniformVec3(sp, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
		GLSL_SetUniformVec3(sp, UNIFORM_LOCALVIEWORIGIN, backEnd.or.viewOrigin);

		GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

		GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
		if (deformGen != DGEN_NONE)
		{
			GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
			GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
		}

		if ( input->fogNum ) {
			vec4_t fogColorMask;

			GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, fogDistanceVector);
			GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, fogDepthVector);
			GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, eyeT);

			ComputeFogColorMask(pStage, fogColorMask);

			GLSL_SetUniformVec4(sp, UNIFORM_FOGCOLORMASK, fogColorMask);
		}

		{
			vec4_t baseColor;
			vec4_t vertColor;

			ComputeShaderColors(pStage, baseColor, vertColor, GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE);

			GLSL_SetUniformVec4(sp, UNIFORM_BASECOLOR, baseColor);
			GLSL_SetUniformVec4(sp, UNIFORM_VERTCOLOR, vertColor);
		}

		if (pStage->alphaGen == AGEN_PORTAL)
		{
			GLSL_SetUniformFloat(sp, UNIFORM_PORTALRANGE, tess.shader->portalRange);
		}

		GLSL_SetUniformInt(sp, UNIFORM_COLORGEN, pStage->rgbGen);
		GLSL_SetUniformInt(sp, UNIFORM_ALPHAGEN, pStage->alphaGen);

		GLSL_SetUniformVec3(sp, UNIFORM_DIRECTEDLIGHT, dl->color);

		VectorSet(vector, 0, 0, 0);
		GLSL_SetUniformVec3(sp, UNIFORM_AMBIENTLIGHT, vector);

		VectorCopy(dl->origin, vector);
		vector[3] = 1.0f;
		GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vector);

		GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, radius);

		GLSL_SetUniformVec4(sp, UNIFORM_NORMALSCALE, pStage->normalScale);
		GLSL_SetUniformVec4(sp, UNIFORM_SPECULARSCALE, pStage->specularScale);
		
		// include GLS_DEPTHFUNC_EQUAL so alpha tested surfaces don't add light
		// where they aren't rendered
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
		GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

		GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, backEnd.or.transformMatrix);

		if (pStage->bundle[TB_DIFFUSEMAP].image[0])
			R_BindAnimatedImageToTMU( &pStage->bundle[TB_DIFFUSEMAP], TB_DIFFUSEMAP);

		// bind textures that are sampled and used in the glsl shader, and
		// bind whiteImage to textures that are sampled but zeroed in the glsl shader
		//
		// alternatives:
		//  - use the last bound texture
		//     -> costs more to sample a higher res texture then throw out the result
		//  - disable texture sampling in glsl shader with #ifdefs, as before
		//     -> increases the number of shaders that must be compiled
		//

		if (pStage->bundle[TB_NORMALMAP].image[0])
		{
			R_BindAnimatedImageToTMU( &pStage->bundle[TB_NORMALMAP], TB_NORMALMAP);
		}
		else if (r_normalMapping->integer)
			GL_BindToTMU( tr.whiteImage, TB_NORMALMAP );

		if (pStage->bundle[TB_SPECULARMAP].image[0])
		{
			R_BindAnimatedImageToTMU( &pStage->bundle[TB_SPECULARMAP], TB_SPECULARMAP);
		}
		else if (r_specularMapping->integer)
			GL_BindToTMU( tr.whiteImage, TB_SPECULARMAP );

		{
			vec4_t enableTextures;

			VectorSet4(enableTextures, 0.0f, 0.0f, 0.0f, 0.0f);
			GLSL_SetUniformVec4(sp, UNIFORM_ENABLETEXTURES, enableTextures);
		}

		if (r_dlightMode->integer >= 2)
			GL_BindToTMU(tr.shadowCubemaps[l], TB_SHADOWMAP);

		ComputeTexMods( pStage, TB_DIFFUSEMAP, texMatrix );
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX0, texMatrix[0]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX1, texMatrix[1]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX2, texMatrix[2]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX3, texMatrix[3]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX4, texMatrix[4]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX5, texMatrix[5]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX6, texMatrix[6]);
		GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX7, texMatrix[7]);

		GLSL_SetUniformInt(sp, UNIFORM_TCGEN0, pStage->bundle[0].tcGen);

		//
		// draw
		//

		R_DrawElements(input->numIndexes, input->firstIndex);

		backEnd.pc.c_totalIndexes += tess.numIndexes;
		backEnd.pc.c_dlightIndexes += tess.numIndexes;
		backEnd.pc.c_dlightVertexes += tess.numVertexes;
	}
}


static void ProjectPshadowVBOGLSL( void ) {
	int		l;
	vec3_t	origin;
	float	radius;

	int deformGen;
	vec5_t deformParams;

	shaderCommands_t *input = &tess;

	if ( !backEnd.refdef.num_pshadows ) {
		return;
	}
	
	ComputeDeformValues(&deformGen, deformParams);

	for ( l = 0 ; l < backEnd.refdef.num_pshadows ; l++ ) {
		pshadow_t	*ps;
		shaderProgram_t *sp;
		vec4_t vector;

		if ( !( tess.pshadowBits & ( 1 << l ) ) ) {
			continue;	// this surface definitely doesn't have any of this shadow
		}

		ps = &backEnd.refdef.pshadows[l];
		VectorCopy( ps->lightOrigin, origin );
		radius = ps->lightRadius;

		sp = &tr.pshadowShader;

		GLSL_BindProgram(sp);

		GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

		VectorCopy(origin, vector);
		vector[3] = 1.0f;
		GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vector);

		VectorScale(ps->lightViewAxis[0], 1.0f / ps->viewRadius, vector);
		GLSL_SetUniformVec3(sp, UNIFORM_LIGHTFORWARD, vector);

		VectorScale(ps->lightViewAxis[1], 1.0f / ps->viewRadius, vector);
		GLSL_SetUniformVec3(sp, UNIFORM_LIGHTRIGHT, vector);

		VectorScale(ps->lightViewAxis[2], 1.0f / ps->viewRadius, vector);
		GLSL_SetUniformVec3(sp, UNIFORM_LIGHTUP, vector);

		GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, radius);
	  
		// include GLS_DEPTHFUNC_EQUAL so alpha tested surfaces don't add light
		// where they aren't rendered
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
		GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

		GL_BindToTMU( tr.pshadowMaps[l], TB_DIFFUSEMAP );

		//
		// draw
		//

		R_DrawElements(input->numIndexes, input->firstIndex);

		backEnd.pc.c_totalIndexes += tess.numIndexes;
		//backEnd.pc.c_dlightIndexes += tess.numIndexes;
	}
}



/*
===================
RB_FogPass

Blends a fog texture on top of everything else
===================
*/
/* What a pass of fog is put on: so many indexes of the batch, or if there are
 * none all that waits for this one */
static void RB_DrawFogged( shaderProgram_t *sp, int firstIndex, int numIndexes, int fogNum, qboolean glFog ) {
	vao_t	*vao = tr.worldVao;
	int		first, i;

	if ( !numIndexes || tess.shader->fogPass == FP_EQUAL ) {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
	} else {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
	}
	GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

	if ( numIndexes ) {
		R_DrawElements( numIndexes, firstIndex );
		return;
	}
	first = vao->streamFirstIndex;
	vao->streamFirstIndex = 0;
	firstIndex = 0;
	for ( i = 0 ; i < numFogRanges ; i++ ) {
		if ( glFog ? !fogRanges[i].glFog : fogRanges[i].fogNum != fogNum )
			continue;
		/* one draw, as far as they follow each other in the buffer */
		if ( numIndexes && firstIndex + numIndexes != fogRanges[i].first ) {
			R_DrawElements( numIndexes, firstIndex );
			numIndexes = 0;
		}
		if ( !numIndexes )
			firstIndex = fogRanges[i].first;
		numIndexes += fogRanges[i].count;
	}
	if ( numIndexes )
		R_DrawElements( numIndexes, firstIndex );
	vao->streamFirstIndex = first;
}

static void RB_FogPass( int fogNum, int firstIndex, int numIndexes ) {
	fog_t		*fog;
	vec4_t  color;
	vec4_t	fogDistanceVector, fogDepthVector = {0, 0, 0, 0};
	float	eyeT = 0;
	shaderProgram_t *sp;

	int deformGen;
	vec5_t deformParams;

	if ( numIndexes )
		ComputeDeformValues(&deformGen, deformParams);
	else
		deformGen = DGEN_NONE;

	{
		int index = 0;

		if (deformGen != DGEN_NONE)
			index |= FOGDEF_USE_DEFORM_VERTEXES;

		if (glState.vertexAnimation)
			index |= FOGDEF_USE_VERTEX_ANIMATION;
		else if (glState.boneAnimation)
			index |= FOGDEF_USE_BONE_ANIMATION;
		
		sp = &tr.fogShader[index];
	}

	backEnd.pc.c_fogDraws++;

	GLSL_BindProgram(sp);

	fog = tr.world->fogs + fogNum;

	GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

	GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

	if (glState.boneAnimation)
	{
		GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
	}
	
	GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
	if (deformGen != DGEN_NONE)
	{
		GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
		GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
	}

	color[0] = ((unsigned char *)(&fog->colorInt))[0] / 255.0f;
	color[1] = ((unsigned char *)(&fog->colorInt))[1] / 255.0f;
	color[2] = ((unsigned char *)(&fog->colorInt))[2] / 255.0f;
	color[3] = ((unsigned char *)(&fog->colorInt))[3] / 255.0f;
	GLSL_SetUniformVec4(sp, UNIFORM_COLOR, color);

	{
		const int batchFogNum = tess.fogNum;

		tess.fogNum = fogNum;
		ComputeFogValues(fogDistanceVector, fogDepthVector, &eyeT);
		tess.fogNum = batchFogNum;
	}

	GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, fogDistanceVector);
	GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, fogDepthVector);
	GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, eyeT);
#ifdef WOLF
	RB_GlFogUniforms( sp, qfalse );
#endif
	RB_DrawFogged( sp, firstIndex, numIndexes, fogNum, qfalse );
}

#ifdef WOLF


/*
===================
RB_GlFogPass

The same for the fog that is everywhere: tr_glfog.c
===================
*/
static void RB_GlFogPass( int firstIndex, int numIndexes ) {
	vec4_t  color;
	const vec4_t none = { 0, 0, 0, 0 };
	shaderProgram_t *sp;

	int deformGen;
	vec5_t deformParams;

	if ( numIndexes )
		ComputeDeformValues(&deformGen, deformParams);
	else
		deformGen = DGEN_NONE;

	{
		int index = 0;

		if (deformGen != DGEN_NONE)
			index |= FOGDEF_USE_DEFORM_VERTEXES;

		if (glState.vertexAnimation)
			index |= FOGDEF_USE_VERTEX_ANIMATION;
		else if (glState.boneAnimation)
			index |= FOGDEF_USE_BONE_ANIMATION;
		
		sp = &tr.fogShader[index];
	}

	backEnd.pc.c_fogDraws++;

	GLSL_BindProgram(sp);

	GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

	GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

	if (glState.boneAnimation)
	{
		GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
	}
	
	GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
	if (deformGen != DGEN_NONE)
	{
		GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
		GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
	}

	RB_GlFogColor( color );
	GLSL_SetUniformVec4(sp, UNIFORM_COLOR, color);

	/* nothing of a volume's */
	GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, none);
	GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, none);
	GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, 1.0f);
	RB_GlFogUniforms( sp, qtrue );
	RB_DrawFogged( sp, firstIndex, numIndexes, 0, qtrue );
}
#endif


/*
===================
RB_DrawWorldPasses

What waits, but for that of the batch that is on its way. depthHack: what was
drawn last was in the front part of the depth range
===================
*/
void RB_DrawWorldPasses( qboolean depthHack ) {
	mat4_t			projection, modelview;
	orientationr_t	or;
	qboolean		glFog = qfalse;
	int				i, j;

	if ( !RB_WorldPassesWait() )
		return;

	or = backEnd.or;
	Mat4Copy( glState.projection, projection );
	Mat4Copy( glState.modelview, modelview );
	backEnd.or = backEnd.viewParms.world;
	GL_SetProjectionMatrix( backEnd.viewParms.projectionMatrix );
	GL_SetModelviewMatrix( backEnd.or.modelMatrix );
	if ( depthHack )
		qglDepthRange( 0, 1 );
	GL_Cull( backEnd.viewParms.isMirror ? CT_BACK_SIDED : CT_FRONT_SIDED );
	R_BindVao( tr.worldVao );

	RB_DrawDlightTriangles( 0, numDlightTrianglesDrawn );
	for ( i = 0 ; i < numFogRanges ; i++ ) {
		glFog |= fogRanges[i].glFog;
		for ( j = 0 ; j < i && fogRanges[j].fogNum != fogRanges[i].fogNum ; j++ )
			;
		if ( fogRanges[i].fogNum && j == i )
			RB_FogPass( fogRanges[i].fogNum, 0, 0 );
	}
#ifdef WOLF
	if ( glFog )
		RB_GlFogPass( 0, 0 );
#endif
	numFogRanges = 0;

	/* those of the batch are the first now */
	for ( i = 0 ; i < numDlightTriangles - numDlightTrianglesDrawn ; i++ ) {
		VectorCopy( dlightTriangles[numDlightTrianglesDrawn + i], dlightTriangles[i] );
		dlightTriangleBits[i] = dlightTriangleBits[numDlightTrianglesDrawn + i];
	}
	numDlightTriangles = i;
	numDlightTrianglesDrawn = 0;
	numDlightIndexes -= numDlightIndexesDrawn;
	numDlightIndexesDrawn = 0;

	if ( depthHack )
		qglDepthRange( 0, 0.3 );
	backEnd.or = or;
	GL_SetProjectionMatrix( projection );
	GL_SetModelviewMatrix( modelview );
}

/* The indexes of a batch of the world. What waits is drawn while the ones that
 * it needs are still in the buffer, and there is room for those of the lights. */
static void RB_SendWorldBatch( void ) {
	const vao_t	*vao = tr.worldVao;

	Com_Memcpy( tess.worldIndexes + tess.numIndexes - tess.numSharedIndexes, tess.sharedIndexes,
		tess.numSharedIndexes * sizeof( tess.sharedIndexes[0] ) );
	if ( numFogRanges && vao->indexesUsed + ( tess.numIndexes + numDlightIndexes ) * (int)glRefConfig.worldIndexSize > vao->indexesSize )
		RB_DrawWorldPasses( qfalse );
	RB_UpdateWorldVao( tess.worldIndexes, tess.numIndexes );
}

/*
===================
RB_WorldBatchPasses

The lights and the fog of a batch of the world that has just been drawn: puts
down what can wait, and draws the rest
===================
*/
static void RB_WorldBatchPasses( void ) {
	const qboolean	inVolume = RB_InFogVolume( tess.shader, tess.fogNum );
	const qboolean	glFog = RB_InGlFog( tess.shader );
	const qboolean	fog = inVolume || glFog;
	const qboolean	wait = tess.passesWait && !( fog && numFogRanges == MAX_FOG_RANGES );
	const int		numWait = wait ? tess.numIndexes - tess.numSharedIndexes : 0;
	vao_t			*vao = tr.worldVao;

	if ( tess.dlightsListed ) {
		const int firstIndex = vao->streamFirstIndex, used = vao->indexesUsed;

		if ( !wait )
			RB_DrawDlightTriangles( numDlightTrianglesDrawn, numDlightTriangles - numDlightTrianglesDrawn );
		else {
			numDlightTrianglesDrawn = numDlightTriangles;
			numDlightIndexesDrawn = numDlightIndexes;
		}
		RB_DrawDlightTriangles( MAX_DLIGHT_TRIANGLES - numDlightTrianglesNow, numDlightTrianglesNow );
		if ( vao->indexesUsed != used ) {
			/* the batch's own again, for the passes that follow */
			if ( glRefConfig.mapBufferRange && vao->indexesUsed > used )
				vao->streamFirstIndex = firstIndex;
			else
				RB_UpdateWorldVao( tess.worldIndexes, tess.numIndexes );
		}
	}

	if ( !fog )
		return;
	if ( numWait ) {
		const int	fogNum = inVolume ? tess.fogNum : 0;
		const int	last = numFogRanges - 1;

		if ( numFogRanges && fogRanges[last].first + fogRanges[last].count == vao->streamFirstIndex
			&& fogRanges[last].fogNum == fogNum && fogRanges[last].glFog == glFog )
			fogRanges[last].count += numWait;
		else {
			fogRanges[numFogRanges].first = vao->streamFirstIndex;
			fogRanges[numFogRanges].count = numWait;
			fogRanges[numFogRanges].fogNum = fogNum;
			fogRanges[numFogRanges++].glFog = glFog;
		}
	}
	if ( numWait < tess.numIndexes ) {
		if ( inVolume )
			RB_FogPass( tess.fogNum, numWait, tess.numIndexes - numWait );
#ifdef WOLF
		if ( glFog )
			RB_GlFogPass( numWait, tess.numIndexes - numWait );
#endif
	}
}


static unsigned int RB_CalcShaderVertexAttribs( shaderCommands_t *input )
{
	unsigned int vertexAttribs = input->shader->vertexAttribs;

	if ( input->spritesBaked )
		vertexAttribs |= ATTR_COLOR;

	if(glState.vertexAnimation)
	{
		vertexAttribs |= ATTR_POSITION2;
		if (vertexAttribs & ATTR_NORMAL)
		{
			vertexAttribs |= ATTR_NORMAL2;
			vertexAttribs |= ATTR_TANGENT2;
		}
	}

	return vertexAttribs;
}

/* The colours of baked sprites are the stage's, but for the overbright bits of
 * these two, which a normalized vertex attribute has no room for. */
static qboolean RB_StageOverbright( const shaderStage_t *pStage )
{
	return pStage->rgbGen == CGEN_IDENTITY || pStage->rgbGen == CGEN_EXACT_VERTEX;
}

/*
===============
RB_SpritesMergable

Whether a's sprite and b's can be in one batch of this shader
===============
*/
qboolean RB_SpritesMergable( const shader_t *shader, const trRefEntity_t *a, const trRefEntity_t *b )
{
	if ( !shader->spriteBake || a->e.reType != RT_SPRITE || b->e.reType != RT_SPRITE || a->mirrored != b->mirrored ||
		( ( a->e.renderfx ^ b->e.renderfx ) & ( RF_DEPTHHACK | RF_CROSSHAIR ) ) ||
		( ( a->stefFlags | b->stefFlags ) & STEF_RF_FORCE_ENT_ALPHA ) )
		return qfalse;
#ifdef WOLF
	return !a->e.fadeStartTime && !b->e.fadeStartTime;
#else
	return qtrue;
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
void RB_BakeSprite( void )
{
	shaderStage_t *pStage = tess.xstages[0];
	const int first = tess.numVertexes - 4;
	vec4_t baseColor, vertColor, texMatrix[8];
	float scale;
	int i, j;

	ComputeShaderColors( pStage, baseColor, vertColor, pStage->stateBits );
	if ( RB_StageOverbright( pStage ) )
	{
		scale = 1.0f / MAX( MAX( baseColor[0], vertColor[0] ), 1.0f );
		VectorScale( baseColor, scale, baseColor );
		VectorScale( vertColor, scale, vertColor );
	}
	if ( pStage->bundle[0].numTexMods )
		ComputeTexMods( pStage, TB_DIFFUSEMAP, texMatrix );

	for ( i = first; i < first + 4; i++ )
	{
		vec4_t color;

		for ( j = 0; j < 4; j++ )
		{
			color[j] = baseColor[j] + vertColor[j] * ( tess.color[i][j] / 65535.0f );
			color[j] = Com_Clamp( 0.0f, 1.0f, color[j] );
		}
		R_VaoPackColor( tess.color[i], color );

		if ( pStage->bundle[0].numTexMods )
		{
			const float s = tess.texCoords[i][0], t = tess.texCoords[i][1];

			tess.texCoords[i][0] = s * texMatrix[0][0] + t * texMatrix[0][1] + texMatrix[0][2];
			tess.texCoords[i][1] = s * texMatrix[1][0] + t * texMatrix[1][1] + texMatrix[1][2];
		}
	}
	tess.spritesBaked = qtrue;
}

static void RB_IterateStagesGeneric( shaderCommands_t *input )
{
	int stage;
	shaderStage_t bakedStage;
	
#ifdef WOLF
	vec4_t fogDistanceVector = {0, 0, 0, 0}, fogDepthVector = {0, 0, 0, 0};
	float eyeT = 1.0f;
	float fade = 1.0f;
#else
	vec4_t fogDistanceVector, fogDepthVector = {0, 0, 0, 0};
	float eyeT = 0;
#endif

	int deformGen;
	vec5_t deformParams;

	qboolean renderToCubemap = tr.renderCubeFbo && glState.currentFBO == tr.renderCubeFbo;

#ifdef WOLF
	if ( backEnd.currentEntity && backEnd.currentEntity->e.fadeStartTime
		&& tr.refdef.time >= backEnd.currentEntity->e.fadeStartTime ) {
		const refEntity_t *ent = &backEnd.currentEntity->e;

		if ( ent->fadeEndTime <= tr.refdef.time )
			return;		// nothing is left of it
		fade = (float)( ent->fadeEndTime - tr.refdef.time ) / ( ent->fadeEndTime - ent->fadeStartTime );
	}

#endif
	ComputeDeformValues(&deformGen, deformParams);

	ComputeFogValues(fogDistanceVector, fogDepthVector, &eyeT);

	for ( stage = 0; stage < MAX_SHADER_STAGES; stage++ )
	{
		shaderStage_t *pStage = input->xstages[stage];
		shaderProgram_t *sp;
		vec4_t texMatrix[8];

		if ( !pStage )
		{
			break;
		}
		if ( input->spritesBaked )
		{
			/* the vertexes have it all, but what fog does to it */
			bakedStage = *pStage;
			bakedStage.rgbGen = RB_StageOverbright( pStage ) ? CGEN_EXACT_VERTEX : CGEN_VERTEX;
			bakedStage.alphaGen = AGEN_SKIP;
			bakedStage.bundle[0].numTexMods = 0;
			pStage = &bakedStage;
		}

		if (backEnd.depthFill)
		{
#ifdef WOLF
			/* what is fading away hides nothing */
			if ( backEnd.currentEntity && backEnd.currentEntity->e.fadeStartTime
				&& tr.refdef.time >= backEnd.currentEntity->e.fadeStartTime )
				return;

#endif
			if (pStage->glslShaderGroup == tr.lightallShader)
			{
				int index = 0;

				if (backEnd.currentEntity && backEnd.currentEntity != &tr.worldEntity)
				{
					if (glState.boneAnimation)
					{
						index |= LIGHTDEF_ENTITY_BONE_ANIMATION;
					}
					else
					{
						index |= LIGHTDEF_ENTITY_VERTEX_ANIMATION;
					}
				}

				if (pStage->stateBits & GLS_ATEST_BITS)
				{
					index |= LIGHTDEF_USE_TCGEN_AND_TCMOD;
				}

				sp = &pStage->glslShaderGroup[index];
			}
			else
			{
				int shaderAttribs = 0;

				if (tess.shader->numDeforms && !ShaderRequiresCPUDeforms(tess.shader))
				{
					shaderAttribs |= GENERICDEF_USE_DEFORM_VERTEXES;
				}

				if (glState.vertexAnimation)
				{
					shaderAttribs |= GENERICDEF_USE_VERTEX_ANIMATION;
				}
				else if (glState.boneAnimation)
				{
					shaderAttribs |= GENERICDEF_USE_BONE_ANIMATION;
				}

				if (pStage->stateBits & GLS_ATEST_BITS)
				{
					shaderAttribs |= GENERICDEF_USE_TCGEN_AND_TCMOD;
				}

				sp = &tr.genericShader[shaderAttribs];
			}
		}
		else if (pStage->glslShaderGroup == tr.lightallShader)
		{
			int index = pStage->glslShaderIndex;

			if (backEnd.currentEntity && backEnd.currentEntity != &tr.worldEntity)
			{
				if (glState.boneAnimation)
				{
					index |= LIGHTDEF_ENTITY_BONE_ANIMATION;
				}
				else
				{
					index |= LIGHTDEF_ENTITY_VERTEX_ANIMATION;
				}
			}

			if (r_sunlightMode->integer && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && (index & LIGHTDEF_LIGHTTYPE_MASK))
			{
				index |= LIGHTDEF_USE_SHADOWMAP;
			}

			if (r_lightmap->integer && ((index & LIGHTDEF_LIGHTTYPE_MASK) == LIGHTDEF_USE_LIGHTMAP))
			{
				index = LIGHTDEF_USE_TCGEN_AND_TCMOD;
			}

			sp = &pStage->glslShaderGroup[index];

			backEnd.pc.c_lightallDraws++;
		}
		else
		{
			sp = GLSL_GetGenericShaderProgram(pStage);

			backEnd.pc.c_genericDraws++;
		}

		sp = GLSL_SolidProgram(sp, pStage->stateBits);
		GLSL_BindProgram(sp);

		GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);
		GLSL_SetUniformVec3(sp, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
		GLSL_SetUniformVec3(sp, UNIFORM_LOCALVIEWORIGIN, backEnd.or.viewOrigin);

		GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

		if (glState.boneAnimation)
		{
			GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
		}
		
		GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
		if (deformGen != DGEN_NONE)
		{
			GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
			GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
		}

#ifdef WOLF
		if ( input->shader->numDeforms || pStage->alphaGen == AGEN_NORMALZFADE ) {
			RB_SetFireRise( sp );
		}

		if ( input->fogNum || input->glFogged ) {
#else
		if ( input->fogNum ) {
#endif
			GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, fogDistanceVector);
			GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, fogDepthVector);
			GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, eyeT);
#ifdef WOLF
			RB_GlFogUniforms( sp, RB_GlFogOnStage( pStage ) );
#endif
		}

		if ( backEnd.currentEntity && ( backEnd.currentEntity->stefFlags & STEF_RF_FORCE_ENT_ALPHA )
			&& backEnd.currentEntity->e.shaderRGBA[3] < 0xff && !( pStage->stateBits & GLS_ATEST_BITS ) )
		{
			GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
		}
		else
		{
			GL_State( pStage->stateBits );
		}
		if ((pStage->stateBits & GLS_ATEST_BITS) == GLS_ATEST_GT_0)
		{
			GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 1);
		}
		else if ((pStage->stateBits & GLS_ATEST_BITS) == GLS_ATEST_LT_80)
		{
			GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 2);
		}
		else if ((pStage->stateBits & GLS_ATEST_BITS) == GLS_ATEST_GE_80)
		{
			GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 3);
		}
		else
		{
			GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);
		}


		{
			vec4_t baseColor;
			vec4_t vertColor;

			ComputeShaderColors(pStage, baseColor, vertColor, pStage->stateBits);
#ifdef WOLF
			if ( fade < 1.0f ) {
				VectorScale4( baseColor, fade, baseColor );
				VectorScale4( vertColor, fade, vertColor );
				GL_State( ( pStage->stateBits & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_DEPTHMASK_TRUE ) )
					| GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
				GL_Cull( CT_FRONT_SIDED );
			}
#endif

			GLSL_SetUniformVec4(sp, UNIFORM_BASECOLOR, baseColor);
			GLSL_SetUniformVec4(sp, UNIFORM_VERTCOLOR, vertColor);
		}

		if (pStage->rgbGen == CGEN_LIGHTING_DIFFUSE)
		{
			vec4_t vec;

			VectorScale(backEnd.currentEntity->ambientLight, 1.0f / 255.0f, vec);
			GLSL_SetUniformVec3(sp, UNIFORM_AMBIENTLIGHT, vec);

			VectorScale(backEnd.currentEntity->directedLight, 1.0f / 255.0f, vec);
			GLSL_SetUniformVec3(sp, UNIFORM_DIRECTEDLIGHT, vec);
			
			VectorCopy(backEnd.currentEntity->lightDir, vec);
			vec[3] = 0.0f;
			GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vec);
			GLSL_SetUniformVec3(sp, UNIFORM_MODELLIGHTDIR, backEnd.currentEntity->modelLightDir);

			GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, 0.0f);
		}

		if (pStage->alphaGen == AGEN_PORTAL)
		{
			GLSL_SetUniformFloat(sp, UNIFORM_PORTALRANGE, tess.shader->portalRange);
		}
#ifdef WOLF
		else if (pStage->alphaGen == AGEN_NORMALZFADE)
		{
			/* -1000: from the entity, for a zombie as it fades */
			GLSL_SetUniformFloat(sp, UNIFORM_ZFADELOWEST, pStage->zFadeBounds[1] == -1000 ? -1000 : pStage->zFadeBounds[0]);
			GLSL_SetUniformFloat(sp, UNIFORM_ZFADEHIGHEST, pStage->zFadeBounds[1]);
		}
#endif

		GLSL_SetUniformInt(sp, UNIFORM_COLORGEN, pStage->rgbGen);
		GLSL_SetUniformInt(sp, UNIFORM_ALPHAGEN, pStage->alphaGen);

#ifdef WOLF
		if ( input->fogNum || input->glFogged )
#else
		if ( input->fogNum )
#endif
		{
			vec4_t fogColorMask;

			ComputeFogColorMask(pStage, fogColorMask);

			GLSL_SetUniformVec4(sp, UNIFORM_FOGCOLORMASK, fogColorMask);
		}

		if (r_lightmap->integer)
		{
			vec4_t st[2];
			VectorSet4(st[0], 1.0f, 0.0f, 0.0f, 0.0f);
			VectorSet4(st[1], 0.0f, 1.0f, 0.0f, 0.0f);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX0, st[0]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX1, st[1]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX2, st[0]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX3, st[1]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX4, st[0]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX5, st[1]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX6, st[0]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX7, st[1]);

			GLSL_SetUniformInt(sp, UNIFORM_TCGEN0, TCGEN_LIGHTMAP);
		}
		else
		{
			ComputeTexMods(pStage, TB_DIFFUSEMAP, texMatrix);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX0, texMatrix[0]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX1, texMatrix[1]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX2, texMatrix[2]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX3, texMatrix[3]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX4, texMatrix[4]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX5, texMatrix[5]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX6, texMatrix[6]);
			GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX7, texMatrix[7]);

			GLSL_SetUniformInt(sp, UNIFORM_TCGEN0, pStage->bundle[0].tcGen);
			if (pStage->bundle[0].tcGen == TCGEN_VECTOR)
			{
				vec3_t vec;

				VectorCopy(pStage->bundle[0].tcGenVectors[0], vec);
				GLSL_SetUniformVec3(sp, UNIFORM_TCGEN0VECTOR0, vec);
				VectorCopy(pStage->bundle[0].tcGenVectors[1], vec);
				GLSL_SetUniformVec3(sp, UNIFORM_TCGEN0VECTOR1, vec);
			}
#ifdef WOLF
			else if (pStage->bundle[0].tcGen == TCGEN_FIRERISEENV_MAPPED)
			{
				vec3_t vec;

				VectorNegate(backEnd.currentEntity->e.fireRiseDir, vec);
				VectorNormalize(vec);
				GLSL_SetUniformVec3(sp, UNIFORM_TCGEN0VECTOR0, vec);
			}
#endif
		}

		GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, backEnd.or.transformMatrix);

		GLSL_SetUniformVec4(sp, UNIFORM_NORMALSCALE, pStage->normalScale);

		{
			vec4_t specularScale;
			Vector4Copy(pStage->specularScale, specularScale);

			if (renderToCubemap)
			{
				// force specular to nonmetal if rendering cubemaps
				if (r_pbr->integer)
					specularScale[1] = 0.0f;
			}

			GLSL_SetUniformVec4(sp, UNIFORM_SPECULARSCALE, specularScale);
		}

		//GLSL_SetUniformFloat(sp, UNIFORM_MAPLIGHTSCALE, backEnd.refdef.mapLightScale);

		//
		// do multitexture
		//
		if ( backEnd.depthFill )
		{
			if (!(pStage->stateBits & GLS_ATEST_BITS))
				GL_BindToTMU( tr.whiteImage, TB_COLORMAP );
			else if ( pStage->bundle[TB_COLORMAP].image[0] != 0 )
				R_BindAnimatedImageToTMU( &pStage->bundle[TB_COLORMAP], TB_COLORMAP );
		}
		else if ( pStage->glslShaderGroup == tr.lightallShader )
		{
			int i;
			vec4_t enableTextures;

			if (r_sunlightMode->integer && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK))
			{
				// FIXME: screenShadowImage is NULL if no framebuffers
				if (tr.screenShadowImage)
					GL_BindToTMU(tr.screenShadowImage, TB_SHADOWMAP);
				GLSL_SetUniformVec3(sp, UNIFORM_PRIMARYLIGHTAMBIENT, backEnd.refdef.sunAmbCol);
				if (r_pbr->integer)
				{
					vec3_t color;

					color[0] = backEnd.refdef.sunCol[0] * backEnd.refdef.sunCol[0];
					color[1] = backEnd.refdef.sunCol[1] * backEnd.refdef.sunCol[1];
					color[2] = backEnd.refdef.sunCol[2] * backEnd.refdef.sunCol[2];
					GLSL_SetUniformVec3(sp, UNIFORM_PRIMARYLIGHTCOLOR, color);
				}
				else
				{
					GLSL_SetUniformVec3(sp, UNIFORM_PRIMARYLIGHTCOLOR, backEnd.refdef.sunCol);
				}
				GLSL_SetUniformVec4(sp, UNIFORM_PRIMARYLIGHTORIGIN,  backEnd.refdef.sunDir);
			}

			VectorSet4(enableTextures, 0, 0, 0, 0);
			if ((r_lightmap->integer == 1 || r_lightmap->integer == 2) && pStage->bundle[TB_LIGHTMAP].image[0])
			{
				for (i = 0; i < NUM_TEXTURE_BUNDLES; i++)
				{
					if (i == TB_COLORMAP)
						R_BindAnimatedImageToTMU( &pStage->bundle[TB_LIGHTMAP], i);
					else
						GL_BindToTMU( tr.whiteImage, i );
				}
			}
			else if (r_lightmap->integer == 3 && pStage->bundle[TB_DELUXEMAP].image[0])
			{
				for (i = 0; i < NUM_TEXTURE_BUNDLES; i++)
				{
					if (i == TB_COLORMAP)
						R_BindAnimatedImageToTMU( &pStage->bundle[TB_DELUXEMAP], i);
					else
						GL_BindToTMU( tr.whiteImage, i );
				}
			}
			else
			{
				qboolean light = (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) != 0;
				qboolean fastLight = !(r_normalMapping->integer || r_specularMapping->integer);

				if (pStage->bundle[TB_DIFFUSEMAP].image[0])
					R_BindAnimatedImageToTMU( &pStage->bundle[TB_DIFFUSEMAP], TB_DIFFUSEMAP);

				if (pStage->bundle[TB_LIGHTMAP].image[0])
					R_BindAnimatedImageToTMU( &pStage->bundle[TB_LIGHTMAP], TB_LIGHTMAP);

				// bind textures that are sampled and used in the glsl shader, and
				// bind whiteImage to textures that are sampled but zeroed in the glsl shader
				//
				// alternatives:
				//  - use the last bound texture
				//     -> costs more to sample a higher res texture then throw out the result
				//  - disable texture sampling in glsl shader with #ifdefs, as before
				//     -> increases the number of shaders that must be compiled
				//
				if (light && !fastLight)
				{
					if (pStage->bundle[TB_NORMALMAP].image[0])
					{
						R_BindAnimatedImageToTMU( &pStage->bundle[TB_NORMALMAP], TB_NORMALMAP);
						enableTextures[0] = 1.0f;
					}
					else if (r_normalMapping->integer)
						GL_BindToTMU( tr.whiteImage, TB_NORMALMAP );

					if (pStage->bundle[TB_DELUXEMAP].image[0])
					{
						R_BindAnimatedImageToTMU( &pStage->bundle[TB_DELUXEMAP], TB_DELUXEMAP);
						enableTextures[1] = 1.0f;
					}
					else if (r_deluxeMapping->integer)
						GL_BindToTMU( tr.whiteImage, TB_DELUXEMAP );

					if (pStage->bundle[TB_SPECULARMAP].image[0])
					{
						R_BindAnimatedImageToTMU( &pStage->bundle[TB_SPECULARMAP], TB_SPECULARMAP);
						enableTextures[2] = 1.0f;
					}
					else if (r_specularMapping->integer)
						GL_BindToTMU( tr.whiteImage, TB_SPECULARMAP );
				}

				enableTextures[3] = (r_cubeMapping->integer && !(tr.viewParms.flags & VPF_NOCUBEMAPS) && input->cubemapIndex) ? 1.0f : 0.0f;
			}

			GLSL_SetUniformVec4(sp, UNIFORM_ENABLETEXTURES, enableTextures);
		}
		else if ( pStage->bundle[1].image[0] != 0 )
		{
			R_BindAnimatedImageToTMU( &pStage->bundle[0], 0 );
			R_BindAnimatedImageToTMU( &pStage->bundle[1], 1 );
		}
		else 
		{
			//
			// set state
			//
			R_BindAnimatedImageToTMU( &pStage->bundle[0], 0 );
		}

		//
		// testing cube map
		//
		if (!(tr.viewParms.flags & VPF_NOCUBEMAPS) && input->cubemapIndex && r_cubeMapping->integer)
		{
			vec4_t vec;
			cubemap_t *cubemap = &tr.cubemaps[input->cubemapIndex - 1];

			// FIXME: cubemap image could be NULL if cubemap isn't renderer or loaded
			if (cubemap->image)
				GL_BindToTMU( cubemap->image, TB_CUBEMAP);

			VectorSubtract(cubemap->origin, backEnd.viewParms.or.origin, vec);
			vec[3] = 1.0f;

			VectorScale4(vec, 1.0f / cubemap->parallaxRadius, vec);

			GLSL_SetUniformVec4(sp, UNIFORM_CUBEMAPINFO, vec);
		}

		//
		// draw
		//
		R_DrawElements(input->numIndexes, input->firstIndex);

		// allow skipping out to show just lightmaps during development
		if ( r_lightmap->integer && ( pStage->bundle[0].isLightmap || pStage->bundle[1].isLightmap ) )
		{
			break;
		}

		if (backEnd.depthFill)
			break;
	}
}


static void RB_RenderShadowmap( shaderCommands_t *input )
{
	int deformGen;
	vec5_t deformParams;

	ComputeDeformValues(&deformGen, deformParams);

	{
		shaderProgram_t *sp = &tr.shadowmapShader[0];

		if (glState.vertexAnimation)
		{
			sp = &tr.shadowmapShader[SHADOWMAPDEF_USE_VERTEX_ANIMATION];
		}
		else if (glState.boneAnimation)
		{
			sp = &tr.shadowmapShader[SHADOWMAPDEF_USE_BONE_ANIMATION];
		}

		vec4_t vector;

		GLSL_BindProgram(sp);

		GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

		GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, backEnd.or.transformMatrix);

		GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

		if (glState.boneAnimation)
		{
			GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
		}

		GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
		if (deformGen != DGEN_NONE)
		{
			GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
			GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
		}

		VectorCopy(backEnd.viewParms.or.origin, vector);
		vector[3] = 1.0f;
		GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vector);
		GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, backEnd.viewParms.zFar);

		GL_State( 0 );
		GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

		//
		// do multitexture
		//
		//if ( pStage->glslShaderGroup )
		{
			//
			// draw
			//

			R_DrawElements(input->numIndexes, input->firstIndex);
		}
	}
}



/*
** RB_StageIteratorGeneric
*/
void RB_StageIteratorGeneric( void )
{
	shaderCommands_t *input;
	unsigned int vertexAttribs = 0;

	input = &tess;
	
	if (!input->numVertexes || !input->numIndexes)
	{
		return;
	}

	if (tess.useInternalVao)
	{
		RB_DeformTessGeometry();
	}

	vertexAttribs = RB_CalcShaderVertexAttribs( input );

	if (tess.useInternalVao)
	{
		RB_UpdateTessVao(vertexAttribs);
	}
	else
	{
		backEnd.pc.c_staticVaoDraws++;
	}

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
	if (input->shader->cullType == CT_TWO_SIDED)
	{
		GL_Cull( CT_TWO_SIDED );
	}
	else
	{
		qboolean cullFront = (input->shader->cullType == CT_FRONT_SIDED);

		if ( backEnd.viewParms.flags & VPF_DEPTHSHADOW )
			cullFront = !cullFront;

		if ( backEnd.viewParms.isMirror )
			cullFront = !cullFront;

		if ( backEnd.currentEntity && backEnd.currentEntity->mirrored )
			cullFront = !cullFront;

		if (cullFront)
			GL_Cull( CT_FRONT_SIDED );
		else
			GL_Cull( CT_BACK_SIDED );
	}

	// set polygon offset if necessary
	if ( input->shader->polygonOffset )
	{
		qglEnable( GL_POLYGON_OFFSET_FILL );
	}

	//
	// render depth if in depthfill mode
	//
	if (backEnd.depthFill)
	{
		RB_IterateStagesGeneric( input );

		//
		// reset polygon offset
		//
		if ( input->shader->polygonOffset )
		{
			qglDisable( GL_POLYGON_OFFSET_FILL );
		}

		return;
	}

	//
	// render shadowmap if in shadowmap mode
	//
	if (backEnd.viewParms.flags & VPF_SHADOWMAP)
	{
		if ( input->shader->sort == SS_OPAQUE )
		{
			RB_RenderShadowmap( input );
		}
		//
		// reset polygon offset
		//
		if ( input->shader->polygonOffset )
		{
			qglDisable( GL_POLYGON_OFFSET_FILL );
		}

		return;
	}

	//
	//
	// call shader function
	//
	RB_IterateStagesGeneric( input );

	//
	// pshadows!
	//
	if (glRefConfig.framebufferObject && r_shadows->integer == 4 && tess.pshadowBits
		&& tess.shader->sort <= SS_OPAQUE && !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY) ) ) {
		ProjectPshadowVBOGLSL();
	}


	// 
	// now do any dynamic lighting needed
	//
	if ( !( tess.useWorldVao && tess.dlightsListed )
		&& tess.dlightBits && tess.shader->sort <= SS_OPAQUE && r_lightmap->integer == 0
		&& !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY) ) ) {
		if (tess.shader->numUnfoggedPasses == 1 && tess.xstages[0]->glslShaderGroup == tr.lightallShader
			&& (tess.xstages[0]->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) && r_dlightMode->integer)
		{
			ForwardDlight();
		}
		else
		{
			ProjectDlightTexture();
		}
	}

	//
	// now do fog
	//
	if ( tess.useWorldVao ) {
		RB_WorldBatchPasses();
	} else {
		if ( RB_InFogVolume( tess.shader, tess.fogNum ) )
			RB_FogPass( tess.fogNum, tess.firstIndex, tess.numIndexes );
#ifdef WOLF
		if ( RB_InGlFog( tess.shader ) )
			RB_GlFogPass( tess.firstIndex, tess.numIndexes );
#endif
	}

	//
	// reset polygon offset
	//
	if ( input->shader->polygonOffset )
	{
		qglDisable( GL_POLYGON_OFFSET_FILL );
	}
}

/*
** RB_EndSurface
*/
void RB_EndSurface( void ) {
	shaderCommands_t *input;

	input = &tess;

	if (input->numIndexes == 0 || input->numVertexes == 0) {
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

	if (tess.useWorldVao)
	{
		RB_SendWorldBatch();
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
	tess.currentStageIteratorFunc();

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
	tess.numVertexes = 0;
	tess.firstIndex = 0;
	tess.useWorldVao = qfalse;
	tess.useInternalVao = qfalse;

	GLimp_LogComment( "----------\n" );
}
