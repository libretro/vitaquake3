/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2006-2012 Thilo Schulz, Zack Middleton (ioEF, Lilium Voyager)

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
/* snd_codec_mp3.c -- MP3, which Elite Force's voices and music are in.
 *
 * Decoded by libretro-common's rmp3, a frame at a time from what is read of
 * the file. A savestate leaves the sound system out, which plays on when one
 * is loaded, so the track's block is one that it leaves out too. */

#include "client.h"
#include "snd_codec.h"
#include <formats/rmp3.h>

#define MP3_INPUT_SIZE	8192	/* several frames of any kind */

typedef struct {
	rmp3dec		decoder;
	byte		in[MP3_INPUT_SIZE];
	int			inPos, inEnd;		/* what is left of it to decode */
	int			fileLeft;			/* and of the file to read */
	short		pcm[RMP3_MAX_SAMPLES_PER_FRAME];
	int			pcmPos, pcmEnd;		/* in samples a channel */
	int			skip;				/* samples to drop from the start */
	int			left;				/* until the track ends; -1 when not told */
	int			channels;
	int			rate;
} mp3Stream_t;

static void *S_MP3_CodecLoad( const char *filename, snd_info_t *info );
static snd_stream_t *S_MP3_CodecOpenStream( const char *filename );
static int S_MP3_CodecReadStream( snd_stream_t *stream, int bytes, void *buffer );
static void S_MP3_CodecCloseStream( snd_stream_t *stream );
static qboolean S_MP3_CodecRewindStream( snd_stream_t *stream );

snd_codec_t mp3_codec = {
	"mp3",
	S_MP3_CodecLoad,
	S_MP3_CodecOpenStream,
	S_MP3_CodecReadStream,
	S_MP3_CodecCloseStream,
	S_MP3_CodecRewindStream,
	NULL
};

static void S_MP3_Fill( snd_stream_t *stream, mp3Stream_t *mp3 )
{
	int size;

	if ( mp3->inEnd - mp3->inPos > MP3_INPUT_SIZE / 2 || !mp3->fileLeft )
		return;
	memmove( mp3->in, mp3->in + mp3->inPos, mp3->inEnd - mp3->inPos );
	mp3->inEnd -= mp3->inPos;
	mp3->inPos = 0;

	size = MP3_INPUT_SIZE - mp3->inEnd;
	if ( size > mp3->fileLeft )
		size = mp3->fileLeft;
	size = FS_Read( mp3->in + mp3->inEnd, size, stream->file );
	if ( size <= 0 ) {
		mp3->fileLeft = 0;
		return;
	}
	mp3->inEnd += size;
	mp3->fileLeft -= size;
}

/* Decodes the next frame that sounds; qfalse at the end of the file. */
static qboolean S_MP3_NextFrame( snd_stream_t *stream, mp3Stream_t *mp3 )
{
	for ( ;; ) {
		rmp3dec_frame_info info;
		int samples;

		S_MP3_Fill( stream, mp3 );
		samples = rmp3dec_decode_s16( &mp3->decoder, mp3->in + mp3->inPos,
			mp3->inEnd - mp3->inPos, mp3->pcm, &info );
		if ( !info.frame_bytes ) {
			/* no frame in all that is there: nothing more to come */
			return qfalse;
		}
		mp3->inPos += info.frame_bytes;
		if ( samples <= 0 )
			continue;
		if ( !mp3->rate ) {
			mp3->rate = info.hz;
			mp3->channels = info.channels;
		}
		if ( info.hz != mp3->rate || info.channels != mp3->channels )
			continue;
		mp3->pcmPos = 0;
		mp3->pcmEnd = samples;
		return qtrue;
	}
}

/* Passes over an ID3v2 tag, and over the frame that only says how long the
 * track is and what of it is the encoder's padding. */
static void S_MP3_ReadTags( snd_stream_t *stream, mp3Stream_t *mp3 )
{
	rmp3_vbr_tag		tag;
	rmp3dec_frame_info	info;
	const byte			*in = mp3->in;

	mp3->left = -1;
	S_MP3_Fill( stream, mp3 );
	if ( mp3->inEnd >= 10 && !memcmp( in, "ID3", 3 ) ) {
		int size = 10 + ( ( in[6] & 127 ) << 21 | ( in[7] & 127 ) << 14
			| ( in[8] & 127 ) << 7 | ( in[9] & 127 ) );

		if ( size <= mp3->inEnd ) {
			mp3->inPos = size;
		} else if ( size - mp3->inEnd <= mp3->fileLeft ) {
			FS_Seek( stream->file, size, FS_SEEK_SET );
			mp3->fileLeft -= size - mp3->inEnd;
			mp3->inPos = mp3->inEnd = 0;
		}
		S_MP3_Fill( stream, mp3 );
	}

	/* where the first frame is, from decoding it */
	rmp3dec_decode_s16( &mp3->decoder, in + mp3->inPos, mp3->inEnd - mp3->inPos,
		mp3->pcm, &info );
	if ( info.frame_bytes && rmp3_parse_vbr_tag( in + mp3->inPos, info.frame_bytes, &tag ) ) {
		mp3->inPos += info.frame_bytes;
		if ( tag.has_delay ) {
			mp3->skip = tag.encoder_delay + RMP3_DECODER_DELAY;
			if ( tag.frames ) {
				mp3->left = tag.frames * tag.frame_samples
					- tag.encoder_delay - tag.encoder_padding;
				if ( mp3->left < 0 )
					mp3->left = 0;
			}
		} else if ( tag.frames ) {
			mp3->left = tag.frames * tag.frame_samples;
		}
	}
	rmp3dec_init( &mp3->decoder );
}

