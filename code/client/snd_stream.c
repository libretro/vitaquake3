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
/* snd_stream.c -- music and the sound of cinematics
 *
 * Both are streams at a rate of their own. The decoder writes stereo float
 * straight into the buffer that the resampler reads, as much of it as the video
 * frame needs, and the resampler adds to the mix. It is a windowed sinc with
 * its weights worked out when the stream starts, exact at every pair of rates,
 * and cut off below the lower of the two. */

#include <math.h>
#include <stdlib.h>
#include "client.h"
#include "snd_local.h"
#include "snd_kernel.h"

#define STREAM_TAPS		64				/* at the lower rate */
#define STREAM_COEFS	( STREAM_TAPS * 640 )
#define STREAM_FRAMES	16384
#define STREAM_DECODE	1152			/* an MP3 frame: decoded in place if there is this much room */
#define RAW_CUSHION		0.060f			/* the silence that a cinematic's sound starts with, in seconds. It
										   comes with the pictures, 30 times a second and as late as those
										   are: this is what plays on until the next of it is there */

typedef struct {
	int		in, out;					/* the rates it is for */
	int		taps, phases;
	float	coefs[STREAM_COEFS];
} sndFilter_t;

typedef struct {
	sndFilter_t	filter;
	int			phase;					/* past frames[first], in 1/filter.out */
	int			first, count;			/* in frames[], which the resampler has not passed */
	float		gain;
	float		lastL, lastR;			/* what it last added */
	float		frames[STREAM_FRAMES * 2];
} sndResampler_t;

static sndResampler_t	s_music, s_raw;
static snd_stream_t		*s_musicStream;
static char				s_musicIntro[MAX_QPATH];
static char				s_musicLoop[MAX_QPATH];
static qboolean			s_musicLooping;	/* s_musicStream is of s_musicLoop */
static int				s_musicStart;	/* when it was asked for */
static int				s_musicPadding;	/* silence behind its end so far */
static qboolean			s_rawPlaying;
/* Wolfenstein's */
static sndFade_t		s_musicFade;
static char				s_musicNext[MAX_QPATH];	/* for when this one is over */
static int				s_musicNextType;		/* -1: once, -2: as the one that loops */

/*
=============================================================================

resampler

=============================================================================
*/

static double S_Bessel0( double x )
{
	double	sum = 1.0, term = 1.0;
	int		k;

	for ( k = 1; term > sum * 1e-12; k++ ) {
		term *= ( x * 0.5 / k ) * ( x * 0.5 / k );
		sum += term;
	}
	return sum;
}

static void S_FilterSet( sndFilter_t *f, int in, int out )
{
	const double	pi = 3.14159265358979323846, beta = 9.0;
	double			cutoff, scale;
	int				a = in, b = out, p, k;

	if ( f->in == in && f->out == out )
		return;
	f->in = in;
	f->out = out;
	if ( in == out ) {
		f->taps = f->phases = 1;
		f->coefs[0] = 1.0f;
		return;
	}

	while ( b ) {
		const int r = a % b;
		a = b;
		b = r;
	}
	f->taps = STREAM_TAPS;
	if ( in > out )
		f->taps *= ( in + out - 1 ) / out;
	f->phases = out / a;
	if ( f->phases > STREAM_COEFS / f->taps )
		f->phases = STREAM_COEFS / f->taps;	/* an odd rate: the nearest of so many */

	cutoff = in > out ? 0.94 * out / in : 0.94;	/* of half the input's rate */
	scale = 1.0 / S_Bessel0( beta );
	for ( p = 0; p < f->phases; p++ ) {
		float	*c = f->coefs + p * f->taps;
		double	sum = 0.0;

		for ( k = 0; k < f->taps; k++ ) {
			const double t = k - ( f->taps / 2 - 1 ) - (double)p / f->phases;
			const double w = t / ( f->taps / 2 );
			const double x = pi * cutoff * t;
			double h = fabs( x ) < 1e-9 ? 1.0 : sin( x ) / x;

			h *= w * w < 1.0 ? S_Bessel0( beta * sqrt( 1.0 - w * w ) ) * scale : 0.0;
			c[k] = (float)h;
			sum += h;
		}
		for ( k = 0; k < f->taps; k++ )
			c[k] = (float)( c[k] / sum );
	}
}

