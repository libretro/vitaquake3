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
/* snd_codec_ogg.c -- Ogg Vorbis, which OpenArena's music and some of its
 * sounds are in, decoded by libretro-common's rvorbis */

#include "client.h"
#include "snd_codec.h"
#include <formats/rvorbis.h>

/* Only as far as the headers go without a buffer. */
static int S_OGG_Read( snd_stream_t *stream, float *out, int frames )
{
	int done = 0;

	while ( !stream->ended ) {
		size_t	read = 0, wrote = 0;
		int		result;

		rvorbis_stream_set_in( stream->decoder, stream->window + stream->windowPos,
			stream->windowEnd - stream->windowPos );
		rvorbis_stream_set_out_f32( stream->decoder,
			out ? out + done * stream->channels : NULL, frames - done );
		result = rvorbis_stream_process( stream->decoder, &read, &wrote );
		stream->windowPos += (int)read;
		done += (int)wrote;

		if ( result == RVORBIS_STREAM_OK )
			break;
		if ( result != RVORBIS_STREAM_NEED_IN || !S_CodecFill( stream ) )
			stream->ended = qtrue;
	}
	if ( out )
		S_CodecToStereo( out, done, stream->channels );
	return done;
}

static qboolean S_OGG_Open( snd_stream_t *stream )
{
	rvorbis_info info;

	stream->decoder = rvorbis_stream_new();
	if ( !stream->decoder )
		return qfalse;
	S_OGG_Read( stream, NULL, 0 );
	if ( !rvorbis_stream_info( stream->decoder, &info ) )
		return qfalse;
	stream->rate = info.sample_rate;
	stream->channels = info.channels;
	return qtrue;
}

/* The headers stay parsed */
static void S_OGG_Rewind( snd_stream_t *stream )
{
	rvorbis_stream_rewind( stream->decoder );
}

static void S_OGG_Close( snd_stream_t *stream )
{
	if ( stream->decoder )
		rvorbis_stream_free( stream->decoder );
}

static qboolean S_OGG_Load( const char *filename, snd_pcm_t *pcm )
{
	rvorbis			*decoder;
	rvorbis_info	info;
	void			*file;
	unsigned		frames;
	int				length, got, error = 0;

	length = FS_ReadFile( filename, &file );
	if ( !file )
		return qfalse;

	pcm->pcm = NULL;
	pcm->frames = 0;
	decoder = length > 0 ? rvorbis_open_memory( file, length, &error, NULL ) : NULL;
	if ( decoder ) {
		info = rvorbis_get_info( decoder );
		frames = rvorbis_stream_length_in_samples( decoder );
		if ( info.channels >= 1 && info.channels <= 2 && frames && frames < 0x4000000 )
			pcm->pcm = S_PcmAlloc( frames, info.channels );
		if ( pcm->pcm ) {
			pcm->rate = info.sample_rate;
			pcm->channels = info.channels;
			while ( pcm->frames < (int)frames && ( got = rvorbis_get_samples_s16_interleaved( decoder,
				info.channels, pcm->pcm + pcm->frames * info.channels,
				( (int)frames - pcm->frames ) * info.channels ) ) > 0 )
				pcm->frames += got;
		}
		rvorbis_close( decoder );
	}
	FS_FreeFile( file );

	if ( !pcm->frames ) {
		S_PcmFree( pcm->pcm );
		Com_Printf( S_COLOR_YELLOW "WARNING: %s is no mono or stereo Ogg Vorbis file\n", filename );
		return qfalse;
	}
	return qtrue;
}

const snd_codec_t ogg_codec = {
	"ogg", S_OGG_Load, S_OGG_Open, S_OGG_Read, S_OGG_Rewind, S_OGG_Close
};
