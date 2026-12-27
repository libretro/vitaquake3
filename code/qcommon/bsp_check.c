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
/* bsp_check.c -- whether what a map's file says of itself is so
 *
 * A map is tables that point into one another by number. The collision model
 * and the renderer take those numbers as they are, so one that is wrong (a
 * scratched disc, a broken download) would be read from anywhere later on.
 * This goes over all of them once, before either loads the map. */

#include "q_shared.h"
#include "qcommon.h"

typedef struct {
	const byte	*bsp_base;
	int			bsp_ofs[HEADER_LUMPS];
	int			bsp_len[HEADER_LUMPS];
} bspCheck_t;

/* what a lump is an array of; 0: it is none */
static const int bspItem[HEADER_LUMPS] = {
	0,
	sizeof( dshader_t ),
	sizeof( dplane_t ),
	sizeof( dnode_t ),
	sizeof( dleaf_t ),
	sizeof( int ),
	sizeof( int ),
	sizeof( dmodel_t ),
	sizeof( dbrush_t ),
	sizeof( dbrushside_t ),
	sizeof( drawVert_t ),
	sizeof( int ),
	sizeof( dfog_t ),
	sizeof( dsurface_t ),
	0,
	0,
	0
};

static int BSP_Count( const bspCheck_t *b, int lump ) {
	return b->bsp_len[lump] / bspItem[lump];
}

#define BSP_LUMP( b, lump, type )	( (const type *)( (b)->bsp_base + (b)->bsp_ofs[lump] ) )

/* first, first + 1, .. of them are all among count; none is anywhere */
static qboolean BSP_Range( int first, int num, int count ) {
	return num == 0 || ( num > 0 && first >= 0 && first < count && num <= count - first );
}

/* neither infinite nor no number */
static qboolean BSP_Finite( const float *f, int num ) {
	int		i;
	int		bits;

	for ( i = 0 ; i < num ; i++ ) {
		Com_Memcpy( &bits, &f[i], sizeof( bits ) );
		if ( ( LittleLong( bits ) & 0x7f800000 ) == 0x7f800000 ) {
			return qfalse;
		}
	}
	return qtrue;
}

static const char *BSP_CheckTree( const bspCheck_t *b ) {
	const dnode_t	*node = BSP_LUMP( b, LUMP_NODES, dnode_t );
	const dleaf_t	*leaf = BSP_LUMP( b, LUMP_LEAFS, dleaf_t );
	const int		numNodes = BSP_Count( b, LUMP_NODES );
	const int		numLeafs = BSP_Count( b, LUMP_LEAFS );
	int				numClusters = numLeafs;
	int				i, j;

	if ( b->bsp_len[LUMP_VISIBILITY] ) {
		const int	*vis = BSP_LUMP( b, LUMP_VISIBILITY, int );
		int			clusterBytes;

		if ( b->bsp_len[LUMP_VISIBILITY] < 8 ) {
			return "visibility";
		}
		numClusters = LittleLong( vis[0] );
		clusterBytes = LittleLong( vis[1] );
		if ( numClusters < 0 || clusterBytes < 0 || clusterBytes < ( numClusters >> 3 ) + ( ( numClusters & 7 ) != 0 )
			|| ( clusterBytes && numClusters > ( b->bsp_len[LUMP_VISIBILITY] - 8 ) / clusterBytes ) ) {
			return "visibility";
		}
	}

	for ( i = 0 ; i < numNodes ; i++, node++ ) {
		if ( (unsigned)LittleLong( node->planeNum ) >= (unsigned)BSP_Count( b, LUMP_PLANES ) ) {
			return "a node's plane";
		}
		for ( j = 0 ; j < 2 ; j++ ) {
			const int	child = LittleLong( node->children[j] );

			/* a node is written before those under it, so that none leads back */
			if ( child >= 0 ? ( child <= i || child >= numNodes ) : -1 - child >= numLeafs ) {
				return "a node's child";
			}
		}
	}

	for ( i = 0 ; i < numLeafs ; i++, leaf++ ) {
		if ( LittleLong( leaf->cluster ) < -1 || LittleLong( leaf->cluster ) >= numClusters ) {
			return "a leaf's cluster";
		}
		if ( LittleLong( leaf->area ) < -1 || LittleLong( leaf->area ) >= MAX_MAP_AREAS ) {
			return "a leaf's area";
		}
		if ( !BSP_Range( LittleLong( leaf->firstLeafSurface ), LittleLong( leaf->numLeafSurfaces ), BSP_Count( b, LUMP_LEAFSURFACES ) ) ) {
			return "a leaf's surfaces";
		}
		if ( !BSP_Range( LittleLong( leaf->firstLeafBrush ), LittleLong( leaf->numLeafBrushes ), BSP_Count( b, LUMP_LEAFBRUSHES ) ) ) {
			return "a leaf's brushes";
		}
	}
	return NULL;
}

