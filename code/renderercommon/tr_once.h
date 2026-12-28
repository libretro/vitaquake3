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
/* tr_once.h -- what is in the core once for all of its renderers and both
 * engines: the image loaders, the JPEG writer and the noise. They ask the engine
 * itself, and not through ri. */

#ifndef TR_ONCE_H
#define TR_ONCE_H

#include "../qcommon/q_shared.h"

void	R_LoadBMP( const char *name, byte **pic, int *width, int *height );
void	R_LoadJPG( const char *name, byte **pic, int *width, int *height );
void	R_ShutdownJPG( void );
void	R_ShutdownPNG( void );
void	R_LoadPCX( const char *name, byte **pic, int *width, int *height );
void	R_LoadPNG( const char *name, byte **pic, int *width, int *height );
void	R_LoadTGA( const char *name, byte **pic, int *width, int *height );

void	RE_SaveJPG( char *filename, int quality, int image_width, int image_height,
			byte *image_buffer, int padding );
size_t	RE_SaveJPGToBuffer( byte *buffer, size_t bufSize, int quality,
			int image_width, int image_height, byte *image_buffer, int padding );

void	R_NoiseInit( void );
float	R_NoiseGet4f( float x, float y, float z, double t );

#endif
