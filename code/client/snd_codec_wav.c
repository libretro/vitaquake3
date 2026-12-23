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
/* snd_codec_wav.c -- .wav files of plain samples, 8 to 32 bits */

#include "client.h"
#include "snd_codec.h"

static unsigned S_WAV_Long( const byte *p )
{
	return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
}

static qboolean S_WAV_Get( snd_stream_t *stream, byte *to, int size )
{
	if ( size > stream->fileLeft || FS_Read( to, size, stream->file ) != size )
		return qfalse;
	stream->fileLeft -= size;
	return qtrue;
}

/* To the samples; everything that the file says is held to what it has. */
static qboolean S_WAV_Open( snd_stream_t *stream )
{
	byte	head[16];
	int		size, format, frame = 0;

	if ( !S_WAV_Get( stream, head, 12 ) || memcmp( head, "RIFF", 4 ) || memcmp( head + 8, "WAVE", 4 ) )
		return qfalse;

	while ( S_WAV_Get( stream, head, 8 ) ) {
		const unsigned chunk = S_WAV_Long( head + 4 );

		size = chunk > (unsigned)stream->fileLeft ? stream->fileLeft : (int)chunk;
		if ( !memcmp( head, "data", 4 ) ) {
			if ( !frame )
				return qfalse;
			stream->dataStart = stream->length - stream->fileLeft;
			stream->left = stream->leftAtStart = size / frame;
			return qtrue;
		}
		if ( !memcmp( head, "fmt ", 4 ) && size >= 16 ) {
			if ( !S_WAV_Get( stream, head, 16 ) )
				return qfalse;
			size -= 16;
			format = head[0] | head[1] << 8;
			stream->channels = head[2] | head[3] << 8;
			stream->rate = (int)S_WAV_Long( head + 4 );
			stream->width = ( head[14] | head[15] << 8 ) / 8;
			if ( ( format != 1 && format != 0xFFFE ) || stream->channels < 1 || stream->channels > 2
				|| stream->width < 1 || stream->width > 4 )
				return qfalse;
			frame = stream->channels * stream->width;
		}
		S_CodecSeek( stream, stream->length - stream->fileLeft + ( ( size + 1 ) & ~1 ) );
	}
	return qfalse;
}

/* The top 16 bits of a sample, and all of one as float */
static int S_WAV_Sample( const byte *p, int width )
{
	return width == 1 ? ( p[0] - 128 ) * 256 : (short)( p[width - 2] | p[width - 1] << 8 );
}

static float S_WAV_SampleFloat( const byte *p, int width )
{
	if ( width <= 2 )
		return S_WAV_Sample( p, width ) * ( 1.0f / 32768.0f );
	return (int)( (unsigned)p[width - 1] << 24 | p[width - 2] << 16 | p[width - 3] << 8 )
		* ( 1.0f / 2147483648.0f );
}

/* The file's samples go to the end of where the converted ones go, which
 * are never longer, and are converted from there from the first on. */
static int S_WAV_Read( snd_stream_t *stream, float *out, int frames )
{
	const int	width = stream->width, count = frames * stream->channels;
	const byte	*from = (byte *)( out + count ) - count * width;
	int			i, got;

	got = FS_Read( (byte *)from, count * width, stream->file ) / ( width * stream->channels );
	if ( got <= 0 ) {
		stream->ended = qtrue;
		return 0;
	}
	for ( i = 0; i < got * stream->channels; i++ )
		out[i] = S_WAV_SampleFloat( from + i * width, width );
	S_CodecToStereo( out, got, stream->channels );
	return got;
}

static void S_WAV_Rewind( snd_stream_t *stream )
{
}

static void S_WAV_Close( snd_stream_t *stream )
{
}

static qboolean S_WAV_Load( const char *filename, snd_pcm_t *pcm )
{
	snd_stream_t	*stream = S_CodecOpenFile( filename, &wav_codec );
	const byte		*from;
	int				width, count, i;

	if ( !stream )
		return qfalse;

	pcm->pcm = NULL;
	if ( S_WAV_Open( stream ) && stream->left > 0 ) {
		pcm->rate = stream->rate;
		pcm->channels = stream->channels;
		pcm->frames = stream->left;
		width = stream->width;
		count = pcm->frames * pcm->channels;
		if ( width <= 2 ) {
			/* read to where it stays, 8 bits to the second half of it */
			pcm->pcm = S_PcmAlloc( pcm->frames, pcm->channels );
			if ( pcm->pcm ) {
				from = (byte *)( pcm->pcm + count ) - count * width;
				FS_Read( (byte *)from, count * width, stream->file );
#ifndef Q3_BIG_ENDIAN
				if ( width == 1 )
#endif
				for ( i = 0; i < count; i++ )
					pcm->pcm[i] = S_WAV_Sample( from + i * width, width );
			}
		} else {
			byte *file = Hunk_AllocateTempMemory( count * width );

			FS_Read( file, count * width, stream->file );
			pcm->pcm = S_PcmAlloc( pcm->frames, pcm->channels );
			for ( i = 0; pcm->pcm && i < count; i++ )
				pcm->pcm[i] = S_WAV_Sample( file + i * width, width );
			Hunk_FreeTempMemory( file );
		}
	}
	S_CodecCloseStream( stream );

	if ( !pcm->pcm ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: %s is no .wav file of plain mono or stereo samples\n", filename );
		return qfalse;
	}
	return qtrue;
}

const snd_codec_t wav_codec = {
	"wav", S_WAV_Load, S_WAV_Open, S_WAV_Read, S_WAV_Rewind, S_WAV_Close
};
