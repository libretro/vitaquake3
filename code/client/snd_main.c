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
/* snd_main.c -- voices, where they are heard from, and the mix
 *
 * Each video frame, S_Render mixes that frame's sound straight into the buffer
 * that the frontend is handed. A voice reads its sound's samples where they
 * were loaded and brings them to the output's rate as it goes; music and
 * cinematics come from snd_stream.c into the same buffer.
 *
 * Nothing here clicks: a voice's volume moves to its new value over the frame,
 * the step that a voice leaves where it starts, ends or is cut off dies away in
 * a couple of milliseconds, and the sum is held under full scale by a limiter
 * where it would be cut off.
 *
 * What plays is part of the savestates (SS_Sound): run-ahead plays each frame
 * twice, once unheard. Of the time that is heard there is only one, which is
 * in s_heard. */

#include <math.h>
#include "client.h"
#include "snd_local.h"
#include "snd_kernel.h"

#define MAX_SFX			4096	/* more than MAX_SOUNDS, for custom player sounds */
#define SFX_HASH		128
#define SFX_BUDGET		( 64 << 20 )	/* bytes to keep of sounds that this map did not ask for */

#define SND_VOICES		96
#define SND_LOOPS		96

#define SOUND_FULLVOLUME	80		/* up to here there is no attenuation */
#define SOUND_ATTENUATE		0.0008f
#define SOUND_INAUDIBLE		0.25f	/* of 255 */
#define MAX_DOPPLER_SCALE	50.0f	/* arbitrary */
#define THIRD_PERSON_THRESHOLD_SQ	( 48.0f * 48.0f )

#define STEP_SECONDS	0.0015		/* for a step to fall to 1/e */
#define STEP_FLOOR		( 1.0f / 131072.0f )
#define LIMIT_SECONDS	0.25
#define LIMIT_CEILING	0.98f

typedef struct {
	int			sfx;				/* -1: free */
	int			entnum;				/* of a loop: whose it is, or -1 for all of that sound */
	int			entchannel;
	int			allocTime;
	vec3_t		origin;				/* only used if fixedOrigin is set */
	qboolean	fixedOrigin;
	qboolean	fullVolume;
	qboolean	fresh;				/* not mixed yet */
	float		volumeL, volumeR;	/* where it is heard from, 0 to 255 */
	float		gainL, gainR;		/* what it is mixed with, on its way there */
	float		pitch;
	uint64_t	at;					/* the frame that is next, in 2^-32 */
#ifdef WOLF
	int			flags;				/* SND_* */
#endif
} sndVoice_t;

typedef struct {
	vec3_t		origin;
	int			sfx;				/* that it loops */
	float		pitch;				/* 1 without doppler */
	byte		active;
	byte		kill;				/* until the next S_ClearLoopingSounds */
	byte		listed;
#ifdef WOLF
	byte		volume;				/* of 255 */
	int			range;
#else
	byte		unused;
#endif
} sndEntity_t;

static struct {
	sndVoice_t	voices[SND_VOICES];
	sndVoice_t	loops[SND_LOOPS];
	int			numVoices, numLoops;		/* past these all are free */
	sndEntity_t	entities[MAX_GENTITIES];
	int			looping[MAX_GENTITIES];		/* the entities that are listed */
	int			numLooping;
	int			listener;
	vec3_t		listenerOrigin;
	vec3_t		listenerAxis[3];
	float		stepL, stepR;				/* what voices left since the last frame */
	int			owed;						/* output frames, in 1/fps */
	uint64_t	clock;						/* output frames so far */
#ifdef WOLF
	sndFade_t	fade;						/* of all the sound */
#endif
} s_state;

static struct {
	uint64_t	clock;						/* where s_state's was after what was last heard */
	float		l, r;						/* what the voices were at then */
	float		limit;
	uint32_t	dither[4];
} s_heard = { 0, 0.0f, 0.0f, 1.0f, { 0x9E3779B9u, 0x7F4A7C15u, 0xF39CC060u, 0x5CEDC834u } };

int					s_outputRate = 48000;
static qboolean		s_started;
static qboolean		s_disabled;		/* until the next S_BeginRegistration */
static float		s_stepDecay, s_limitRise;

static sfx_t		s_knownSfx[MAX_SFX];
static int			s_numSfx;
static sfx_t		*s_sfxHash[SFX_HASH];
static int			s_registration;

#define SND_WALKS		8
static sndkWalk_t	s_walks[SND_WALKS];
static int			s_numWalks;

static cvar_t		*s_volume;
static cvar_t		*s_musicVolume;
static cvar_t		*s_doppler;

SS_REGIONS( SS_Sound ) {
	SS_VAR( s_state );
}

/*
=============================================================================

sounds

=============================================================================
*/

static sfx_t *S_FindName( const char *name )
{
	unsigned	hash = 0;
	sfx_t		*sfx;
	int			i;

	if ( !name || !name[0] ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: Sound name is empty\n" );
		return NULL;
	}
	if ( strlen( name ) >= MAX_QPATH ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: Sound name is too long: %s\n", name );
		return NULL;
	}
	if ( name[0] == '*' ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: Tried to load player sound directly: %s\n", name );
		return NULL;
	}

	/* without the extension */
	for ( i = 0; name[i] && name[i] != '.'; i++ ) {
		const int letter = tolower( (byte)name[i] );
		hash += ( letter == '\\' ? '/' : letter ) * ( i + 119 );
	}
	hash %= SFX_HASH;

	for ( sfx = s_sfxHash[hash]; sfx; sfx = sfx->next )
		if ( !Q_stricmp( sfx->name, name ) )
			return sfx;

	if ( s_numSfx == MAX_SFX )
		Com_Error( ERR_FATAL, "S_FindName: out of sfx_t" );
	sfx = &s_knownSfx[s_numSfx++];
	Com_Memset( sfx, 0, sizeof( *sfx ) );
	strcpy( sfx->name, name );
	sfx->next = s_sfxHash[hash];
	s_sfxHash[hash] = sfx;
	return sfx;
}

