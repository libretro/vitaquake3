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
/* snd_kernel.h -- the sound mixer's inner loops
 *
 * Included by snd_main.c and snd_stream.c, and by tests/snd_kernel_test.c,
 * which checks the vector loops against the plain ones. Nothing here knows
 * about the engine. Everything is added to interleaved stereo float, full
 * scale being 1. */

#ifndef SND_KERNEL_H
#define SND_KERNEL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

#if !defined( SNDK_NO_SIMD )
#if defined( __SSE2__ ) || defined( _M_X64 ) || ( defined( _M_IX86_FP ) && _M_IX86_FP >= 2 )
#include <emmintrin.h>
#define SNDK_SIMD	1
#define SNDK_SSE2	1
typedef __m128 sndk_v4;
#define SNDK_SET1( x )			_mm_set1_ps( x )
#define SNDK_SETR( a, b, c, d )	_mm_setr_ps( a, b, c, d )
#define SNDK_ADD( a, b )		_mm_add_ps( a, b )
#define SNDK_SUB( a, b )		_mm_sub_ps( a, b )
#define SNDK_MUL( a, b )		_mm_mul_ps( a, b )
#define SNDK_LOAD( p )			_mm_loadu_ps( p )
#define SNDK_STORE( p, v )		_mm_storeu_ps( p, v )
#define SNDK_ZIPLO( a, b )		_mm_unpacklo_ps( a, b )
#define SNDK_ZIPHI( a, b )		_mm_unpackhi_ps( a, b )
#elif defined( __ARM_NEON ) || defined( __ARM_NEON__ ) || defined( _M_ARM64 )
#include <arm_neon.h>
#define SNDK_SIMD	1
#define SNDK_NEON	1
typedef float32x4_t sndk_v4;
static INLINE sndk_v4 sndk_setr( float a, float b, float c, float d )
{
	float t[4];
	t[0] = a; t[1] = b; t[2] = c; t[3] = d;
	return vld1q_f32( t );
}
#define SNDK_SET1( x )			vdupq_n_f32( x )
#define SNDK_SETR( a, b, c, d )	sndk_setr( a, b, c, d )
#define SNDK_ADD( a, b )		vaddq_f32( a, b )
#define SNDK_SUB( a, b )		vsubq_f32( a, b )
#define SNDK_MUL( a, b )		vmulq_f32( a, b )
#define SNDK_LOAD( p )			vld1q_f32( p )
#define SNDK_STORE( p, v )		vst1q_f32( p, v )
#define SNDK_ZIPLO( a, b )		( vzipq_f32( a, b ).val[0] )
#define SNDK_ZIPHI( a, b )		( vzipq_f32( a, b ).val[1] )
#endif
#endif

/* The top 24 bits of a fraction: all a float holds. */
#define SNDK_FRAC( f )	( (float)(int)( ( f ) >> 8 ) * ( 1.0f / 16777216.0f ) )

/* A quantity that moves by the same amount each frame, for each side. */
typedef struct {
	float	l, r;
	float	dl, dr;
} sndkGain_t;

/* Between b and c, on the cubic through the four around them. */
static INLINE float sndk_cubic( float a, float b, float c, float d, float t )
{
	return b + 0.5f * t * ( ( c - a )
		+ t * ( ( 2.0f * a - 5.0f * b + 4.0f * c - d )
		+ t * ( 3.0f * ( b - c ) + d - a ) ) );
}

/*
 * A voice. n frames are read from sample *idx, fraction *frac (of 2^32), on,
 * step_i and step_f from one to the next. The caller sees to it that each has
 * the sample before it and the two after it. Position and gains are left where
 * the next frame takes them.
 */
static INLINE void sndk_mono_plain( const short *pcm, uint32_t *idx, uint32_t *frac,
	uint32_t step_i, uint32_t step_f, float *out, int n, sndkGain_t *g )
{
	uint32_t	at = *idx, f = *frac;
	float		l = g->l, r = g->r;
	int			i;

	for ( i = 0; i < n; i++ ) {
		const short	*p = pcm + at;
		const uint32_t was = f;
		const float	s = sndk_cubic( p[-1], p[0], p[1], p[2], SNDK_FRAC( f ) );

		out[i * 2] += s * l;
		out[i * 2 + 1] += s * r;
		l += g->dl;
		r += g->dr;
		f += step_f;
		at += step_i + ( f < was );
	}
	*idx = at;
	*frac = f;
	g->l = l;
	g->r = r;
}

