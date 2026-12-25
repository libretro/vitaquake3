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
/* snd_local.h -- private sound definitions */

#ifndef _SND_LOCAL_H_
#define _SND_LOCAL_H_

#include <stdint.h>
#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "snd_public.h"
#include "snd_codec.h"

/* A sound effect: its samples as the file has them, at the file's rate. They
 * are brought to the output's rate as they are mixed. */
typedef struct sfx_s {
	short			*pcm;			/* NULL: not loaded */
	int				frames;
	int				channels;		/* 1 or 2 */
	uint64_t		step;			/* frames to an output frame, in 2^-32 */
	int				rate;
	qboolean		missing;
	int				registration;	/* the last one that asked for it */
	int				loopFrame;		/* S_AddLoops' own */
	int				loopWanted;
	struct sfx_s	*next;
	char			name[MAX_QPATH];
} sfx_t;

#ifdef WOLF
typedef struct {
	float	now, to;
	int		left;		/* output frames */
	int		asked;		/* when it was started */
} sndFade_t;

void	S_FadeStart( sndFade_t *fade, float to, int time );
float	S_FadeRun( sndFade_t *fade, int frames );		/* the volume so many frames on */

#endif
/* snd_mem.c */
extern int	s_pcmBytes;
qboolean	S_LoadSound( sfx_t *sfx );

/* snd_stream.c */
void	S_StreamInit( void );
void	S_StreamMix( float *out, int frames, float musicGain, float rawGain );
void	S_StreamInfo( void );
short	*S_ConvertRate( const snd_pcm_t *from, int rate, int *frames );

/* snd_main.c: a step of this much at out[0], taken up by an offset that dies
 * away in a couple of milliseconds */
void	S_AddStep( float *out, int frames, float l, float r );

#endif