/* The samples of a sound to be played: they are there, but for a handle from
 * before the last registrations. */
static qboolean S_Have( sfx_t *sfx )
{
	if ( !sfx->pcm && !sfx->missing )
		sfx->missing = !S_LoadSound( sfx );
	return !sfx->missing;
}

static sfx_t *S_ByHandle( sfxHandle_t handle, const char *caller )
{
	if ( handle < 0 || handle >= s_numSfx ) {
		Com_Printf( S_COLOR_YELLOW "%s: handle %i out of range\n", caller, handle );
		return NULL;
	}
	return S_Have( &s_knownSfx[handle] ) ? &s_knownSfx[handle] : NULL;
}

sfxHandle_t S_RegisterSound( const char *name, qboolean compressed )
{
	sfx_t *sfx;

	if ( !s_started )
		return 0;
	sfx = S_FindName( name );
	if ( !sfx )
		return 0;

	sfx->registration = s_registration;
	if ( !sfx->pcm && !sfx->missing && !S_Have( sfx ) )
		Com_Printf( S_COLOR_YELLOW "WARNING: could not find %s - using default\n", name );
	return sfx->missing ? 0 : sfx - s_knownSfx;
}

void S_BeginRegistration( void )
{
	int i;

	if ( !s_started )
		return;
	s_disabled = qfalse;		/* we can play again */

	/* Nothing plays now. Sounds that the last map did not ask for either go
	 * when there are that many. */
	if ( s_pcmBytes > SFX_BUDGET )
		for ( i = 1; i < s_numSfx; i++ )
			if ( s_knownSfx[i].registration != s_registration ) {
				S_PcmFree( s_knownSfx[i].pcm );
				s_knownSfx[i].pcm = NULL;
			}
	s_registration++;
	for ( i = 0; i < s_numSfx; i++ )
		s_knownSfx[i].missing = qfalse;

	/* what is played for one that is missing */
	S_RegisterSound( com_stef ? "sound/null.wav" : "sound/feedback/hit.wav", qfalse );
}

/*
=============================================================================

one voice

=============================================================================
*/

/* A sound's frame, also where that is before its start or past its end: a
 * loop goes round, any other stays as it is there. */
static const short *S_FrameAt( const sfx_t *sfx, int at, qboolean loop )
{
	if ( at < 0 )
		at = loop ? sfx->frames - 1 - ( -1 - at ) % sfx->frames : 0;
	else if ( at >= sfx->frames )
		at = loop ? at % sfx->frames : sfx->frames - 1;
	return sfx->pcm + at * sfx->channels;
}

static void S_ValueAt( const sfx_t *sfx, uint64_t where, qboolean loop, float *l, float *r )
{
	const int	at = (int)( where >> 32 );
	const float	t = SNDK_FRAC( (uint32_t)where );
	const short	*a = S_FrameAt( sfx, at - 1, loop ), *b = S_FrameAt( sfx, at, loop );
	const short	*c = S_FrameAt( sfx, at + 1, loop ), *d = S_FrameAt( sfx, at + 2, loop );

	*l = sndk_cubic( a[0], b[0], c[0], d[0], t ) * ( 1.0f / 32768.0f );
	*r = sfx->channels == 1 ? *l
		: sndk_cubic( a[1], b[1], c[1], d[1], t ) * ( 1.0f / 32768.0f );
}

/* The tables for the rates that the sounds of a game come in, few as they are.
 * NULL where there is none. */
static const sndkWalk_t *S_Walk( int rate )
{
	size_t	size;
	int		i;

	for ( i = 0; i < s_numWalks; i++ )
		if ( s_walks[i].rate == rate )
			return s_walks[i].weights ? &s_walks[i] : NULL;
	if ( i == SND_WALKS )
		return NULL;
	size = sndk_walk_size( rate, s_outputRate );
	if ( size ) {
		void *memory = malloc( size );

		if ( memory )
			sndk_walk_set( &s_walks[i], memory, rate, s_outputRate );
	}
	s_walks[i].rate = rate;
	s_numWalks++;
	return s_walks[i].weights ? &s_walks[i] : NULL;
}

static uint64_t S_VoiceStep( const sndVoice_t *v, const sfx_t *sfx )
{
	return v->pitch == 1.0f ? sfx->step : (uint64_t)( (double)sfx->step * v->pitch );
}

/* Takes up a step at out[0]; what of it is left after so many frames, all of
 * it with none, is for the next to begin with. */
void S_AddStep( float *out, int frames, float l, float r )
{
	int i;

	for ( i = 0; i < frames; i++ ) {
		if ( l < STEP_FLOOR && l > -STEP_FLOOR && r < STEP_FLOOR && r > -STEP_FLOOR )
			return;
		out[i * 2] += l;
		out[i * 2 + 1] += r;
		l *= s_stepDecay;
		r *= s_stepDecay;
	}
	s_state.stepL += l;
	s_state.stepR += r;
}

/* What it put out last is taken up from out[0] on. */
static void S_VoiceOver( const sndVoice_t *v, const sfx_t *sfx, qboolean loop, uint64_t step,
	float *out, int frames, float gainL, float gainR )
{
	uint64_t	last = v->at;
	float		l, r;

	if ( last < step )
		last += loop ? (uint64_t)sfx->frames << 32 : step;
	S_ValueAt( sfx, last - step, loop, &l, &r );
	S_AddStep( out, frames, l * gainL, r * gainR );
}

