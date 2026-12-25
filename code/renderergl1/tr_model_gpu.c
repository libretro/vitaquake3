/*
===========================================================================
This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/
/* tr_model_gpu.c -- models drawn from where they lie on the GPU
 *
 * Every frame of every MD3 of a level goes there once, when the level has
 * loaded them all (R_BuildModelVbo), as the files have them: short positions
 * and a normal in two angles. Models that come later, those of players who
 * join, go into room kept for them (R_AddToModelVbo). What RB_SurfaceMesh, RB_DeformTessGeometry and
 * the shader stages work out for each vertex each frame - between two frames,
 * lit, shining, mirroring, its texture moved - the vertex shader does
 * (model.vert), from nine vectors that a draw comes with. What it cannot do
 * (R_ShaderModelGpu, RB_ModelOnGpu) and a model there was no room for are drawn
 * from tess as before.
 */

#include "tr_local.h"

/* No more of them than this: the rest are drawn from tess */
#define MODEL_VBO_MAX		( 96 * 1024 * 1024 )
/* Room for the models that come during a level. A player's is 1 to 17 MB, most
 * of them 2 or 3; Wolfenstein's players are not of this kind. */
#ifdef WOLF
#define MODEL_VBO_SPARE		( 2 * 1024 * 1024 )
#else
#define MODEL_VBO_SPARE		( 24 * 1024 * 1024 )
#endif

/*
=================
R_ShaderModelGpu

Whether the vertex shader can do all that a shader does to a model's vertexes
=================
*/
static qboolean R_BundleModelGpu( const textureBundle_t *bundle ) {
	int		i;

	/* Elite Force has another way of mirroring */
	if ( bundle->tcGen != TCGEN_TEXTURE && ( bundle->tcGen != TCGEN_ENVIRONMENT_MAPPED || com_stef ) )
		return qfalse;
	for ( i = 0; i < bundle->numTexMods; i++ ) {
		switch ( bundle->texMods[i].type ) {
		case TMOD_NONE:
			return qtrue;
		case TMOD_SCALE:
		case TMOD_SCROLL:
		case TMOD_STRETCH:
		case TMOD_TRANSFORM:
		case TMOD_ROTATE:
		case TMOD_ENTITY_TRANSLATE:
			break;
		default:
			return qfalse;
		}
	}
	return qtrue;
}

qboolean R_ShaderModelGpu( const shader_t *shader, const shaderStage_t *stages ) {
	int		i;

	if ( shader->isSky || shader->numDeforms || !stages[0].active
		|| ( shader->optimalStageIteratorFunc != RB_StageIteratorGeneric
			&& shader->optimalStageIteratorFunc != RB_StageIteratorVertexLitTexture ) )
		return qfalse;

	for ( i = 0; i < MAX_SHADER_STAGES && stages[i].active; i++ ) {
		switch ( stages[i].rgbGen ) {
		case CGEN_IDENTITY:
		case CGEN_IDENTITY_LIGHTING:
		case CGEN_LIGHTING_DIFFUSE:
		case CGEN_CONST:
		case CGEN_WAVEFORM:
		case CGEN_ENTITY:
		case CGEN_ONE_MINUS_ENTITY:
			break;
		default:
			return qfalse;
		}
		switch ( stages[i].alphaGen ) {
		case AGEN_SKIP:
		case AGEN_IDENTITY:
		case AGEN_CONST:
		case AGEN_WAVEFORM:
		case AGEN_LIGHTING_SPECULAR:
		case AGEN_ENTITY:
		case AGEN_ONE_MINUS_ENTITY:
			break;
		default:
			return qfalse;
		}
		if ( !R_BundleModelGpu( &stages[i].bundle[0] )
			|| ( stages[i].bundle[1].image[0] && !R_BundleModelGpu( &stages[i].bundle[1] ) ) )
			return qfalse;
	}
	return qtrue;
}

/*
=================
R_BuildModelVbo

Every model there is, one surface after another: its frames, its texture
coordinates and its triangles. md3Surface_t.flags, which nothing else reads,
is where it is: 1 + the offset / 8, or 0.
=================
*/
static md3Surface_t *R_NextMd3Surface( md3Surface_t *surf ) {
	return (md3Surface_t *)( (byte *)surf + surf->ofsEnd );
}

