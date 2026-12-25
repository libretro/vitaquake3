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
 * and a normal in two angles. Wolfenstein's compressed models (.mdc), most of
 * whose frames are what they differ from another in, are made into the same
 * then, and those that bones move (.mds, .mdr, .iqm) are there as what each vertex is in
 * its bones: the CPU still puts the skeleton together, and the vertex shader
 * moves the vertexes by it. Models that come later, those of players who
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

#ifndef HAVE_HWR
/* tr_hwr.h's, for OpenGL alone */
#define HWR_MAX_BONES		64
typedef struct {
	float		weights[4][4];
	float		normal[3];
	float		st[2];
	byte		bones[4];
} hwr_skin_t;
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

Every model there is, one surface after another: its texture coordinates, its
triangles (for OpenGL: with the others each frame's indexes are in memory of
their own) and its frames. The surface's own flags, which nothing else reads,
are where it is: 1 + the offset / 8, or 0; the bits from MODEL_SCALE_SHIFT on
are how fine its positions are.
=================
*/
#define MODEL_SCALE_SHIFT	26
/* what is unpacked at a time, or a surface of more */
#define UNPACK_SIZE			( 1024 * 1024 )
#define MODEL_AT( flags )	( ( ( (flags) & ( ( 1 << MODEL_SCALE_SHIFT ) - 1 ) ) - 1 ) * 8 )

/* What of a surface is needed here, of any kind */
typedef struct {
	int					*flags;
	int					numVerts, numTriangles;
	int					ofsEnd;
	int					stSize;		/* 0: they are with the vertexes */
	const md3St_t		*st;
	const md3Triangle_t	*triangles;
} modelSurface_t;

static void R_ModelSurface( modelSurface_t *s, void *surface ) {
	byte	*base = (byte *)surface;

#ifdef WOLF
	if ( *(surfaceType_t *)surface == SF_MDC ) {
		mdcSurface_t	*mdc = (mdcSurface_t *)surface;

		s->flags = &mdc->flags;
		s->numVerts = mdc->numVerts;
		s->numTriangles = mdc->numTriangles;
		s->ofsEnd = mdc->ofsEnd;
		s->st = (const md3St_t *)( base + mdc->ofsSt );
		s->triangles = (const md3Triangle_t *)( base + mdc->ofsTriangles );
	} else if ( *(surfaceType_t *)surface == SF_MDS ) {
		mdsSurface_t	*mds = (mdsSurface_t *)surface;

		s->flags = ANIM_GPU( mds );
		s->numVerts = mds->numVerts;
		s->numTriangles = mds->numTriangles;
		s->ofsEnd = mds->ofsEnd;
		s->st = NULL;
		s->triangles = (const md3Triangle_t *)( base + mds->ofsTriangles );
	} else
#endif
	if ( *(surfaceType_t *)surface == SF_MDR ) {
		mdrSurface_t	*mdr = (mdrSurface_t *)surface;

		s->flags = ANIM_GPU( mdr );
		s->numVerts = mdr->numVerts;
		s->numTriangles = mdr->numTriangles;
		s->ofsEnd = mdr->ofsEnd;
		s->st = NULL;
		s->triangles = (const md3Triangle_t *)( base + mdr->ofsTriangles );
	} else if ( *(surfaceType_t *)surface == SF_IQM ) {
		srfIQModel_t	*iqm = (srfIQModel_t *)surface;

		s->flags = &iqm->modelGpu;
		s->numVerts = iqm->num_vertexes;
		s->numTriangles = iqm->num_triangles;
		s->ofsEnd = (int)sizeof( *iqm );
		s->st = NULL;
		s->triangles = (const md3Triangle_t *)( iqm->data->triangles + 3 * iqm->first_triangle );
	} else {
		md3Surface_t	*md3 = (md3Surface_t *)surface;

		s->flags = &md3->flags;
		s->numVerts = md3->numVerts;
		s->numTriangles = md3->numTriangles;
		s->ofsEnd = md3->ofsEnd;
		s->st = (const md3St_t *)( base + md3->ofsSt );
		s->triangles = (const md3Triangle_t *)( base + md3->ofsTriangles );
	}
	s->stSize = s->st ? s->numVerts * (int)sizeof( md3St_t ) : 0;
}

/* Whether the triangles are in there with the vertexes: all but Direct3D 9
 * take them from the same buffer */
static qboolean R_ModelTrianglesThere( void ) {
#ifdef HAVE_HWR
	if ( hwr_active )
		return HWR_ModelIndexes();
#endif
	return qtrue;
}

/* From where a surface is: its triangles, where they are there, and its frames */
static int R_ModelTrianglesAt( const modelSurface_t *s ) {
	return s->stSize;
}

static int R_ModelFramesAt( const modelSurface_t *s ) {
	int		at = R_ModelTrianglesAt( s );

	if ( R_ModelTrianglesThere() )
		at += s->numTriangles * (int)sizeof( md3Triangle_t );
	return ( at + 7 ) & ~7;
}

/* The next surface of any of the models. A level of detail can be the one
 * before it again. */
typedef struct {
	int				model, lod, left;
	int				numFrames;
	void			*surf;
	modelSurface_t	s;
} modelWalk_t;