static const char *BSP_CheckBrushes( const bspCheck_t *b ) {
	const dbrush_t		*brush = BSP_LUMP( b, LUMP_BRUSHES, dbrush_t );
	const dbrushside_t	*side = BSP_LUMP( b, LUMP_BRUSHSIDES, dbrushside_t );
	const dfog_t		*fog = BSP_LUMP( b, LUMP_FOGS, dfog_t );
	const unsigned		numShaders = BSP_Count( b, LUMP_SHADERS );
	const int			numSides = BSP_Count( b, LUMP_BRUSHSIDES );
	int					i, n;

	for ( i = 0 ; i < numSides ; i++, side++ ) {
		if ( (unsigned)LittleLong( side->planeNum ) >= (unsigned)BSP_Count( b, LUMP_PLANES ) ) {
			return "a brush side's plane";
		}
		if ( (unsigned)LittleLong( side->shaderNum ) >= numShaders ) {
			return "a brush side's shader";
		}
	}

	/* the first six sides are its box */
	n = BSP_Count( b, LUMP_BRUSHES );
	for ( i = 0 ; i < n ; i++ ) {
		if ( LittleLong( brush[i].numSides ) < 6
			|| !BSP_Range( LittleLong( brush[i].firstSide ), LittleLong( brush[i].numSides ), numSides ) ) {
			return "a brush's sides";
		}
		if ( (unsigned)LittleLong( brush[i].shaderNum ) >= numShaders ) {
			return "a brush's shader";
		}
	}

	n = BSP_Count( b, LUMP_FOGS );
	for ( i = 0 ; i < n ; i++, fog++ ) {
		const int	num = LittleLong( fog->brushNum );

		if ( !memchr( fog->shader, 0, sizeof( fog->shader ) ) ) {
			return "a fog's shader";
		}
		/* (the renderer says itself what it thinks of one without a brush) */
		if ( num >= 0 && num < BSP_Count( b, LUMP_BRUSHES ) && ( LittleLong( fog->visibleSide ) < -1
			|| LittleLong( fog->visibleSide ) >= LittleLong( brush[num].numSides ) ) ) {
			return "a fog's brush";
		}
	}
	return NULL;
}

static const char *BSP_CheckSurfaces( const bspCheck_t *b ) {
	const dsurface_t	*surf = BSP_LUMP( b, LUMP_SURFACES, dsurface_t );
	const drawVert_t	*vert = BSP_LUMP( b, LUMP_DRAWVERTS, drawVert_t );
	const int			*index = BSP_LUMP( b, LUMP_DRAWINDEXES, int );
	const int			numSurfs = BSP_Count( b, LUMP_SURFACES );
	const int			numVerts = BSP_Count( b, LUMP_DRAWVERTS );
	int					i, j;

	for ( i = 0 ; i < numVerts ; i++, vert++ ) {
		if ( !BSP_Finite( vert->xyz, 3 ) ) {
			return "a vertex";
		}
	}

	for ( i = 0 ; i < numSurfs ; i++, surf++ ) {
		const int	type = LittleLong( surf->surfaceType );
		const int	verts = LittleLong( surf->numVerts );
		const int	*in;

		if ( type <= MST_BAD || type > MST_FLARE ) {
			return "a surface's type";
		}
		if ( (unsigned)LittleLong( surf->shaderNum ) >= (unsigned)BSP_Count( b, LUMP_SHADERS ) ) {
			return "a surface's shader";
		}
		/* (fogNum is one of none in maps that are as they were made: the
		 * renderer takes that for no fog) */
		if ( type == MST_FLARE ) {
			continue;
		}
		if ( !BSP_Range( LittleLong( surf->firstVert ), verts, numVerts ) ) {
			return "a surface's vertexes";
		}
		if ( type == MST_PATCH ) {
			const int	width = LittleLong( surf->patchWidth );
			const int	height = LittleLong( surf->patchHeight );

			/* (odd, as each three share one with the next) */
			if ( width < 3 || height < 3 || width > 63 || height > 63
				|| !( width & 1 ) || !( height & 1 ) || width * height > 32 * 32
				|| !BSP_Range( LittleLong( surf->firstVert ), width * height, numVerts ) ) {
				return "a patch's size";
			}
			continue;
		}
		if ( !BSP_Range( LittleLong( surf->firstIndex ), LittleLong( surf->numIndexes ), BSP_Count( b, LUMP_DRAWINDEXES ) ) ) {
			return "a surface's indexes";
		}
		in = index + LittleLong( surf->firstIndex );
		for ( j = LittleLong( surf->numIndexes ) - 1 ; j >= 0 ; j-- ) {
			if ( (unsigned)LittleLong( in[j] ) >= (unsigned)verts ) {
				return "an index of a surface";
			}
		}
	}
	return NULL;
}

