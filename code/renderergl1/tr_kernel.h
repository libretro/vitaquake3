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
/* tr_kernel.h -- what is worked out for every vertex of a model
 *
 * Included by tr_surface.c and tr_shade_calc.c, and by tests/tr_kernel_test.c,
 * which checks the vector loops against the plain ones: to the bit, but where
 * the compiler joins a multiplication and an addition. Nothing here knows about
 * the engine. Points and normals are four floats, of which three count. */

#ifndef TR_KERNEL_H
#define TR_KERNEL_H

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

#if !defined( TRK_NO_SIMD )
#if defined( __SSE2__ ) || defined( _M_X64 ) || ( defined( _M_IX86_FP ) && _M_IX86_FP >= 2 )
#include <emmintrin.h>
#define TRK_SIMD	1
typedef __m128	trk_v4;
typedef __m128i	trk_i4;
#define TRK_SET1( x )			_mm_set1_ps( x )
#define TRK_LOAD( p )			_mm_loadu_ps( p )
#define TRK_STORE( p, v )		_mm_storeu_ps( p, v )
#define TRK_ADD( a, b )			_mm_add_ps( a, b )
#define TRK_SUB( a, b )			_mm_sub_ps( a, b )
#define TRK_MUL( a, b )			_mm_mul_ps( a, b )
#define TRK_MIN( a, b )			_mm_min_ps( a, b )
#define TRK_MAX( a, b )			_mm_max_ps( a, b )
#define TRK_SPLAT( v, i )		_mm_shuffle_ps( v, v, _MM_SHUFFLE( i, i, i, i ) )
#define TRK_TRUNC( v )			_mm_cvttps_epi32( v )
#define TRK_ROUND( v )			_mm_cvtps_epi32( v )		/* as lrintf */
#define TRK_ISET1( x )			_mm_set1_epi32( x )
#define TRK_ILOAD( p )			_mm_loadu_si128( (const __m128i *)( p ) )
#define TRK_ISTORE( p, v )		_mm_storeu_si128( (__m128i *)( p ), v )
#define TRK_IOR( a, b )			_mm_or_si128( a, b )
#define TRK_IAND( a, b )		_mm_and_si128( a, b )
#define TRK_ISHL( a, n )		_mm_slli_epi32( a, n )
#define TRK_ISEL( m, a, b )		_mm_or_si128( _mm_and_si128( m, a ), _mm_andnot_si128( m, b ) )
#define TRK_ABOVE0( v )			_mm_castps_si128( _mm_cmpgt_ps( v, _mm_setzero_ps() ) )
/* four shorts */
#define TRK_SHORTS( p )			_mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpacklo_epi16( _mm_setzero_si128(), \
	_mm_loadl_epi64( (const __m128i *)( p ) ) ), 16 ) )
#define TRK_ZIPLO( a, b )		_mm_unpacklo_ps( a, b )
#define TRK_ZIPHI( a, b )		_mm_unpackhi_ps( a, b )
#define TRK_LOWS( a, b )		_mm_movelh_ps( a, b )
#define TRK_HIGHS( a, b )		_mm_movehl_ps( b, a )
static INLINE trk_v4 trk_rsqrtStart( trk_v4 v )
{
	return _mm_castsi128_ps( _mm_sub_epi32( _mm_set1_epi32( 0x5f3759df ), _mm_srai_epi32( _mm_castps_si128( v ), 1 ) ) );
}
#elif defined( __aarch64__ ) || defined( _M_ARM64 )
#include <arm_neon.h>
#define TRK_SIMD	1
typedef float32x4_t	trk_v4;
typedef int32x4_t	trk_i4;
#define TRK_SET1( x )			vdupq_n_f32( x )
#define TRK_LOAD( p )			vld1q_f32( p )
#define TRK_STORE( p, v )		vst1q_f32( p, v )
#define TRK_ADD( a, b )			vaddq_f32( a, b )
#define TRK_SUB( a, b )			vsubq_f32( a, b )
#define TRK_MUL( a, b )			vmulq_f32( a, b )
#define TRK_MIN( a, b )			vminq_f32( a, b )
#define TRK_MAX( a, b )			vmaxq_f32( a, b )
#define TRK_SPLAT( v, i )		vdupq_laneq_f32( v, i )
#define TRK_TRUNC( v )			vcvtq_s32_f32( v )
#define TRK_ROUND( v )			vcvtnq_s32_f32( v )
#define TRK_ISET1( x )			vdupq_n_s32( x )
#define TRK_ILOAD( p )			vreinterpretq_s32_u8( vld1q_u8( (const uint8_t *)( p ) ) )
#define TRK_ISTORE( p, v )		vst1q_u8( (uint8_t *)( p ), vreinterpretq_u8_s32( v ) )
#define TRK_IOR( a, b )			vorrq_s32( a, b )
#define TRK_IAND( a, b )		vandq_s32( a, b )
#define TRK_ISHL( a, n )		vshlq_n_s32( a, n )
#define TRK_ISEL( m, a, b )		vbslq_s32( vreinterpretq_u32_s32( m ), a, b )
#define TRK_ABOVE0( v )			vreinterpretq_s32_u32( vcgtq_f32( v, vdupq_n_f32( 0.0f ) ) )
#define TRK_SHORTS( p )			vcvtq_f32_s32( vmovl_s16( vld1_s16( p ) ) )
#define TRK_ZIPLO( a, b )		vzip1q_f32( a, b )
#define TRK_ZIPHI( a, b )		vzip2q_f32( a, b )
#define TRK_LOWS( a, b )		vcombine_f32( vget_low_f32( a ), vget_low_f32( b ) )
#define TRK_HIGHS( a, b )		vcombine_f32( vget_high_f32( a ), vget_high_f32( b ) )
static INLINE trk_v4 trk_rsqrtStart( trk_v4 v )
{
	return vreinterpretq_f32_s32( vsubq_s32( vdupq_n_s32( 0x5f3759df ), vshrq_n_s32( vreinterpretq_s32_f32( v ), 1 ) ) );
}
#endif
#endif

