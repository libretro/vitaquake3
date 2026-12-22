/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2005 Stuart Dalton (badcdev@gmail.com)
Copyright (C) 2005-2006 Joerg Dietrich <dietrich_joerg@gmx.de>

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
/* snd_codec_ogg.c -- Ogg Vorbis, which OpenArena's music and some of its
 * sounds are in, decoded by libretro-common's rvorbis.
 *
 * Music is decoded from a small window of the file as it plays; a sound
 * effect is decoded whole. */

#include "client.h"
#include "snd_codec.h"
#include <formats/rvorbis.h>

#define OGG_INPUT_SIZE		8192
#define OGG_SAMPLEWIDTH		2		/* 16 bits */

typedef struct {
	rvorbis_stream_t	*decoder;
	byte				in[OGG_INPUT_SIZE];
	int					inPos, inEnd;	/* what is left of it to decode */
	int					fileLeft;		/* and of the file to read */
	qboolean			ended;
} oggStream_t;

static void *S_OGG_CodecLoad( const char *filename, snd_info_t *info );
static snd_stream_t *S_OGG_CodecOpenStream( const char *filename );
static int S_OGG_CodecReadStream( snd_stream_t *stream, int bytes, void *buffer );
static void S_OGG_CodecCloseStream( snd_stream_t *stream );
static qboolean S_OGG_CodecRewindStream( snd_stream_t *stream );

snd_codec_t ogg_codec = {
	"ogg",
	S_OGG_CodecLoad,
	S_OGG_CodecOpenStream,
	S_OGG_CodecReadStream,
	S_OGG_CodecCloseStream,
	S_OGG_CodecRewindStream,
	NULL
};

/* qfalse when the file has no more */
static qboolean S_OGG_Fill( snd_stream_t *stream, oggStream_t *ogg )
{
	int size;

	memmove( ogg->in, ogg->in + ogg->inPos, ogg->inEnd - ogg->inPos );
	ogg->inEnd -= ogg->inPos;
	ogg->inPos = 0;

	size = OGG_INPUT_SIZE - ogg->inEnd;
	if ( size > ogg->fileLeft )
		size = ogg->fileLeft;
	if ( size > 0 )
		size = FS_Read( ogg->in + ogg->inEnd, size, stream->file );
	if ( size <= 0 ) {
		ogg->fileLeft = 0;
		return qfalse;
	}
	ogg->inEnd += size;
	ogg->fileLeft -= size;
	return qtrue;
}

/* Decodes up to so many frames; none of them, and only as far as the
 * headers go, without a buffer. */
static int S_OGG_Decode( snd_stream_t *stream, oggStream_t *ogg, short *out, int frames )
{
	int done = 0;

	while ( !ogg->ended ) {
		size_t	read = 0, wrote = 0;
		int		result;

		rvorbis_stream_set_in( ogg->decoder, ogg->in + ogg->inPos, ogg->inEnd - ogg->inPos );
		rvorbis_stream_set_out_s16( ogg->decoder,
			out ? out + done * stream->info.channels : NULL, frames - done );
		result = rvorbis_stream_process( ogg->decoder, &read, &wrote );
		ogg->inPos += (int)read;
		done += (int)wrote;

		if ( result == RVORBIS_STREAM_OK )
			break;
		if ( result != RVORBIS_STREAM_NEED_IN || !S_OGG_Fill( stream, ogg ) )
			ogg->ended = qtrue;
	}
	return done;
}

static snd_stream_t *S_OGG_CodecOpenStream( const char *filename )
{
	snd_stream_t	*stream = S_CodecUtilOpen( filename, &ogg_codec );
	oggStream_t		*ogg;
	rvorbis_info	info;

	if ( !stream )
		return NULL;

	ogg = Z_SysMalloc( sizeof( *ogg ) );
	stream->ptr = ogg;
	ogg->fileLeft = stream->length;
	ogg->decoder = rvorbis_stream_new();
	if ( ogg->decoder )
		S_OGG_Decode( stream, ogg, NULL, 0 );
	if ( !ogg->decoder || !rvorbis_stream_info( ogg->decoder, &info )
		|| info.channels < 1 || info.channels > 2 || !info.sample_rate ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: %s is no mono or stereo Ogg Vorbis file\n", filename );
		S_OGG_CodecCloseStream( stream );
		return NULL;
	}

	stream->info.rate = info.sample_rate;
	stream->info.width = OGG_SAMPLEWIDTH;
	stream->info.channels = info.channels;
	return stream;
}

static void S_OGG_CodecCloseStream( snd_stream_t *stream )
{
	oggStream_t *ogg = stream->ptr;

	if ( ogg->decoder )
		rvorbis_stream_free( ogg->decoder );
	Z_Free( ogg );
	S_CodecUtilClose( &stream );
}

static int S_OGG_CodecReadStream( snd_stream_t *stream, int bytes, void *buffer )
{
	const int frameSize = stream->info.channels * OGG_SAMPLEWIDTH;

	return S_OGG_Decode( stream, stream->ptr, buffer, bytes / frameSize ) * frameSize;
}

/* The headers stay parsed */
static qboolean S_OGG_CodecRewindStream( snd_stream_t *stream )
{
	oggStream_t *ogg = stream->ptr;

	FS_Seek( stream->file, 0, FS_SEEK_SET );
	ogg->fileLeft = stream->length;
	ogg->inPos = ogg->inEnd = 0;
	ogg->ended = qfalse;
	rvorbis_stream_rewind( ogg->decoder );
	return qtrue;
}

static void *S_OGG_CodecLoad( const char *filename, snd_info_t *info )
{
	snd_stream_t	*stream = S_CodecUtilOpen( filename, &ogg_codec );
	rvorbis			*decoder;
	rvorbis_info	ogg;
	byte			*file;
	short			*buffer = NULL;
	unsigned		frames;
	int				length, got, done = 0, error = 0;

	if ( !stream )
		return NULL;
	length = stream->length;
	file = Z_SysMalloc( length + 1 );
	length = FS_Read( file, length, stream->file );
	S_CodecUtilClose( &stream );

	decoder = length > 0 ? rvorbis_open_memory( file, length, &error, NULL ) : NULL;
	if ( decoder ) {
		ogg = rvorbis_get_info( decoder );
		frames = rvorbis_stream_length_in_samples( decoder );
		if ( ogg.channels >= 1 && ogg.channels <= 2 && ogg.sample_rate
			&& frames && frames < 0x10000000 ) {
			buffer = Hunk_AllocateTempMemory( frames * ogg.channels * OGG_SAMPLEWIDTH );
			while ( done < (int)frames && ( got = rvorbis_get_samples_s16_interleaved( decoder,
				ogg.channels, buffer + done * ogg.channels,
				( (int)frames - done ) * ogg.channels ) ) > 0 )
				done += got;
		}
		rvorbis_close( decoder );
	}
	Z_Free( file );

	if ( !done ) {
		if ( buffer )
			Hunk_FreeTempMemory( buffer );
		Com_Printf( S_COLOR_YELLOW "WARNING: %s is no mono or stereo Ogg Vorbis file\n", filename );
		return NULL;
	}

	info->rate = ogg.sample_rate;
	info->width = OGG_SAMPLEWIDTH;
	info->channels = ogg.channels;
	info->samples = done;
	info->size = done * ogg.channels * OGG_SAMPLEWIDTH;
	info->dataofs = 0;
	return buffer;
}