static INLINE void sndk_stereo( const short *pcm, uint32_t *idx, uint32_t *frac,
	uint32_t step_i, uint32_t step_f, float *out, int n, sndkGain_t *g )
{
	uint32_t	at = *idx, f = *frac;
	float		l = g->l, r = g->r;
	int			i;

	for ( i = 0; i < n; i++ ) {
		const short	*p = pcm + (size_t)at * 2;
		const uint32_t was = f;
		const float	t = SNDK_FRAC( f );

		out[i * 2] += sndk_cubic( p[-2], p[0], p[2], p[4], t ) * l;
		out[i * 2 + 1] += sndk_cubic( p[-1], p[1], p[3], p[5], t ) * r;
		l += g->dl;
		r += g->dr;
		f += step_f;
		at += step_i + ( f < was );
	}
	*idx = at;
	*frac = f;
	g->l = l;
	g->r = r;
}

#ifdef SNDK_SIMD
#define SNDK_RAMP( v, dv, from, by ) do { \
		v = SNDK_ADD( SNDK_SET1( from ), SNDK_MUL( SNDK_SET1( by ), SNDK_SETR( 0.0f, 1.0f, 2.0f, 3.0f ) ) ); \
		dv = SNDK_SET1( ( by ) * 4.0f ); \
	} while ( 0 )
#define SNDK_EMIT4( o, s, vl, vr ) do { \
		const sndk_v4 left_ = SNDK_MUL( s, vl ), right_ = SNDK_MUL( s, vr ); \
		SNDK_STORE( o, SNDK_ADD( SNDK_LOAD( o ), SNDK_ZIPLO( left_, right_ ) ) ); \
		SNDK_STORE( ( o ) + 4, SNDK_ADD( SNDK_LOAD( ( o ) + 4 ), SNDK_ZIPHI( left_, right_ ) ) ); \
	} while ( 0 )

/* The four samples from each of four places, sorted by which of the four. */
static INLINE void sndk_gather( const short *p0, const short *p1, const short *p2,
	const short *p3, sndk_v4 v[4] )
{
#ifdef SNDK_SSE2
	const __m128i x = _mm_unpacklo_epi16( _mm_loadl_epi64( (const __m128i *)p0 ),
		_mm_loadl_epi64( (const __m128i *)p1 ) );
	const __m128i y = _mm_unpacklo_epi16( _mm_loadl_epi64( (const __m128i *)p2 ),
		_mm_loadl_epi64( (const __m128i *)p3 ) );
	const __m128i ab = _mm_unpacklo_epi32( x, y ), cd = _mm_unpackhi_epi32( x, y );

	v[0] = _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpacklo_epi16( ab, ab ), 16 ) );
	v[1] = _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpackhi_epi16( ab, ab ), 16 ) );
	v[2] = _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpacklo_epi16( cd, cd ), 16 ) );
	v[3] = _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpackhi_epi16( cd, cd ), 16 ) );
#else
	const int16x4x2_t x = vtrn_s16( vld1_s16( p0 ), vld1_s16( p1 ) );
	const int16x4x2_t y = vtrn_s16( vld1_s16( p2 ), vld1_s16( p3 ) );
	const int32x2x2_t ac = vtrn_s32( vreinterpret_s32_s16( x.val[0] ), vreinterpret_s32_s16( y.val[0] ) );
	const int32x2x2_t bd = vtrn_s32( vreinterpret_s32_s16( x.val[1] ), vreinterpret_s32_s16( y.val[1] ) );

	v[0] = vcvtq_f32_s32( vmovl_s16( vreinterpret_s16_s32( ac.val[0] ) ) );
	v[1] = vcvtq_f32_s32( vmovl_s16( vreinterpret_s16_s32( bd.val[0] ) ) );
	v[2] = vcvtq_f32_s32( vmovl_s16( vreinterpret_s16_s32( ac.val[1] ) ) );
	v[3] = vcvtq_f32_s32( vmovl_s16( vreinterpret_s16_s32( bd.val[1] ) ) );