/* Q_rsqrt */
static INLINE float trk_rsqrt1( float v )
{
	const float	half = v * 0.5f;
	int32_t		i;
	float		y;

	memcpy( &i, &v, sizeof( i ) );
	i = 0x5f3759df - ( i >> 1 );
	memcpy( &y, &i, sizeof( y ) );
	return y * ( 1.5f - ( half * y * y ) );
}

#ifdef TRK_SIMD
static INLINE trk_v4 trk_rsqrt( trk_v4 v )
{
	const trk_v4	y = trk_rsqrtStart( v );

	return TRK_MUL( y, TRK_SUB( TRK_SET1( 1.5f ), TRK_MUL( TRK_MUL( TRK_MUL( v, TRK_SET1( 0.5f ) ), y ), y ) ) );
}

static INLINE trk_v4 trk_dot( const trk_v4 *a, const trk_v4 *b )
{
	return TRK_ADD( TRK_ADD( TRK_MUL( a[0], b[0] ), TRK_MUL( a[1], b[1] ) ), TRK_MUL( a[2], b[2] ) );
}

/* The x, y and z of four */
static INLINE void trk_load3( const float *p, trk_v4 *v )
{
	const trk_v4	a = TRK_LOAD( p ), b = TRK_LOAD( p + 4 ), c = TRK_LOAD( p + 8 ), d = TRK_LOAD( p + 12 );
	const trk_v4	ab = TRK_ZIPLO( a, b ), cd = TRK_ZIPLO( c, d );

	v[0] = TRK_LOWS( ab, cd );
	v[1] = TRK_HIGHS( ab, cd );
	v[2] = TRK_LOWS( TRK_ZIPHI( a, b ), TRK_ZIPHI( c, d ) );
}

/* light reflected at the normal n: n * 2 * d - light, d their product */
static INLINE void trk_reflect( const trk_v4 *n, const trk_v4 *light, trk_v4 *out )
{
	const trk_v4	two = TRK_SET1( 2.0f ), d = trk_dot( n, light );

	out[0] = TRK_SUB( TRK_MUL( TRK_MUL( n[0], two ), d ), light[0] );
	out[1] = TRK_SUB( TRK_MUL( TRK_MUL( n[1], two ), d ), light[1] );
	out[2] = TRK_SUB( TRK_MUL( TRK_MUL( n[2], two ), d ), light[2] );
}
#endif

/* MD3's normals are two angles of a byte each. A normal is the product of what
 * these have for the two. */
typedef struct {
	float	lat[256][4];	/* cos, sin, 1, 0 */
	float	lng[256][4];	/* sin, sin, cos, 0 */
} trkNormals_t;