/* It is over at once, between two frames. */
static void S_FreeVoice( sndVoice_t *v, qboolean loop )
{
	if ( v->sfx >= 0 && !v->fresh ) {
		const sfx_t *sfx = &s_knownSfx[v->sfx];

		if ( sfx->pcm )
			S_VoiceOver( v, sfx, loop, S_VoiceStep( v, sfx ), NULL, 0, v->gainL, v->gainR );
	}
	v->sfx = -1;
}

/* Moves it on unheard; qfalse when it ended. */
static qboolean S_SkipVoice( sndVoice_t *v, const sfx_t *sfx, qboolean loop, int frames )
{
	const uint64_t end = (uint64_t)sfx->frames << 32;

	v->at += S_VoiceStep( v, sfx ) * frames;
	v->fresh = qfalse;
	if ( v->at >= end ) {
		if ( !loop )
			return qfalse;
		v->at %= end;
	}
	return qtrue;
}

/* Mixes it into out, its volume going from where it is to gainL and gainR;
 * qfalse when it ended. */
static qboolean S_MixVoice( sndVoice_t *v, const sfx_t *sfx, qboolean loop, float *out,
	int frames, float gainL, float gainR )
{
	const float		unit = 1.0f / 32768.0f;
	const uint64_t	step = S_VoiceStep( v, sfx );
	const uint64_t	end = (uint64_t)sfx->frames << 32;
	/* from the second frame up to here, all four that it takes are there */
	const uint64_t	inner = sfx->frames > 2 ? (uint64_t)( sfx->frames - 2 ) << 32 : 0;
	const sndkWalk_t	*walk = v->pitch == 1.0f && sfx->channels == 1 && step != (uint64_t)1 << 32 ? S_Walk( sfx->rate ) : NULL;
	sndkGain_t		g;

	if ( v->at < end )
		sndk_fetch( sfx->pcm + (size_t)( v->at >> 32 ) * sfx->channels,
			(size_t)( ( ( end - v->at < step * frames ? end - v->at : step * frames ) >> 32 ) + 4 ) * sfx->channels * sizeof( short ) );

	if ( v->fresh ) {
		v->fresh = qfalse;
		if ( loop ) {
			/* it was going round before it was heard: it fades in */
			v->gainL = v->gainR = 0.0f;
		} else {
			/* an attack stays an attack, but for the step of a first
			 * sample that is not silence */
			float l, r;

			v->gainL = gainL;
			v->gainR = gainR;
			S_ValueAt( sfx, v->at, loop, &l, &r );
			S_AddStep( out, frames, -l * gainL, -r * gainR );
		}
	}
	g.l = v->gainL * unit;
	g.r = v->gainR * unit;
	g.dl = ( gainL - v->gainL ) * unit / frames;
	g.dr = ( gainR - v->gainR ) * unit / frames;

	while ( frames > 0 ) {
		int n = 1;

		if ( step >= (uint64_t)2 << 32 ) {
			/* Doppler at more than twice the speed: the mean of all that
			 * goes by, or the most of it would come out as noise. */
			const int	passed = (int)( ( ( v->at & 0xFFFFFFFFu ) + step ) >> 32 );
			const int	at = (int)( v->at >> 32 );
			float		l = 0.0f, r = 0.0f;
			int			i;

			for ( i = 0; i < passed; i++ ) {
				const short *p = S_FrameAt( sfx, at + i, loop );
				l += p[0];
				r += p[sfx->channels - 1];
			}
			out[0] += l / passed * g.l;
			out[1] += r / passed * g.r;
			g.l += g.dl;
			g.r += g.dr;
			v->at += step;
		} else if ( v->at >= (uint64_t)1 << 32 && v->at < inner ) {
			const uint64_t	fit = ( inner - v->at + step - 1 ) / step;
			uint32_t		at = (uint32_t)( v->at >> 32 ), frac = (uint32_t)v->at;

			n = fit > (uint64_t)frames ? frames : (int)fit;
			if ( sfx->channels == 2 ) {
				sndk_stereo( sfx->pcm, &at, &frac, (uint32_t)( step >> 32 ), (uint32_t)step, out, n, &g );
			} else if ( step == (uint64_t)1 << 32 && !frac ) {
				sndk_mono_direct( sfx->pcm + at, out, n, &g );
				at += n;
			} else if ( walk && v->at + ( (uint64_t)2 << 32 ) < inner ) {
				/* (two samples short of it: the table is exact, the
				 * step not quite, and may be the one behind) */
				const uint64_t	most = ( inner - v->at - ( (uint64_t)1 << 32 ) - 1 ) / step;
				int				next, row = sndk_walk_row( walk, frac, &next );

				if ( (uint64_t)n > most )
					n = (int)most;
				sndk_mono_walk( sfx->pcm + at + next, walk, row, out, n, &g );
				v->at += step * n;
				at = (uint32_t)( v->at >> 32 );
				frac = (uint32_t)v->at;
			} else {
				sndk_mono( sfx->pcm, &at, &frac, (uint32_t)( step >> 32 ), (uint32_t)step, out, n, &g );
			}
			v->at = (uint64_t)at << 32 | frac;
		} else {
			float l, r;

			S_ValueAt( sfx, v->at, loop, &l, &r );
			out[0] += l * 32768.0f * g.l;
			out[1] += r * 32768.0f * g.r;
			g.l += g.dl;
			g.r += g.dr;
			v->at += step;
		}
		out += n * 2;
		frames -= n;

		if ( v->at >= end ) {
			if ( !loop ) {
				S_VoiceOver( v, sfx, loop, step, out, frames, g.l * 32768.0f, g.r * 32768.0f );
				return qfalse;
			}
			v->at %= end;
		}
	}
	v->gainL = gainL;
	v->gainR = gainR;
	return qtrue;
}

/*
=============================================================================

starting sounds

=============================================================================
*/

#ifdef WOLF
#define SOUND_RANGE		1250	/* SOUND_ATTENUATE, and SOUND_FULLVOLUME is 0.064 of it */