#endif
}

static INLINE sndk_v4 sndk_shorts( const short *p )
{
#ifdef SNDK_SSE2
	const __m128i x = _mm_loadl_epi64( (const __m128i *)p );
	return _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpacklo_epi16( x, x ), 16 ) );
#else
	return vcvtq_f32_s32( vmovl_s16( vld1_s16( p ) ) );
#endif
}
#endif

static INLINE void sndk_mono( const short *pcm, uint32_t *idx, uint32_t *frac,
	uint32_t step_i, uint32_t step_f, float *out, int n, sndkGain_t *g )
{
	int i = 0;
#ifdef SNDK_SIMD
	if ( n >= 4 ) {
		const sndk_v4	half = SNDK_SET1( 0.5f ), two = SNDK_SET1( 2.0f );
		const sndk_v4	three = SNDK_SET1( 3.0f ), four = SNDK_SET1( 4.0f ), five = SNDK_SET1( 5.0f );
		sndk_v4			vl, vr, dl, dr;
		uint32_t		a0 = *idx, f0 = *frac;

		SNDK_RAMP( vl, dl, g->l, g->dl );
		SNDK_RAMP( vr, dr, g->r, g->dr );
		for ( ; i + 4 <= n; i += 4 ) {
			const uint32_t f1 = f0 + step_f, a1 = a0 + step_i + ( f1 < f0 );
			const uint32_t f2 = f1 + step_f, a2 = a1 + step_i + ( f2 < f1 );
			const uint32_t f3 = f2 + step_f, a3 = a2 + step_i + ( f3 < f2 );
			const sndk_v4 t = SNDK_SETR( SNDK_FRAC( f0 ), SNDK_FRAC( f1 ), SNDK_FRAC( f2 ), SNDK_FRAC( f3 ) );
			sndk_v4 v[4], s;

			sndk_gather( pcm + a0 - 1, pcm + a1 - 1, pcm + a2 - 1, pcm + a3 - 1, v );
			s = SNDK_SUB( SNDK_ADD( SNDK_MUL( three, SNDK_SUB( v[1], v[2] ) ), v[3] ), v[0] );
			s = SNDK_ADD( SNDK_SUB( SNDK_ADD( SNDK_SUB( SNDK_MUL( two, v[0] ), SNDK_MUL( five, v[1] ) ),
				SNDK_MUL( four, v[2] ) ), v[3] ), SNDK_MUL( t, s ) );
			s = SNDK_ADD( SNDK_SUB( v[2], v[0] ), SNDK_MUL( t, s ) );
			s = SNDK_ADD( v[1], SNDK_MUL( SNDK_MUL( half, t ), s ) );
			SNDK_EMIT4( out + i * 2, s, vl, vr );
			vl = SNDK_ADD( vl, dl );
			vr = SNDK_ADD( vr, dr );
			f0 = f3 + step_f;
			a0 = a3 + step_i + ( f0 < f3 );
		}
		*idx = a0;
		*frac = f0;
		g->l += g->dl * i;
		g->r += g->dr * i;
	}
#endif
	sndk_mono_plain( pcm, idx, frac, step_i, step_f, out + i * 2, n - i, g );
}

/* A mono sound at the output's own rate: nothing to interpolate. */
static INLINE void sndk_mono_direct( const short *pcm, float *out, int n, sndkGain_t *g )
{
	float	l, r;
	int		i = 0;
#ifdef SNDK_SIMD
	if ( n >= 4 ) {
		sndk_v4 vl, vr, dl, dr;

		SNDK_RAMP( vl, dl, g->l, g->dl );
		SNDK_RAMP( vr, dr, g->r, g->dr );
		for ( ; i + 4 <= n; i += 4 ) {
			const sndk_v4 s = sndk_shorts( pcm + i );

			SNDK_EMIT4( out + i * 2, s, vl, vr );
			vl = SNDK_ADD( vl, dl );
			vr = SNDK_ADD( vr, dr );
		}
	}
#endif
	l = g->l + g->dl * i;
	r = g->r + g->dr * i;
	for ( ; i < n; i++ ) {
		out[i * 2] += pcm[i] * l;
		out[i * 2 + 1] += pcm[i] * r;
		l += g->dl;
		r += g->dr;
	}
	g->l = l;
	g->r = r;
}