/* n vertexes of an MD3, each of x, y, z and a normal, between two frames */
static INLINE void trk_lerp( const short *newer, const short *older, int n, float newXyz, float oldXyz,
	float newNormal, float oldNormal, const trkNormals_t *angles, float *xyz, float *normal )
{
	int		i = 0;

#ifdef TRK_SIMD
	const trk_v4	nx = TRK_SET1( newXyz ), ox = TRK_SET1( oldXyz );
	const trk_v4	nn = TRK_SET1( newNormal ), on = TRK_SET1( oldNormal );

	for ( ; i + 4 <= n; i += 4 ) {
		trk_v4	v[4], c[3], length;
		int		k;

		for ( k = 0; k < 4; k++ ) {
			const short		*a = newer + ( i + k ) * 4, *b = older + ( i + k ) * 4;
			const unsigned	na = (unsigned short)a[3], nb = (unsigned short)b[3];

			TRK_STORE( xyz + ( i + k ) * 4, TRK_ADD( TRK_MUL( TRK_SHORTS( b ), ox ), TRK_MUL( TRK_SHORTS( a ), nx ) ) );
			v[k] = TRK_ADD(
				TRK_MUL( TRK_MUL( TRK_LOAD( angles->lat[nb >> 8] ), TRK_LOAD( angles->lng[nb & 255] ) ), on ),
				TRK_MUL( TRK_MUL( TRK_LOAD( angles->lat[na >> 8] ), TRK_LOAD( angles->lng[na & 255] ) ), nn ) );
		}
		{
			const trk_v4	ab = TRK_ZIPLO( v[0], v[1] ), cd = TRK_ZIPLO( v[2], v[3] );

			c[0] = TRK_LOWS( ab, cd );
			c[1] = TRK_HIGHS( ab, cd );
			c[2] = TRK_LOWS( TRK_ZIPHI( v[0], v[1] ), TRK_ZIPHI( v[2], v[3] ) );
		}
		length = trk_rsqrt( trk_dot( c, c ) );
		TRK_STORE( normal + i * 4,      TRK_MUL( v[0], TRK_SPLAT( length, 0 ) ) );
		TRK_STORE( normal + i * 4 + 4,  TRK_MUL( v[1], TRK_SPLAT( length, 1 ) ) );
		TRK_STORE( normal + i * 4 + 8,  TRK_MUL( v[2], TRK_SPLAT( length, 2 ) ) );
		TRK_STORE( normal + i * 4 + 12, TRK_MUL( v[3], TRK_SPLAT( length, 3 ) ) );
	}
#endif
	for ( ; i < n; i++ ) {
		const short		*a = newer + i * 4, *b = older + i * 4;
		const float		*lata = angles->lat[(unsigned short)a[3] >> 8], *lnga = angles->lng[a[3] & 255];
		const float		*latb = angles->lat[(unsigned short)b[3] >> 8], *lngb = angles->lng[b[3] & 255];
		float			*out = normal + i * 4, length;
		int				k;

		for ( k = 0; k < 3; k++ ) {
			xyz[i * 4 + k] = b[k] * oldXyz + a[k] * newXyz;
			out[k] = latb[k] * lngb[k] * oldNormal + lata[k] * lnga[k] * newNormal;
		}
		length = trk_rsqrt1( out[0] * out[0] + out[1] * out[1] + out[2] * out[2] );
		for ( k = 0; k < 3; k++ )
			out[k] *= length;
	}
}

/* The same on a frame */
static INLINE void trk_copy( const short *in, int n, float scale, const trkNormals_t *angles, float *xyz, float *normal )
{
	int		i;

	for ( i = 0; i < n; i++, in += 4, xyz += 4, normal += 4 ) {
		const float	*lat = angles->lat[(unsigned short)in[3] >> 8], *lng = angles->lng[in[3] & 255];

#ifdef TRK_SIMD
		TRK_STORE( xyz, TRK_MUL( TRK_SHORTS( in ), TRK_SET1( scale ) ) );
		TRK_STORE( normal, TRK_MUL( TRK_LOAD( lat ), TRK_LOAD( lng ) ) );
#else
		int		k;

		for ( k = 0; k < 3; k++ ) {
			xyz[k] = in[k] * scale;
			normal[k] = lat[k] * lng[k];
		}
#endif
	}
}

/* Highlights: to the alpha of the colours. The light is a place, or with isDir
 * a direction. */