static int R_Md3FramesSize( const md3Surface_t *surf ) {
	return surf->numVerts * surf->numFrames * (int)sizeof( md3XyzNormal_t );
}

static int R_Md3TrianglesSize( const md3Surface_t *surf ) {
	return surf->numTriangles * (int)sizeof( md3Triangle_t );
}

static int R_Md3Size( const md3Surface_t *surf ) {
	int		size = R_Md3FramesSize( surf ) + surf->numVerts * (int)sizeof( md3St_t );

#ifdef HAVE_HWR
	/* (there each frame's indexes are in memory of their own) */
	if ( !hwr_active )
#endif
		size += R_Md3TrianglesSize( surf );
	return ( size + 7 ) & ~7;
}

/* The next surface of any of the models. A level of detail can be the one
 * before it again. */
typedef struct {
	int				model, lod, left;
	md3Surface_t	*surf;
} md3Walk_t;

static md3Surface_t *R_WalkMd3Surfaces( md3Walk_t *walk ) {
	while ( !walk->left ) {
		const model_t	*mod;
		md3Header_t		*md3;

		if ( walk->model >= tr.numModels )
			return NULL;
		mod = tr.models[walk->model];
		if ( mod->type != MOD_MESH || walk->lod >= MD3_MAX_LODS ) {
			walk->model++;
			walk->lod = 0;
			continue;
		}
		md3 = mod->md3[walk->lod];
		if ( md3 && ( !walk->lod || md3 != mod->md3[walk->lod - 1] ) ) {
			walk->left = md3->numSurfaces;
			walk->surf = (md3Surface_t *)( (byte *)md3 + md3->ofsSurfaces );
		}
		walk->lod++;
		if ( walk->left ) {
			walk->left--;
			return walk->surf;
		}
	}
	walk->left--;
	walk->surf = R_NextMd3Surface( walk->surf );
	return walk->surf;
}

