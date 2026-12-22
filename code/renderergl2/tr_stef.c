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
/* tr_stef.c -- Star Trek: Voyager - Elite Force's entities (see
 * renderercommon/tr_stef.h) */

#include "tr_local.h"

static void STEF_Vertex( int n, const vec3_t xyz, float s, float t, const byte *rgba )
{
	vec3_t	normal;
	int		i;

	VectorCopy( xyz, tess.xyz[n] );
	VectorSubtract( vec3_origin, backEnd.viewParms.or.axis[0], normal );
	R_VaoPackNormal( tess.normal[n], normal );
	VectorSet2( tess.texCoords[n], s, t );
	VectorSet2( tess.lightCoords[n], s, t );
	for ( i = 0; i < 4; i++ )
		tess.color[n][i] = rgba[i] * 257;
}

#include "../renderercommon/tr_stef.h"