/* Empty, but for the silence before the first frame that it is centred on. */
static void S_StreamReset( sndResampler_t *rs, int rate )
{
	if ( rate )
		S_FilterSet( &rs->filter, rate, s_outputRate );
	rs->phase = 0;
	rs->first = 0;
	rs->count = rs->filter.taps / 2 - ( rs->filter.taps > 1 );
	Com_Memset( rs->frames, 0, rs->count * 2 * sizeof( float ) );
}

/* Where the next room frames go; NULL when it is that full. */
static float *S_StreamRoom( sndResampler_t *rs, int room )
{
	if ( rs->first + rs->count + room > STREAM_FRAMES ) {
		if ( rs->count + room > STREAM_FRAMES )
			return NULL;
		memmove( rs->frames, rs->frames + rs->first * 2, rs->count * 2 * sizeof( float ) );
		rs->first = 0;
	}
	return rs->frames + ( rs->first + rs->count ) * 2;
}

/* The frames that it takes to put out so many */
static int S_StreamNeed( const sndResampler_t *rs, int frames )
{
	return rs->filter.taps
		+ (int)( ( rs->phase + (int64_t)( frames - 1 ) * rs->filter.in ) / rs->filter.out );
}

static void S_StreamPull( sndResampler_t *rs, float *out, int frames, float gain )
{
	const sndFilter_t	*f = &rs->filter;
	const float			*in = rs->frames + rs->first * 2;
	const float			delta = ( gain - rs->gain ) / frames;
	float				g = rs->gain, l = 0.0f, r = 0.0f;
	int					phase = rs->phase, passed = 0;
	int					i;

	for ( i = 0; i < frames; i++ ) {
		if ( f->taps == 1 ) {
			l = in[passed * 2];
			r = in[passed * 2 + 1];
		} else {
			sndk_fir( in + passed * 2,
				f->coefs + (int)( (int64_t)phase * f->phases / f->out ) * f->taps, f->taps, &l, &r );
		}
		g += delta;
		out[i * 2] += l * g;
		out[i * 2 + 1] += r * g;
		phase += f->in;
		passed += phase / f->out;
		phase %= f->out;
	}
	rs->gain = gain;
	rs->lastL = l * g;
	rs->lastR = r * g;
	rs->phase = phase;
	rs->first += passed;
	rs->count -= passed;
}

/* It goes silent here: what it was at dies away. */
static void S_StreamCut( sndResampler_t *rs, float *out, int frames )
{
	S_AddStep( out, frames, rs->lastL, rs->lastR );
	rs->lastL = rs->lastR = 0.0f;
}

/* A sound effect at another, lower rate */
short *S_ConvertRate( const snd_pcm_t *from, int rate, int *frames )
{
	sndFilter_t	*f = calloc( 1, sizeof( *f ) );
	short		*pcm;
	int			at = 0, phase = 0, i, c, k;

	if ( !f )
		return NULL;
	S_FilterSet( f, from->rate, rate );
	*frames = (int)( ( (int64_t)from->frames * rate + from->rate - 1 ) / from->rate );
	pcm = S_PcmAlloc( *frames, from->channels );
	for ( i = 0; pcm && i < *frames; i++ ) {
		const float *coefs = f->coefs + (int)( (int64_t)phase * f->phases / rate ) * f->taps;

		for ( c = 0; c < from->channels; c++ ) {
			float sum = 0.0f;

			for ( k = 0; k < f->taps; k++ ) {
				const int in = at + k - ( f->taps / 2 - 1 );

				if ( in >= 0 && in < from->frames )
					sum += coefs[k] * from->pcm[in * from->channels + c];
			}
			pcm[i * from->channels + c] = (short)( sum >= 32767.0f ? 32767
				: sum <= -32768.0f ? -32768 : (int)floor( sum + 0.5f ) );
		}
		phase += from->rate;
		at += phase / rate;
		phase %= rate;
	}
	free( f );
	return pcm;
}

/*
=============================================================================

music

=============================================================================
*/

static void S_MusicClose( void )
{
	if ( s_musicStream )
		S_CodecCloseStream( s_musicStream );
	s_musicStream = NULL;
}

