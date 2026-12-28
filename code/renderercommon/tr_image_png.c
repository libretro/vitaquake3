/*
===========================================================================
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
/* PNG images, by libretro-common's rpng: decoded into the memory that is
 * handed on, with no image of its own in between. */

#include "tr_once.h"
#include "../qcommon/qcommon.h"

#include <formats/image.h>
#include <formats/rpng.h>

/* The decoder and its memory, kept between images */
static struct rpng_pool r_png_pool;

static byte *R_PNGDecode( rpng_t *rpng, void *file, size_t len, unsigned *width, unsigned *height )
{
	struct rpng_info info;
	void *out  = NULL;
	byte *mine = NULL;
	int   ret;

	if ( !rpng_set_buf_ptr( rpng, file, len ) || !rpng_start( rpng ) )
		return NULL;
	while ( rpng_iterate_image( rpng ) );
	if ( !rpng_is_valid( rpng ) || !rpng_get_info( rpng, &info ) )
		return NULL;
	if ( (uint64_t)info.width * info.height > 0x1FFFFFFF )
		return NULL;

	/* a texture's samples as they are, whatever colours the file says that
	 * they stand for */
	rpng_set_raw_colour( rpng, true );
	mine = Z_TagMalloc( info.width * info.height * 4, TAG_RENDERER );
	if ( rpng_set_output( rpng, (uint32_t *)mine, info.width ) )
	{
		do
			ret = rpng_process_image( rpng, &out, len, width, height, true );
		while ( ret == IMAGE_PROCESS_NEXT );
		if ( ret == IMAGE_PROCESS_END )
			return mine;
	}
	Z_Free( mine );
	return NULL;
}

void R_LoadPNG( const char *name, byte **pic, int *width, int *height )
{
	union
	{
		byte *b;
		void *v;
	} file;
	unsigned w = 0, h = 0;
	rpng_t  *rpng;
	int      len = FS_ReadFile( name, &file.v );

	*pic = NULL;
	if ( !file.b || len < 0 )
		return;

	if ( ( rpng = rpng_alloc_pooled( &r_png_pool ) ) )
	{
		*pic = R_PNGDecode( rpng, file.b, (size_t)len, &w, &h );
		rpng_free( rpng );
	}
	if ( *pic )
	{
		*width  = (int)w;
		*height = (int)h;
	}
	else
		Com_RefPrintf( PRINT_WARNING, "LoadPNG: %s is damaged or not a PNG\n", name );
	FS_FreeFile( file.v );
}

void R_ShutdownPNG( void )
{
	rpng_pool_release( &r_png_pool );
}