static qboolean R_WalkModelSurfaces( modelWalk_t *walk ) {
	while ( !walk->left ) {
		const model_t	*mod;

		if ( walk->model >= tr.numModels )
			return qfalse;
		mod = tr.models[walk->model];
		if ( walk->lod >= ( mod->type == MOD_MDR ? ( (mdrHeader_t *)mod->modelData )->numLODs : MD3_MAX_LODS ) ) {
			walk->model++;
			walk->lod = 0;
			continue;
		}
		if ( mod->type == MOD_MESH ) {
			md3Header_t	*md3 = mod->md3[walk->lod];

			if ( md3 && ( !walk->lod || md3 != mod->md3[walk->lod - 1] ) ) {
				walk->left = md3->numSurfaces;
				walk->numFrames = md3->numFrames;
				walk->surf = (byte *)md3 + md3->ofsSurfaces;
			}
		}
		else if ( mod->type == MOD_MDR ) {
			mdrHeader_t	*mdr = (mdrHeader_t *)mod->modelData;
			mdrLOD_t	*lod = (mdrLOD_t *)( (byte *)mdr + mdr->ofsLODs );
			int			i;

			for ( i = 0; i < walk->lod; i++ )
				lod = (mdrLOD_t *)( (byte *)lod + lod->ofsEnd );
			walk->left = lod->numSurfaces;
			walk->numFrames = 1;
			walk->surf = (byte *)lod + lod->ofsSurfaces;
		}
		else if ( mod->type == MOD_IQM && !walk->lod ) {
			const iqmData_t	*iqm = (const iqmData_t *)mod->modelData;

			walk->left = iqm->num_surfaces;
			walk->numFrames = 1;
			walk->surf = iqm->surfaces;
		}
#ifdef WOLF
		else if ( mod->type == MOD_MDC ) {
			mdcHeader_t	*mdc = mod->mdc[walk->lod];

			if ( mdc && ( !walk->lod || mdc != mod->mdc[walk->lod - 1] ) ) {
				walk->left = mdc->numSurfaces;
				walk->numFrames = mdc->numFrames;
				walk->surf = (byte *)mdc + mdc->ofsSurfaces;
			}
		}
#endif
#ifdef WOLF
		else if ( mod->type == MOD_MDS && !walk->lod ) {
			walk->left = mod->mds->numSurfaces;
			walk->numFrames = 1;
			walk->surf = (byte *)mod->mds + mod->mds->ofsSurfaces;
		}
#endif
		walk->lod++;
		if ( walk->left ) {
			walk->left--;
			R_ModelSurface( &walk->s, walk->surf );
			return qtrue;
		}
	}
	walk->left--;
	walk->surf = (byte *)walk->surf + walk->s.ofsEnd;
	R_ModelSurface( &walk->s, walk->surf );
	return qtrue;
}

/* Whether bones move it: its vertexes are hwr_skin_t */
static qboolean R_SurfaceAnimated( const void *surf ) {
#ifdef WOLF
	if ( *(const surfaceType_t *)surf == SF_MDS )
		return qtrue;
#endif
	return *(const surfaceType_t *)surf == SF_MDR || *(const surfaceType_t *)surf == SF_IQM;
}

static int R_ModelFramesSize( const modelWalk_t *walk ) {
	if ( R_SurfaceAnimated( walk->surf ) )
		return walk->s.numVerts * (int)sizeof( hwr_skin_t );
	return walk->s.numVerts * walk->numFrames * (int)sizeof( md3XyzNormal_t );
}

static int R_ModelSize( const modelWalk_t *walk ) {
	return R_ModelFramesAt( &walk->s ) + R_ModelFramesSize( walk );
}

static void R_SkinVertex( hwr_skin_t *out, const vec3_t normal, const vec2_t st ) {
	Com_Memset( out, 0, sizeof( *out ) );
	VectorCopy( normal, out->normal );
	out->st[0] = st[0];
	out->st[1] = st[1];
}

static void R_SkinWeight( hwr_skin_t *out, int which, const vec3_t offset, float weight, int bone ) {
	VectorScale( offset, weight, out->weights[which] );
	out->weights[which][3] = weight;
	out->bones[which] = bone;
}

/* A .mdr's vertexes with what each is in its bones, and those as places in a
 * list of them that is made here; qfalse for one with more of either than there
 * is room for */
static qboolean R_UnpackMdr( mdrSurface_t *surf, hwr_skin_t *out ) {
	const mdrHeader_t	*header = (const mdrHeader_t *)( (const byte *)surf + surf->ofsHeader );
	const mdrVertex_t	*v = (const mdrVertex_t *)( (const byte *)surf + surf->ofsVerts );
	byte				*refs = ANIM_REFS( surf );
	int					i, j, k;

	surf->numBoneReferences = 0;
	for ( i = 0; i < surf->numVerts; i++, out++ ) {
		if ( v->numWeights < 1 || v->numWeights > 4 )
			return qfalse;
		R_SkinVertex( out, v->normal, v->texCoords );
		for ( j = 0; j < v->numWeights; j++ ) {
			const mdrWeight_t	*w = &v->weights[j];

			if ( w->boneIndex < 0 || w->boneIndex >= header->numBones || w->boneIndex > 255 )
				return qfalse;
			for ( k = 0; k < surf->numBoneReferences && refs[k] != w->boneIndex; k++ )
				;
			if ( k == surf->numBoneReferences ) {
				if ( k == ANIM_MAX_REFS )
					return qfalse;
				refs[surf->numBoneReferences++] = w->boneIndex;
			}
			R_SkinWeight( out, j, w->offset, w->boneWeight, k );
		}
		v = (const mdrVertex_t *)&v->weights[v->numWeights];
	}
	return qtrue;
}

