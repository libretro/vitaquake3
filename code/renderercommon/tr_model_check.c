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
/* tr_model_check.c -- whether what a model's file says of itself is so
 *
 * As with a map (qcommon/bsp_check.c): the loaders, and what draws a model,
 * take the numbers in it as they are, so all of them are gone over before. */

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "tr_public.h"

typedef struct {
	const byte	*md_base;
	int			md_len;
} mdPart_t;

/* a table of num items at ofs, all of it in the part. NULL if it is not */
static const void *R_CheckTable( const mdPart_t *part, int ofs, int num, int item ) {
	if ( num == 0 ) {
		return part->md_base;
	}
	if ( num < 0 || ofs < 0 || ofs > part->md_len || ( ofs & 3 ) || num > ( part->md_len - ofs ) / item ) {
		return NULL;
	}
	return part->md_base + ofs;
}

/* as many for each of so many */
static const void *R_CheckTables( const mdPart_t *part, int ofs, int num, int each, int item ) {
	if ( num < 0 || each < 0 || ( num && each > part->md_len / num ) ) {
		return NULL;
	}
	return R_CheckTable( part, ofs, num * each, item );
}

/* What is at ofs of a file, or of a part of one, on its own; it is to have
 * room for its header */
static qboolean R_CheckPart( const mdPart_t *of, int ofs, int header, mdPart_t *part ) {
	if ( ofs < 0 || ofs > of->md_len || ( ofs & 3 ) || of->md_len - ofs < header ) {
		return qfalse;
	}
	part->md_base = of->md_base + ofs;
	part->md_len = of->md_len - ofs;
	return qtrue;
}

/* The end of a part, which the next one follows. A negative or no length would
 * lead back. */
static qboolean R_CheckEnd( const mdPart_t *part, int end, int header, qboolean last ) {
	if ( last ) {
		return qtrue;
	}
	return end >= header && end <= part->md_len && !( end & 3 );
}

static qboolean R_CheckText( const char *s, int size ) {
	return memchr( s, 0, size ) != NULL;
}

/* three numbers of vertexes each */
static qboolean R_CheckTriangles( const mdPart_t *surf, int ofs, int num, int numVerts ) {
	const int	*index = (const int *)R_CheckTable( surf, ofs, num, 3 * sizeof( int ) );
	int			i;

	if ( !index ) {
		return qfalse;
	}
	for ( i = 0 ; i < num * 3 ; i++ ) {
		if ( (unsigned)LittleLong( index[i] ) >= (unsigned)numVerts ) {
			return qfalse;
		}
	}
	return qtrue;
}

static qboolean R_CheckShaders( const mdPart_t *surf, int ofs, int num ) {
	const md3Shader_t	*shader = (const md3Shader_t *)R_CheckTable( surf, ofs, num, sizeof( *shader ) );
	int					i;

	for ( i = 0 ; shader && i < num ; i++ ) {
		if ( !R_CheckText( shader[i].name, sizeof( shader[i].name ) ) ) {
			return qfalse;
		}
	}
	return shader != NULL;
}