static qboolean S_MusicOpen( const char *name )
{
	S_MusicClose();
	if ( com_wop && !strcmp( name, "<nextsongCMD>" ) ) {
		/* its menus have a list, and a command that starts the next of it */
		Cbuf_ExecuteText( EXEC_APPEND, "wop_nextsong\n" );
		return qfalse;
	}
	s_musicStream = S_CodecOpenStream( name );
	if ( !s_musicStream ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: couldn't open music file %s\n", name );
		return qfalse;
	}
	s_musicPadding = 0;
	return qtrue;
}

void S_StopBackgroundTrack( void )
{
	if ( !s_musicStream )
		return;
	S_MusicClose();
	S_StreamCut( &s_music, NULL, 0 );
	s_music.gain = 0.0f;
}

void S_StartBackgroundTrack( const char *intro, const char *loop )
{
	if ( !intro )
		intro = "";
	if ( !loop || !loop[0] )
		loop = intro;
	Com_DPrintf( "S_StartBackgroundTrack( %s, %s )\n", intro, loop );

	/* A frame that is run again, as in run-ahead, asks again. */
	if ( s_musicStream && s_musicStart == Com_Milliseconds()
		&& !Q_stricmp( intro, s_musicIntro ) && !Q_stricmp( loop, s_musicLoop ) )
		return;

	S_StopBackgroundTrack();
	Q_strncpyz( s_musicIntro, intro, sizeof( s_musicIntro ) );
	Q_strncpyz( s_musicLoop, loop, sizeof( s_musicLoop ) );
	if ( !intro[0] || !S_MusicOpen( intro ) )
		return;
	s_musicStart = Com_Milliseconds();
	s_musicLooping = !Q_stricmp( intro, loop );
	S_StreamReset( &s_music, s_musicStream->rate );
}

void S_FadeInBackgroundTrack( const char *intro, const char *loop, int fadeTime )
{
	char	same[MAX_QPATH];

	if ( fadeTime < 0 ) {
		Q_strncpyz( s_musicNext, intro ? intro : "", sizeof( s_musicNext ) );
		s_musicNextType = s_musicNext[0] ? fadeTime : 0;
		if ( !s_musicNext[0] )
			s_musicLoop[0] = 0;		/* it stops when it is done */
		else if ( fadeTime == -2 )
			Cvar_Set( "s_currentMusic", intro );	/* for the saved games */
		return;
	}

	if ( loop && !Q_stricmp( loop, "onetimeonly" ) ) {
		/* what looped goes on after this */
		Q_strncpyz( same, s_musicLoop, sizeof( same ) );
		loop = same;
	}
	S_StartBackgroundTrack( intro, loop );
	s_musicFade.now = fadeTime ? 0.0f : 1.0f;
	s_musicFade.to = -1.0f;
	S_FadeStart( &s_musicFade, 1.0f, fadeTime );
	Cvar_Set( "s_currentMusic", s_musicStream ? s_musicLoop : "" );
}

void S_FadeBackgroundTrack( float volume, int time )
{
	S_FadeStart( &s_musicFade, volume > 0.0f ? volume : 0.0f, time );
}

/* The current track is over: the next one, if one waits */
static void S_MusicNext( void )
{
	char		name[MAX_QPATH];
	const int	type = s_musicNextType;

	S_StopBackgroundTrack();
	Q_strncpyz( name, s_musicNext, sizeof( name ) );
	s_musicNext[0] = 0;
	s_musicNextType = 0;
	if ( name[0] )
		S_FadeInBackgroundTrack( name, type == -1 ? "onetimeonly" : name, 0 );
}

/* Decodes until there are so many frames; qfalse when the track is over. */
static qboolean S_MusicFill( int need )
{
	qboolean restarted = qfalse;

	while ( s_music.count < need ) {
		const int	want = need - s_music.count > STREAM_DECODE ? need - s_music.count : STREAM_DECODE;
		float		*to = S_StreamRoom( &s_music, want );
		int			got;

		if ( !to )
			return qfalse;
		got = s_musicPadding ? 0 : S_CodecReadStream( s_musicStream, to, want );
		if ( got > 0 ) {
			s_music.count += got;
			restarted = qfalse;
			continue;
		}

		if ( !s_musicPadding && !s_musicNext[0] && s_musicLoop[0] && !restarted ) {
			restarted = qtrue;	/* nothing right after this: it has no sound */
			if ( s_musicLooping ) {
				/* the file is not opened again in the middle of the game */
				S_CodecRewindStream( s_musicStream );
				continue;
			}
			if ( S_MusicOpen( s_musicLoop ) ) {
				s_musicLooping = qtrue;
				if ( s_musicStream->rate != s_music.filter.in )
					S_StreamReset( &s_music, s_musicStream->rate );
				continue;
			}
			return qfalse;
		}

		/* its last frames are still to come out of the filter */
		if ( s_musicPadding > s_music.filter.taps )
			return qfalse;
		Com_Memset( to, 0, want * 2 * sizeof( float ) );
		s_music.count += want;
		s_musicPadding += want;
	}
	return qtrue;
}