/* A .iqm's the same: its vertexes are where the model stands, and what a joint
 * moves them by is taken from there. One without a joint stays there. */
static qboolean R_UnpackIqm( srfIQModel_t *surf, hwr_skin_t *out ) {
	const iqmData_t	*data = surf->data;
	int				i, j, k;

	/* RB_IQMSurfaceAnim's normals get longer with the vertexes */
	if ( !data->unscaled )
		return qfalse;
	surf->numJoints = 0;
	for ( i = surf->first_vertex; i < surf->first_vertex + surf->num_vertexes; i++, out++ ) {
		R_SkinVertex( out, &data->normals[i * 3], &data->texcoords[i * 2] );
		for ( j = 0; j < 4; j++ ) {
			float	weight = 0;
			int		joint = IQM_NO_JOINT;

			if ( data->num_poses > 0 && data->num_frames > 0 && data->influences ) {
				const int	at = data->influences[i] * 4 + j;

				weight = data->blendWeightsType == IQM_FLOAT ? data->influenceBlendWeights.f[at]
					: data->influenceBlendWeights.b[at] / 255.0f;
				joint = data->influenceBlendIndexes[at];
			}
			if ( weight <= 0 ) {
				if ( j )
					break;
				weight = 1;
				joint = IQM_NO_JOINT;
			}
			for ( k = 0; k < surf->numJoints && surf->joints[k] != joint; k++ )
				;
			if ( k == surf->numJoints ) {
				if ( k == IQM_SURFACE_JOINTS )
					return qfalse;
				surf->joints[surf->numJoints++] = joint;
			}
			R_SkinWeight( out, j, &data->positions[i * 3], weight, k );
			if ( joint == IQM_NO_JOINT )
				break;
		}
	}
	return qtrue;
}

#ifdef WOLF
/* A .mdc's positions are 1/64ths and 1/20ths added up: 1/320ths, which are what
 * its frames are in here, as far as they reach. A larger model's are in twice
 * that, and so on, and what is cut off is as little of it. */
#define MDC_FINEST			320.0f
#define MODEL_SCALE( flags )	( (float)( 1 << ( (flags) >> MODEL_SCALE_SHIFT ) ) / MDC_FINEST )
/* the table's normals as an md3's: two angles */
static void R_MdcNormals( short normals[NUMMDCVERTEXNORMALS] ) {
	int		i;

	for ( i = 0; i < NUMMDCVERTEXNORMALS; i++ ) {
		const float	*n = r_anormals[i];
		float		z = n[2] < -1.0f ? -1.0f : n[2] > 1.0f ? 1.0f : n[2];
		int			lng = (int)( acos( z ) * ( 128.0 / M_PI ) + 0.5 );
		int			lat = (int)floor( atan2( n[1], n[0] ) * ( 128.0 / M_PI ) + 0.5 ) & 255;

		normals[i] = (short)(unsigned short)( ( lat << 8 ) | lng );
	}
}

/* a frame's vertexes, and what it differs from them by */
typedef struct {
	const md3XyzNormal_t		*xyz;
	const mdcXyzCompressed_t	*ofs;	/* or NULL */
} mdcFrame_t;

static void R_MdcFrame( mdcFrame_t *f, const mdcSurface_t *surf, int frame ) {
	const byte	*base = (const byte *)surf;
	const int	comp = surf->numCompFrames > 0 ? ( (const short *)( base + surf->ofsFrameCompFrames ) )[frame] : -1;

	f->xyz = (const md3XyzNormal_t *)( base + surf->ofsXyzNormals )
		+ ( (const short *)( base + surf->ofsFrameBaseFrames ) )[frame] * surf->numVerts;
	f->ofs = comp >= 0 ? (const mdcXyzCompressed_t *)( base + surf->ofsXyzCompressed ) + comp * surf->numVerts : NULL;
}

static int R_MdcPosition( const mdcFrame_t *f, int vert, int axis ) {
	int		at = f->xyz[vert].xyz[axis] * 5;

	if ( f->ofs )
		at += ( (int)( ( f->ofs[vert].ofsVec >> ( axis * 8 ) ) & 255 ) - 127 ) * 16;
	return at;
}

static int R_UnpackMdc( const mdcSurface_t *surf, int numFrames, const short *normals, md3XyzNormal_t *out ) {
	mdcFrame_t	f;
	int			i, j, k, largest = 0, scale = 0;

	for ( i = 0; i < numFrames; i++ ) {
		R_MdcFrame( &f, surf, i );
		for ( j = 0; j < surf->numVerts; j++ ) {
			for ( k = 0; k < 3; k++ ) {
				const int	at = R_MdcPosition( &f, j, k );

				if ( at > largest )
					largest = at;
				if ( -at > largest )
					largest = -at;
			}
		}
	}
	/* (32766 with the rounding) */
	while ( largest >> scale > 32766 )
		scale++;
	for ( i = 0; i < numFrames; i++ ) {
		R_MdcFrame( &f, surf, i );
		for ( j = 0; j < surf->numVerts; j++, out++ ) {
			for ( k = 0; k < 3; k++ )
				out->xyz[k] = (short)( ( R_MdcPosition( &f, j, k ) + ( ( 1 << scale ) >> 1 ) ) >> scale );
			out->normal = f.ofs ? normals[f.ofs[j].ofsVec >> 24] : f.xyz[j].normal;
		}
	}
	return scale;
}

