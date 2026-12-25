/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2006-2012 Thilo Schulz, Zack Middleton (ioEF, Lilium Voyager)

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
/* tr_stef.h -- what Elite Force's QVMs draw that Quake III has no surfaces
 * for: the code both renderers share. Each one's tr_stef.c includes this
 * after its tr_local.h, and after
 *
 * static void STEF_Vertex( int n, const vec3_t xyz, float s, float t, const byte *rgba )
 *     which sets a vertex of the batch. */

#ifndef __TR_STEF_H
#define __TR_STEF_H

/*
=============================================================================

from the QVMs

=============================================================================
*/

extern int r_numentities;

void RE_AddStefRefEntityToScene( const void *vmEntity )
{
	/* Elite Force's refEntityType_t */
	static const int types[] = {
		RT_MODEL,
		RT_SPRITE,
		RT_STEF_ORIENTEDSPRITE,
		RT_STEF_ALPHAVERTPOLY,
		RT_BEAM,
		RT_RAIL_CORE,
		RT_RAIL_RINGS,
		RT_LIGHTNING,
		RT_PORTALSURFACE,
		RT_STEF_LINE,
		RT_STEF_ORIENTEDLINE,
		RT_STEF_LINE2,
		RT_STEF_BEZIER,
		RT_STEF_CYLINDER,
		RT_STEF_ELECTRICITY
	};
	/* the renderfx flags Quake III does not have, or has another use for */
	const int		stefFlags = STEF_RF_FULLBRIGHT | STEF_RF_CROSSHAIR
						| STEF_RF_CAP_FRAMES | STEF_RF_FORCE_ENT_ALPHA;
	const int		index = r_numentities;
#ifdef TR_BOTH	/* (renderergl1's own is another) */
	refEntityQ3_t	ent;
#else
	refEntity_t		ent;
#endif
	stefRefData_t	data;
	size_t			at;
	int				type, flags;

	/* the same up to what each type has of its own */
	at = (size_t)( (const byte *)&ent.radius - (const byte *)&ent );
	Com_Memcpy( &ent, vmEntity, at );
	Com_Memcpy( &data, (const byte *)vmEntity + at, sizeof( data ) );

	type = (int)ent.reType;
	if ( type < 0 || type >= (int)ARRAY_LEN( types ) )
		ri.Error( ERR_DROP, "RE_AddRefEntityToScene: bad reType %i", type );
	type = types[type];
	flags = ent.renderfx;

	ent.reType = 0;		/* RT_MODEL */
	ent.renderfx &= ~stefFlags;
	if ( flags & STEF_RF_CROSSHAIR )
		ent.renderfx |= RF_CROSSHAIR;
	ent.radius = ent.rotation = 0;
	if ( type == RT_SPRITE || type == RT_STEF_ORIENTEDSPRITE || type == RT_STEF_ALPHAVERTPOLY ) {
		ent.radius = data.sprite.radius;
		ent.rotation = data.sprite.rotation;
	}

	RE_AddRefEntityToScene( &ent );
	if ( r_numentities != index ) {
		trRefEntity_t *added = &backEndData->entities[index];

		added->e.reType = type;
		added->stefFlags = flags & stefFlags;
		added->stefData = data;
	}
}

/* A shader for models and effects, not for the 2D screen */
qhandle_t RE_RegisterShader3D( const char *name )
{
	const shader_t *sh;

	if ( strlen( name ) >= MAX_QPATH ) {
		ri.Printf( PRINT_ALL, "Shader name exceeds MAX_QPATH\n" );
		return 0;
	}
	sh = R_FindShader( name, LIGHTMAP_NONE, qfalse );
	return sh->defaultShader ? 0 : sh->index;
}

/* rgbGen wave random: on or off, another draw each time t passes a whole
 * number. Drawn from the number itself, so that every view of a frame, and
 * the same frame drawn again, has the same. */
int R_StefRandomOn( double t )
{
	unsigned h = (unsigned)(int64_t)floor( t );

	h = ( h ^ ( h >> 16 ) ) * 0x45d9f3bu;
	h = ( h ^ ( h >> 16 ) ) * 0x45d9f3bu;
	return ( h >> 16 ) & 1;
}

/*
=============================================================================

surfaces

=============================================================================
*/

/* Corners in order around it. Seen from both sides, whatever the shader
 * says, if twoSided. */
