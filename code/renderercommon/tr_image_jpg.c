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

/* JPEG textures through libretro-common's rjpeg, decoded straight into
 * the texture's memory; screenshots and motion JPEG frames through
 * rjpeg_encode, read from the caller's rows with no copy. */

#include "tr_once.h"
#include "../qcommon/qcommon.h"

#include <formats/rjpeg.h>
#include <formats/rjpeg_encode.h>

/* Kept between images: one no bigger than the last needs no memory */
static rjpeg_t *r_jpg_dec;

typedef struct
{
	const char *name;
	byte       *out;
	unsigned    width;
} r_jpg_load_t;

static bool R_JPGSize(void *user, unsigned width, unsigned height)
{
	r_jpg_load_t *l = (r_jpg_load_t *)user;

	if (!width || !height || (uint64_t)width * height > 0x1FFFFFFF)
	{
		Com_RefPrintf(PRINT_WARNING, "LoadJPG: %s has an invalid size %ux%u\n",
				l->name, width, height);
		return false;
	}
	l->out   = Z_TagMalloc( width * height * 4, TAG_RENDERER );
	l->width = width;
	return true;
}

static uint8_t *R_JPGRow(void *user, unsigned y)
{
	r_jpg_load_t *l = (r_jpg_load_t *)user;
	return l->out + (size_t)y * l->width * 4;
}

void R_LoadJPG(const char *filename, unsigned char **pic, int *width, int *height)
{
	union
	{
		byte *b;
		void *v;
	} fbuffer;
	r_jpg_load_t      l;
	struct rjpeg_rows rows;
	unsigned          w = 0, h = 0;
	int               len = FS_ReadFile((char *)filename, &fbuffer.v);

	if (!fbuffer.b || len < 0)
		return;

	if (!r_jpg_dec && !(r_jpg_dec = rjpeg_alloc()))
	{
		FS_FreeFile(fbuffer.v);
		return;
	}

	l.name    = filename;
	l.out     = NULL;
	l.width   = 0;
	rows.size = R_JPGSize;
	rows.row  = R_JPGRow;
	rows.done = NULL;
	rows.user = &l;

	if (rjpeg_decode_rows(r_jpg_dec, fbuffer.b, (size_t)len, true, &rows, &w, &h))
	{
		*pic    = l.out;
		*width  = (int)w;
		*height = (int)h;
	}
	else
	{
		/* a declined size has been reported already */
		if (l.out)
		{
			Z_Free(l.out);
			Com_RefPrintf(PRINT_WARNING, "LoadJPG: %s is damaged\n", filename);
		}
		else if (!w)
			Com_RefPrintf(PRINT_WARNING, "LoadJPG: %s is not a JPEG\n", filename);
	}

	FS_FreeFile(fbuffer.v);
}

void R_ShutdownJPG(void)
{
	if (r_jpg_dec)
		rjpeg_free(r_jpg_dec);
	r_jpg_dec = NULL;
}

/* RGB rows bottom up, as glReadPixels leaves them */
typedef struct
{
	const byte *top;
	size_t      stride;
	unsigned    width;
	unsigned    height;
	unsigned    sub_y; /* chroma rows halved (4:2:0) */
} r_jpg_src_t;

static const byte *R_JPGSrcRow(const r_jpg_src_t *s, unsigned y)
{
	if (y >= s->height)
		y = s->height - 1;
	return s->top - (ptrdiff_t)y * (ptrdiff_t)s->stride;
}

static byte R_JPGClamp(int v)
{
	return v > 255 ? 255 : (byte)v;
}

