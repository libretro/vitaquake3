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
/* be_aas_lib.h -- what a map's areas and the routes between them are read, worked
 * out, optimized and written with is in the core once (be_aas_file.c,
 * be_aas_reach.c, be_aas_cluster.c, be_aas_optimize.c, all done while a map loads).
 * What runs in every frame is there for Quake III and for Wolfenstein: this is
 * what the first asks of the second. Included by both bot libraries, each with its
 * own be_aas_def.h before it. The two aas_t are the same up to their entities, and
 * an aas_areasettings_t only has something of Wolfenstein's after it. */

#ifndef BE_AAS_LIB_H
#define BE_AAS_LIB_H

typedef struct aas_loadmove_s
{
	vec3_t endpos;			//position at the end of movement prediction
	vec3_t velocity;		//velocity at the end of movement prediction
	int endarea;			//area at end of movement prediction
	int stopevent;			//event that made the prediction stop
	int frames;				//number of frames predicted ahead
} aas_loadmove_t;

typedef struct aas_lib_s
{
	const aas_settings_t *settings;
	int areasettingssize;
	void (QDECL *Error)(char *fmt, ...);
	int (*PointAreaNum)(vec3_t point);
	int (*AreaPresenceType)(int areanum);
	int (*AreaReachability)(int areanum);
	qboolean (*PointInsideFace)(int facenum, vec3_t point, float epsilon);
	int (*TraceAreas)(vec3_t start, vec3_t end, int *areas, vec3_t *points, int maxareas);
	aas_trace_t (*TraceClientBBox)(vec3_t start, vec3_t end, int presencetype, int passent);
	aas_link_t *(*LinkEntityClientBBox)(vec3_t absmins, vec3_t absmaxs, int entnum, int presencetype);
	void (*UnlinkFromAreas)(aas_link_t *areas);
	int (*HorizontalVelocityForJump)(float zvel, vec3_t start, vec3_t end, float *velocity);
	void (*LoadMovement)(aas_loadmove_t *move, vec3_t origin, int onground,
						vec3_t velocity, vec3_t cmdmove, int cmdframes,
						int stopevent, int stopareanum, int visualize);
	void (*PermanentLine)(vec3_t start, vec3_t end, int color);
	//only for rocket jumps, which Wolfenstein's soldiers do not do
	float (*RocketJumpZVelocity)(vec3_t origin);
	float (*BFGJumpZVelocity)(vec3_t origin);
	int (*DropToFloor)(vec3_t origin, vec3_t mins, vec3_t maxs);
	int (*BestReachableArea)(vec3_t origin, vec3_t mins, vec3_t maxs, vec3_t goalorigin);
} aas_lib_t;

//the library that runs, and the world that is worked on (be_aas_reach.c)
extern const aas_lib_t *aasload_lib;
extern aas_t *aasload_world;

#endif
