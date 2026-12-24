/* tr_mdcmdv.c -- Wolfenstein's compressed models (.mdc) for the GLSL renderer,
 * which has all frames of a model in a vertex buffer: as an md3 for R_LoadMD3,
 * and the vertexes aside, since they are finer than an md3's. */

#include "../renderergl2/tr_local.h"

float r_anormals[NUMMDCVERTEXNORMALS][3] = {
#include "anorms256.h"
};

/* the vertexes of what R_LoadMD3 loads, frame by frame; or NULL */
const mdvVertex_t *r_mdcVertexes;

static void R_MDCVertexes( const mdcSurface_t *surf, int numFrames, mdvVertex_t *v ) {
	const int	numVerts = LittleLong( surf->numVerts );
	const short	*base = (const short *)( (const byte *)surf + LittleLong( surf->ofsFrameBaseFrames ) );
	const short	*comp = (const short *)( (const byte *)surf + LittleLong( surf->ofsFrameCompFrames ) );
	int			i, j;

	for ( i = 0 ; i < numFrames ; i++, base++, comp++ ) {
		const md3XyzNormal_t *xyz = (const md3XyzNormal_t *)( (const byte *)surf + LittleLong( surf->ofsXyzNormals ) )
			+ LittleShort( *base ) * numVerts;
		const mdcXyzCompressed_t *ofs = NULL;

		if ( LittleLong( surf->numCompFrames ) > 0 && LittleShort( *comp ) >= 0 )
			ofs = (const mdcXyzCompressed_t *)( (const byte *)surf + LittleLong( surf->ofsXyzCompressed ) )
				+ LittleShort( *comp ) * numVerts;

		for ( j = 0 ; j < numVerts ; j++, xyz++, v++ ) {
			vec3_t normal;

			v->xyz[0] = LittleShort( xyz->xyz[0] ) * MD3_XYZ_SCALE;
			v->xyz[1] = LittleShort( xyz->xyz[1] ) * MD3_XYZ_SCALE;
			v->xyz[2] = LittleShort( xyz->xyz[2] ) * MD3_XYZ_SCALE;

			if ( ofs ) {
				const unsigned int	packed = LittleLong( ofs[j].ofsVec );
				vec3_t				vec;

				R_MDC_DecodeXyzCompressed( packed, vec, normal );
				VectorAdd( v->xyz, vec, v->xyz );
			} else {
				const unsigned int	latLong = (unsigned short)LittleShort( xyz->normal );
				const int			lat = ( latLong >> 8 ) * ( FUNCTABLE_SIZE / 256 );
				const int			lng = ( latLong & 0xff ) * ( FUNCTABLE_SIZE / 256 );

				normal[0] = tr.sinTable[( lat + FUNCTABLE_SIZE / 4 ) & FUNCTABLE_MASK] * tr.sinTable[lng];
				normal[1] = tr.sinTable[lat] * tr.sinTable[lng];
				normal[2] = tr.sinTable[( lng + FUNCTABLE_SIZE / 4 ) & FUNCTABLE_MASK];
			}
			R_VaoPackNormal( v->normal, normal );
			Com_Memset( v->tangent, 0, sizeof( v->tangent ) );
		}
	}
}

