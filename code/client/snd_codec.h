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
/* snd_codec.h -- sound and music files */

#ifndef _SND_CODEC_H_
#define _SND_CODEC_H_

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

/* A sound effect, decoded: what S_PcmAlloc gave, native 16 bit samples,
 * interleaved */
typedef struct {
	short	*pcm;
	int		rate;
	int		channels;	/* 1 or 2 */
	int		frames;
} snd_pcm_t;

typedef struct snd_codec_s snd_codec_t;

#define SND_WINDOW		16384	/* more than any frame of any format */

/* A track being played. Its file is read through a small window. */
typedef struct {
	const snd_codec_t	*codec;
	fileHandle_t		file;
	int					length;			/* of the file, in bytes */
	int					fileLeft;		/* of them not read yet */
	int					rate;
	int					channels;		/* 1 or 2 */
	void				*decoder;
	qboolean			ended;
	int					skip;			/* frames to drop from the start */
	int					skipAtStart;
	int					left;			/* until the end; -1 when not told */
	int					leftAtStart;
	int					dataStart;		/* where in the file the sound begins */
	int					width;			/* of a sample, of .wav */
	int					windowPos, windowEnd;
	byte				window[SND_WINDOW];
} snd_stream_t;

struct snd_codec_s {
	const char	*ext;
	qboolean	( *load )( const char *filename, snd_pcm_t *pcm );
	/* the stream is there with its file open; qfalse if it is no such file */
	qboolean	( *open )( snd_stream_t *stream );
	/* up to so many frames, as stereo float, straight into out; 0 at the end */
	int			( *read )( snd_stream_t *stream, float *out, int frames );
	/* back to the start: the file and the window are there already */
	void		( *rewind )( snd_stream_t *stream );
	void		( *close )( snd_stream_t *stream );
};

extern const snd_codec_t	wav_codec, mp3_codec, ogg_codec;

qboolean		S_CodecLoad( const char *filename, snd_pcm_t *pcm );
snd_stream_t	*S_CodecOpenStream( const char *filename );
void			S_CodecCloseStream( snd_stream_t *stream );
int				S_CodecReadStream( snd_stream_t *stream, float *out, int frames );
void			S_CodecRewindStream( snd_stream_t *stream );

/* for the codecs */
snd_stream_t	*S_CodecOpenFile( const char *filename, const snd_codec_t *codec );
qboolean		S_CodecFill( snd_stream_t *stream );
void			S_CodecSeek( snd_stream_t *stream, int offset );
void			S_CodecToStereo( float *out, int frames, int channels );
short			*S_PcmAlloc( int frames, int channels );
void			S_PcmFree( short *pcm );

#endif