/*
 * From one rate to another a sound is read at only so many places between two
 * of its samples, in the same order over and over: 160 for 44100 to 48000. A
 * table of that round has for each output sample where it is read and what the
 * four samples there count, which is sndk_cubic's curve. The weights are
 * turned over, of -32768, as the 1 there is in them has no other place in 16
 * bits, and add up to all of it: a level stays that level.
 */
#define SNDK_WALK_MOST	1024

typedef struct {
	int				rate;			/* that it comes from */
	int				round;			/* output samples to a round, */
	int				inputs;			/* which takes so many of the sound */
	unsigned short	*first;			/* of the output samples: the one it is after, */
	unsigned short	*where;			/* and of the places, which output sample has it */
	short			*weights;		/* four to an output sample */
} sndkWalk_t;

static INLINE int sndk_gcd( int a, int b )
{
	while ( b ) {
		const int c = a % b;

		a = b;
		b = c;
	}
	return a;
}

/* The bytes that it takes, 0 for rates that have no such table */
static INLINE size_t sndk_walk_size( int from, int to )
{
	const int round = from > 0 && to > 0 ? to / sndk_gcd( from, to ) : 0;

	/* (three more than there are: four at a time may begin with the last) */
	return round < 1 || round > SNDK_WALK_MOST || from > to ? 0 : (size_t)( round + 3 ) * 12;
}

static INLINE void sndk_walk_set( sndkWalk_t *w, void *memory, int from, int to )
{
	const int	part = sndk_gcd( from, to );
	int			i, k;

	w->rate = from;
	w->round = to / part;
	w->inputs = from / part;
	w->weights = (short *)memory;
	w->first = (unsigned short *)( w->weights + ( w->round + 3 ) * 4 );
	w->where = w->first + w->round + 3;
	for ( i = 0; i < w->round + 3; i++ ) {
		const int		place = (int)( (int64_t)i * w->inputs % w->round );
		const double	t = (double)place / w->round;
		double			c[4];
		short			*out = w->weights + i * 4;
		int				sum = 0;

		c[0] = 0.5 * t * ( -1.0 + t * ( 2.0 - t ) );
		c[1] = 1.0 + 0.5 * t * t * ( -5.0 + 3.0 * t );
		c[2] = 0.5 * t * ( 1.0 + t * ( 4.0 - 3.0 * t ) );
		c[3] = 0.5 * t * t * ( t - 1.0 );
		for ( k = 0; k < 4; k++ ) {
			const double	v = c[k] * -32768.0;

			out[k] = (short)( v < 0.0 ? (int)( v - 0.5 ) : (int)( v + 0.5 ) );
			sum += out[k];
		}
		/* the larger one of the middle two has room for what is amiss */
		out[place * 2 > w->round ? 2 : 1] += (short)( -32768 - sum );
		w->first[i] = (unsigned short)( (int64_t)i * w->inputs / w->round );
		if ( i < w->round )
			w->where[place] = (unsigned short)i;
	}
}

/* Which output sample of the round it is that is read at frac (of 2^32).
 * *next: it is so close to the next sample that it is that one's. */
static INLINE int sndk_walk_row( const sndkWalk_t *w, uint32_t frac, int *next )
{
	const int place = (int)( ( (uint64_t)frac * (unsigned)w->round + 0x80000000u ) >> 32 );

	*next = place == w->round;
	return *next ? 0 : w->where[place];
}