/* From the start of the file to the first frame that sounds */
static qboolean S_MP3_Start( snd_stream_t *stream, mp3Stream_t *mp3 )
{
	mp3->fileLeft = stream->length;
	mp3->inPos = mp3->inEnd = 0;
	mp3->pcmPos = mp3->pcmEnd = 0;
	mp3->skip = 0;
	rmp3dec_init( &mp3->decoder );
	S_MP3_ReadTags( stream, mp3 );
	return mp3->left && S_MP3_NextFrame( stream, mp3 );
}

static qboolean S_MP3_CodecRewindStream( snd_stream_t *stream )
{
	FS_Seek( stream->file, 0, FS_SEEK_SET );
	return S_MP3_Start( stream, stream->ptr );
}

static snd_stream_t *S_MP3_CodecOpenStream( const char *filename )
{
	snd_stream_t *stream = S_CodecUtilOpen( filename, &mp3_codec );
	mp3Stream_t *mp3;

	if ( !stream )
		return NULL;

	mp3 = Z_SysMalloc( sizeof( *mp3 ) );
	stream->ptr = mp3;
	stream->pos = 0;

	/* the first frame says what the track is */
	if ( !S_MP3_Start( stream, mp3 ) ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: %s is no MP3 file\n", filename );
		S_MP3_CodecCloseStream( stream );
		return NULL;
	}
	stream->info.rate = mp3->rate;
	stream->info.width = 2;
	stream->info.channels = mp3->channels;
	stream->info.samples = mp3->left > 0 ? mp3->left : 0;
	stream->info.size = stream->info.samples * mp3->channels * 2;
	stream->info.dataofs = 0;
	return stream;
}

static void S_MP3_CodecCloseStream( snd_stream_t *stream )
{
	Z_Free( stream->ptr );
	S_CodecUtilClose( &stream );
}

static int S_MP3_CodecReadStream( snd_stream_t *stream, int bytes, void *buffer )
{
	mp3Stream_t	*mp3 = stream->ptr;
	const int	frameSize = mp3->channels * 2;
	const int	want = bytes / frameSize;
	int			done = 0;

	while ( done < want && mp3->left ) {
		int count = mp3->pcmEnd - mp3->pcmPos;

		if ( count <= 0 ) {
			if ( !S_MP3_NextFrame( stream, mp3 ) )
				break;
			continue;
		}
		if ( mp3->skip ) {
			if ( count > mp3->skip )
				count = mp3->skip;
			mp3->skip -= count;
			mp3->pcmPos += count;
			continue;
		}
		if ( count > want - done )
			count = want - done;
		if ( mp3->left > 0 ) {
			if ( count > mp3->left )
				count = mp3->left;
			mp3->left -= count;
		}
		Com_Memcpy( (byte *)buffer + done * frameSize,
			mp3->pcm + mp3->pcmPos * mp3->channels, count * frameSize );
		mp3->pcmPos += count;
		done += count;
	}
	return done * frameSize;
}

/* A sound effect: all of it. How long it is, is only known from a tag, or
 * once it has been decoded. */
static void *S_MP3_CodecLoad( const char *filename, snd_info_t *info )
{
	snd_stream_t	*stream = S_MP3_CodecOpenStream( filename );
	short			chunk[1152 * 2];
	byte			*buffer;
	int				size, got;

	if ( !stream )
		return NULL;

	size = stream->info.size;
	if ( !size ) {
		while ( ( got = S_MP3_CodecReadStream( stream, sizeof( chunk ), chunk ) ) > 0 )
			size += got;
		S_MP3_CodecCloseStream( stream );
		if ( !size || !( stream = S_MP3_CodecOpenStream( filename ) ) )
			return NULL;
	}

	buffer = Hunk_AllocateTempMemory( size );
	size = S_MP3_CodecReadStream( stream, size, buffer );

	*info = stream->info;
	info->size = size;
	info->samples = size / ( info->width * info->channels );
	S_MP3_CodecCloseStream( stream );
	if ( !size ) {
		Hunk_FreeTempMemory( buffer );
		return NULL;
	}
	return buffer;
}