static INLINE void trk_specular( const float *xyz, const float *normal, int n, const float *light, int isDir,
	const float *eye, unsigned char *colors )
{
	int		i = 0, k;

#ifdef TRK_SIMD
	{
		const trk_v4	zero = TRK_SET1( 0.0f ), full = TRK_SET1( 255.0f );
		trk_v4			from[3], to[3];

		for ( k = 0; k < 3; k++ ) {
			from[k] = TRK_SET1( light[k] );
			to[k] = TRK_SET1( eye[k] );
		}
		for ( ; i + 4 <= n; i += 4 ) {
			trk_v4	v[3], nor[3], dir[3], view[3], refl[3], s;

			trk_load3( xyz + i * 4, v );
			trk_load3( normal + i * 4, nor );
			for ( k = 0; k < 3; k++ ) {
				dir[k] = isDir ? from[k] : TRK_SUB( from[k], v[k] );
				view[k] = TRK_SUB( to[k], v[k] );
			}
			s = trk_rsqrt( trk_dot( dir, dir ) );
			for ( k = 0; k < 3; k++ )
				dir[k] = TRK_MUL( dir[k], s );
			trk_reflect( nor, dir, refl );
			s = TRK_MUL( trk_dot( refl, view ), trk_rsqrt( trk_dot( view, view ) ) );
			s = TRK_MAX( s, zero );
			s = TRK_MUL( s, s );
			s = TRK_MUL( s, s );
			s = TRK_MIN( TRK_MUL( s, full ), full );
			TRK_ISTORE( colors + i * 4, TRK_IOR( TRK_IAND( TRK_ILOAD( colors + i * 4 ), TRK_ISET1( 0xffffff ) ),
				TRK_ISHL( TRK_TRUNC( s ), 24 ) ) );
		}
	}
#endif
	for ( ; i < n; i++ ) {
		const float	*v = xyz + i * 4, *nor = normal + i * 4;
		float		dir[3], view[3], refl[3], s, d;

		for ( k = 0; k < 3; k++ ) {
			dir[k] = isDir ? light[k] : light[k] - v[k];
			view[k] = eye[k] - v[k];
		}
		s = trk_rsqrt1( dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] );
		for ( k = 0; k < 3; k++ )
			dir[k] *= s;
		/* not cut off where d < 0: the facets would show */
		d = nor[0] * dir[0] + nor[1] * dir[1] + nor[2] * dir[2];
		for ( k = 0; k < 3; k++ )
			refl[k] = nor[k] * 2 * d - dir[k];
		s = ( refl[0] * view[0] + refl[1] * view[1] + refl[2] * view[2] ) *
			trk_rsqrt1( view[0] * view[0] + view[1] * view[1] + view[2] * view[2] );
		if ( s > 0 ) {
			s *= s;
			s *= s;
			s *= 255.0f;
			colors[i * 4 + 3] = s < 255.0f ? (unsigned char)s : 255;
		} else
			colors[i * 4 + 3] = 0;
	}
}

/* Light from around and from one side; ambientColor is what the former alone is */
static INLINE void trk_diffuse( const float *normal, int n, const float *ambient, const float *directed,
	const float *dir, const unsigned char *ambientColor, unsigned char *colors )
{
	int		i = 0, k;

#ifdef TRK_SIMD
	{
		const trk_v4	full = TRK_SET1( 255.0f );
		int32_t			alone;
		trk_i4			dark;
		trk_v4			from[3];

		memcpy( &alone, ambientColor, 4 );
		dark = TRK_ISET1( alone );
		for ( k = 0; k < 3; k++ )
			from[k] = TRK_SET1( dir[k] );
		for ( ; i + 4 <= n; i += 4 ) {
			trk_v4	nor[3], in;
			trk_i4	c[3];

			trk_load3( normal + i * 4, nor );
			in = trk_dot( nor, from );
			for ( k = 0; k < 3; k++ )
				c[k] = TRK_ROUND( TRK_MIN( TRK_ADD( TRK_SET1( ambient[k] ), TRK_MUL( in, TRK_SET1( directed[k] ) ) ), full ) );
			c[0] = TRK_IOR( TRK_IOR( c[0], TRK_ISHL( c[1], 8 ) ), TRK_IOR( TRK_ISHL( c[2], 16 ), TRK_ISET1( (int)0xff000000 ) ) );
			TRK_ISTORE( colors + i * 4, TRK_ISEL( TRK_ABOVE0( in ), c[0], dark ) );
		}
	}
#endif
	for ( ; i < n; i++ ) {
		const float	*nor = normal + i * 4;
		const float	in = nor[0] * dir[0] + nor[1] * dir[1] + nor[2] * dir[2];

		if ( !( in > 0 ) ) {
			memcpy( colors + i * 4, ambientColor, 4 );
			continue;
		}
		for ( k = 0; k < 3; k++ ) {
			const float	c = ambient[k] + in * directed[k];

			colors[i * 4 + k] = c < 255.0f ? (unsigned char)lrintf( c ) : 255;
		}
		colors[i * 4 + 3] = 255;
	}
}