static const char *R_CheckMD3( const mdPart_t *file ) {
	const md3Header_t	*md3 = (const md3Header_t *)file->md_base;
	const md3Tag_t		*tag;
	mdPart_t			all, surf;
	int					numFrames, numTags, ofs;
	int					i;

	if ( file->md_len < (int)sizeof( *md3 ) || LittleLong( md3->ofsEnd ) < (int)sizeof( *md3 )
		|| LittleLong( md3->ofsEnd ) > file->md_len ) {
		return "it is not all there";
	}
	all.md_base = file->md_base;
	all.md_len = LittleLong( md3->ofsEnd );
	numFrames = LittleLong( md3->numFrames );
	numTags = LittleLong( md3->numTags );

	if ( numFrames < 1 || !R_CheckTable( &all, LittleLong( md3->ofsFrames ), numFrames, sizeof( md3Frame_t ) ) ) {
		return "its frames";
	}
	if ( !( tag = (const md3Tag_t *)R_CheckTables( &all, LittleLong( md3->ofsTags ), numFrames, numTags, sizeof( *tag ) ) ) ) {
		return "its tags";
	}
	for ( i = 0 ; i < numFrames * numTags ; i++ ) {
		if ( !R_CheckText( tag[i].name, sizeof( tag[i].name ) ) ) {
			return "a tag's name";
		}
	}

	ofs = LittleLong( md3->ofsSurfaces );
	if ( LittleLong( md3->numSurfaces ) < 0 ) {
		return "its surfaces";
	}
	for ( i = LittleLong( md3->numSurfaces ) ; i > 0 ; i-- ) {
		const md3Surface_t	*s;
		int					numVerts;

		if ( !R_CheckPart( &all, ofs, sizeof( *s ), &surf ) ) {
			return "a surface";
		}
		s = (const md3Surface_t *)surf.md_base;
		numVerts = LittleLong( s->numVerts );
		if ( !R_CheckText( s->name, sizeof( s->name ) ) || LittleLong( s->numFrames ) != numFrames
			|| !R_CheckEnd( &surf, LittleLong( s->ofsEnd ), sizeof( *s ), i == 1 ) ) {
			return "a surface";
		}
		if ( !R_CheckShaders( &surf, LittleLong( s->ofsShaders ), LittleLong( s->numShaders ) ) ) {
			return "a surface's shaders";
		}
		if ( !R_CheckTable( &surf, LittleLong( s->ofsSt ), numVerts, sizeof( md3St_t ) )
			|| !R_CheckTables( &surf, LittleLong( s->ofsXyzNormals ), numFrames, numVerts, sizeof( md3XyzNormal_t ) ) ) {
			return "a surface's vertexes";
		}
		if ( !R_CheckTriangles( &surf, LittleLong( s->ofsTriangles ), LittleLong( s->numTriangles ), numVerts ) ) {
			return "a surface's triangles";
		}
		ofs += LittleLong( s->ofsEnd );
	}
	return NULL;
}

/* which of num each frame is made from */
static qboolean R_CheckFrameList( const mdPart_t *surf, int ofs, int numFrames, int num, int least ) {
	const short	*list;
	int			i;

	/* (shorts, so one can start between two ints) */
	if ( ofs < 0 || ofs > surf->md_len || ( ofs & 1 ) || numFrames > ( surf->md_len - ofs ) / (int)sizeof( short ) ) {
		return qfalse;
	}
	list = (const short *)( surf->md_base + ofs );
	for ( i = 0 ; i < numFrames ; i++ ) {
		if ( LittleShort( list[i] ) < least || LittleShort( list[i] ) >= num ) {
			return qfalse;
		}
	}
	return qtrue;
}