#ifdef Q3_LITTLE_ENDIAN
static qboolean R_MakeModelPrograms( void ) {
	/* env 0 to 8 are model.vert's nine vectors. The normals' angles are the
	 * fourth short: 0..255 of a turn in each of its bytes. */
	static const char	head[] =
		"!!ARBvp1.0\n"
		"PARAM mvp[4] = { state.matrix.mvp };\n"
		"PARAM m[9] = { program.env[0..8] };\n"
		"PARAM c = { 0.0, 0.5, 1.0, 2.0 };\n"
		"PARAM b = { 0.00390625, 256.0, 65536.0, 0.25 };\n"
		"PARAM q = { 0.0, 0.25, 0.0, 0.25 };\n"
		"PARAM s0 = { 81.60525, -41.34170, 6.2831853, -0.0 };\n"
		"PARAM s1 = { -76.70586, 42.05869, 0.0, 0.0 };\n"
		"TEMP p, n, o, a, r, t, e, l, u;\n"
		/* between the two frames */
		"MUL p, vertex.position, m[0].x;\n"
		"MAD p, vertex.texcoord[1], m[0].y, p;\n"
		"MOV p.w, c.z;\n"
		/* the two normals: a are the four sines wanted of one */
#define MODEL_NORMAL( in, out ) \
		"SLT t.x, " in ".w, c.x;\n" \
		"MAD t.x, t.x, b.z, " in ".w;\n" \
		"MUL t.x, t.x, b.x;\n" \
		"FLR t.y, t.x;\n" \
		"ADD a.xy, t.x, -t.y;\n" \
		"MUL a.zw, t.y, b.x;\n" \
		/* sin( 2 pi a ) = sin( 2 pi ( | fract( a - 1/4 ) - 1/2 | - 1/4 ) ) */ \
		"ADD a, a, q;\n" \
		"ADD a, a, -b.w;\n" \
		"FRC a, a;\n" \
		"ADD a, a, -c.y;\n" \
		"ABS a, a;\n" \
		"ADD a, a, -b.w;\n" \
		"MUL r, a, a;\n" \
		"MAD t, r, s1.y, s1.x;\n" \
		"MAD t, t, r, s0.x;\n" \
		"MAD t, t, r, s0.y;\n" \
		"MAD t, t, r, s0.z;\n" \
		"MUL a, a, t;\n" \
		"MUL " out ".x, a.w, a.x;\n" \
		"MUL " out ".y, a.z, a.x;\n" \
		"MOV " out ".z, a.y;\n"
		MODEL_NORMAL( "vertex.position", "n" )
		MODEL_NORMAL( "vertex.texcoord[1]", "o" )
		"MUL n.xyz, n, m[0].z;\n"
		"MAD n.xyz, o, m[0].w, n;\n"
		"DP3 n.w, n, n;\n"
		"RSQ n.w, n.w;\n"
		"MUL n.xyz, n, n.w;\n"
		"DP4 result.position.x, mvp[0], p;\n"
		"DP4 result.position.y, mvp[1], p;\n"
		"DP4 result.position.z, mvp[2], p;\n"
		"DP4 result.position.w, mvp[3], p;\n";
	static const char	shade[] =
		/* to the eye */
		"ADD e.xyz, m[4], -p;\n"
		"DP3 e.w, e, e;\n"
		"RSQ e.w, e.w;\n"
		"MUL e.xyz, e, e.w;\n"
		/* the light around and from one side */
		"DP3 t.x, n, m[3];\n"
		"MAX t.x, t.x, c.x;\n"
		"MAD r, m[2], t.x, m[1];\n"
		"MIN result.color.xyz, r, c.z;\n"
		/* what it shines */
		"ADD t.x, c.z, -m[5].w;\n"
		"MAD l.xyz, -p, t.x, m[5];\n"
		"DP3 l.w, l, l;\n"
		"RSQ l.w, l.w;\n"
		"MUL l.xyz, l, l.w;\n"
		"DP3 t.x, n, l;\n"
		"MUL t.x, t.x, c.w;\n"
		"MAD l.xyz, n, t.x, -l;\n"
		"DP3 t.x, l, e;\n"
		"MAX t.x, t.x, c.x;\n"
		"MUL t.x, t.x, t.x;\n"
		"MUL t.x, t.x, t.x;\n"
		"MIN t.x, t.x, c.z;\n"
		"ADD t.x, t.x, -m[1].w;\n"
		"MAD result.color.w, t.x, m[2].w, m[1].w;\n"
		/* what it mirrors, or its own coordinates */
		"DP3 t.x, n, e;\n"
		"MUL t.x, t.x, c.w;\n"
		"MAD l.xyz, n, t.x, -e;\n"
		"MAD u.x, l.y, c.y, c.y;\n"
		"MAD u.y, -l.z, c.y, c.y;\n"
		"ADD u.xy, u, -vertex.texcoord[0];\n"
		"MAD u.xy, u, m[3].w, vertex.texcoord[0];\n"
		"MOV u.z, c.z;\n"
		"DP3 t.x, u, m[6];\n"
		"DP4 t.y, p, m[8];\n"
		"ADD result.texcoord[0].x, t.x, t.y;\n"
		"DP3 result.texcoord[0].y, u, m[7];\n"
		"MOV result.texcoord[0].zw, c.xxxz;\n"
		"END\n";
	static const char	fog[] =
		/* as R_MakeFogProgram's */
		"PARAM f = { 0.0, 0.03125, 0.9375, 1.0 };\n"
		"DP4 result.texcoord[0].x, m[6], p;\n"
		"DP4 t.x, m[7], p;\n"
		"ADD r.x, t.x, -m[4].x;\n"
		"MAX r.x, r.x, f.w;\n"
		"RCP r.x, r.x;\n"
		"MAD r.x, t.x, r.x, -f.w;\n"
		"MAD r.x, r.x, m[4].y, f.w;\n"
		"SGE t.y, t.x, m[4].y;\n"
		"MUL r.x, r.x, t.y;\n"
		"MAD result.texcoord[0].y, r.x, f.z, f.y;\n"
		"MOV result.texcoord[0].zw, f.xxxw;\n"
		"MOV result.color, m[1];\n"
		"END\n";
	char				program[sizeof( head ) + sizeof( shade )];

	Q_strncpyz( program, head, sizeof( program ) );
	Q_strcat( program, sizeof( program ), shade );
	tr.modelProgram = R_MakeVertexProgram( program, "models" );
	Q_strncpyz( program, head, sizeof( program ) );
	Q_strcat( program, sizeof( program ), fog );
	tr.modelFogProgram = R_MakeVertexProgram( program, "models in fog" );
	return tr.modelProgram && tr.modelFogProgram;
}
#endif