static INLINE void sndk_mono_walk_plain( const short *pcm, const sndkWalk_t *w, int row, float *out, int n, sndkGain_t *g )
{
	const float	unit = -1.0f / 32768.0f;
	float		l = g->l * unit, r = g->r * unit;
	const float	dl = g->dl * unit, dr = g->dr * unit;
	int			i;

	pcm -= w->first[row] + 1;
	for ( i = 0; i < n; i++ ) {
		const short	*p = pcm + w->first[row], *c = w->weights + row * 4;
		const float	s = (float)( p[0] * c[0] + p[1] * c[1] + p[2] * c[2] + p[3] * c[3] );

		out[i * 2] += s * l;
		out[i * 2 + 1] += s * r;
		l += dl;
		r += dr;
		if ( ++row == w->round ) {
			row = 0;
			pcm += w->inputs;
		}
	}
	g->l += g->dl * n;
	g->r += g->dr * n;
}

/* A mono sound that is at pcm[0], by the table, in which it is at row */
static INLINE void sndk_mono_walk( const short *pcm, const sndkWalk_t *w, int row, float *out, int n, sndkGain_t *g )
{
#ifdef SNDK_SIMD
	int i = 0;

	if ( n >= 4 ) {
		const float	unit = -1.0f / 32768.0f;
		const short	*from = pcm - w->first[row] - 1;
		sndk_v4		vl, vr, dl, dr;

		SNDK_RAMP( vl, dl, g->l * unit, g->dl * unit );
		SNDK_RAMP( vr, dr, g->r * unit, g->dr * unit );
		for ( ; i + 4 <= n; i += 4 ) {
			const unsigned short	*at = w->first + row;
			const short				*c = w->weights + row * 4;
			sndk_v4					s;
#ifdef SNDK_SSE2
			const __m128i a = _mm_madd_epi16( _mm_loadu_si128( (const __m128i *)c ), _mm_unpacklo_epi64(
				_mm_loadl_epi64( (const __m128i *)( from + at[0] ) ), _mm_loadl_epi64( (const __m128i *)( from + at[1] ) ) ) );
			const __m128i b = _mm_madd_epi16( _mm_loadu_si128( (const __m128i *)( c + 8 ) ), _mm_unpacklo_epi64(
				_mm_loadl_epi64( (const __m128i *)( from + at[2] ) ), _mm_loadl_epi64( (const __m128i *)( from + at[3] ) ) ) );
			const __m128 x = _mm_castsi128_ps( a ), y = _mm_castsi128_ps( b );

			s = _mm_cvtepi32_ps( _mm_add_epi32( _mm_castps_si128( _mm_shuffle_ps( x, y, _MM_SHUFFLE( 2, 0, 2, 0 ) ) ),
				_mm_castps_si128( _mm_shuffle_ps( x, y, _MM_SHUFFLE( 3, 1, 3, 1 ) ) ) ) );
#else
			const int32x4_t	p0 = vmull_s16( vld1_s16( from + at[0] ), vld1_s16( c ) );
			const int32x4_t	p1 = vmull_s16( vld1_s16( from + at[1] ), vld1_s16( c + 4 ) );
			const int32x4_t	p2 = vmull_s16( vld1_s16( from + at[2] ), vld1_s16( c + 8 ) );
			const int32x4_t	p3 = vmull_s16( vld1_s16( from + at[3] ), vld1_s16( c + 12 ) );

			s = vcvtq_f32_s32( vcombine_s32(
				vpadd_s32( vadd_s32( vget_low_s32( p0 ), vget_high_s32( p0 ) ), vadd_s32( vget_low_s32( p1 ), vget_high_s32( p1 ) ) ),
				vpadd_s32( vadd_s32( vget_low_s32( p2 ), vget_high_s32( p2 ) ), vadd_s32( vget_low_s32( p3 ), vget_high_s32( p3 ) ) ) ) );
#endif
			SNDK_EMIT4( out + i * 2, s, vl, vr );
			vl = SNDK_ADD( vl, dl );
			vr = SNDK_ADD( vr, dr );
			for ( row += 4; row >= w->round; row -= w->round )
				from += w->inputs;
		}
		g->l += g->dl * i;
		g->r += g->dr * i;
		pcm = from + w->first[row] + 1;
	}
	sndk_mono_walk_plain( pcm, w, row, out + i * 2, n - i, g );
#else
	sndk_mono_walk_plain( pcm, w, row, out, n, g );
#endif
}

/* Asks for memory that is read next: lines asked for together come side by
 * side, and not each when the loop gets there. */
