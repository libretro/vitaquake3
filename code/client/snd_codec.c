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
/* snd_codec.c -- finds the decoder for a sound or music file */

#include "client.h"
#include "snd_codec.h"

/* .wav is tried first where a name says nothing */
static const snd_codec_t *const s_codecs[] = { &wav_codec, &mp3_codec, &ogg_codec };

/* Opens the file for a codec to look at. */
snd_stream_t *S_CodecOpenFile( const char *filename, const snd_codec_t *codec )
{
	snd_stream_t	*stream;
	fileHandle_t	file;
	int				length = FS_FOpenFileRead( filename, &file, qtrue );

	if ( !file )
		return NULL;

	stream = Z_SysMalloc( sizeof( *stream ) );
	stream->codec = codec;
	stream->file = file;
	stream->length = stream->fileLeft = length;
	stream->left = stream->leftAtStart = -1;
	return stream;
}

/* More of the file behind what is left in the window; qfalse without any. */
qboolean S_CodecFill( snd_stream_t *stream )
{
	int size;

	memmove( stream->window, stream->window + stream->windowPos, stream->windowEnd - stream->windowPos );
	stream->windowEnd -= stream->windowPos;
	stream->windowPos = 0;

	size = SND_WINDOW - stream->windowEnd;
	if ( size > stream->fileLeft )
		size = stream->fileLeft;
	if ( size > 0 )
		size = FS_Read( stream->window + stream->windowEnd, size, stream->file );
	if ( size <= 0 ) {
		stream->fileLeft = 0;
		return qfalse;
	}
	stream->windowEnd += size;
	stream->fileLeft -= size;
	return qtrue;
}

void S_CodecSeek( snd_stream_t *stream, int offset )
{
	if ( offset < 0 || offset > stream->length )
		offset = stream->length;
	FS_Seek( stream->file, offset, FS_SEEK_SET );
	stream->fileLeft = stream->length - offset;
	stream->windowPos = stream->windowEnd = 0;
}

/* Frames of one channel, in the first half of where they go, to both. */
void S_CodecToStereo( float *out, int frames, int channels )
{
	if ( channels == 1 )
		while ( --frames >= 0 )
			out[frames * 2] = out[frames * 2 + 1] = out[frames];
}

static qboolean S_CodecTry( const snd_codec_t *codec, const char *filename,
	snd_pcm_t *pcm, snd_stream_t **stream )
{
	if ( pcm )
		return codec->load( filename, pcm );

	*stream = S_CodecOpenFile( filename, codec );
	if ( !*stream )
		return qfalse;
	if ( codec->open( *stream ) && ( (*stream)->channels == 1 || (*stream)->channels == 2 )
		&& (*stream)->rate >= 1000 && (*stream)->rate <= 192000 )
		return qtrue;
	Com_Printf( S_COLOR_YELLOW "WARNING: %s cannot be played\n", filename );
	S_CodecCloseStream( *stream );
	*stream = NULL;
	return qfalse;
}

/* By the name's extension, and where there is no such file, by each of the
 * others: the games name .wav files that packs have as something else. */
static qboolean S_CodecFind( const char *filename, snd_pcm_t *pcm, snd_stream_t **stream )
{
	const snd_codec_t	*tried = NULL;
	const char			*ext = COM_GetExtension( filename );
	char				name[MAX_QPATH];
	int					i;

	if ( *ext ) {
		for ( i = 0; i < ARRAY_LEN( s_codecs ); i++ )
			if ( !Q_stricmp( ext, s_codecs[i]->ext ) )
				break;
		if ( i < ARRAY_LEN( s_codecs ) ) {
			tried = s_codecs[i];
			if ( S_CodecTry( tried, filename, pcm, stream ) )
				return qtrue;
		}
	}

	for ( i = 0; i < ARRAY_LEN( s_codecs ); i++ ) {
		if ( s_codecs[i] == tried )
			continue;
		if ( tried )
			COM_StripExtension( filename, name, sizeof( name ) );
		else
			Q_strncpyz( name, filename, sizeof( name ) );
		Q_strcat( name, sizeof( name ), va( ".%s", s_codecs[i]->ext ) );
		if ( S_CodecTry( s_codecs[i], name, pcm, stream ) )
			return qtrue;
	}
	return qfalse;
}

qboolean S_CodecLoad( const char *filename, snd_pcm_t *pcm )
{
	/* Elite Force's German voices are in a directory of their own */
	if ( com_stef && !Q_stricmpn( filename, "sound/voice", 11 )
		&& !Q_stricmp( Cvar_VariableString( "s_language" ), "DEUTSCH" ) ) {
		char name[MAX_QPATH];

		Q_strncpyz( name, filename, sizeof( name ) );
		memcpy( name + 8, "x_d", 3 );
		if ( S_CodecFind( name, pcm, NULL ) )
			return qtrue;
	}
	return S_CodecFind( filename, pcm, NULL );
}

snd_stream_t *S_CodecOpenStream( const char *filename )
{
	snd_stream_t *stream = NULL;

	S_CodecFind( filename, NULL, &stream );
	return stream;
}

void S_CodecCloseStream( snd_stream_t *stream )
{
	stream->codec->close( stream );
	FS_FCloseFile( stream->file );
	Z_Free( stream );
}

/* Less than asked for is not the end yet; nothing is. */
int S_CodecReadStream( snd_stream_t *stream, float *out, int frames )
{
	int got;

	while ( stream->skip && !stream->ended ) {
		got = stream->codec->read( stream, out, stream->skip < frames ? stream->skip : frames );
		if ( got <= 0 )
			return 0;
		stream->skip -= got;
	}
	if ( stream->left >= 0 && frames > stream->left )
		frames = stream->left;
	if ( frames <= 0 || stream->ended )
		return 0;
	got = stream->codec->read( stream, out, frames );
	if ( stream->left >= 0 )
		stream->left -= got;
	return got;
}

/* To the start again without opening the file again */
void S_CodecRewindStream( snd_stream_t *stream )
{
	S_CodecSeek( stream, stream->dataStart );
	stream->ended = qfalse;
	stream->skip = stream->skipAtStart;
	stream->left = stream->leftAtStart;
	stream->codec->rewind( stream );
}
