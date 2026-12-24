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
/* snd_public.h -- the sound system as the rest of the engine sees it */

void S_Init( void );
void S_Shutdown( void );

/* The rate sound is mixed at, set before S_Init. */
extern int	s_outputRate;

/* Mixes the sound of one video frame, 1/fps of a second, as interleaved
 * stereo into out, which has room for room frames, and from there into out16
 * where the frontend takes that. Without out nobody hears it: the sounds only
 * move on. Returns the frames that the video frame has. */
int S_Render( float *out, short *out16, int room, int fps );

/* if origin is NULL, the sound will be dynamically sourced from the entity */
void S_StartSound( const vec3_t origin, int entnum, int entchannel, sfxHandle_t sfx );
void S_StartLocalSound( sfxHandle_t sfx, int channelNum );
#ifdef WOLF
/* with SND_* for what it cuts off on its channel, and what may cut it off */
void S_StartSoundEx( const vec3_t origin, int entnum, int entchannel, sfxHandle_t sfx, int flags );
#endif

void S_StartBackgroundTrack( const char *intro, const char *loop );
void S_StopBackgroundTrack( void );
#ifdef WOLF
/* The same, coming up over so many milliseconds. Less than 0: intro is for
 * when the current track is over, -1 to play once and -2 to loop. */
void S_FadeInBackgroundTrack( const char *intro, const char *loop, int fadeTime );
/* The music, or all of the sound, to a volume of 0 to 1 over milliseconds.
 * The music is over when it got to 0. */
void S_FadeBackgroundTrack( float volume, int time );
void S_FadeAllSounds( float volume, int time );
/* how loud an entity speaks in a moment, 0 to 510 */
int S_GetVoiceAmplitude( int entityNum );
#endif

/* A cinematic's sound. It decodes its next stereo frames to where S_RawLend
 * says, NULL when there is no room for them, and tells with S_RawCommit how
 * many it did. S_RawReset before the first. */
void S_RawReset( void );
short *S_RawLend( int rate, int frames );
void S_RawCommit( int frames );

/* all sounds stop, the second with the background track */
void S_StopSounds( void );
void S_StopAllSounds( void );

/* all continuous looping sounds must be added before calling S_Respatialize */
void S_ClearLoopingSounds( qboolean killall );
#ifdef WOLF
/* range: how far it is heard, 0 for as far as any; volume of 255 */
void S_AddLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, int range, sfxHandle_t sfx, int volume );
void S_AddRealLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, int range, sfxHandle_t sfx );
#else
void S_AddLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, sfxHandle_t sfx );
void S_AddRealLoopingSound( int entityNum, const vec3_t origin, const vec3_t velocity, sfxHandle_t sfx );
#endif
void S_StopLoopingSound( int entityNum );

/* recompute the relative volumes for all running sounds
 * relative to the given entityNum / orientation */
void S_Respatialize( int entityNum, const vec3_t origin, vec3_t axis[3], int inwater );

/* let the sound system know where an entity currently is */
void S_UpdateEntityPosition( int entityNum, const vec3_t origin );

void S_DisableSounds( void );
void S_BeginRegistration( void );

/* A sound that cannot be found gives 0, and is not looked for again until the
 * next S_BeginRegistration. */
sfxHandle_t S_RegisterSound( const char *sample, qboolean compressed );