void S_FadeStart( sndFade_t *fade, float to, int time )
{
	const int frames = (int)( (int64_t)time * s_outputRate / 1000 );

	/* A frame that is run again, as in run-ahead, asks again. */
	if ( fade->asked == Com_Milliseconds() && fade->to == to )
		return;
	fade->asked = Com_Milliseconds();
	fade->to = to;
	fade->left = frames > 0 ? frames : 0;
	if ( !fade->left )
		fade->now = to;
}

float S_FadeRun( sndFade_t *fade, int frames )
{
	if ( fade->left <= frames ) {
		fade->left = 0;
		fade->now = fade->to;
	} else {
		fade->now += ( fade->to - fade->now ) * frames / fade->left;
		fade->left -= frames;
	}
	return fade->now;
}

void S_FadeAllSounds( float volume, int time )
{
	S_FadeStart( &s_state.fade, volume > 0.0f ? volume < 1.0f ? volume : 1.0f : 0.0f, time );
}

static void S_SpatializeRange( const vec3_t origin, float volume, int range, float *left, float *right );

static void S_Spatialize( const vec3_t origin, float volume, float *left, float *right )
{
	S_SpatializeRange( origin, volume, SOUND_RANGE, left, right );
}

static void S_SpatializeRange( const vec3_t origin, float volume, int range, float *left, float *right )
#undef SOUND_FULLVOLUME
#undef SOUND_ATTENUATE
#define SOUND_FULLVOLUME	( range * 0.064f )
#define SOUND_ATTENUATE		( 1.0f / range )
#else
/* How loud something there is on each side, of what it would be close by */
static void S_Spatialize( const vec3_t origin, float volume, float *left, float *right )
#endif
{
	vec3_t	source, dir;
	float	dist, scale;

	VectorSubtract( origin, s_state.listenerOrigin, source );
	dist = VectorNormalize( source ) - SOUND_FULLVOLUME;
	if ( dist < 0 )
		dist = 0;			/* close enough to be at full volume */
	scale = 1.0f - dist * SOUND_ATTENUATE;
	if ( !( scale > 0.0f ) ) {
		*left = *right = 0.0f;
		return;
	}

	VectorRotate( source, s_state.listenerAxis, dir );
	*right = volume * scale * 0.5f * ( 1.0f - dir[1] );
	*left = volume * scale * 0.5f * ( 1.0f + dir[1] );
	if ( *right < 0.0f )
		*right = 0.0f;
	if ( *left < 0.0f )
		*left = 0.0f;
}

/* The listener's own sounds are at full volume, unless they are watched from
 * outside: that is told by where the listener is, as nothing else tells the
 * sound system. */
static qboolean S_HearingThroughEntity( int entityNum, const vec3_t origin )
{
	return entityNum == s_state.listener
		&& DistanceSquared( origin ? origin : s_state.entities[entityNum].origin,
			s_state.listenerOrigin ) <= THIRD_PERSON_THRESHOLD_SQ;
}

/* The oldest of the voices that may be cut off for a new one: of the same
 * entity, of any but the listener's own, or, when all are the listener's, of
 * those. */
static sndVoice_t *S_OldestVoice( int entityNum, int time )
{
	sndVoice_t	*v, *oldest = NULL;
	int			pass;

	for ( pass = 0; pass < 3 && !oldest; pass++ ) {
		if ( pass == 2 && s_state.voices[0].entnum != s_state.listener )
			break;
		for ( v = s_state.voices; v < s_state.voices + s_state.numVoices; v++ ) {
			if ( v->allocTime >= ( oldest ? oldest->allocTime : time ) )
				continue;
			if ( pass < 2 && ( v->entnum == s_state.listener || v->entchannel == CHAN_ANNOUNCER ) )
				continue;
			if ( pass == 0 && v->entnum != entityNum )
				continue;
			oldest = v;
		}
	}
	return oldest;
}

#ifdef WOLF
/* What a new sound with those flags cuts off on its channel */
static void S_CutChannel( int entityNum, int entchannel, sfxHandle_t handle, int flags )
{
	sndVoice_t *v;

	for ( v = s_state.voices; v < s_state.voices + s_state.numVoices; v++ ) {
		if ( v->sfx < 0 || v->entnum != entityNum || v->entchannel != entchannel )
			continue;
		if ( !( flags & SND_CUTOFF_ALL ) ) {
			if ( v->flags & SND_NOCUT )
				continue;
			/* a voice is for one thing at a time, and the same sound starts over */
			if ( !( entityNum < MAX_CLIENTS && entchannel != CHAN_AUTO && entchannel != CHAN_WEAPON )
				&& !( v->flags & SND_OKTOCUT )
				&& !( ( flags & SND_CUTOFF ) && ( v->flags & SND_REQUESTCUT ) )
				&& !( entchannel != CHAN_AUTO && v->sfx == handle ) )
				continue;
		}
		S_FreeVoice( v, qfalse );
	}
}

int S_GetVoiceAmplitude( int entityNum )
{
	const sndVoice_t *v;

	for ( v = s_state.voices; v < s_state.voices + s_state.numVoices; v++ ) {
		const sfx_t	*sfx = &s_knownSfx[v->sfx < 0 ? 0 : v->sfx];
		int			sum = 0, i, at;

		if ( v->sfx < 0 || v->entnum != entityNum || v->entchannel != CHAN_VOICE || !sfx->pcm )
			continue;
		/* a quarter of a second on: the face takes that long to get there */
		at = (int)( v->at >> 32 ) + (int)( ( sfx->step * ( s_outputRate / 4 ) ) >> 32 );
		if ( at + 100 > sfx->frames )
			continue;
		for ( i = 0; i < 100; i++ ) {
			const int data = sfx->pcm[( at + i ) * sfx->channels];

			if ( data > 5000 || data < -5000 )
				sum += data;
		}
		sum = ( sum < 0 ? -sum : sum ) / 200;
		return sum < 25 ? 0 : sum > 255 ? 510 : sum * 2;
	}
	return 0;
}