#define MODEL_PARTS		96

#ifndef HAVE_HWR
typedef struct {
	int			at, size;
	const void	*data;
} hwr_part_t;
#endif

static void R_WriteModelVbo( const hwr_part_t *parts, int numParts ) {
	int		i;

	if ( !numParts )
		return;
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_WriteModelVbo( parts, numParts );
		return;
	}
#endif
	qglBindBuffer( GL_ARRAY_BUFFER, tr.modelVbo );
	for ( i = 0; i < numParts; i++ )
		qglBufferSubData( GL_ARRAY_BUFFER, parts[i].at, parts[i].size, parts[i].data );
	qglBindBuffer( GL_ARRAY_BUFFER, 0 );
}

static void R_ModelPart( hwr_part_t *part, int *at, const md3Surface_t *surf, int offset, int size ) {
	part->at = *at;
	part->data = (const byte *)surf + offset;
	part->size = size;
	*at += size;
}

/* The models from tr.modelVboModels on, as far as they fit */
static void R_FillModelVbo( void ) {
	hwr_part_t		parts[MODEL_PARTS];
	md3Walk_t		walk;
	md3Surface_t	*surf;
	int				numParts = 0;

	Com_Memset( &walk, 0, sizeof( walk ) );
	walk.model = tr.modelVboModels;
	tr.modelVboModels = tr.numModels;
	while ( ( surf = R_WalkMd3Surfaces( &walk ) ) != NULL ) {
		const int	size = R_Md3Size( surf );
		int			at = tr.modelVboUsed;

		surf->flags = 0;
		if ( surf->numVerts <= 0 || surf->numTriangles <= 0 || size > tr.modelVboSize - at )
			continue;
		surf->flags = at / 8 + 1;
		tr.modelVboUsed += size;
		if ( numParts > MODEL_PARTS - 3 ) {
			R_WriteModelVbo( parts, numParts );
			numParts = 0;
		}
		R_ModelPart( &parts[numParts++], &at, surf, surf->ofsXyzNormals, R_Md3FramesSize( surf ) );
		R_ModelPart( &parts[numParts++], &at, surf, surf->ofsSt, surf->numVerts * (int)sizeof( md3St_t ) );
#ifdef HAVE_HWR
		if ( !hwr_active )
#endif
			R_ModelPart( &parts[numParts++], &at, surf, surf->ofsTriangles, R_Md3TrianglesSize( surf ) );
	}
	R_WriteModelVbo( parts, numParts );
}

void R_BuildModelVbo( void ) {
#ifdef Q3_LITTLE_ENDIAN
	md3Walk_t		walk;
	md3Surface_t	*surf;
	int				size = 0;

	if ( tr.modelVbo && tr.modelVboModels == tr.numModels )
		return;
	R_FreeModelVbo();

	Com_Memset( &walk, 0, sizeof( walk ) );
	while ( ( surf = R_WalkMd3Surfaces( &walk ) ) != NULL ) {
		surf->flags = 0;
		if ( size < MODEL_VBO_MAX )
			size += R_Md3Size( surf );
	}
	if ( !size )
		return;
	size += MODEL_VBO_SPARE;
	if ( size > MODEL_VBO_MAX )
		size = MODEL_VBO_MAX;

#ifdef HAVE_HWR
	if ( hwr_active ) {
		tr.modelVbo = HWR_CreateModelVbo( size );
	} else
#endif
	if ( qglGenBuffers && qglBindBuffer && qglBufferData && qglBufferSubData && qglDeleteBuffers
		&& qglActiveTexture && qglClientActiveTexture && R_MakeModelPrograms() ) {
		qglGenBuffers( 1, &tr.modelVbo );
		qglBindBuffer( GL_ARRAY_BUFFER, tr.modelVbo );
		qglBufferData( GL_ARRAY_BUFFER, size, NULL, GL_STATIC_DRAW );
		qglBindBuffer( GL_ARRAY_BUFFER, 0 );
	}
	if ( !tr.modelVbo ) {
		R_FreeModelVbo();
		return;
	}
	tr.modelVboSize = size;
	tr.modelVboUsed = 0;
	tr.modelVboModels = 0;
	R_FillModelVbo();
#endif
}