static void STEF_QuadIndexes( int first, qboolean twoSided )
{
	static const byte order[12] = { 0, 1, 3, 3, 1, 2, 0, 3, 1, 3, 2, 1 };
	const int	count = twoSided && tess.shader->cullType != CT_TWO_SIDED ? 12 : 6;
	int			i;

	for ( i = 0; i < count; i++ )
		tess.indexes[tess.numIndexes++] = first + order[i];
}

static void STEF_Sprite( qboolean oriented, const byte rgba[4][4] )
{
	const trRefEntity_t	*ent = backEnd.currentEntity;
	const vec3_t		*axis = oriented ? ent->e.axis : backEnd.viewParms.or.axis;
	const float			radius = ent->e.radius;
	const float			ang = M_PI * ent->e.rotation / 180;
	const float			s = radius * sin( ang );
	const float			c = radius * cos( ang );
	static const byte	corner[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
	vec3_t				left, up;
	int					i;

	VectorScale( axis[1], c, left );
	VectorMA( left, -s, axis[2], left );
	VectorScale( axis[2], c, up );
	VectorMA( up, s, axis[1], up );
	if ( backEnd.viewParms.isMirror )
		VectorSubtract( vec3_origin, left, left );

	RB_CHECKOVERFLOW( 4, 6 );
	for ( i = 0; i < 4; i++ ) {
		vec3_t xyz;

		VectorMA( ent->e.origin, corner[i][0] ? -1 : 1, left, xyz );
		VectorMA( xyz, corner[i][1] ? -1 : 1, up, xyz );
		STEF_Vertex( tess.numVertexes + i, xyz, corner[i][0], corner[i][1], rgba[i] );
	}
	STEF_QuadIndexes( tess.numVertexes, qfalse );
	tess.numVertexes += 4;
}

/* Half the width of a line to its left, as the viewer sees it */
static void STEF_LineSide( const vec3_t start, const vec3_t end, float width, vec3_t side )
{
	vec3_t line, view;

	VectorSubtract( end, start, line );
	VectorSubtract( backEnd.viewParms.or.origin, start, view );
	CrossProduct( view, line, side );
	VectorNormalize( side );
	VectorScale( side, width / 2, side );
}

/* ends[0] to ends[1], each { left, right } */
static void STEF_LineQuad( const vec3_t ends[2][2], float t1, float t2 )
{
	const byte	*rgba = backEnd.currentEntity->e.shaderRGBA;
	const int	n = tess.numVertexes;

	STEF_Vertex( n, ends[0][0], 0, t1, rgba );
	STEF_Vertex( n + 1, ends[0][1], 1, t1, rgba );
	STEF_Vertex( n + 2, ends[1][1], 1, t2, rgba );
	STEF_Vertex( n + 3, ends[1][0], 0, t2, rgba );
	STEF_QuadIndexes( n, qtrue );
	tess.numVertexes += 4;
}

static void STEF_Line( qboolean oriented )
{
	const trRefEntity_t	*ent = backEnd.currentEntity;
	vec3_t				ends[2][2], side;

	if ( oriented ) {
		VectorCopy( ent->e.axis[1], side );
		VectorNormalize( side );
		VectorScale( side, ent->stefData.line.width / 2, side );
	} else {
		STEF_LineSide( ent->e.origin, ent->e.oldorigin, ent->stefData.line.width, side );
	}
	VectorAdd( ent->e.origin, side, ends[0][0] );
	VectorSubtract( ent->e.origin, side, ends[0][1] );
	VectorAdd( ent->e.oldorigin, side, ends[1][0] );
	VectorSubtract( ent->e.oldorigin, side, ends[1][1] );

	RB_CHECKOVERFLOW( 4, 12 );
	STEF_LineQuad( (const vec3_t (*)[2])ends, 0, oriented ? 1 : ent->stefData.line.stscale );
}

/* Of another width at each end: two quads that meet in the middle, so that
 * the texture runs straight along it */
static void STEF_TaperedLine( void )
{
	const trRefEntity_t	*ent = backEnd.currentEntity;
	const byte			*rgba = ent->e.shaderRGBA;
	const int			verts = 6;
	vec3_t				side, xyz;
	int					i, n;

	STEF_LineSide( ent->e.origin, ent->e.oldorigin, 2, side );	/* of length 1 */

	RB_CHECKOVERFLOW( verts, 24 );
	n = tess.numVertexes;
	for ( i = 0; i < 3; i++ ) {
		const float at = 1 - i;		/* left, middle, right */

		VectorMA( ent->e.origin, at * ent->stefData.line.width / 2, side, xyz );
		STEF_Vertex( n + i, xyz, i * 0.5f, 0, rgba );
		VectorMA( ent->e.oldorigin, at * ent->stefData.line.width2 / 2, side, xyz );
		STEF_Vertex( n + 3 + i, xyz, i * 0.5f, 1, rgba );
	}
	for ( i = 0; i < 2; i++ ) {
		/* STEF_QuadIndexes takes the corners in order */
		static const byte order[12] = { 0, 1, 3, 3, 1, 4, 0, 3, 1, 3, 4, 1 };
		const int count = tess.shader->cullType != CT_TWO_SIDED ? 12 : 6;
		int k;

		for ( k = 0; k < count; k++ )
			tess.indexes[tess.numIndexes++] = n + i + order[k];
	}
	tess.numVertexes += verts;
}

/* A line through points, each quad beginning where the one before ended */
static void STEF_NextSegment( vec3_t ends[2][2], const vec3_t from, const vec3_t to,
	float width, float t1, float t2 )
{
	vec3_t side;

	STEF_LineSide( from, to, width, side );
	VectorAdd( to, side, ends[1][0] );
	VectorSubtract( to, side, ends[1][1] );
	RB_CHECKOVERFLOW( 4, 12 );
	STEF_LineQuad( (const vec3_t (*)[2])ends, t1, t2 );
	VectorCopy( ends[1][0], ends[0][0] );
	VectorCopy( ends[1][1], ends[0][1] );
}

#define STEF_BEZIER_SEGMENTS	32

static void STEF_Bezier( void )
{
	const trRefEntity_t	*ent = backEnd.currentEntity;
	vec3_t				ends[2][2], from, to;
	int					i, k;

	/* it begins in a point */
	VectorCopy( ent->e.origin, from );
	VectorCopy( from, ends[0][0] );
	VectorCopy( from, ends[0][1] );
	for ( i = 1; i <= STEF_BEZIER_SEGMENTS; i++ ) {
		const float t = i / (float)STEF_BEZIER_SEGMENTS;
		const float u = 1 - t;

		for ( k = 0; k < 3; k++ )
			to[k] = ent->e.origin[k] * u * u * u
				+ 3 * ent->stefData.bezier.control1[k] * t * u * u
				+ 3 * ent->stefData.bezier.control2[k] * t * t * u
				+ ent->e.oldorigin[k] * t * t * t;
		STEF_NextSegment( ends, from, to, ent->stefData.bezier.width,
			( i - 1 ) / ( 2.0f * STEF_BEZIER_SEGMENTS ), t / 2 );
		VectorCopy( to, from );
	}
}

#define STEF_BOLT_SEGMENTS	16

static float STEF_Crandom( unsigned *seed )
{
	*seed = *seed * 69069 + 1;
	return ( *seed >> 16 ) / 32767.5f - 1;
}

static void STEF_Electricity( void )
{
	const trRefEntity_t	*ent = backEnd.currentEntity;
	const float			*end = ent->e.oldorigin;
	vec3_t				ends[2][2], from, to, whole, side;
	float				width = ent->stefData.electricity.width;
	float				deviation;
	unsigned			seed;
	int					i, k;

	/* another bolt every frame, but the same in each view of it */
	seed = backEnd.refdef.time;
	for ( i = 0; i < 3; i++ ) {
		floatint_t fi;

		fi.f = ent->e.origin[i];
		seed = seed * 69069 + fi.ui;
	}

	VectorSubtract( end, ent->e.origin, whole );
	deviation = ent->stefData.electricity.deviation * VectorLength( whole );

	VectorCopy( ent->e.origin, from );
	for ( i = 0; i < STEF_BOLT_SEGMENTS; i++ ) {
		if ( i == STEF_BOLT_SEGMENTS - 1 ) {
			VectorCopy( end, to );
		} else {
			VectorCopy( from, to );
			if ( i == STEF_BOLT_SEGMENTS - 2 ) {
				/* it has strayed by now: half way back to the end */
				VectorAdd( from, end, to );
				VectorScale( to, 0.5f, to );
			}
			for ( k = 0; k < 3; k++ )
				to[k] += ( whole[k] + STEF_Crandom( &seed ) * deviation
					* ( k == 2 ? 0.5f : 1 ) ) / STEF_BOLT_SEGMENTS;
		}
		if ( ent->stefData.electricity.taper )
			width = ent->stefData.electricity.width
				* ( STEF_BOLT_SEGMENTS - i ) / STEF_BOLT_SEGMENTS;
		if ( !i ) {
			STEF_LineSide( from, to, width, side );
			VectorAdd( from, side, ends[0][0] );
			VectorSubtract( from, side, ends[0][1] );
		}
		STEF_NextSegment( ends, from, to, width, 0, ent->stefData.electricity.stscale );
		VectorCopy( to, from );
	}
}

#define STEF_CYLINDER_PLANES	64

/* A cone cut off, open at both ends */
static void STEF_Cylinder( void )
{
	const trRefEntity_t	*ent = backEnd.currentEntity;
	const float			height = ent->stefData.cylinder.height;
	const float			r1 = ent->stefData.cylinder.width / 2;
	const float			r2 = ent->stefData.cylinder.width2 / 2;
	const float			stscale = ent->stefData.cylinder.stscale;
	const byte			*rgba = ent->e.shaderRGBA;
	vec3_t				bottom, top, x, y, view;
	float				distance, along, wanted;
	int					planes, i, k;

	VectorCopy( ent->e.origin, bottom );
	VectorMA( bottom, height, ent->e.axis[0], top );

	/* as many sides as it is large on the screen: by the distance to the
	 * nearest point of its axis */
	VectorSubtract( backEnd.viewParms.or.origin, bottom, view );
	along = DotProduct( view, ent->e.axis[0] );
	if ( along < 0 )
		along = 0;
	else if ( along > height )
		along = height;
	VectorMA( view, -along, ent->e.axis[0], view );
	distance = VectorLength( view );
	wanted = 8 * ( r1 > r2 ? r1 : r2 ) * STEF_CYLINDER_PLANES;
	if ( wanted >= distance * STEF_CYLINDER_PLANES )
		planes = STEF_CYLINDER_PLANES;
	else {
		planes = wanted / distance;
		if ( planes < 8 )
			planes = 8;
	}

	PerpendicularVector( x, ent->e.axis[0] );
	RotatePointAroundVector( y, ent->e.axis[0], x, 90 );

	RB_CHECKOVERFLOW( 4 * planes, 6 * planes );
	for ( i = 0; i < planes; i++ ) {
		const int n = tess.numVertexes;

		for ( k = 0; k < 2; k++ ) {
			const float	ang = 2 * M_PI * ( i + k ) / planes;
			const float	s = ent->stefData.cylinder.wrap
				? stscale * ( i + k ) / planes : stscale * k;
			vec3_t		out, xyz;

			VectorScale( x, cos( ang ), out );
			VectorMA( out, sin( ang ), y, out );
			VectorMA( bottom, r1, out, xyz );
			STEF_Vertex( n + 2 * k, xyz, s, 0, rgba );
			VectorMA( top, r2, out, xyz );
			STEF_Vertex( n + 2 * k + 1, xyz, s, 1, rgba );
		}
		tess.indexes[tess.numIndexes++] = n;
		tess.indexes[tess.numIndexes++] = n + 2;
		tess.indexes[tess.numIndexes++] = n + 3;
		tess.indexes[tess.numIndexes++] = n;
		tess.indexes[tess.numIndexes++] = n + 3;
		tess.indexes[tess.numIndexes++] = n + 1;
		tess.numVertexes += 4;
	}
}

/* qfalse for an entity that is not one of Elite Force's */
qboolean RB_StefSurfaceEntity( void )
{
	const trRefEntity_t *ent = backEnd.currentEntity;

	switch ( (int)ent->e.reType ) {
	case RT_STEF_ORIENTEDSPRITE:
		{
			byte rgba[4][4];
			int i;

			for ( i = 0; i < 4; i++ )
				Com_Memcpy( rgba[i], ent->e.shaderRGBA, 4 );
			STEF_Sprite( qtrue, (const byte (*)[4])rgba );
		}
		break;
	case RT_STEF_ALPHAVERTPOLY:
		STEF_Sprite( qfalse, ent->stefData.sprite.vertRGBA );
		break;
	case RT_STEF_LINE:
		STEF_Line( qfalse );
		break;
	case RT_STEF_ORIENTEDLINE:
		STEF_Line( qtrue );
		break;
	case RT_STEF_LINE2:
		STEF_TaperedLine();
		break;
	case RT_STEF_BEZIER:
		STEF_Bezier();
		break;
	case RT_STEF_CYLINDER:
		STEF_Cylinder();
		break;
	case RT_STEF_ELECTRICITY:
		STEF_Electricity();
		break;
	default:
		return qfalse;
	}
	return qtrue;
}

#endif