static void S_StartFlags( const vec3_t origin, int entityNum, int entchannel, sfxHandle_t handle,
	qboolean local, int flags )
#define S_Start( origin, entityNum, entchannel, handle, local ) \
	S_StartFlags( origin, entityNum, entchannel, handle, local, 0 )
#else
static void S_Start( const vec3_t origin, int entityNum, int entchannel, sfxHandle_t handle, qboolean local )
#endif
{
	const int	time = Com_Milliseconds();
	sndVoice_t	*v, *use = NULL;
	sfx_t		*sfx;
	int			playing = 0;

	if ( !s_started || s_disabled )
		return;
	if ( !origin && ( entityNum < 0 || entityNum >= MAX_GENTITIES ) )
		Com_Error( ERR_DROP, "S_StartSound: bad entitynum %i", entityNum );
#ifdef WOLF
	if ( !handle && entchannel == CHAN_WEAPON )
		S_CutChannel( entityNum, entchannel, handle, flags );	/* nothing takes its place */
#endif
	sfx = S_ByHandle( handle, "S_StartSound" );
	if ( !sfx )
		return;

	for ( v = s_state.voices; v < s_state.voices + s_state.numVoices; v++ ) {
		if ( v->sfx < 0 ) {
			if ( !use )
				use = v;
			continue;
		}
		if ( v->sfx != handle || v->entnum != entityNum )
			continue;
		if ( (unsigned)( time - v->allocTime ) < 50 )
			return;			/* double sound start */
		if ( com_stef ) {
			/* its long firing sounds start over, they do not pile up */
			S_FreeVoice( v, qfalse );
			if ( !use )
				use = v;
			continue;
		}
		playing++;
	}
	if ( playing > ( entityNum == s_state.listener ? 8 : 4 ) )
		return;

#ifdef WOLF
	S_CutChannel( entityNum, entchannel, handle, flags );
	for ( v = s_state.voices; !use && v < s_state.voices + s_state.numVoices; v++ )
		if ( v->sfx < 0 )
			use = v;
#endif
	if ( !use && s_state.numVoices < SND_VOICES )
		use = &s_state.voices[s_state.numVoices++];
	if ( !use ) {
		use = S_OldestVoice( entityNum, time );
		if ( !use ) {
			Com_DPrintf( "dropping sound\n" );
			return;
		}
		S_FreeVoice( use, qfalse );
	}

	Com_Memset( use, 0, sizeof( *use ) );
	use->sfx = handle;
	use->entnum = entityNum;
	use->entchannel = entchannel;
	use->allocTime = time;
	if ( origin ) {
		VectorCopy( origin, use->origin );
		use->fixedOrigin = qtrue;
	}
	use->fullVolume = local || S_HearingThroughEntity( entityNum, origin );
	use->fresh = qtrue;
	use->volumeL = use->volumeR = 127.0f;	/* until the next S_Respatialize */
	use->pitch = 1.0f;
#ifdef WOLF
	use->flags = flags;
#endif
}

void S_StartSound( const vec3_t origin, int entityNum, int entchannel, sfxHandle_t sfx )
{
	S_Start( origin, entityNum, entchannel, sfx, qfalse );
}

#ifdef WOLF
void S_StartSoundEx( const vec3_t origin, int entityNum, int entchannel, sfxHandle_t sfx, int flags )
{
	if ( clc.state == CA_ACTIVE || clc.state == CA_DISCONNECTED )
		S_StartFlags( origin, entityNum, entchannel, sfx, qfalse, flags );
}

#endif
void S_StartLocalSound( sfxHandle_t sfx, int channelNum )
{
	S_Start( NULL, s_state.listener, channelNum, sfx, qtrue );
}

/*
=============================================================================

looping sounds, which are added again each frame

=============================================================================
*/

void S_StopLoopingSound( int entityNum )
{
	if ( entityNum >= 0 && entityNum < MAX_GENTITIES )
		s_state.entities[entityNum].active = s_state.entities[entityNum].kill = 0;
}

void S_ClearLoopingSounds( qboolean killall )
{
	int i, kept = 0;

	for ( i = 0; i < s_state.numLooping; i++ ) {
		sndEntity_t *ent = &s_state.entities[s_state.looping[i]];

		if ( killall || ent->kill )
			ent->active = ent->kill = 0;
		if ( ent->active )
			s_state.looping[kept++] = s_state.looping[i];
		else
			ent->listed = 0;
	}
	for ( i = kept; i < s_state.numLooping; i++ )
		s_state.looping[i] = 0;
	s_state.numLooping = kept;
}

static sndEntity_t *S_AddLoop( int entityNum, const vec3_t origin, sfxHandle_t handle, qboolean kill )
{
	sndEntity_t *ent;

	if ( !s_started || s_disabled || entityNum < 0 || entityNum >= MAX_GENTITIES
		|| !S_ByHandle( handle, "S_AddLoopingSound" ) )
		return NULL;

	ent = &s_state.entities[entityNum];
	VectorCopy( origin, ent->origin );
	ent->sfx = handle;
	ent->pitch = 1.0f;
	ent->active = 1;
	ent->kill = kill;
#ifdef WOLF
	ent->volume = 255;
	ent->range = SOUND_RANGE;
#endif
	if ( !ent->listed ) {
		ent->listed = 1;
		s_state.looping[s_state.numLooping++] = entityNum;
	}
	return ent;
}