/* At the start of a frame: what has come since */
void R_AddToModelVbo( void ) {
	if ( tr.modelVbo && tr.modelVboModels != tr.numModels ) {
		R_IssuePendingRenderCommands();
		R_FillModelVbo();
	}
}

void R_FreeModelVbo( void ) {
	if ( tr.modelVbo ) {
#ifdef HAVE_HWR
		if ( hwr_active )
			HWR_DestroyModelVbo();
		else
#endif
		qglDeleteBuffers( 1, &tr.modelVbo );
		tr.modelVbo = 0;
	}
	if ( tr.modelProgram )
		qglDeleteProgramsARB( 1, &tr.modelProgram );
	if ( tr.modelFogProgram )
		qglDeleteProgramsARB( 1, &tr.modelFogProgram );
	tr.modelProgram = tr.modelFogProgram = 0;
}

/*
=================
RB_BeginModels

At the start of a batch: whether models can be drawn from the GPU's memory
with its shader. RB_ModelOnGpu asks the rest, of the entity.
=================
*/
qboolean RB_BeginModels( const shader_t *shader, int fogNum ) {
	return tr.modelVbo && ( fogNum ? shader->modelGpuFog : shader->modelGpu ) && shader != tr.shadowShader
#ifdef WOLF
		&& ( !tess.glFogged || shader->fogPass ) && !( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) && !skyboxportal
#endif
#ifdef HAVE_HWR
		/* (its motion vectors are drawn from tess's vertexes) */
		&& !( hwr_active && UPS_Active() )
#endif
		&& !r_showtris->integer && !r_shownormals->integer && !r_lightmap->integer && !r_greyscale->value
		&& !r_debugSort->integer;
}

static qboolean RB_ModelOnGpu( const md3Surface_t *surf ) {
	const trRefEntity_t	*ent = backEnd.currentEntity;

	if ( !tess.modelGpu || !surf->flags || !ent || ent == &tr.worldEntity )
		return qfalse;
#ifdef WOLF
	if ( ent->e.fadeStartTime || ( ent->e.reFlags & ( REFLAG_ZOMBIEFX | REFLAG_ZOMBIEFX2 ) ) )
		return qfalse;
#else
	if ( ent->stefFlags & STEF_RF_FORCE_ENT_ALPHA )
		return qfalse;
#endif
#ifdef HAVE_HWR
	if ( hwr_active )
		return qtrue;
#endif
	/* OpenGL's clip plane is not for vertex programs */
	return !backEnd.viewParms.isPortal;
}

/*
=================
RB_DrawModelGpu

A surface of an MD3, drawn at once and not added to tess; qfalse when it has to
be. Shader stages and fog in RB_StageIteratorGeneric's order.
=================
*/
#define MODEL_VECTORS	9

typedef struct {
	const md3Surface_t	*surf;
	const glIndex_t		*indexes;
	int					newer, older, st;	/* in tr.modelVbo */
	vec4_t				v[MODEL_VECTORS];
} modelDraw_t;

/* See model.vert */
#define MV_LERP		0
#define MV_COLOR	1
#define MV_DIRECTED	2
#define MV_LIGHTDIR	3
#define MV_EYE		4
#define MV_SHINE	5
#define MV_S		6
#define MV_T		7
#define MV_PLANE	8
#define MODEL_VECTOR( v, a, b, c, d )	( (v)[0] = (a), (v)[1] = (b), (v)[2] = (c), (v)[3] = (d) )

