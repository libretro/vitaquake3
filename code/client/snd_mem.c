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
/* snd_mem.c -- a sound effect's samples */

#include <stdlib.h>
#include "client.h"
#include "snd_local.h"

int		s_pcmBytes;

/* Room for a sound's samples, outside of the engine's own memory: they stay
 * from map to map, and savestates have no use for them. */
short *S_PcmAlloc( int frames, int channels )
{
	const size_t	size = (size_t)frames * channels * sizeof( short );
	size_t			*block = malloc( size + 16 );

	if ( !block )
		return NULL;
	*block = size;
	s_pcmBytes += (int)size;
	return (short *)( (byte *)block + 16 );
}

void S_PcmFree( short *pcm )
{
	size_t *block;

	if ( !pcm )
		return;
	block = (size_t *)( (byte *)pcm - 16 );
	s_pcmBytes -= (int)*block;
	free( block );
}

qboolean S_LoadSound( sfx_t *sfx )
{
	snd_pcm_t pcm;

	Com_Memset( &pcm, 0, sizeof( pcm ) );
	if ( !S_CodecLoad( sfx->name, &pcm ) )
		return qfalse;
	if ( pcm.rate < 1000 || pcm.rate > 192000 || pcm.frames < 1 ) {
		S_PcmFree( pcm.pcm );
		return qfalse;
	}

	/* What the output cannot carry goes now, once, and not into the audible
	 * range each time the sound plays. */
	if ( pcm.rate > s_outputRate ) {
		int		frames;
		short	*lower = S_ConvertRate( &pcm, s_outputRate, &frames );

		if ( lower ) {
			S_PcmFree( pcm.pcm );
			pcm.pcm = lower;
			pcm.frames = frames;
			pcm.rate = s_outputRate;
		}
	}

	sfx->pcm = pcm.pcm;
	sfx->frames = pcm.frames;
	sfx->channels = pcm.channels;
	sfx->rate = pcm.rate;
	sfx->step = ( (uint64_t)pcm.rate << 32 ) / (unsigned)s_outputRate;
	return qtrue;
}
