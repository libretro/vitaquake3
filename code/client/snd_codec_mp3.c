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
/* snd_codec_mp3.c -- MP3, which Elite Force's voices and music are in,
 * decoded by libretro-common's rmp3 */

#include "client.h"
#include "snd_codec.h"
#include <formats/rmp3.h>

/* One step of the decoder with what is in the window, or with more of it;
 * the frames that it gave. Its output is set by the caller. */
static int S_MP3_Step( snd_stream_t *stream )
{
	size_t	read = 0, wrote = 0;
	int		result;

	if ( !stream->fileLeft )
		rmp3_stream_set_eof( stream->decoder );
	rmp3_stream_set_in( stream->decoder, stream->window + stream->windowPos,
		stream->windowEnd - stream->windowPos );
	result = rmp3_stream_process( stream->decoder, &read, &wrote );
	stream->windowPos += (int)read;

	if ( result == RMP3_STREAM_NEED_IN ) {
		/* a tag with pictures in it is not read to be thrown away */
		const int skip = stream->windowPos < stream->windowEnd ? 0
			: (int)rmp3_stream_skip_in( stream->decoder, stream->fileLeft );

		if ( skip )
			S_CodecSeek( stream, stream->length - stream->fileLeft + skip );
		/* (once told of the end, it takes what it holds as all there is) */
		if ( !S_CodecFill( stream ) && !read && !wrote && !skip )
			stream->ended = qtrue;
	} else if ( result != RMP3_STREAM_OK ) {
		stream->ended = qtrue;
	}
	return (int)wrote;
}

static int S_MP3_Read( snd_stream_t *stream, float *out, int frames )
{
	int done = 0;

	while ( !stream->ended && done < frames ) {
		rmp3_stream_set_out_f32( stream->decoder, out + done * stream->channels, frames - done );
		done += S_MP3_Step( stream );
	}
	S_CodecToStereo( out, done, stream->channels );
	return done;
}

static void S_MP3_Rewind( snd_stream_t *stream )
{
	rmp3_stream_rewind( stream->decoder );
}

/* Finds the first frame, which says what the track is, without decoding it.
 * The decoder leaves out the encoder's padding, so that a loop has no gap. */
static qboolean S_MP3_Open( snd_stream_t *stream )
{
	unsigned channels, rate;

	stream->decoder = rmp3_stream_new();
	if ( !stream->decoder )
		return qfalse;
	rmp3_stream_set_gapless( stream->decoder, 1 );
	rmp3_stream_set_out_f32( stream->decoder, NULL, 0 );
	while ( !rmp3_stream_info( stream->decoder, &channels, &rate ) ) {
		if ( stream->ended )
			return qfalse;
		S_MP3_Step( stream );
	}
	stream->channels = channels;
	stream->rate = rate;
	stream->dataStart = (int)rmp3_stream_rewind( stream->decoder );
	S_CodecRewindStream( stream );
	return qtrue;
}

static void S_MP3_Close( snd_stream_t *stream )
{
	if ( stream->decoder )
		rmp3_stream_free( stream->decoder );
}

/* The length is found by going through the frames without decoding them, so
 * that they can then be decoded to where they stay. */
static qboolean S_MP3_Load( const char *filename, snd_pcm_t *pcm )
{
	snd_stream_t	*stream = S_CodecOpenFile( filename, &mp3_codec );
	int				frames = 0, done = 0;

	if ( !stream )
		return qfalse;

	pcm->pcm = NULL;
	if ( S_MP3_Open( stream ) ) {
		rmp3_stream_set_out_s16( stream->decoder, NULL, 0 );
		while ( !stream->ended && frames < 0x4000000 )
			frames += S_MP3_Step( stream );
		if ( frames )
			pcm->pcm = S_PcmAlloc( frames, stream->channels );
	}
	if ( pcm->pcm ) {
		S_CodecRewindStream( stream );
		while ( !stream->ended && done < frames ) {
			rmp3_stream_set_out_s16( stream->decoder, pcm->pcm + done * stream->channels, frames - done );
			done += S_MP3_Step( stream );
		}
	}
	pcm->rate = stream->rate;
	pcm->channels = stream->channels;
	pcm->frames = done;
	S_CodecCloseStream( stream );

	if ( !done ) {
		S_PcmFree( pcm->pcm );
		Com_Printf( S_COLOR_YELLOW "WARNING: %s is no MP3 file\n", filename );
		return qfalse;
	}
	return qtrue;
}

const snd_codec_t mp3_codec = {
	"mp3", S_MP3_Load, S_MP3_Open, S_MP3_Read, S_MP3_Rewind, S_MP3_Close
};