#ifdef WOLF
void S_AddLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, int range, sfxHandle_t sfx, int volume )
{
	sndEntity_t *ent = volume > 0 && clc.state == CA_ACTIVE ? S_AddLoop( entityNum, origin, sfx, qtrue ) : NULL;

	if ( ent ) {
		ent->volume = volume < 255 ? volume : 255;
		if ( range > 0 )
			ent->range = range;
	}
#else
void S_AddLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, sfxHandle_t sfx )
{
	sndEntity_t *ent = S_AddLoop( entityNum, origin, sfx, qtrue );
#endif

	/* one that comes by close and fast sounds higher */
	if ( ent && s_doppler->integer && VectorLengthSquared( velocity ) > 0.0f ) {
		const float	*ears = s_state.entities[s_state.listener].origin;
		vec3_t		next;
		float		scale;

		VectorAdd( origin, velocity, next );
		scale = DistanceSquared( ears, next ) / ( DistanceSquared( ears, origin ) * 100.0f );
		if ( scale > MAX_DOPPLER_SCALE )
			scale = MAX_DOPPLER_SCALE;
		if ( scale > 1.0f )
			ent->pitch = scale;
	}
}

#ifdef WOLF
void S_AddRealLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, int range, sfxHandle_t sfx )
{
	sndEntity_t *ent = S_AddLoop( entityNum, origin, sfx, qfalse );

	if ( ent && range > 0 )
		ent->range = range;
#else
void S_AddRealLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, sfxHandle_t sfx )
{
	S_AddLoop( entityNum, origin, sfx, qfalse );
#endif
}

/* All that loop the same sound are one voice, as loud as they are together;
 * one with doppler has its own. A voice stays from frame to frame, and fades
 * when nobody wants it any more. */
static void S_AddLoops( void )
{
	static int	frame;
	struct {
		int		sfx, entnum;
		float	l, r, pitch;
	} wanted[SND_LOOPS];
	int			numWanted = 0, i, k;
	sndVoice_t	*v;

	frame++;
	for ( i = 0; i < s_state.numLooping; i++ ) {
		const sndEntity_t	*ent = &s_state.entities[s_state.looping[i]];
		sfx_t				*sfx = &s_knownSfx[ent->sfx];
		const qboolean		shared = ent->pitch == 1.0f;
		float				l, r;

		if ( !ent->active )
			continue;
#ifdef WOLF
		S_SpatializeRange( ent->origin, 90.0f * ent->volume / 256.0f, ent->range, &l, &r );
#else
		S_Spatialize( ent->origin, ent->kill ? 127.0f : 90.0f, &l, &r );	/* 3d or a sphere */
#endif
		if ( l < SOUND_INAUDIBLE && r < SOUND_INAUDIBLE )
			continue;
		if ( shared && sfx->loopFrame == frame ) {
			wanted[sfx->loopWanted].l += l;
			wanted[sfx->loopWanted].r += r;
			continue;
		}
		if ( numWanted == SND_LOOPS )
			continue;
		if ( shared ) {
			sfx->loopFrame = frame;
			sfx->loopWanted = numWanted;
		}
		wanted[numWanted].sfx = ent->sfx;
		wanted[numWanted].entnum = shared ? -1 : s_state.looping[i];
		wanted[numWanted].l = l;
		wanted[numWanted].r = r;
		wanted[numWanted].pitch = ent->pitch;
		numWanted++;
	}

	/* to the voices that are there already */
	for ( v = s_state.loops; v < s_state.loops + s_state.numLoops; v++ ) {
		if ( v->sfx < 0 )
			continue;
		v->volumeL = v->volumeR = 0.0f;
		for ( i = 0; i < numWanted; i++ )
			if ( wanted[i].sfx == v->sfx && wanted[i].entnum == v->entnum ) {
				v->volumeL = wanted[i].l > 255.0f ? 255.0f : wanted[i].l;
				v->volumeR = wanted[i].r > 255.0f ? 255.0f : wanted[i].r;
				v->pitch = wanted[i].pitch;
				wanted[i].sfx = -1;
				break;
			}
	}

	/* and new ones for the rest */
	for ( i = 0; i < numWanted; i++ ) {
		const sfx_t	*sfx;
		int			from = -1;

		if ( wanted[i].sfx < 0 )
			continue;
		for ( k = 0, v = NULL; k < s_state.numLoops; k++ ) {
			if ( s_state.loops[k].sfx < 0 ) {
				if ( !v )
					v = &s_state.loops[k];
			} else if ( s_state.loops[k].sfx == wanted[i].sfx ) {
				from = k;
			}
		}
		if ( !v && s_state.numLoops < SND_LOOPS )
			v = &s_state.loops[s_state.numLoops++];
		if ( !v )
			break;		/* the ones that fade out leave room for the next frame */
		sfx = &s_knownSfx[wanted[i].sfx];
		Com_Memset( v, 0, sizeof( *v ) );
		v->sfx = wanted[i].sfx;
		v->entnum = wanted[i].entnum;
		v->fresh = qtrue;
		v->volumeL = wanted[i].l > 255.0f ? 255.0f : wanted[i].l;
		v->volumeR = wanted[i].r > 255.0f ? 255.0f : wanted[i].r;
		v->pitch = wanted[i].pitch;
		/* where the same sound is already, or as if it had always been there */
		v->at = from >= 0 ? s_state.loops[from].at
			: sfx->step * ( s_state.clock % ( ( (uint64_t)sfx->frames << 32 ) / sfx->step + 1 ) )
				% ( (uint64_t)sfx->frames << 32 );
	}
}

/*
=============================================================================

listener

=============================================================================
*/

void S_UpdateEntityPosition( int entityNum, const vec3_t origin )
{
	if ( entityNum < 0 || entityNum >= MAX_GENTITIES )
		Com_Error( ERR_DROP, "S_UpdateEntityPosition: bad entitynum %i", entityNum );
	VectorCopy( origin, s_state.entities[entityNum].origin );
}

