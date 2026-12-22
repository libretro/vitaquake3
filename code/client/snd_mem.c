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

/*****************************************************************************
 * name:		snd_mem.c
 *
 * desc:		sound caching
 *
 * $Archive: /MissionPack/code/client/snd_mem.c $
 *
 *****************************************************************************/

#include "snd_local.h"
#include "snd_codec.h"


/*
===============================================================================

memory management

===============================================================================
*/

static	sndBuffer	*buffer = NULL;
static	int			bufferChunks = 0;
static	sndBuffer	*freelist = NULL;
static	int inUse = 0;
static	int totalInUse = 0;

short *sfxScratchBuffer = NULL;
sfx_t *sfxScratchPointer = NULL;
int	   sfxScratchIndex = 0;

void	SND_free(sndBuffer *v) {
	*(sndBuffer **)v = freelist;
	freelist = (sndBuffer*)v;
	inUse += sizeof(sndBuffer);
}

sndBuffer*	SND_malloc(void) {
	sndBuffer *v;
redo:
	if (freelist == NULL) {
		/* S_FreeOldestSound always frees the least-recently-used resident
		 * sound (it scans for the minimum lastTimeUsed with <=, so it makes
		 * progress even when every sound shares the current frame's timestamp
		 * under the frame-locked clock). The pool is sized so a single frame's
		 * working set always fits, so this terminates. */
		S_FreeOldestSound();
		goto redo;
	}

	inUse -= sizeof(sndBuffer);
	totalInUse += sizeof(sndBuffer);

	v = freelist;
	freelist = *(sndBuffer **)freelist;
	v->next = NULL;
	return v;
}

void SND_setup(void)
{
	sndBuffer *p, *q;
	/* Sound buffer pool, byte-derived so the size is honest regardless of
	 * sizeof(sndBuffer) (which grew when SND_CHUNK_SIZE was raised to 1024).
	 * Sounds are kept resampled to the output rate. Stock Quake 3 kept 8 MB
	 * of them at 22 kHz; at 44.1 or 48 kHz that holds less than half of what
	 * a map and a few players register, and what it pushed out was read,
	 * inflated and resampled again the first time it played, in that frame.
	 * 16 MB per 22.05 kHz holds them (a five-player bot match on an
	 * OpenArena map uses about 18 MB at 48 kHz), made here at registration,
	 * never during play. It stays a soft LRU cache: SND_malloc evicts via
	 * S_FreeOldestSound when full, and it is far larger than any single
	 * sound, so a load never deadlocks the eviction loop. The sounds are all
	 * forgotten when this runs (S_Base_BeginRegistration), so it may be made
	 * again at another size. */
	int rate = dma.speed > 0 ? dma.speed : 22050;
	int scs = (int)(((double)rate / 22050.0 * 16.0 * 1024.0 * 1024.0) / sizeof(sndBuffer));
	if (buffer != NULL && bufferChunks != scs) {
		free(buffer);
		buffer = NULL;
	}
	if (buffer == NULL) {
		buffer = malloc(scs*sizeof(sndBuffer) );
		bufferChunks = scs;
	}
	// allocate the stack based hunk allocator
	if (sfxScratchBuffer == NULL) sfxScratchBuffer = malloc(SND_CHUNK_SIZE * sizeof(short) * 4);	//Hunk_Alloc(SND_CHUNK_SIZE * sizeof(short) * 4);
	sfxScratchPointer = NULL;

	inUse = scs*sizeof(sndBuffer);
	p = buffer;
	q = p + scs;
	while (--q > p)
		*(sndBuffer **)q = q-1;
	
	*(sndBuffer **)q = NULL;
	freelist = p + scs - 1;

	Com_Printf("Sound memory manager started\n");
}

void SND_shutdown(void)
{
	//->free(sfxScratchBuffer);
	//->free(buffer);
}

/*
================
S_SfxCoefs

A sound's rate and the output's repeat their alignment after a few hundred
samples (22050 to 48000 Hz: after 320). For each of those positions between
two samples, the weights of the four samples around it, in 1/16384, that
follow the cubic through them.
================
*/
#define SFX_MAX_PHASES	2048

static short	s_sfxCoefs[SFX_MAX_PHASES][4];
static int		s_sfxCoefsIn, s_sfxCoefsOut;	// the rates they are for
static int		s_sfxPhases;					// positions between two samples
static int		s_sfxStep;						// of them from one output sample to the next