/* JFIF's full-range BT.601, in 16-bit fixed point */
static void R_JPGBlock(void *user, unsigned c, unsigned x, unsigned y, uint8_t *px)
{
	const r_jpg_src_t *s = (const r_jpg_src_t *)user;
	unsigned i, j;

	if (!c)
	{
		for (j = 0; j < 8; j++)
		{
			const byte *row = R_JPGSrcRow(s, y + j);
			for (i = 0; i < 8; i++)
			{
				unsigned    xx = x + i < s->width ? x + i : s->width - 1;
				const byte *p  = row + xx * 3;
				*px++ = (byte)((19595 * p[0] + 38470 * p[1] + 7471 * p[2] + 32768) >> 16);
			}
		}
		return;
	}

	{
		unsigned cw = (s->width + 1) >> 1;
		unsigned ch = s->sub_y ? (s->height + 1) >> 1 : s->height;

		for (j = 0; j < 8; j++)
		{
			unsigned    cy = y + j < ch ? y + j : ch - 1;
			unsigned    y0 = s->sub_y ? cy << 1 : cy;
			const byte *r0 = R_JPGSrcRow(s, y0);
			const byte *r1 = s->sub_y ? R_JPGSrcRow(s, y0 + 1) : r0;

			for (i = 0; i < 8; i++)
			{
				unsigned    cx = x + i < cw ? x + i : cw - 1;
				unsigned    x0 = cx << 1;
				unsigned    x1 = x0 + 1 < s->width ? x0 + 1 : x0;
				const byte *a  = r0 + x0 * 3, *b = r0 + x1 * 3;
				const byte *d  = r1 + x0 * 3, *e = r1 + x1 * 3;
				/* sums of four samples: 2 more bits of shift */
				int R = a[0] + b[0] + d[0] + e[0];
				int G = a[1] + b[1] + d[1] + e[1];
				int B = a[2] + b[2] + d[2] + e[2];

				if (c == 1)
					*px++ = R_JPGClamp((-11059 * R - 21709 * G + 32768 * B
								+ (128 << 18) + (1 << 17)) >> 18);
				else
					*px++ = R_JPGClamp((32768 * R - 27439 * G - 5329 * B
								+ (128 << 18) + (1 << 17)) >> 18);
			}
		}
	}
}

static rjpeg_encoder_t r_jpg_enc;
static int             r_jpg_enc_quality = -1;

/*
=================
SaveJPGToBuffer

Encodes JPEG from image in image_buffer and writes to buffer.
Expects RGB input data
=================
*/
size_t RE_SaveJPGToBuffer(byte *buffer, size_t bufSize, int quality,
    int image_width, int image_height, byte *image_buffer, int padding)
{
	struct rjpeg_encode_source src;
	r_jpg_src_t                s;
	size_t                     n;

	if (image_width <= 0 || image_height <= 0)
		return 0;

	if (quality < 1)
		quality = 1;
	else if (quality > 100)
		quality = 100;
	if (quality != r_jpg_enc_quality)
	{
		rjpeg_encoder_init(&r_jpg_enc, (unsigned)quality);
		r_jpg_enc_quality = quality;
	}

	s.stride = (size_t)image_width * 3 + padding;
	s.top    = image_buffer + (size_t)(image_height - 1) * s.stride;
	s.width  = (unsigned)image_width;
	s.height = (unsigned)image_height;
	/* high quality keeps chroma's full height */
	s.sub_y  = quality < 85;

	src.block            = R_JPGBlock;
	src.user             = &s;
	src.sampling         = s.sub_y ? RJPEG_ENCODE_420 : RJPEG_ENCODE_422;
	src.grey             = 0;
	src.restart_interval = 0;

	n = rjpeg_encode_blocks(&r_jpg_enc, buffer, bufSize,
			s.width, s.height, &src);
	if (!n)
		Com_RefPrintf(PRINT_WARNING, "SaveJPG: a %dx%d picture did not fit %u bytes\n",
				image_width, image_height, (unsigned)bufSize);
	return n;
}

void RE_SaveJPG(char * filename, int quality, int image_width, int image_height, byte *image_buffer, int padding)
{
	byte  *out;
	size_t bufSize;

	if (image_width <= 0 || image_height <= 0)
		return;

	bufSize = rjpeg_encode_bound((unsigned)image_width, (unsigned)image_height);
	out     = Hunk_AllocateTempMemory((int)bufSize);

	bufSize = RE_SaveJPGToBuffer(out, bufSize, quality, image_width, image_height, image_buffer, padding);
	if (bufSize)
		FS_WriteFile(filename, out, (int)bufSize);

	Hunk_FreeTempMemory(out);
}