static const char *R_CheckMDC( const mdPart_t *file ) {
	const mdcHeader_t	*mdc = (const mdcHeader_t *)file->md_base;
	const mdcTagName_t	*tag;
	mdPart_t			all, surf;
	int					numFrames, numTags, ofs;
	int					i;

	if ( file->md_len < (int)sizeof( *mdc ) || LittleLong( mdc->ofsEnd ) < (int)sizeof( *mdc )
		|| LittleLong( mdc->ofsEnd ) > file->md_len ) {
		return "it is not all there";
	}
	all.md_base = file->md_base;
	all.md_len = LittleLong( mdc->ofsEnd );
	numFrames = LittleLong( mdc->numFrames );
	numTags = LittleLong( mdc->numTags );

	if ( numFrames < 1 || !R_CheckTable( &all, LittleLong( mdc->ofsFrames ), numFrames, sizeof( md3Frame_t ) ) ) {
		return "its frames";
	}
	if ( !( tag = (const mdcTagName_t *)R_CheckTable( &all, LittleLong( mdc->ofsTagNames ), numTags, sizeof( *tag ) ) )
		|| !R_CheckTables( &all, LittleLong( mdc->ofsTags ), numFrames, numTags, sizeof( mdcTag_t ) ) ) {
		return "its tags";
	}
	for ( i = 0 ; i < numTags ; i++ ) {
		if ( !R_CheckText( tag[i].name, sizeof( tag[i].name ) ) ) {
			return "a tag's name";
		}
	}

	ofs = LittleLong( mdc->ofsSurfaces );
	if ( LittleLong( mdc->numSurfaces ) < 0 ) {
		return "its surfaces";
	}
	for ( i = LittleLong( mdc->numSurfaces ) ; i > 0 ; i-- ) {
		const mdcSurface_t	*s;
		int					numVerts;

		if ( !R_CheckPart( &all, ofs, sizeof( *s ), &surf ) ) {
			return "a surface";
		}
		s = (const mdcSurface_t *)surf.md_base;
		numVerts = LittleLong( s->numVerts );
		if ( !R_CheckText( s->name, sizeof( s->name ) )
			|| !R_CheckEnd( &surf, LittleLong( s->ofsEnd ), sizeof( *s ), i == 1 ) ) {
			return "a surface";
		}
		if ( !R_CheckShaders( &surf, LittleLong( s->ofsShaders ), LittleLong( s->numShaders ) ) ) {
			return "a surface's shaders";
		}
		if ( !R_CheckTable( &surf, LittleLong( s->ofsSt ), numVerts, sizeof( md3St_t ) )
			|| !R_CheckTables( &surf, LittleLong( s->ofsXyzNormals ), LittleLong( s->numBaseFrames ), numVerts, sizeof( md3XyzNormal_t ) )
			|| !R_CheckTables( &surf, LittleLong( s->ofsXyzCompressed ), LittleLong( s->numCompFrames ), numVerts, sizeof( mdcXyzCompressed_t ) ) ) {
			return "a surface's vertexes";
		}
		/* (the second is not looked at where nothing is compressed) */
		if ( !R_CheckFrameList( &surf, LittleLong( s->ofsFrameBaseFrames ), numFrames, LittleLong( s->numBaseFrames ), 0 )
			|| ( LittleLong( s->numCompFrames ) > 0
				&& !R_CheckFrameList( &surf, LittleLong( s->ofsFrameCompFrames ), numFrames, LittleLong( s->numCompFrames ), -1 ) ) ) {
			return "a surface's frames";
		}
		if ( !R_CheckTriangles( &surf, LittleLong( s->ofsTriangles ), LittleLong( s->numTriangles ), numVerts ) ) {
			return "a surface's triangles";
		}
		ofs += LittleLong( s->ofsEnd );
	}
	return NULL;
}

/* Vertexes of as many weights as each says, one after another. What is before
 * the weights is header bytes, and numWeights is at count of it. */
static qboolean R_CheckWeights( const mdPart_t *surf, int ofs, int num, int header, int count, int numBones ) {
	/* (the two kinds of weights are the same) */
	const int	item = sizeof( mdrWeight_t );
	int			i, n;

	if ( num < 0 || ofs < 0 || ofs > surf->md_len || ( ofs & 3 ) ) {
		return qfalse;
	}
	for ( ; num > 0 ; num-- ) {
		if ( surf->md_len - ofs < header ) {
			return qfalse;
		}
		n = LittleLong( *(const int *)( surf->md_base + ofs + count ) );
		ofs += header;
		if ( n < 0 || n > ( surf->md_len - ofs ) / item ) {
			return qfalse;
		}
		for ( i = 0 ; i < n ; i++, ofs += item ) {
			if ( (unsigned)LittleLong( ( (const mdrWeight_t *)( surf->md_base + ofs ) )->boneIndex ) >= (unsigned)numBones ) {
				return qfalse;
			}
		}
	}
	return qtrue;
}