static void S_SfxCoefs( int inrate )
{
	int a = inrate, b = dma.speed, i;

	if ( s_sfxCoefsIn == inrate && s_sfxCoefsOut == dma.speed )
		return;
	s_sfxCoefsIn = inrate;
	s_sfxCoefsOut = dma.speed;

	while ( b ) {
		const int r = a % b;
		a = b;
		b = r;
	}
	s_sfxPhases = dma.speed / a;
	s_sfxStep = inrate / a;
	if ( s_sfxPhases > SFX_MAX_PHASES ) {
		// an odd rate: to the nearest position
		s_sfxStep = (int)( (double)SFX_MAX_PHASES * inrate / dma.speed + 0.5 );
		s_sfxPhases = SFX_MAX_PHASES;
		if ( s_sfxStep < 1 )
			s_sfxStep = 1;
	}

	for ( i = 0 ; i < s_sfxPhases ; i++ ) {
		const float	f = (float)i / s_sfxPhases;
		short		*c = s_sfxCoefs[i];

		c[0] = (short)( 8192.0f * f * ( f * ( 2.0f - f ) - 1.0f ) );
		c[2] = (short)( 8192.0f * f * ( f * ( 4.0f - 3.0f * f ) + 1.0f ) );
		c[3] = (short)( 8192.0f * f * f * ( f - 1.0f ) );
		c[1] = 16384 - c[0] - c[2] - c[3];	// a steady level stays as it is
	}
}

static ID_INLINE int S_SfxSample( const byte *data, int width, int index )
{
	return width == 2 ? ((const short *)data)[index] : ( data[index] - 128 ) * 256;
}

static int S_SfxLength( int inrate, int samples )
{
	return (int)( (double)samples * dma.speed / inrate );
}

/*
================
ResampleSfx

Resamples to the output's rate, into raw, or without it into the sound's own
chunks. Returns the length in samples.
================
*/
static int ResampleSfx( sfx_t *sfx, short *raw, int channels, int inrate, int inwidth, int samples, const byte *data ) {
	const int	outcount = S_SfxLength( inrate, samples );
	sndBuffer	*chunk = NULL;
	short		*out = raw;
	int			room = raw ? outcount * channels : 0;
	int			at = 0, phase = 0;
	int			i, j, k;

	S_SfxCoefs( inrate );

	for ( i = 0 ; i < outcount ; i++ ) {
		const short *c = s_sfxCoefs[phase];

		if ( !room ) {
			sndBuffer *newchunk = SND_malloc();

			if ( chunk )
				chunk->next = newchunk;
			else
				sfx->soundData = newchunk;
			chunk = newchunk;
			out = chunk->sndChunk;
			room = SND_CHUNK_SIZE;
		}

		for ( j = 0 ; j < channels ; j++ ) {
			int sum = 8192;

			for ( k = 0 ; k < 4 ; k++ ) {
				int from = at + k - 1;

				if ( from < 0 )
					from = 0;
				else if ( from >= samples )
					from = samples - 1;
				sum += c[k] * S_SfxSample( data, inwidth, from * channels + j );
			}
			sum >>= 14;
			*out++ = sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum;
		}
		room -= channels;

		phase += s_sfxStep;
		at += phase / s_sfxPhases;
		phase %= s_sfxPhases;
	}

	return outcount;
}

//=============================================================================

/*
==============
S_LoadSound

The filename may be different than sfx->name in the case
of a forced fallback of a player specific sound
==============
*/
qboolean S_LoadSound( sfx_t *sfx )
{
	byte	*data;
	short	*samples;
	snd_info_t	info;
//	int		size;

	// load it in
	data = S_CodecLoad(sfx->soundName, &info);
	if(!data)
		return qfalse;

	if ( info.width == 1 ) {
		Com_DPrintf(S_COLOR_YELLOW "WARNING: %s is a 8 bit audio file\n", sfx->soundName);
	}

	if ( info.rate != 22050 ) {
		Com_DPrintf(S_COLOR_YELLOW "WARNING: %s is not a 22kHz audio file\n", sfx->soundName);
	}

	sfx->lastTimeUsed = Com_Milliseconds()+1;

	// each of these compression schemes works just fine
	// but the 16bit quality is much nicer and with a local
	// install assured we can rely upon the sound memory
	// manager to do the right thing for us and page
	// sound in as needed

	if( info.channels == 1 && sfx->soundCompressed == qtrue) {
		sfx->soundCompressionMethod = 1;
		sfx->soundData = NULL;
		samples = Hunk_AllocateTempMemory( S_SfxLength( info.rate, info.samples ) * sizeof( short ) );
		sfx->soundLength = ResampleSfx( sfx, samples, info.channels, info.rate, info.width, info.samples, data + info.dataofs );
		S_AdpcmEncodeSound(sfx, samples);
		Hunk_FreeTempMemory(samples);
	} else {
		sfx->soundCompressionMethod = 0;
		sfx->soundData = NULL;
		sfx->soundLength = ResampleSfx( sfx, NULL, info.channels, info.rate, info.width, info.samples, data + info.dataofs );
	}

	sfx->soundChannels = info.channels;
	
	Hunk_FreeTempMemory(data);

	return qtrue;
}

void S_DisplayFreeMemory(void) {
	Com_Printf("%d bytes free sound buffer memory, %d total used\n", inUse, totalInUse);
}