void S_Respatialize( int entityNum, const vec3_t head, vec3_t axis[3], int inwater )
{
	sndVoice_t *v;

	if ( !s_started || s_disabled || entityNum < 0 || entityNum >= MAX_GENTITIES )
		return;

	s_state.listener = entityNum;
	VectorCopy( head, s_state.listenerOrigin );
	AxisCopy( axis, s_state.listenerAxis );

	for ( v = s_state.voices; v < s_state.voices + s_state.numVoices; v++ ) {
		if ( v->sfx < 0 )
			continue;
		if ( v->fullVolume )
			v->volumeL = v->volumeR = 127.0f;
		else
			S_Spatialize( v->fixedOrigin ? v->origin : s_state.entities[v->entnum].origin,
				127.0f, &v->volumeL, &v->volumeR );
	}
	S_AddLoops();
}

/*
=============================================================================

the mix

=============================================================================
*/

/* Where the sum would pass full scale, all of it is turned down, at once and
 * back over a while: what is loud keeps its shape. Nothing is touched while
 * nothing is that loud. */
static void S_Limit( float *out, int frames, float peak )
{
	float	g = s_heard.limit;
	int		i;

	if ( peak <= LIMIT_CEILING && g >= 1.0f )
		return;
	for ( i = 0; i < frames; i++ ) {
		const float	l = out[i * 2] < 0.0f ? -out[i * 2] : out[i * 2];
		const float	r = out[i * 2 + 1] < 0.0f ? -out[i * 2 + 1] : out[i * 2 + 1];
		const float	loud = l > r ? l : r;

		if ( loud * g > LIMIT_CEILING )
			g = LIMIT_CEILING / loud;
		out[i * 2] *= g;
		out[i * 2 + 1] *= g;
		g += ( 1.0f - g ) * s_limitRise;
	}
	s_heard.limit = g > 0.9999f ? 1.0f : g;
}

static float S_CvarVolume( const cvar_t *cv )
{
	return cv->value > 0.0f ? ( cv->value < 4.0f ? cv->value : 4.0f ) : 0.0f;	/* (or no number) */
}

/* Returns how many there are up to the last that goes on. */
static int S_MixVoices( sndVoice_t *voices, int count, qboolean loop, float *out, int frames, float volume )
{
	int			i, used = 0;

	for ( i = 0; i < count; i++ ) {
		sndVoice_t	*v = &voices[i];
		const sfx_t	*sfx;
		float		gainL, gainR;
		qboolean	on;

		if ( v->sfx < 0 )
			continue;
		sfx = &s_knownSfx[v->sfx];
		if ( !sfx->pcm ) {
			v->sfx = -1;
			continue;
		}
		if ( v->volumeL < SOUND_INAUDIBLE && v->volumeR < SOUND_INAUDIBLE )
			gainL = gainR = 0.0f;
		else {
			gainL = v->volumeL * volume;
			gainR = v->volumeR * volume;
		}

		if ( out && ( gainL > 0.0f || gainR > 0.0f || ( !v->fresh && ( v->gainL > 0.0f || v->gainR > 0.0f ) ) ) )
			on = S_MixVoice( v, sfx, loop, out, frames, gainL, gainR );
		else
			on = S_SkipVoice( v, sfx, loop, frames );
		v->gainL = gainL;
		v->gainR = gainR;
		if ( !on || ( loop && v->volumeL == 0.0f && v->volumeR == 0.0f ) )
			v->sfx = -1;
		else
			used = i + 1;
	}
	return used;
}

int S_Render( float *out, short *out16, int room, int fps )
{
	const uint64_t	clock = s_state.clock;
	float			volume, peak, l, r;
	int				frames;

	/* the fraction of a frame that this leaves is for the next one */
	s_state.owed += s_outputRate;
	frames = s_state.owed / fps;
	s_state.owed %= fps;
	if ( frames > room )
		frames = room;
	if ( frames <= 0 )
		return 0;

	if ( out )
		Com_Memset( out, 0, frames * 2 * sizeof( float ) );
	if ( !s_started ) {
		if ( out && out16 )
			Com_Memset( out16, 0, frames * 2 * sizeof( short ) );
		return frames;
	}

	volume = S_CvarVolume( s_volume );
#ifdef WOLF
	volume *= S_FadeRun( &s_state.fade, frames );
#endif
	s_state.clock += frames;
	l = s_state.stepL;
	r = s_state.stepR;
	s_state.stepL = s_state.stepR = 0.0f;
	if ( !out ) {
		/* what voices left dies away unheard */
		const float decay = (float)pow( s_stepDecay, frames );

		s_state.stepL = l * decay;
		s_state.stepR = r * decay;
		s_state.numVoices = S_MixVoices( s_state.voices, s_state.numVoices, qfalse, NULL, frames, volume / 256.0f );
		s_state.numLoops = S_MixVoices( s_state.loops, s_state.numLoops, qtrue, NULL, frames, volume / 256.0f );
		return frames;
	}

	S_AddStep( out, frames, l, r );
	s_state.numVoices = S_MixVoices( s_state.voices, s_state.numVoices, qfalse, out, frames, volume / 256.0f );
	s_state.numLoops = S_MixVoices( s_state.loops, s_state.numLoops, qtrue, out, frames, volume / 256.0f );
	/* another time than follows what was heard: a savestate */
	if ( clock != s_heard.clock )
		S_AddStep( out, frames, s_heard.l - out[0], s_heard.r - out[1] );
	s_heard.clock = s_state.clock;
	s_heard.l = out[frames * 2 - 2];
	s_heard.r = out[frames * 2 - 1];

	S_StreamMix( out, frames, S_CvarVolume( s_musicVolume ) * volume, volume );

	peak = sndk_peak( out, frames * 2 );
	S_Limit( out, frames, peak );
	if ( out16 ) {
		/* silence stays silence */
		if ( peak == 0.0f )
			Com_Memset( out16, 0, frames * 2 * sizeof( short ) );
		else
			sndk_to_s16( out, out16, frames * 2, s_heard.dither );
	}
	return frames;
}