/* Where a mirroring surface shows its picture of what is around */
static INLINE void trk_environment( const float *xyz, const float *normal, int n, const float *eye, float *st )
{
	int		i = 0, k;

#ifdef TRK_SIMD
	{
		const trk_v4	half = TRK_SET1( 0.5f );
		trk_v4			to[3];

		for ( k = 0; k < 3; k++ )
			to[k] = TRK_SET1( eye[k] );
		for ( ; i + 4 <= n; i += 4 ) {
			trk_v4	v[3], nor[3], refl[3], s, t;

			trk_load3( xyz + i * 4, v );
			trk_load3( normal + i * 4, nor );
			for ( k = 0; k < 3; k++ )
				v[k] = TRK_SUB( to[k], v[k] );
			s = trk_rsqrt( trk_dot( v, v ) );
			for ( k = 0; k < 3; k++ )
				v[k] = TRK_MUL( v[k], s );
			trk_reflect( nor, v, refl );
			s = TRK_ADD( half, TRK_MUL( refl[1], half ) );
			t = TRK_SUB( half, TRK_MUL( refl[2], half ) );
			TRK_STORE( st + i * 2, TRK_ZIPLO( s, t ) );
			TRK_STORE( st + i * 2 + 4, TRK_ZIPHI( s, t ) );
		}
	}
#endif
	for ( ; i < n; i++ ) {
		const float	*nor = normal + i * 4;
		float		view[3], s, d;

		for ( k = 0; k < 3; k++ )
			view[k] = eye[k] - xyz[i * 4 + k];
		s = trk_rsqrt1( view[0] * view[0] + view[1] * view[1] + view[2] * view[2] );
		for ( k = 0; k < 3; k++ )
			view[k] *= s;
		d = nor[0] * view[0] + nor[1] * view[1] + nor[2] * view[2];
		st[i * 2] = 0.5f + ( nor[1] * 2 * d - view[1] ) * 0.5f;
		st[i * 2 + 1] = 0.5f - ( nor[2] * 2 * d - view[2] ) * 0.5f;
	}
}

/*
 * Copies. Out of place these go through pointers in tess, which the compiler
 * has to read again for every element, as what is written could have changed
 * them: here it can do several at once.
 */

/* Triangles of a surface that begins at vertex first */
static INLINE void trk_indexes( uint32_t *out, const void *in, int n, uint32_t first )
{
	const uint32_t	*from = (const uint32_t *)in;
	int				i;

	for ( i = 0; i < n; i++ )
		out[i] = from[i] + first;
}

/* n pairs of texture coordinates, of which those of a surface lie four floats
 * apart */
static INLINE void trk_pairs4( float *out, const float *in, int n )
{
	int		i;

	for ( i = 0; i < n; i++ ) {
		out[i * 2] = in[i * 4];
		out[i * 2 + 1] = in[i * 4 + 1];
	}
}

static INLINE void trk_pairsTo4( float *out, const float *in, int n )
{
	int		i;

	for ( i = 0; i < n; i++ ) {
		out[i * 4] = in[i * 2];
		out[i * 4 + 1] = in[i * 2 + 1];
	}
}

/* One colour for all, or only its alpha */
static INLINE void trk_colors( void *colors, int n, const void *color )
{
	uint32_t	*out = (uint32_t *)colors;
	uint32_t	one;
	int			i;

	memcpy( &one, color, 4 );
	for ( i = 0; i < n; i++ )
		out[i] = one;
}

static INLINE void trk_alphas( void *colors, int n, unsigned char alpha )
{
	unsigned char	keep[4] = { 255, 255, 255, 0 }, add[4] = { 0, 0, 0, 0 };
	uint32_t		*out = (uint32_t *)colors;
	uint32_t		k, a;
	int				i;

	add[3] = alpha;
	memcpy( &k, keep, 4 );
	memcpy( &a, add, 4 );
	for ( i = 0; i < n; i++ )
		out[i] = ( out[i] & k ) | a;
}

#endif /* TR_KERNEL_H */