static void RB_DrawModelPass( modelDraw_t *d, qboolean fog ) {
	const int	numIndexes = d->surf->numTriangles * 3;

#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_ArrayModel( d->v[0], MODEL_VECTORS, d->newer, d->older, d->st, fog );
		HWR_DrawElements( numIndexes, d->indexes );
	} else
#endif
	{
		int		i;

		qglBindProgramARB( GL_VERTEX_PROGRAM_ARB, fog ? tr.modelFogProgram : tr.modelProgram );
		for ( i = 0; i < MODEL_VECTORS; i++ )
			qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, i, d->v[i] );
		qglDrawElements( GL_TRIANGLES, numIndexes, GL_UNSIGNED_INT, d->indexes );
	}
	backEnd.pc.c_totalIndexes += numIndexes;
}

static void RB_ModelColor( modelDraw_t *d, const byte color[4] ) {
	int		i;

	for ( i = 0; i < 4; i++ )
		d->v[MV_COLOR][i] = color[i] * ( 1.0f / 255.0f );
	MODEL_VECTOR( d->v[MV_DIRECTED], 0, 0, 0, 0 );
}

static void RB_ModelStage( modelDraw_t *d, const shaderStage_t *stage ) {
	const trRefEntity_t	*ent = backEnd.currentEntity;
	byte				color[4];
	int					b, i;

	RB_CalcStageColor( stage, color );
	RB_ModelColor( d, color );
	if ( stage->rgbGen == CGEN_LIGHTING_DIFFUSE ) {
		for ( i = 0; i < 3; i++ ) {
			d->v[MV_COLOR][i] = ent->ambientLight[i] * ( 1.0f / 255.0f );
			d->v[MV_DIRECTED][i] = ent->directedLight[i] * ( 1.0f / 255.0f );
		}
	}
	d->v[MV_DIRECTED][3] = stage->alphaGen == AGEN_LIGHTING_SPECULAR;

	GL_State( stage->stateBits );
	for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ ) {
		const textureBundle_t	*bundle = &stage->bundle[b];

		if ( b && !bundle->image[0] )
			break;
		d->v[MV_LIGHTDIR][3] = bundle->tcGen == TCGEN_ENVIRONMENT_MAPPED;
		RB_CalcModelTexCoords( bundle, d->v[MV_S], d->v[MV_T] );
		R_BindAnimatedImage( (textureBundle_t *)bundle );
		RB_DrawModelPass( d, qfalse );
	}
}

static void RB_ModelFogState( void ) {
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
		( tess.shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ) );
}