/*
=================
R_MDCToMD3

NULL for one that is of no use. Its numbers are in the file's byte order,
except for ofsEnd as LittleLong has it, which is the same again.
=================
*/
md3Header_t *R_MDCToMD3( const mdcHeader_t *mdc, const char *name ) {
	const int			version = LittleLong( mdc->version );
	const int			numFrames = LittleLong( mdc->numFrames );
	const int			numTags = LittleLong( mdc->numTags );
	const int			numSurfaces = LittleLong( mdc->numSurfaces );
	const mdcSurface_t	*in;
	const mdcTag_t		*mdcTag;
	const mdcTagName_t	*tagName;
	md3Header_t			*md3;
	md3Tag_t			*tag;
	mdvVertex_t			*verts;
	byte				*out;
	int					i, j, size, numVertexes = 0;

	if ( version != MDC_VERSION ) {
		ri.Printf( PRINT_WARNING, "R_LoadMDC: %s has wrong version (%i should be %i)\n",
				   name, version, MDC_VERSION );
		return NULL;
	}

	size = sizeof( md3Header_t ) + numFrames * sizeof( md3Frame_t ) + numTags * numFrames * sizeof( md3Tag_t );
	in = (const mdcSurface_t *)( (const byte *)mdc + LittleLong( mdc->ofsSurfaces ) );
	for ( i = 0 ; i < numSurfaces ; i++ ) {
		const int numVerts = LittleLong( in->numVerts );

		size += sizeof( md3Surface_t ) + LittleLong( in->numShaders ) * sizeof( md3Shader_t )
			+ LittleLong( in->numTriangles ) * sizeof( md3Triangle_t )
			+ numVerts * sizeof( md3St_t ) + numVerts * numFrames * sizeof( md3XyzNormal_t );
		numVertexes += numVerts * numFrames;
		in = (const mdcSurface_t *)( (const byte *)in + LittleLong( in->ofsEnd ) );
	}

	md3 = ri.Malloc( size + numVertexes * sizeof( mdvVertex_t ) );
	Com_Memset( md3, 0, size );
	verts = (mdvVertex_t *)( (byte *)md3 + size );
	r_mdcVertexes = verts;

	md3->ident = LittleLong( MD3_IDENT );
	md3->version = LittleLong( MD3_VERSION );
	md3->numFrames = mdc->numFrames;
	md3->numTags = mdc->numTags;
	md3->numSurfaces = mdc->numSurfaces;
	md3->ofsFrames = LittleLong( sizeof( md3Header_t ) );
	md3->ofsTags = LittleLong( sizeof( md3Header_t ) + numFrames * sizeof( md3Frame_t ) );
	md3->ofsSurfaces = LittleLong( sizeof( md3Header_t ) + numFrames * sizeof( md3Frame_t )
		+ numTags * numFrames * sizeof( md3Tag_t ) );
	md3->ofsEnd = LittleLong( size );

	out = (byte *)( md3 + 1 );
	Com_Memcpy( out, (const byte *)mdc + LittleLong( mdc->ofsFrames ), numFrames * sizeof( md3Frame_t ) );
	tag = (md3Tag_t *)( out + numFrames * sizeof( md3Frame_t ) );
	mdcTag = (const mdcTag_t *)( (const byte *)mdc + LittleLong( mdc->ofsTags ) );
	tagName = (const mdcTagName_t *)( (const byte *)mdc + LittleLong( mdc->ofsTagNames ) );
	for ( i = 0 ; i < numTags * numFrames ; i++, tag++, mdcTag++ ) {
		vec3_t	angles, axis[3];
		int		k;

		Q_strncpyz( tag->name, tagName[i % numTags].name, sizeof( tag->name ) );
		for ( j = 0 ; j < 3 ; j++ ) {
			tag->origin[j] = LittleFloat( LittleShort( mdcTag->xyz[j] ) * MD3_XYZ_SCALE );
			angles[j] = LittleShort( mdcTag->angles[j] ) * MDC_TAG_ANGLE_SCALE;
		}
		AnglesToAxis( angles, axis );
		for ( j = 0 ; j < 3 ; j++ )
			for ( k = 0 ; k < 3 ; k++ )
				tag->axis[j][k] = LittleFloat( axis[j][k] );
	}

	out = (byte *)tag;
	in = (const mdcSurface_t *)( (const byte *)mdc + LittleLong( mdc->ofsSurfaces ) );
	for ( i = 0 ; i < numSurfaces ; i++ ) {
		const int		numVerts = LittleLong( in->numVerts );
		md3Surface_t	*surf = (md3Surface_t *)out;
		int				ofs = sizeof( *surf );

		surf->ident = LittleLong( MD3_IDENT );
		Q_strncpyz( surf->name, in->name, sizeof( surf->name ) );
		surf->numFrames = mdc->numFrames;
		surf->numShaders = in->numShaders;
		surf->numVerts = in->numVerts;
		surf->numTriangles = in->numTriangles;

		surf->ofsShaders = LittleLong( ofs );
		j = LittleLong( in->numShaders ) * sizeof( md3Shader_t );
		Com_Memcpy( out + ofs, (const byte *)in + LittleLong( in->ofsShaders ), j );
		ofs += j;
		surf->ofsTriangles = LittleLong( ofs );
		j = LittleLong( in->numTriangles ) * sizeof( md3Triangle_t );
		Com_Memcpy( out + ofs, (const byte *)in + LittleLong( in->ofsTriangles ), j );
		ofs += j;
		surf->ofsSt = LittleLong( ofs );
		j = numVerts * sizeof( md3St_t );
		Com_Memcpy( out + ofs, (const byte *)in + LittleLong( in->ofsSt ), j );
		ofs += j;
		surf->ofsXyzNormals = LittleLong( ofs );	/* zeros: see r_mdcVertexes */
		ofs += numVerts * numFrames * sizeof( md3XyzNormal_t );
		surf->ofsEnd = LittleLong( ofs );
		out += ofs;

		R_MDCVertexes( in, numFrames, verts );
		verts += numVerts * numFrames;
		in = (const mdcSurface_t *)( (const byte *)in + LittleLong( in->ofsEnd ) );
	}
	return md3;
}

void R_FreeMDCToMD3( md3Header_t *md3 ) {
	r_mdcVertexes = NULL;
	if ( md3 )
		ri.Free( md3 );
}