/*
=============================================================================

on and off

=============================================================================
*/

/* All but the music */
void S_StopSounds( void )
{
	int i;

	if ( !s_started )
		return;
	S_RawReset();
	S_ClearLoopingSounds( qtrue );
	for ( i = 0; i < SND_VOICES; i++ )
		S_FreeVoice( &s_state.voices[i], qfalse );
	for ( i = 0; i < SND_LOOPS; i++ )
		S_FreeVoice( &s_state.loops[i], qtrue );
}

void S_StopAllSounds( void )
{
	S_StopSounds();
	S_StopBackgroundTrack();
}

/* Until the next S_BeginRegistration */
void S_DisableSounds( void )
{
	S_StopAllSounds();
	s_disabled = qtrue;
}

static void S_Play_f( void )
{
	int i;

	if ( Cmd_Argc() < 2 ) {
		Com_Printf( "Usage: play <sound filename> [sound filename] [sound filename] ...\n" );
		return;
	}
	for ( i = 1; i < Cmd_Argc(); i++ ) {
		const sfxHandle_t sfx = S_RegisterSound( Cmd_Argv( i ), qfalse );

		if ( sfx )
			S_StartLocalSound( sfx, CHAN_LOCAL_SOUND );
	}
}

static void S_Music_f( void )
{
	char intro[MAX_QPATH];

	if ( Cmd_Argc() != 2 && Cmd_Argc() != 3 ) {
		Com_Printf( "Usage: music <musicfile> [loopfile]\n" );
		return;
	}
	Q_strncpyz( intro, Cmd_Argv( 1 ), sizeof( intro ) );
	S_StartBackgroundTrack( intro, Cmd_Argv( 2 ) );
}

static void S_SoundInfo_f( void )
{
	int i, voices = 0, loops = 0;

	for ( i = 0; i < SND_VOICES; i++ )
		voices += s_state.voices[i].sfx >= 0;
	for ( i = 0; i < SND_LOOPS; i++ )
		loops += s_state.loops[i].sfx >= 0;
	Com_Printf( "Output: %i Hz stereo\n", s_outputRate );
	Com_Printf( "Playing: %i sounds, %i loops\n", voices, loops );
	Com_Printf( "Loaded: %i sounds, %i KB\n", s_numSfx, s_pcmBytes / 1024 );
	S_StreamInfo();
}

static void S_SoundList_f( void )
{
	int i;

	for ( i = 0; i < s_numSfx; i++ ) {
		const sfx_t *sfx = &s_knownSfx[i];

		Com_Printf( "%7i frames %s%s : %s\n", sfx->frames, sfx->channels == 2 ? "stereo" : "mono",
			sfx->missing ? ", missing" : sfx->pcm ? "" : ", not loaded", sfx->name );
	}
}

void S_Init( void )
{
	int i;

	Com_Printf( "------ Initializing Sound ------\n" );

	s_volume = Cvar_Get( "s_volume", "0.8", CVAR_ARCHIVE );
	s_musicVolume = Cvar_Get( "s_musicvolume", "0.25", CVAR_ARCHIVE );
	s_doppler = Cvar_Get( "s_doppler", "1", CVAR_ARCHIVE );

	if ( !Cvar_Get( "s_initsound", "1", 0 )->integer ) {
		Com_Printf( "Sound disabled.\n" );
	} else {
		Cmd_AddCommand( "play", S_Play_f );
		Cmd_AddCommand( "music", S_Music_f );
		Cmd_AddCommand( "stopmusic", S_StopBackgroundTrack );
		Cmd_AddCommand( "s_list", S_SoundList_f );
		Cmd_AddCommand( "s_stop", S_StopAllSounds );
		Cmd_AddCommand( "s_info", S_SoundInfo_f );

		Com_Memset( &s_state, 0, sizeof( s_state ) );
		for ( i = 0; i < SND_VOICES; i++ )
			s_state.voices[i].sfx = -1;
		for ( i = 0; i < SND_LOOPS; i++ )
			s_state.loops[i].sfx = -1;
#ifdef WOLF
		s_state.fade.now = s_state.fade.to = 1.0f;
#endif
		s_heard.clock = 0;
		s_heard.limit = 1.0f;
		s_stepDecay = (float)exp( -1.0 / ( STEP_SECONDS * s_outputRate ) );
		s_limitRise = (float)( 1.0 - exp( -1.0 / ( LIMIT_SECONDS * s_outputRate ) ) );
		S_StreamInit();
		s_started = qtrue;
		s_disabled = qtrue;
		Com_Printf( "%i Hz stereo\n", s_outputRate );
	}

	Com_Printf( "--------------------------------\n" );
}

void S_Shutdown( void )
{
	int i;

	if ( !s_started )
		return;
	S_StopAllSounds();
	s_started = qfalse;

	for ( i = 0; i < s_numSfx; i++ )
		S_PcmFree( s_knownSfx[i].pcm );
	s_numSfx = 0;
	for ( i = 0; i < s_numWalks; i++ )
		free( s_walks[i].weights );
	Com_Memset( s_walks, 0, sizeof( s_walks ) );
	s_numWalks = 0;
	Com_Memset( s_sfxHash, 0, sizeof( s_sfxHash ) );

	Cmd_RemoveCommand( "play" );
	Cmd_RemoveCommand( "music" );
	Cmd_RemoveCommand( "stopmusic" );
	Cmd_RemoveCommand( "s_list" );
	Cmd_RemoveCommand( "s_stop" );
	Cmd_RemoveCommand( "s_info" );
}