/* A .mds's vertexes with what each is in its bones, and those as places in the
 * surface's list of them; qfalse for one with more of either than the vertex
 * shader takes */
static qboolean R_UnpackMds( const mdsSurface_t *surf, hwr_skin_t *out ) {
	const int			*refs = (const int *)( (const byte *)surf + surf->ofsBoneReferences );
	const mdsVertex_t	*v = (const mdsVertex_t *)( (const byte *)surf + surf->ofsVerts );
	int					i, j, k;

	if ( surf->numBoneReferences > HWR_MAX_BONES )
		return qfalse;
	for ( i = 0; i < surf->numVerts; i++, out++ ) {
		if ( v->numWeights < 1 || v->numWeights > 4 )
			return qfalse;
		R_SkinVertex( out, v->normal, v->texCoords );
		for ( j = 0; j < v->numWeights; j++ ) {
			const mdsWeight_t	*w = &v->weights[j];

			for ( k = 0; k < surf->numBoneReferences && refs[k] != w->boneIndex; k++ )
				;
			if ( k == surf->numBoneReferences )
				return qfalse;
			R_SkinWeight( out, j, w->offset, w->boneWeight, k );
		}
		v = (const mdsVertex_t *)&v->weights[v->numWeights];
	}
	return qtrue;
}
#endif