/*
=============================================================================

cinematics

=============================================================================
*/

void S_RawReset( void )
{
	if ( s_rawPlaying )
		S_StreamCut( &s_raw, NULL, 0 );
	s_rawPlaying = qfalse;
	S_StreamReset( &s_raw, 0 );
}

/* Behind the cushion: at the start, and where it ran dry */
static void S_RawPrime( void )
{
	const int silence = (int)( s_raw.filter.in * RAW_CUSHION );
	float *to = S_StreamRoom( &s_raw, silence );

	if ( !to )
		return;
	Com_Memset( to, 0, silence * 2 * sizeof( float ) );
	s_raw.count += silence;
	s_rawPlaying = qtrue;
}

/* The samples go to the end of where they go as float, and are converted from
 * there from the first on. */
short *S_RawLend( int rate, int frames )
{
	float *to;

	if ( rate != s_raw.filter.in || s_outputRate != s_raw.filter.out )
		S_StreamReset( &s_raw, rate );
	if ( !s_rawPlaying )
		S_RawPrime();
	to = frames > 0 ? S_StreamRoom( &s_raw, frames ) : NULL;
	if ( !to )
		return NULL;
	return (short *)( to + frames );
}

void S_RawCommit( int frames )
{
	float		*to = s_raw.frames + ( s_raw.first + s_raw.count ) * 2;
	const short	*from = (short *)( to + frames );
	int			i;

	for ( i = 0; i < frames * 2; i++ )
		to[i] = from[i] * ( 1.0f / 32768.0f );
	s_raw.count += frames;
}

/*
=============================================================================
*/

void S_StreamInit( void )
{
	s_musicNext[0] = 0;
	s_musicNextType = 0;
	S_StreamReset( &s_raw, 0 );
	s_rawPlaying = qfalse;
	s_music.gain = s_raw.gain = 0.0f;
	s_music.lastL = s_music.lastR = s_raw.lastL = s_raw.lastR = 0.0f;
}

void S_StreamMix( float *out, int frames, float musicGain, float rawGain )
{
	int need;

	if ( com_wolf && s_musicStream ) {
		musicGain *= S_FadeRun( &s_musicFade, frames );
		if ( s_musicFade.to <= 0.0f && !s_musicFade.left && s_music.gain <= 0.0f )
			S_MusicNext();
	}
	/* a track that is turned off waits */
	if ( s_musicStream && ( musicGain > 0.0f || s_music.gain > 0.0f ) ) {
		if ( S_MusicFill( S_StreamNeed( &s_music, frames ) ) )
			S_StreamPull( &s_music, out, frames, musicGain );
		else
			S_MusicNext();
	}

	if ( s_rawPlaying ) {
		int n = frames;

		need = S_StreamNeed( &s_raw, n );
		if ( need > s_raw.count ) {
			/* it ran dry, or it is over */
			const int64_t spare = ( (int64_t)s_raw.count - s_raw.filter.taps + 1 ) * s_raw.filter.out
				- s_raw.phase;

			n = spare > 0 ? (int)( ( spare + s_raw.filter.in - 1 ) / s_raw.filter.in ) : 0;
			s_rawPlaying = qfalse;
		}
		if ( n > 0 )
			S_StreamPull( &s_raw, out, n, rawGain );
		if ( !s_rawPlaying )
			S_StreamCut( &s_raw, out + n * 2, frames - n );
	}
}

void S_StreamInfo( void )
{
	if ( s_musicStream )
		Com_Printf( "Music: %s, %i Hz %s\n", s_musicLooping ? s_musicLoop : s_musicIntro,
			s_musicStream->rate, s_musicStream->channels == 2 ? "stereo" : "mono" );
	else
		Com_Printf( "No music.\n" );
}