/* Every number of a lump of numbers is less than count */
static qboolean BSP_CheckList( const bspCheck_t *b, int lump, int count ) {
	const int	*in = BSP_LUMP( b, lump, int );
	const int	n = BSP_Count( b, lump );
	int			i;

	for ( i = 0 ; i < n ; i++ ) {
		if ( (unsigned)LittleLong( in[i] ) >= (unsigned)count ) {
			return qfalse;
		}
	}
	return qtrue;
}

/*
=================
BSP_Check

NULL, or what is wrong with the map. Its header and version are to be as they
are in the file.
=================
*/
const char *BSP_Check( const void *buf, int len ) {
	const dheader_t	*header = (const dheader_t *)buf;
	const char		*wrong;
	bspCheck_t		b;
	int				i, n;

	if ( len < (int)sizeof( *header ) ) {
		return "its header";
	}
	b.bsp_base = (const byte *)buf;
	for ( i = 0 ; i < HEADER_LUMPS ; i++ ) {
		b.bsp_ofs[i] = LittleLong( header->lumps[i].fileofs );
		b.bsp_len[i] = LittleLong( header->lumps[i].filelen );
		if ( !b.bsp_len[i] ) {
			b.bsp_ofs[i] = 0;
			continue;
		}
		if ( b.bsp_len[i] < 0 || b.bsp_ofs[i] < 0 || b.bsp_ofs[i] > len || b.bsp_len[i] > len - b.bsp_ofs[i] ) {
			return "it is not all there";
		}
		if ( bspItem[i] ? ( b.bsp_len[i] % bspItem[i] || ( b.bsp_ofs[i] & 3 ) )
			: ( i == LUMP_VISIBILITY && ( b.bsp_ofs[i] & 3 ) ) ) {
			return "a table's size";
		}
	}

	{
		const dshader_t	*shader = BSP_LUMP( &b, LUMP_SHADERS, dshader_t );

		n = BSP_Count( &b, LUMP_SHADERS );
		for ( i = 0 ; i < n ; i++, shader++ ) {
			if ( !memchr( shader->shader, 0, sizeof( shader->shader ) ) ) {
				return "a shader's name";
			}
		}
	}
	/* (four floats, one after another) */
	if ( !BSP_Finite( (const float *)( b.bsp_base + b.bsp_ofs[LUMP_PLANES] ), BSP_Count( &b, LUMP_PLANES ) * 4 ) ) {
		return "a plane";
	}
	{
		const dmodel_t	*model = BSP_LUMP( &b, LUMP_MODELS, dmodel_t );

		n = BSP_Count( &b, LUMP_MODELS );
		for ( i = 0 ; i < n ; i++, model++ ) {
			if ( !BSP_Finite( model->mins, 3 ) || !BSP_Finite( model->maxs, 3 ) ) {
				return "a model's size";
			}
			if ( !BSP_Range( LittleLong( model->firstSurface ), LittleLong( model->numSurfaces ), BSP_Count( &b, LUMP_SURFACES ) ) ) {
				return "a model's surfaces";
			}
			if ( !BSP_Range( LittleLong( model->firstBrush ), LittleLong( model->numBrushes ), BSP_Count( &b, LUMP_BRUSHES ) ) ) {
				return "a model's brushes";
			}
		}
	}
	if ( !BSP_CheckList( &b, LUMP_LEAFSURFACES, BSP_Count( &b, LUMP_SURFACES ) ) ) {
		return "a leaf's surface";
	}
	if ( !BSP_CheckList( &b, LUMP_LEAFBRUSHES, BSP_Count( &b, LUMP_BRUSHES ) ) ) {
		return "a leaf's brush";
	}
	if ( ( wrong = BSP_CheckTree( &b ) ) || ( wrong = BSP_CheckBrushes( &b ) ) ) {
		return wrong;
	}
	return BSP_CheckSurfaces( &b );
}