#ifdef Q3_LITTLE_ENDIAN
static qboolean R_MakeModelPrograms( void ) {
	/* env 0 to 8 are model.vert's nine vectors. The normals' angles are the
	 * fourth short: 0..255 of a turn in each of its bytes. */
#define MODEL_HEAD \
		"!!ARBvp1.0\n" \
		"PARAM mvp[4] = { state.matrix.mvp };\n" \
		"PARAM m[9] = { program.env[0..8] };\n" \
		"PARAM c = { 0.0, 0.5, 1.0, 2.0 };\n" \
		"PARAM b = { 0.00390625, 256.0, 65536.0, 0.25 };\n" \
		"PARAM q = { 0.0, 0.25, 0.0, 0.25 };\n" \
		"PARAM s0 = { 81.60525, -41.34170, 6.2831853, -0.0 };\n" \
		"PARAM s1 = { -76.70586, 42.05869, 0.0, 0.0 };\n" \
		"TEMP p, n, o, a, r, t, e, l, u;\n"
#define MODEL_PLACE \
		"DP4 result.position.x, mvp[0], p;\n" \
		"DP4 result.position.y, mvp[1], p;\n" \
		"DP4 result.position.z, mvp[2], p;\n" \
		"DP4 result.position.w, mvp[3], p;\n"
	static const char	head[] =
		MODEL_HEAD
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
		MODEL_PLACE;
	/* env 9 on are the bones, three rows each; a vertex's four are bytes in the
	 * colour's place, and where it is in them in the coordinates'. The normal is
	 * the first's, or with m[0].x 1 all of them's. */
	static const char	headBones[] =
		MODEL_HEAD
		"PARAM bone[192] = { program.env[9..200] };\n"
		"PARAM k = { 765.0, 0.5, 0.0, 0.0 };\n"
		"ADDRESS A;\n"
		"MAD l, vertex.color, k.x, k.y;\n"
		"ARL A.x, l.x;\n"
		"DP4 p.x, bone[A.x], vertex.position;\n"
		"DP4 p.y, bone[A.x + 1], vertex.position;\n"
		"DP4 p.z, bone[A.x + 2], vertex.position;\n"
		"DP3 n.x, bone[A.x], vertex.texcoord[4];\n"
		"DP3 n.y, bone[A.x + 1], vertex.texcoord[4];\n"
		"DP3 n.z, bone[A.x + 2], vertex.texcoord[4];\n"
		"ADD t.x, vertex.position.w, -c.z;\n"
		"MAD t.x, t.x, m[0].x, c.z;\n"
		"MUL n.xyz, n, t.x;\n"
#define MODEL_WEIGHT( index, in ) \
		"ARL A.x, l." index ";\n" \
		"DP4 t.x, bone[A.x], " in ";\n" \
		"DP4 t.y, bone[A.x + 1], " in ";\n" \
		"DP4 t.z, bone[A.x + 2], " in ";\n" \
		"ADD p.xyz, p, t;\n" \
		"DP3 t.x, bone[A.x], vertex.texcoord[4];\n" \
		"DP3 t.y, bone[A.x + 1], vertex.texcoord[4];\n" \
		"DP3 t.z, bone[A.x + 2], vertex.texcoord[4];\n" \
		"MUL t.w, " in ".w, m[0].x;\n" \
		"MAD n.xyz, t, t.w, n;\n"
		MODEL_WEIGHT( "y", "vertex.texcoord[1]" )
		MODEL_WEIGHT( "z", "vertex.texcoord[2]" )
		MODEL_WEIGHT( "w", "vertex.texcoord[3]" )
		"MOV p.w, c.z;\n"
		MODEL_PLACE;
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
	char				program[sizeof( headBones ) + sizeof( head ) + sizeof( shade )];

	Q_strncpyz( program, head, sizeof( program ) );
	Q_strcat( program, sizeof( program ), shade );
	tr.modelProgram = R_MakeVertexProgram( program, "models" );
	Q_strncpyz( program, head, sizeof( program ) );
	Q_strcat( program, sizeof( program ), fog );
	tr.modelFogProgram = R_MakeVertexProgram( program, "models in fog" );
	/* (a driver can have too few constants for them: those are drawn from tess) */
	Q_strncpyz( program, headBones, sizeof( program ) );
	Q_strcat( program, sizeof( program ), shade );
	tr.animProgram = R_MakeVertexProgram( program, "models that bones move" );
	Q_strncpyz( program, headBones, sizeof( program ) );
	Q_strcat( program, sizeof( program ), fog );
	tr.animFogProgram = R_MakeVertexProgram( program, "models that bones move in fog" );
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

static void R_ModelPart( hwr_part_t *part, int at, const void *data, int size ) {
	part->at = at;
	part->data = data;
	part->size = size;
}

/* The models from tr.modelVboModels on, as far as they fit */
static void R_FillModelVbo( void ) {
	hwr_part_t		parts[MODEL_PARTS];
	modelWalk_t		walk;
	int				numParts = 0;
#ifdef WOLF
	short			normals[NUMMDCVERTEXNORMALS];
#endif
	byte			*unpacked = NULL;
	int				unpackedSize = 0, unpackedUsed = 0;

	Com_Memset( &walk, 0, sizeof( walk ) );
	walk.model = tr.modelVboModels;
	tr.modelVboModels = tr.numModels;
	while ( R_WalkModelSurfaces( &walk ) ) {
		const modelSurface_t	*s = &walk.s;
		const int				at = tr.modelVboUsed;
		const int				framesSize = R_ModelFramesSize( &walk );
		const void				*frames;

		*s->flags = 0;
		if ( s->numVerts <= 0 || s->numTriangles <= 0 || R_ModelSize( &walk ) > tr.modelVboSize - at )
			continue;
		if ( numParts > MODEL_PARTS - 3 ) {
			R_WriteModelVbo( parts, numParts );
			numParts = 0;
			unpackedUsed = 0;
		}
		if ( *(surfaceType_t *)walk.surf != SF_MD3 ) {
			if ( framesSize > unpackedSize - unpackedUsed ) {
				R_WriteModelVbo( parts, numParts );
				numParts = 0;
				unpackedUsed = 0;
				if ( framesSize > unpackedSize ) {
					if ( unpacked )
						ri.Free( unpacked );
#ifdef WOLF
					else
						R_MdcNormals( normals );
#endif
					unpackedSize = framesSize > UNPACK_SIZE ? framesSize : UNPACK_SIZE;
					unpacked = ri.Malloc( unpackedSize );
				}
			}
			frames = unpacked + unpackedUsed;
#ifdef WOLF
			if ( *(surfaceType_t *)walk.surf == SF_MDC )
				*s->flags = R_UnpackMdc( (const mdcSurface_t *)walk.surf, walk.numFrames, normals,
					(md3XyzNormal_t *)frames ) << MODEL_SCALE_SHIFT;
			else if ( *(surfaceType_t *)walk.surf == SF_MDS ) {
				if ( !R_UnpackMds( (const mdsSurface_t *)walk.surf, (hwr_skin_t *)frames ) )
					continue;
			} else
#endif
			if ( *(surfaceType_t *)walk.surf == SF_IQM ) {
				if ( !R_UnpackIqm( (srfIQModel_t *)walk.surf, (hwr_skin_t *)frames ) )
					continue;
			} else
			if ( !R_UnpackMdr( (mdrSurface_t *)walk.surf, (hwr_skin_t *)frames ) )
				continue;
			unpackedUsed += framesSize;
		} else
			frames = (const byte *)walk.surf + ( (const md3Surface_t *)walk.surf )->ofsXyzNormals;
		*s->flags |= at / 8 + 1;
#ifdef HAVE_HWR
		if ( hwr_active && R_SurfaceAnimated( walk.surf ) )
			HWR_PrecreateBones();
#endif
		tr.modelVboUsed += R_ModelSize( &walk );
		if ( s->st )
			R_ModelPart( &parts[numParts++], at, s->st, s->stSize );
		if ( R_ModelTrianglesThere() )
			R_ModelPart( &parts[numParts++], at + R_ModelTrianglesAt( s ), s->triangles,
				s->numTriangles * (int)sizeof( md3Triangle_t ) );
		R_ModelPart( &parts[numParts++], at + R_ModelFramesAt( s ), frames, framesSize );
	}
	R_WriteModelVbo( parts, numParts );
	if ( unpacked )
		ri.Free( unpacked );
}

void R_BuildModelVbo( void ) {
#ifdef Q3_LITTLE_ENDIAN
	modelWalk_t		walk;
	int				size = 0;

	if ( tr.modelVbo && tr.modelVboModels == tr.numModels )
		return;
	R_FreeModelVbo();

	Com_Memset( &walk, 0, sizeof( walk ) );
	while ( R_WalkModelSurfaces( &walk ) ) {
		*walk.s.flags = 0;
		if ( size < MODEL_VBO_MAX )
			size += R_ModelSize( &walk );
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
	if ( tr.animProgram )
		qglDeleteProgramsARB( 1, &tr.animProgram );
	if ( tr.animFogProgram )
		qglDeleteProgramsARB( 1, &tr.animFogProgram );
	tr.animProgram = tr.animFogProgram = 0;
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
		&& ( !tess.glFogged || shader->fogPass ) && !( backEnd.refdef.rdflags & RDF_SNOOPERVIEW )
		/* (a sky that is another place, of which only its sky is drawn) */
		&& !( skyboxportal && ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL ) && !drawskyboxportal )
#endif
		&& !r_showtris->integer && !r_shownormals->integer && !r_lightmap->integer && !r_greyscale->value
		&& !r_debugSort->integer;
}

static qboolean RB_ModelOnGpu( const modelSurface_t *surf ) {
	const trRefEntity_t	*ent = backEnd.currentEntity;

	if ( !tess.modelGpu || !*surf->flags || !ent || ent == &tr.worldEntity )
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

A surface of an MD3 or a .mdc, drawn at once and not added to tess; qfalse when it has to
be. Shader stages and fog in RB_StageIteratorGeneric's order.
=================
*/
#define MODEL_VECTORS	9

typedef struct {
	int					numIndexes;
	const glIndex_t		*indexes;			/* or from the start of tr.modelVbo */
	qboolean			indexesThere;		/* they are in it */
	qboolean			anim;				/* from tr.modelVbo + newer, moved by bones */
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
	const int	numIndexes = d->numIndexes;

#ifdef HAVE_HWR
	if ( hwr_active ) {
		if ( d->anim )
			HWR_ArrayAnim( d->v[0], MODEL_VECTORS, d->newer, fog );
		else
		HWR_ArrayModel( d->v[0], MODEL_VECTORS, d->newer, d->older, d->st, fog );
		if ( d->indexesThere )
			HWR_DrawModelElements( numIndexes, (int)(intptr_t)d->indexes );
		else
			HWR_DrawElements( numIndexes, d->indexes );
	} else
#endif
	{
		int		i;

		if ( d->anim )
			qglBindProgramARB( GL_VERTEX_PROGRAM_ARB, fog ? tr.animFogProgram : tr.animProgram );
		else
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

/* What is in the batch comes first */
static void RB_ModelBegin( modelDraw_t *d ) {
	if ( tess.numIndexes ) {
		RB_EndSurface();
		RB_BeginSurface( tess.shader, tess.fogNum );
	}
	Com_Memset( d, 0, sizeof( *d ) );
	d->indexesThere = R_ModelTrianglesThere();
	GL_Cull( tess.shader->cullType );
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_DropRooms();
		HWR_SetPolygonOffset( tess.shader->polygonOffset, r_offsetFactor->value, r_offsetUnits->value );
		return;
	}
#endif
	qglBindBuffer( GL_ARRAY_BUFFER, tr.modelVbo );
	qglEnable( GL_VERTEX_PROGRAM_ARB );
	if ( tess.shader->polygonOffset ) {
		qglEnable( GL_POLYGON_OFFSET_FILL );
		qglPolygonOffset( r_offsetFactor->value, r_offsetUnits->value );
	}
}

static void RB_ModelStages( modelDraw_t *d, int numVerts ) {
	const trRefEntity_t	*ent = backEnd.currentEntity;
	const shader_t		*shader = tess.shader;
	int					i;

	VectorCopy( ent->lightDir, d->v[MV_LIGHTDIR] );
	VectorCopy( backEnd.or.viewOrigin, d->v[MV_EYE] );
	/* Elite Force's models shine by the light they are lit with */
	VectorCopy( com_stef ? ent->lightDir : lightOrigin, d->v[MV_SHINE] );
	d->v[MV_SHINE][3] = com_stef ? 1 : 0;

	for ( i = 0; i < MAX_SHADER_STAGES && tess.xstages[i]; i++ )
		RB_ModelStage( d, tess.xstages[i] );

#ifdef WOLF
	if ( tess.glFogged && shader->fogPass ) {
		float	t;

		RB_ModelColor( d, RB_GlFogPlane( d->v[MV_PLANE], &t ) );
		MODEL_VECTOR( d->v[MV_S], 0, 0, 0, 0 );
		MODEL_VECTOR( d->v[MV_T], 0, 0, t, 0 );
		d->v[MV_LIGHTDIR][3] = 0;
		GL_Bind( tr.glfogImage );
		RB_ModelFogState();
		RB_DrawModelPass( d, qfalse );
	}
#endif
	if ( tess.fogNum && shader->fogPass ) {
		const fog_t	*fog = tr.world->fogs + tess.fogNum;

		RB_ModelColor( d, (const byte *)&fog->colorInt );
		d->v[MV_EYE][0] = RB_CalcFogVectors( fog, d->v[MV_S], d->v[MV_T] );
		d->v[MV_EYE][1] = d->v[MV_EYE][0] < 0;
		GL_Bind( tr.fogImage );
		RB_ModelFogState();
		RB_DrawModelPass( d, qtrue );
	}

	backEnd.pc.c_shaders++;
	backEnd.pc.c_vertexes += numVerts;
	backEnd.pc.c_indexes += d->numIndexes;
}

/* An array of coordinates other than the first; NULL for it to go */
static void RB_ModelTexCoords( int unit, int size, GLenum type, int stride, int at ) {
	qglClientActiveTexture( GL_TEXTURE0 + unit );
	if ( size ) {
		qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
		qglTexCoordPointer( size, type, stride, (const void *)(intptr_t)at );
	} else {
		qglDisableClientState( GL_TEXTURE_COORD_ARRAY );
	}
	qglClientActiveTexture( GL_TEXTURE0 );
}

static void RB_ModelEnd( void ) {
#ifdef HAVE_HWR
	if ( hwr_active ) {
		HWR_SetPolygonOffset( qfalse, 0, 0 );
		return;
	}
#endif
	if ( tess.shader->polygonOffset )
		qglDisable( GL_POLYGON_OFFSET_FILL );
	qglDisable( GL_VERTEX_PROGRAM_ARB );
	qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, 0 );
	qglBindBuffer( GL_ARRAY_BUFFER, 0 );
}

qboolean RB_DrawModelGpu( void *surface, float backlerp ) {
	const trRefEntity_t	*ent = backEnd.currentEntity;
	float				scale = MD3_XYZ_SCALE;
	modelSurface_t		s;
	modelDraw_t			d;
	int					at, frame;

	R_ModelSurface( &s, surface );
	if ( !RB_ModelOnGpu( &s ) )
		return qfalse;
#ifdef WOLF
	if ( *(surfaceType_t *)surface == SF_MDC )
		scale = MODEL_SCALE( *s.flags );
#endif
	at = MODEL_AT( *s.flags );
	frame = s.numVerts * (int)sizeof( md3XyzNormal_t );

	RB_ModelBegin( &d );
	d.newer = at + R_ModelFramesAt( &s ) + ent->e.frame * frame;
	d.older = at + R_ModelFramesAt( &s ) + ent->e.oldframe * frame;
	d.st = at;
	d.numIndexes = s.numTriangles * 3;
	d.indexes = (const glIndex_t *)(intptr_t)( at + R_ModelTrianglesAt( &s ) );

#ifdef HAVE_HWR
	if ( hwr_active ) {
		if ( !d.indexesThere ) {
			glIndex_t	*room = HWR_ScratchIndexes( d.numIndexes );

			if ( !room ) {
				RB_ModelEnd();
				return qtrue;	/* no frame, or no room in it for anything */
			}
			Com_Memcpy( room, s.triangles, d.numIndexes * sizeof( glIndex_t ) );
			d.indexes = room;
		}
		scale *= 32767.0f;	/* the GPU reads them as -1..1 */
		if ( UPS_Active() )
			UPS_ModelPose( at + R_ModelFramesAt( &s ), frame, scale );
	} else
#endif
	{
		qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, tr.modelVbo );
		qglVertexPointer( 4, GL_SHORT, sizeof( md3XyzNormal_t ), (const void *)(intptr_t)d.newer );
		qglTexCoordPointer( 2, GL_FLOAT, sizeof( md3St_t ), (const void *)(intptr_t)d.st );
		RB_ModelTexCoords( 1, 4, GL_SHORT, sizeof( md3XyzNormal_t ), d.older );
		qglDisableClientState( GL_COLOR_ARRAY );
	}

	d.v[MV_LERP][0] = scale * ( 1.0f - backlerp );
	d.v[MV_LERP][1] = scale * backlerp;
	d.v[MV_LERP][2] = 1.0f - backlerp;
	d.v[MV_LERP][3] = backlerp;
	RB_ModelStages( &d, s.numVerts );
#ifdef HAVE_HWR
	if ( !hwr_active )
#endif
	{
		qglEnableClientState( GL_COLOR_ARRAY );
		RB_ModelTexCoords( 1, 0, 0, 0, 0 );
	}
	RB_ModelEnd();
	return qtrue;
}

/*
=================
RB_DrawAnimGpu, RB_DrawMdrGpu, RB_DrawIqmGpu

The same for a surface that bones move. RB_BonesBegin asks whether it can be,
then rb_boneRows are filled, and RB_BonesDraw draws it.
=================
*/
static float	rb_boneRows[HWR_MAX_BONES][3][4];

static qboolean RB_BonesBegin( modelDraw_t *d, modelSurface_t *s, void *surface ) {
	R_ModelSurface( s, surface );
	if ( !RB_ModelOnGpu( s ) )
		return qfalse;
#ifdef HAVE_HWR
	if ( !hwr_active )
#endif
		if ( !tr.animProgram || !tr.animFogProgram )
			return qfalse;

	RB_ModelBegin( d );
	d->anim = qtrue;
	d->newer = MODEL_AT( *s->flags ) + R_ModelFramesAt( s );
	return qtrue;
}

/* Its triangles, and how many indexes they are: all of them, or
 * those that are left with renderCount vertexes */
static int RB_BonesIndexes( const modelSurface_t *s, const void *surface, int renderCount, glIndex_t *out ) {
#ifdef WOLF
	if ( renderCount != s->numVerts )
		return RB_AnimIndexes( (const mdsSurface_t *)surface, renderCount, 0, out );
#endif
	Com_Memcpy( out, s->triangles, s->numTriangles * sizeof( md3Triangle_t ) );
	return s->numTriangles * 3;
}

static void RB_BonesDraw( modelDraw_t *d, const modelSurface_t *s, const void *surface, int numBones, int renderCount ) {
	int		i;

	/* all of its triangles, or those that are left */
	d->indexesThere = d->indexesThere && renderCount == s->numVerts;
	d->numIndexes = s->numTriangles * 3;
	d->indexes = (const glIndex_t *)(intptr_t)( MODEL_AT( *s->flags ) + R_ModelTrianglesAt( s ) );

#ifdef HAVE_HWR
	if ( hwr_active ) {
		glIndex_t	*room = d->indexesThere ? NULL : HWR_ScratchIndexes( d->numIndexes );

		if ( ( room || d->indexesThere ) && HWR_ModelBones( rb_boneRows[0][0], numBones ) ) {
			if ( room ) {
				d->indexes = room;
				d->numIndexes = RB_BonesIndexes( s, surface, renderCount, room );
			}
			if ( UPS_Active() )
				UPS_ModelBones( surface, rb_boneRows[0][0], numBones );
			RB_ModelStages( d, renderCount );
		}
	} else
#endif
	{
#define SKIN_AT( member )	( d->newer + (int)offsetof( hwr_skin_t, member ) )
		const int	stride = sizeof( hwr_skin_t );

		for ( i = 0; i < numBones * 3; i++ )
			qglProgramEnvParameter4fvARB( GL_VERTEX_PROGRAM_ARB, MODEL_VECTORS + i, rb_boneRows[i / 3][i % 3] );
		if ( d->indexesThere ) {
			qglBindBuffer( GL_ELEMENT_ARRAY_BUFFER, tr.modelVbo );
		} else {
			/* (tess has nothing in it) */
			d->numIndexes = RB_BonesIndexes( s, surface, renderCount, tess.indexes );
			d->indexes = tess.indexes;
		}
		qglVertexPointer( 4, GL_FLOAT, stride, (const void *)(intptr_t)SKIN_AT( weights[0] ) );
		qglTexCoordPointer( 2, GL_FLOAT, stride, (const void *)(intptr_t)SKIN_AT( st ) );
		qglColorPointer( 4, GL_UNSIGNED_BYTE, stride, (const void *)(intptr_t)SKIN_AT( bones ) );
		for ( i = 1; i < 4; i++ )
			RB_ModelTexCoords( i, 4, GL_FLOAT, stride, SKIN_AT( weights[0] ) + i * 16 );
		RB_ModelTexCoords( 4, 3, GL_FLOAT, stride, SKIN_AT( normal ) );
		RB_ModelStages( d, renderCount );
		for ( i = 1; i < 5; i++ )
			RB_ModelTexCoords( i, 0, 0, 0, 0 );
	}
	RB_ModelEnd();
}

/* A .mdr's: between two frames of its bones */
qboolean RB_DrawMdrGpu( mdrSurface_t *surface, const mdrBone_t *bones, const mdrBone_t *oldBones, float backlerp ) {
	const byte		*refs = ANIM_REFS( surface );
	const float		frontlerp = 1.0f - backlerp;
	modelSurface_t	s;
	modelDraw_t		d;
	int				i, j;

	if ( !RB_BonesBegin( &d, &s, surface ) )
		return qfalse;
	for ( i = 0; i < surface->numBoneReferences; i++ ) {
		const float	*newer = bones[refs[i]].matrix[0];
		const float	*older = oldBones[refs[i]].matrix[0];
		float		*out = rb_boneRows[i][0];

		if ( !backlerp ) {
			Com_Memcpy( out, newer, sizeof( mdrBone_t ) );
			continue;
		}
		for ( j = 0; j < 12; j++ )
			out[j] = frontlerp * newer[j] + backlerp * older[j];
	}
	d.v[MV_LERP][0] = 1;	/* its normals go with all of a vertex's bones */
	RB_BonesDraw( &d, &s, surface, surface->numBoneReferences, s.numVerts );
	return qtrue;
}

/* A .iqm's: poseMats are all of the model's, for the entity; NULL for one that
 * has none */
qboolean RB_DrawIqmGpu( srfIQModel_t *surface, const float *poseMats ) {
	static const float	still[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
	modelSurface_t		s;
	modelDraw_t			d;
	int					i;

	if ( !RB_BonesBegin( &d, &s, surface ) )
		return qfalse;
	for ( i = 0; i < surface->numJoints; i++ )
		Com_Memcpy( rb_boneRows[i][0], surface->joints[i] == IQM_NO_JOINT ? still : poseMats + 12 * surface->joints[i],
			sizeof( still ) );
	d.v[MV_LERP][0] = 1;
	RB_BonesDraw( &d, &s, surface, surface->numJoints, s.numVerts );
	return qtrue;
}

#ifdef WOLF
/* A .mds's: "bones" are its skeleton's, for the entity, and of its vertexes only
 * the first renderCount are left at the distance it is */
qboolean RB_DrawAnimGpu( mdsSurface_t *surface, const mdsBoneFrame_t *bones, int renderCount ) {
	const int		*refs = (const int *)( (const byte *)surface + surface->ofsBoneReferences );
	modelSurface_t	s;
	modelDraw_t		d;
	int				i, j;

	if ( !RB_BonesBegin( &d, &s, surface ) )
		return qfalse;
	for ( i = 0; i < surface->numBoneReferences; i++ ) {
		const mdsBoneFrame_t	*bone = &bones[refs[i]];

		for ( j = 0; j < 3; j++ ) {
			VectorCopy( bone->matrix[j], rb_boneRows[i][j] );
			rb_boneRows[i][j][3] = bone->translation[j];
		}
	}
	RB_BonesDraw( &d, &s, surface, surface->numBoneReferences, renderCount );
	return qtrue;
}
#endif