#if defined( __GNUC__ ) || defined( __clang__ )
#define SNDK_FETCH( p )		__builtin_prefetch( p )
#elif defined( SNDK_SSE2 )
#define SNDK_FETCH( p )		_mm_prefetch( (const char *)( p ), _MM_HINT_T0 )
#else
#define SNDK_FETCH( p )		( (void)0 )
#endif

static INLINE void sndk_fetch( const void *from, size_t bytes )
{
	const char	*p = (const char *)from, *end = p + bytes;

	for ( ; p < end; p += 64 )
		SNDK_FETCH( p );
}

/* One stereo frame of the stream: taps frames of in, weighted. taps is a
 * multiple of four. */
static INLINE void sndk_fir( const float *in, const float *coef, int taps, float *l, float *r )
{
	int i;
#ifdef SNDK_SIMD
	sndk_v4 x = SNDK_SET1( 0.0f ), y = SNDK_SET1( 0.0f );
	float	t[4];

	for ( i = 0; i < taps; i += 4 ) {
		const sndk_v4 c = SNDK_LOAD( coef + i );

		x = SNDK_ADD( x, SNDK_MUL( SNDK_LOAD( in + i * 2 ), SNDK_ZIPLO( c, c ) ) );
		y = SNDK_ADD( y, SNDK_MUL( SNDK_LOAD( in + i * 2 + 4 ), SNDK_ZIPHI( c, c ) ) );
	}
	SNDK_STORE( t, SNDK_ADD( x, y ) );
	*l = t[0] + t[2];
	*r = t[1] + t[3];
#else
	float a = 0.0f, b = 0.0f;

	for ( i = 0; i < taps; i++ ) {
		a += in[i * 2] * coef[i];
		b += in[i * 2 + 1] * coef[i];
	}
	*l = a;
	*r = b;
#endif
}

/* The largest magnitude among n samples. */
static INLINE float sndk_peak( const float *p, int n )
{
	float	peak = 0.0f;
	int		i = 0;
#ifdef SNDK_SIMD
	if ( n >= 4 ) {
		float t[4];
		int k;
#ifdef SNDK_SSE2
		const __m128 sign = _mm_set1_ps( -0.0f );
		__m128 m = _mm_setzero_ps();

		for ( ; i + 4 <= n; i += 4 )
			m = _mm_max_ps( m, _mm_andnot_ps( sign, _mm_loadu_ps( p + i ) ) );
#else
		float32x4_t m = vdupq_n_f32( 0.0f );

		for ( ; i + 4 <= n; i += 4 )
			m = vmaxq_f32( m, vabsq_f32( vld1q_f32( p + i ) ) );
#endif
		SNDK_STORE( t, m );
		for ( k = 0; k < 4; k++ )
			if ( t[k] > peak )
				peak = t[k];
	}
#endif
	for ( ; i < n; i++ ) {
		const float a = p[i] < 0.0f ? -p[i] : p[i];
		if ( a > peak )
			peak = a;
	}
	return peak;
}

/*
 * n samples to signed 16 bit, rounded to the nearest step with triangular
 * dither of one step either way: what the narrowing loses comes out as a faint
 * steady hiss and not as distortion that follows the signal. state is four
 * words, none of them zero. A word is stepped once for two samples (2k and
 * 2k + 1 take word k & 3, its low and its high half, whose two bytes are the
 * two uniform numbers), so the plain loop and the vector ones agree.
 */