static const char *R_CheckMDR( const mdPart_t *file ) {
	const mdrHeader_t	*mdr = (const mdrHeader_t *)file->md_base;
	const mdrTag_t		*tag;
	mdPart_t			all, lod, surf;
	int					numFrames, numBones, ofs, frameSize;
	int					i, j;

	if ( file->md_len < (int)sizeof( *mdr ) || LittleLong( mdr->ofsEnd ) < (int)sizeof( *mdr )
		|| LittleLong( mdr->ofsEnd ) > file->md_len ) {
		return "it is not all there";
	}
	all.md_base = file->md_base;
	all.md_len = LittleLong( mdr->ofsEnd );
	numFrames = LittleLong( mdr->numFrames );
	numBones = LittleLong( mdr->numBones );
	if ( numBones < 0 || numBones > MDR_MAX_BONES ) {
		return "its bones";
	}
	/* (a place before the file's start: with compressed bones) */
	ofs = LittleLong( mdr->ofsFrames );
	frameSize = ofs < 0 ? (int)( offsetof( mdrCompFrame_t, bones ) + numBones * sizeof( mdrCompBone_t ) )
		: (int)( offsetof( mdrFrame_t, bones ) + numBones * sizeof( mdrBone_t ) );
	if ( numFrames < 1 || !R_CheckTable( &all, ofs < 0 ? -ofs : ofs, numFrames, frameSize ) ) {
		return "its frames";
	}
	if ( !( tag = (const mdrTag_t *)R_CheckTable( &all, LittleLong( mdr->ofsTags ), LittleLong( mdr->numTags ), sizeof( *tag ) ) ) ) {
		return "its tags";
	}
	for ( i = LittleLong( mdr->numTags ) ; i > 0 ; i--, tag++ ) {
		if ( (unsigned)LittleLong( tag->boneIndex ) >= (unsigned)numBones || !R_CheckText( tag->name, sizeof( tag->name ) ) ) {
			return "a tag";
		}
	}

	ofs = LittleLong( mdr->ofsLODs );
	if ( LittleLong( mdr->numLODs ) < 1 ) {
		return "its levels of detail";
	}
	for ( j = LittleLong( mdr->numLODs ) ; j > 0 ; j-- ) {
		const mdrLOD_t	*l;
		int				at;

		if ( !R_CheckPart( &all, ofs, sizeof( *l ), &lod ) ) {
			return "a level of detail";
		}
		l = (const mdrLOD_t *)lod.md_base;
		if ( LittleLong( l->numSurfaces ) < 0 || !R_CheckEnd( &lod, LittleLong( l->ofsEnd ), sizeof( *l ), j == 1 ) ) {
			return "a level of detail";
		}
		at = LittleLong( l->ofsSurfaces );
		for ( i = LittleLong( l->numSurfaces ) ; i > 0 ; i-- ) {
			const mdrSurface_t	*s;

			if ( !R_CheckPart( &lod, at, sizeof( *s ), &surf ) ) {
				return "a surface";
			}
			s = (const mdrSurface_t *)surf.md_base;
			if ( !R_CheckText( s->name, sizeof( s->name ) ) || !R_CheckText( s->shader, sizeof( s->shader ) )
				|| !R_CheckEnd( &surf, LittleLong( s->ofsEnd ), sizeof( *s ), i == 1 ) ) {
				return "a surface";
			}
			if ( !R_CheckWeights( &surf, LittleLong( s->ofsVerts ), LittleLong( s->numVerts ), offsetof( mdrVertex_t, weights ),
				offsetof( mdrVertex_t, numWeights ), numBones ) ) {
				return "a surface's vertexes";
			}
			if ( !R_CheckTriangles( &surf, LittleLong( s->ofsTriangles ), LittleLong( s->numTriangles ), LittleLong( s->numVerts ) ) ) {
				return "a surface's triangles";
			}
			at += LittleLong( s->ofsEnd );
		}
		ofs += LittleLong( l->ofsEnd );
	}
	return NULL;
}