qboolean RB_DrawModelGpu( const md3Surface_t *surf, float backlerp ) {
	const trRefEntity_t	*ent = backEnd.currentEntity;
	const shader_t		*shader = tess.shader;
	const int			frame = surf->numVerts * (int)sizeof( md3XyzNormal_t );
	const int			at = ( surf->flags - 1 ) * 8;
	float				scale = MD3_XYZ_SCALE;
	modelDraw_t			d;
	int					i;

	if ( !RB_ModelOnGpu( surf ) )
		return qfalse;
	/* what is in the batch comes first */
	if ( tess.numIndexes ) {
		RB_EndSurface();
		RB_BeginSurface( tess.shader, tess.fogNum );
	}

	Com_Memset( &d, 0, sizeof( d ) );
	d.surf = surf;
	d.newer = at + ent->e.frame * frame;
	d.older = at + ent->e.oldframe * frame;
	d.st = at + R_Md3FramesSize( surf );
	GL_Cull( shader->cullType );

#ifdef HAVE_HWR
	if ( hwr_active ) {
		const int	numIndexes = surf->numTriangles * 3;
		glIndex_t	*room;

		HWR_DropRooms();
		room = HWR_ScratchIndexes( numIndexes );
		if ( !room )
			return qtrue;	/* no frame, or no room in it for anything */
		Com_Memcpy( room, (const byte *)surf + surf->ofsTriangles, numIndexes * sizeof( glIndex_t ) );
		d.indexes = room;
		scale *= 32767.0f;	/* the GPU reads them as -1..1 */
		HWR_SetPolygonOffset( shader->polygonOffset, r_offsetFactor->value, r_offsetUnits->value );
	} else
#endif
	{
		d.indexes = (const glIndex_t *)(intptr_t)( d.st + surf->numVerts * (int)sizeof( md3St_t ) );
		qglBindBuffer( GL_ARRAY_BUFFER, tr.modelVbo );
		qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, tr.modelVbo );
		qglVertexPointer( 4, GL_SHORT, sizeof( md3XyzNormal_t ), (const void *)(intptr_t)d.newer );
		qglTexCoordPointer( 2, GL_FLOAT, sizeof( md3St_t ), (const void *)(intptr_t)d.st );
		qglClientActiveTexture( GL_TEXTURE0 + 1 );
		qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
		qglTexCoordPointer( 4, GL_SHORT, sizeof( md3XyzNormal_t ), (const void *)(intptr_t)d.older );
		qglClientActiveTexture( GL_TEXTURE0 );
		qglDisableClientState( GL_COLOR_ARRAY );
		qglEnable( GL_VERTEX_PROGRAM_ARB );
		if ( shader->polygonOffset ) {
			qglEnable( GL_POLYGON_OFFSET_FILL );
			qglPolygonOffset( r_offsetFactor->value, r_offsetUnits->value );
		}
	}

	d.v[MV_LERP][0] = scale * ( 1.0f - backlerp );
	d.v[MV_LERP][1] = scale * backlerp;
	d.v[MV_LERP][2] = 1.0f - backlerp;
	d.v[MV_LERP][3] = backlerp;
	VectorCopy( ent->lightDir, d.v[MV_LIGHTDIR] );
	VectorCopy( backEnd.or.viewOrigin, d.v[MV_EYE] );
	/* Elite Force's models shine by the light they are lit with */
	VectorCopy( com_stef ? ent->lightDir : lightOrigin, d.v[MV_SHINE] );
	d.v[MV_SHINE][3] = com_stef ? 1 : 0;

	for ( i = 0; i < MAX_SHADER_STAGES && tess.xstages[i]; i++ )
		RB_ModelStage( &d, tess.xstages[i] );

#ifdef WOLF
	if ( tess.glFogged && shader->fogPass ) {
		float	t;

		RB_ModelColor( &d, RB_GlFogPlane( d.v[MV_PLANE], &t ) );
		MODEL_VECTOR( d.v[MV_S], 0, 0, 0, 0 );
		MODEL_VECTOR( d.v[MV_T], 0, 0, t, 0 );
		d.v[MV_LIGHTDIR][3] = 0;
		GL_Bind( tr.glfogImage );
		RB_ModelFogState();
		RB_DrawModelPass( &d, qfalse );
	}
#endif
	if ( tess.fogNum && shader->fogPass ) {
		const fog_t	*fog = tr.world->fogs + tess.fogNum;

		RB_ModelColor( &d, (const byte *)&fog->colorInt );
		d.v[MV_EYE][0] = RB_CalcFogVectors( fog, d.v[MV_S], d.v[MV_T] );
		d.v[MV_EYE][1] = d.v[MV_EYE][0] < 0;
		GL_Bind( tr.fogImage );
		RB_ModelFogState();
		RB_DrawModelPass( &d, qtrue );
	}

	backEnd.pc.c_shaders++;
	backEnd.pc.c_vertexes += surf->numVerts;
	backEnd.pc.c_indexes += surf->numTriangles * 3;

#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_SetPolygonOffset( qfalse, 0, 0 );
		return qtrue;
	}
#endif
	if ( shader->polygonOffset )
		qglDisable( GL_POLYGON_OFFSET_FILL );
	qglDisable( GL_VERTEX_PROGRAM_ARB );
	qglEnableClientState( GL_COLOR_ARRAY );
	qglClientActiveTexture( GL_TEXTURE0 + 1 );
	qglDisableClientState( GL_TEXTURE_COORD_ARRAY );
	qglClientActiveTexture( GL_TEXTURE0 );
	qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, 0 );
	qglBindBuffer( GL_ARRAY_BUFFER, 0 );
	return qtrue;
}