static INLINE void sndk_to_s16( const float *in, short *out, int n, uint32_t *state )
{
	int i = 0;
#ifdef SNDK_SSE2
	if ( n >= 8 ) {
		const __m128	scale = _mm_set1_ps( 32768.0f );
		const __m128	bias = _mm_set1_ps( 32768.5f ), unit = _mm_set1_ps( 1.0f / 256.0f );
		const __m128i	low = _mm_set1_epi16( 0x00FF ), back = _mm_set1_epi32( 32768 );
		__m128i			x = _mm_loadu_si128( (const __m128i *)state );

		for ( ; i + 8 <= n; i += 8 ) {
			__m128i t, q0, q1;
			__m128 v0, v1;

			x = _mm_xor_si128( x, _mm_slli_epi32( x, 13 ) );
			x = _mm_xor_si128( x, _mm_srli_epi32( x, 17 ) );
			x = _mm_xor_si128( x, _mm_slli_epi32( x, 5 ) );
			t = _mm_sub_epi16( _mm_and_si128( x, low ), _mm_srli_epi16( x, 8 ) );
			v0 = _mm_mul_ps( _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpacklo_epi16( t, t ), 16 ) ), unit );
			v1 = _mm_mul_ps( _mm_cvtepi32_ps( _mm_srai_epi32( _mm_unpackhi_epi16( t, t ), 16 ) ), unit );
			v0 = _mm_add_ps( _mm_add_ps( _mm_mul_ps( _mm_loadu_ps( in + i ), scale ), v0 ), bias );
			v1 = _mm_add_ps( _mm_add_ps( _mm_mul_ps( _mm_loadu_ps( in + i + 4 ), scale ), v1 ), bias );
			q0 = _mm_sub_epi32( _mm_cvttps_epi32( v0 ), back );
			q1 = _mm_sub_epi32( _mm_cvttps_epi32( v1 ), back );
			_mm_storeu_si128( (__m128i *)( out + i ), _mm_packs_epi32( q0, q1 ) );
		}
		_mm_storeu_si128( (__m128i *)state, x );
	}
#elif defined( SNDK_NEON )
	if ( n >= 8 ) {
		const float32x4_t	scale = vdupq_n_f32( 32768.0f );
		const float32x4_t	bias = vdupq_n_f32( 32768.5f ), unit = vdupq_n_f32( 1.0f / 256.0f );
		const uint16x8_t	low = vdupq_n_u16( 0x00FF );
		const int32x4_t		back = vdupq_n_s32( 32768 );
		uint32x4_t			x = vld1q_u32( state );

		for ( ; i + 8 <= n; i += 8 ) {
			uint16x8_t h;
			int16x8_t t;
			float32x4_t v0, v1;
			int32x4_t q0, q1;

			x = veorq_u32( x, vshlq_n_u32( x, 13 ) );
			x = veorq_u32( x, vshrq_n_u32( x, 17 ) );
			x = veorq_u32( x, vshlq_n_u32( x, 5 ) );
			h = vreinterpretq_u16_u32( x );
			t = vsubq_s16( vreinterpretq_s16_u16( vandq_u16( h, low ) ),
				vreinterpretq_s16_u16( vshrq_n_u16( h, 8 ) ) );
			v0 = vmulq_f32( vcvtq_f32_s32( vmovl_s16( vget_low_s16( t ) ) ), unit );
			v1 = vmulq_f32( vcvtq_f32_s32( vmovl_s16( vget_high_s16( t ) ) ), unit );
			v0 = vaddq_f32( vaddq_f32( vmulq_f32( vld1q_f32( in + i ), scale ), v0 ), bias );
			v1 = vaddq_f32( vaddq_f32( vmulq_f32( vld1q_f32( in + i + 4 ), scale ), v1 ), bias );
			q0 = vsubq_s32( vcvtq_s32_f32( v0 ), back );
			q1 = vsubq_s32( vcvtq_s32_f32( v1 ), back );
			vst1q_s16( out + i, vcombine_s16( vqmovn_s32( q0 ), vqmovn_s32( q1 ) ) );
		}
		vst1q_u32( state, x );
	}
#endif
	for ( ; i < n; i++ ) {
		uint32_t	x = state[( i >> 1 ) & 3], half;
		float		v;
		int			q;

		if ( !( i & 1 ) ) {
			x ^= x << 13;
			x ^= x >> 17;
			x ^= x << 5;
			state[( i >> 1 ) & 3] = x;
		}
		half = ( i & 1 ) ? x >> 16 : x & 0xFFFF;
		v = ( in[i] * 32768.0f
			+ (float)( (int)( half & 0xFF ) - (int)( half >> 8 ) ) * ( 1.0f / 256.0f ) ) + 32768.5f;
		q = (int)v - 32768;
		out[i] = (short)( q < -32768 ? -32768 : q > 32767 ? 32767 : q );
	}
}

#endif