static const char *R_CheckMDS( const mdPart_t *file ) {
	const mdsHeader_t	*mds = (const mdsHeader_t *)file->md_base;
	const mdsBoneInfo_t	*bone;
	const mdsTag_t		*tag;
	const int			*list;
	mdPart_t			all, surf;
	int					numBones, ofs;
	int					i, j;

	if ( file->md_len < (int)sizeof( *mds ) || LittleLong( mds->ofsEnd ) < (int)sizeof( *mds )
		|| LittleLong( mds->ofsEnd ) > file->md_len ) {
		return "it is not all there";
	}
	all.md_base = file->md_base;
	all.md_len = LittleLong( mds->ofsEnd );
	numBones = LittleLong( mds->numBones );
	if ( numBones < 1 || numBones > MDS_MAX_BONES
		|| (unsigned)LittleLong( mds->torsoParent ) >= (unsigned)numBones
		|| !( bone = (const mdsBoneInfo_t *)R_CheckTable( &all, LittleLong( mds->ofsBones ), numBones, sizeof( *bone ) ) ) ) {
		return "its bones";
	}
	for ( i = 0 ; i < numBones ; i++ ) {
		/* one is written before those that hang on it, so that none leads back */
		if ( LittleLong( bone[i].parent ) >= i ) {
			return "a bone's parent";
		}
	}
	if ( LittleLong( mds->numFrames ) < 1 || !R_CheckTable( &all, LittleLong( mds->ofsFrames ), LittleLong( mds->numFrames ),
		offsetof( mdsFrame_t, bones ) + numBones * sizeof( mdsBoneFrameCompressed_t ) ) ) {
		return "its frames";
	}
	if ( !( tag = (const mdsTag_t *)R_CheckTable( &all, LittleLong( mds->ofsTags ), LittleLong( mds->numTags ), sizeof( *tag ) ) ) ) {
		return "its tags";
	}
	for ( i = LittleLong( mds->numTags ) ; i > 0 ; i--, tag++ ) {
		if ( (unsigned)LittleLong( tag->boneIndex ) >= (unsigned)numBones || !R_CheckText( tag->name, sizeof( tag->name ) ) ) {
			return "a tag";
		}
	}

	ofs = LittleLong( mds->ofsSurfaces );
	if ( LittleLong( mds->numSurfaces ) < 0 ) {
		return "its surfaces";
	}
	for ( i = LittleLong( mds->numSurfaces ) ; i > 0 ; i-- ) {
		const mdsSurface_t	*s;
		int					numVerts;

		if ( !R_CheckPart( &all, ofs, sizeof( *s ), &surf ) ) {
			return "a surface";
		}
		s = (const mdsSurface_t *)surf.md_base;
		numVerts = LittleLong( s->numVerts );
		if ( !R_CheckText( s->name, sizeof( s->name ) ) || !R_CheckText( s->shader, sizeof( s->shader ) )
			/* (from here back to the file's start) */
			|| LittleLong( s->ofsHeader ) != -ofs
			|| !R_CheckEnd( &surf, LittleLong( s->ofsEnd ), sizeof( *s ), i == 1 ) ) {
			return "a surface";
		}
		if ( numVerts > MDS_MAX_VERTS || !R_CheckWeights( &surf, LittleLong( s->ofsVerts ), numVerts, offsetof( mdsVertex_t, weights ),
			offsetof( mdsVertex_t, numWeights ), numBones ) ) {
			return "a surface's vertexes";
		}
		if ( !R_CheckTriangles( &surf, LittleLong( s->ofsTriangles ), LittleLong( s->numTriangles ), numVerts ) ) {
			return "a surface's triangles";
		}
		/* where a vertex goes that is left out: to one before it */
		if ( !( list = (const int *)R_CheckTable( &surf, LittleLong( s->ofsCollapseMap ), numVerts, sizeof( *list ) ) ) ) {
			return "a surface's levels of detail";
		}
		for ( j = 1 ; j < numVerts ; j++ ) {
			if ( LittleLong( list[j] ) < 0 || LittleLong( list[j] ) >= j ) {
				return "a surface's levels of detail";
			}
		}
		if ( !( list = (const int *)R_CheckTable( &surf, LittleLong( s->ofsBoneReferences ), LittleLong( s->numBoneReferences ), sizeof( *list ) ) ) ) {
			return "a surface's bones";
		}
		for ( j = LittleLong( s->numBoneReferences ) - 1 ; j >= 0 ; j-- ) {
			if ( (unsigned)LittleLong( list[j] ) >= (unsigned)numBones ) {
				return "a surface's bones";
			}
		}
		ofs += LittleLong( s->ofsEnd );
	}
	return NULL;
}

/*
=================
R_CheckModel

NULL, or what is wrong with the model, if it is of one of these kinds
=================
*/
const char *R_CheckModel( const void *buf, int len ) {
	mdPart_t	file;
	int			ident;

	if ( len < (int)sizeof( ident ) ) {
		return "it is not all there";
	}
	file.md_base = (const byte *)buf;
	file.md_len = len;
	ident = LittleLong( *(const int *)buf );
	return ident == MD3_IDENT ? R_CheckMD3( &file )
		: ident == MDC_IDENT ? R_CheckMDC( &file )
		: ident == MDR_IDENT ? R_CheckMDR( &file )
		: ident == MDS_IDENT ? R_CheckMDS( &file ) : NULL;
}
