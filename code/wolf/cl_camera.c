/*
===========================================================================

Return to Castle Wolfenstein single player GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.

This file is part of the Return to Castle Wolfenstein single player GPL Source Code (RTCW SP Source Code).

RTCW SP Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

RTCW SP Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with RTCW SP Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the RTCW SP Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the RTCW SP Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/
/* cl_camera.c -- the paths that Wolfenstein's cutscenes send the camera along,
 * and what it looks at: cameras/<name>.camera
 *
 * Both are a place, a line or a b-spline, travelled at a speed that is worked
 * out from the time that they have and that events may change. What moves on is
 * in the savestates: SS_ClCamera, and the zone. */

#include "../client/client.h"

#define MAX_CAMERAS		64		/* cgame's CAM_PRIMARY, and what trains and the like go along */
#define CAMERA_NAME		64

typedef enum {
	PATH_FIXED,
	PATH_INTERPOLATED,
	PATH_SPLINE
} camPathType_t;

typedef enum {
	EVENT_NA,
	EVENT_WAIT,
	EVENT_TARGETWAIT,
	EVENT_SPEED,
	EVENT_TARGET,
	EVENT_SNAPTARGET,
	EVENT_FOV,
	EVENT_CMD,
	EVENT_TRIGGER,
	EVENT_STOP,
	EVENT_CAMERA,
	EVENT_FADEOUT,
	EVENT_FADEIN,
	EVENT_FEATHER
} camEventType_t;

/* so many of a size, in the zone */
typedef struct {
	void	*data;
	int		num, max;
} camList_t;

typedef struct {
	int		start, time;
	float	speed;
} camVelocity_t;

typedef struct {
	camPathType_t	type;
	char			name[CAMERA_NAME];
	int				time;
	int				startTime, lastTime;
	float			baseVelocity;
	float			distance;			/* so far */
	camList_t		velocities;			/* camVelocity_t */
	vec3_t			from, to;			/* from is all that a place has */
	float			granularity;		/* of a spline */
	camList_t		control;			/* vec3_t */
	camList_t		points;				/* vec3_t */
} camPath_t;

typedef struct {
	camEventType_t	type;
	char			param[CAMERA_NAME];
	int				time;
	qboolean		triggered;
} camEvent_t;

typedef struct {
	camPath_t		position;
	camList_t		targets;			/* camPath_t */
	camList_t		events;				/* camEvent_t */
	int				activeTarget;
	float			baseTime, totalTime;	/* seconds */
	int				startTime;
	float			fov, startFov, endFov;
	int				fovStart;
	float			fovLength;
} camera_t;

qboolean loadCamera( int camNum, const char *name );
qboolean getCameraInfo( int camNum, int time, vec3_t *origin, vec3_t *angles, float *fov );

static camera_t	cl_cameras[MAX_CAMERAS];
static int		cl_cameraSkip;			/* msec */
static int		cl_cameraTo;			/* while they are skipped: until when */

SS_REGIONS( SS_ClCamera ) {
	SS_VAR( cl_cameras );
	SS_VAR( cl_cameraSkip );
}

/* A new one at the end, all 0 */
static void *Cam_Append( camList_t *list, int size )
{
	if ( list->num == list->max ) {
		const int	max = list->max ? list->max * 2 : 16;
		void		*data = Z_Malloc( max * size );

		if ( list->data ) {
			Com_Memcpy( data, list->data, list->num * size );
			Z_Free( list->data );
		}
		list->data = data;
		list->max = max;
	}
	return Com_Memset( (byte *)list->data + list->num++ * size, 0, size );
}

static void Cam_FreeList( camList_t *list )
{
	if ( list->data )
		Z_Free( list->data );
	Com_Memset( list, 0, sizeof( *list ) );
}

static void Cam_FreePath( camPath_t *path )
{
	Cam_FreeList( &path->velocities );
	Cam_FreeList( &path->control );
	Cam_FreeList( &path->points );
}

static void Cam_Clear( camera_t *cam )
{
	int i;

	for ( i = 0; i < cam->targets.num; i++ )
		Cam_FreePath( (camPath_t *)cam->targets.data + i );
	Cam_FreePath( &cam->position );
	Cam_FreeList( &cam->targets );
	Cam_FreeList( &cam->events );
	Com_Memset( cam, 0, sizeof( *cam ) );
	cam->baseTime = 30;
	cam->fov = 90;
}

/*
=============================================================================

along a path

=============================================================================
*/

static void Cam_AddVelocity( camPath_t *path, int start, int time, float speed )
{
	camVelocity_t *v = Cam_Append( &path->velocities, sizeof( *v ) );

	v->start = start;
	v->time = time;
	v->speed = speed;
}

static float Cam_Velocity( const camPath_t *path, int t )
{
	const camVelocity_t	*v = path->velocities.data;
	int					i;

	t -= path->startTime;
	for ( i = 0; i < path->velocities.num; i++, v++ )
		if ( t >= v->start && t <= v->start + v->time )
			return v->speed;
	return path->baseVelocity;
}

static void Cam_BuildSpline( camPath_t *path )
{
	const vec3_t	*c = path->control.data;
	int				i, k;
	float			t;

	path->points.num = 0;
	for ( i = 3; i < path->control.num; i++ ) {
		for ( t = 0.0f; t < 1.001f; t += path->granularity ) {
			const double	u = 1 - t, t2 = (double)t * t, t3 = t2 * t;
			const float		w0 = u * u * u / 6;
			const float		w1 = ( 3 * t3 - 6 * t2 + 4 ) / 6;
			const float		w2 = ( -3 * t3 + 3 * t2 + 3 * t + 1 ) / 6;
			const float		w3 = t3 / 6;
			float			*p = Cam_Append( &path->points, sizeof( vec3_t ) );

			for ( k = 0; k < 3; k++ )
				p[k] = c[i - 3][k] * w0 + c[i - 2][k] * w1 + c[i - 1][k] * w2 + c[i][k] * w3;
		}
	}
}

static float Cam_Length( const camPath_t *path )
{
	const vec3_t	*p = path->points.data;
	float			length = 0;
	int				i;

	if ( path->type == PATH_FIXED )
		return 0;
	if ( path->type == PATH_INTERPOLATED )
		return Distance( path->from, path->to );
	for ( i = 1; i < path->points.num; i++ )
		length += Distance( p[i - 1], p[i] );
	return length;
}

static void Cam_StartPath( camPath_t *path, int t )
{
	path->startTime = path->lastTime = t;
	path->distance = 0;
	if ( path->type == PATH_SPLINE && !path->points.num )
		Cam_BuildSpline( path );
	if ( path->type != PATH_FIXED && path->time )
		path->baseVelocity = Cam_Length( path ) / ( path->time / 1000.0f );
}

static void Cam_Position( camPath_t *path, int t, vec3_t out )
{
	const vec3_t	*p;
	float			f;
	double			passed = 0, step = 0;
	int				i;

	VectorCopy( path->from, out );
	if ( path->type == PATH_FIXED )
		return;

	path->distance += ( t - path->lastTime ) / 1000.0f * Cam_Velocity( path, t );
	path->lastTime = t;

	if ( path->type == PATH_INTERPOLATED ) {
		const float length = Cam_Length( path );

		f = length != 0.0f ? path->distance / length : 0;
		f = f > 1 ? 1 : f < 0 ? 0 : f;
		VectorScale( path->from, 1 - f, out );
		VectorMA( out, f, path->to, out );
		return;
	}

	if ( path->type == PATH_SPLINE && !path->points.num )
		Cam_BuildSpline( path );
	p = path->points.data;
	if ( !path->points.num )
		return;
	for ( i = 1; i < path->points.num; i++ ) {
		step = Distance( p[i - 1], p[i] );
		passed += step;
		if ( passed >= path->distance )
			break;
	}
	if ( i >= path->points.num - 1 ) {
		VectorCopy( p[i - 1], out );
		return;
	}
	f = step > 0 ? ( passed - path->distance ) / step : 0;
	VectorScale( p[i], 1 - f, out );
	VectorMA( out, f, p[i - 1], out );
}

/*
=============================================================================

the camera

=============================================================================
*/

static void Cam_TargetByName( camera_t *cam, const char *name )
{
	const camPath_t	*path = cam->targets.data;
	int				i;

	for ( i = 0; i < cam->targets.num; i++ )
		if ( !Q_stricmp( name, path[i].name ) ) {
			cam->activeTarget = i;
			return;
		}
}

/* What the events do to the speed and the times */
static void Cam_Build( camera_t *cam )
{
	const int	loop = 10;
	camEvent_t	*ev = cam->events.data;
	camPath_t	*pos = &cam->position;
	camPath_t	*targets = cam->targets.data;
	float		waits = 0, speed, step;
	int			i, k, t, end, soFar = 0;

	cam->totalTime = cam->baseTime;
	pos->time = cam->totalTime * 1000;
	for ( i = 0; i < cam->events.num; i++ ) {
		ev[i].triggered = qfalse;
		if ( ev[i].type == EVENT_FEATHER ) {
			step = pos->baseVelocity / ( 1000 / loop );
			for ( t = 0, speed = 0; t <= 1000; t += loop ) {
				Cam_AddVelocity( pos, t, loop, speed );
				speed += step;
				if ( speed > pos->baseVelocity )
					speed = pos->baseVelocity;
			}
			t = cam->totalTime * 1000 - 1000;
			for ( end = t + 1000, speed = pos->baseVelocity; t < end; t += loop ) {
				speed -= step;
				if ( speed < 0 )
					speed = 0;
				Cam_AddVelocity( pos, t, loop, speed );
			}
		} else if ( ev[i].type == EVENT_WAIT ) {
			const float	wait = atof( ev[i].param );
			int			steps;

			waits += wait;
			t = ev[i].time > 1000 ? ev[i].time - 1000 : 0;
			speed = pos->baseVelocity;
			steps = ( ev[i].time - t ) / loop;
			step = steps ? speed / steps : 0;
			for ( ; t <= ev[i].time - loop; t += loop, speed -= step )
				Cam_AddVelocity( pos, t, loop, speed );
			Cam_AddVelocity( pos, ev[i].time, wait * 1000, 0 );
			t = ev[i].time + wait * 1000;
			for ( end = t + 1000, speed = 0; t <= end; t += loop, speed += step )
				Cam_AddVelocity( pos, t, loop, speed );
		}
	}
	cam->totalTime += waits;

	/* each target has the time up to where the next one takes over */
	for ( i = 0; i < cam->events.num; i++ ) {
		if ( ev[i].type != EVENT_TARGET )
			continue;
		for ( k = i + 1; k < cam->events.num && ev[k].type != EVENT_TARGET; k++ )
			;
		t = k < cam->events.num ? ev[k].time : (int)( cam->totalTime * 1000 ) - soFar;
		Cam_TargetByName( cam, ev[i].param );
		if ( cam->activeTarget < cam->targets.num )
			targets[cam->activeTarget].time = t;
		soFar += t;
	}
}

static float Cam_Fov( camera_t *cam, int t )
{
	if ( cam->fovLength ) {
		float f = ( t - cam->fovStart ) / cam->fovLength;

		f = f < 0 ? 0 : f > 1 ? 1 : f;
		cam->fov = cam->startFov + ( cam->endFov - cam->startFov ) * f;
		if ( f == 1 )
			cam->fovLength = 0;
	}
	return cam->fov;
}

static void Cam_SetFov( camera_t *cam, float from, float to, int start, float seconds )
{
	cam->startFov = from;
	cam->endFov = to;
	cam->fovStart = start;
	cam->fovLength = seconds * 1000;
}

void startCamera( int camNum, int time )
{
	camera_t *cam;

	if ( camNum < 0 || camNum >= MAX_CAMERAS )
		return;
	cam = &cl_cameras[camNum];
	Cam_FreeList( &cam->position.velocities );
	Cam_StartPath( &cam->position, time );
	Cam_Build( cam );
	Cam_SetFov( cam, 90, 90, time, 0 );
	cam->startTime = time;

	/* After a savestate the cutscene goes on where it was. What happens on
	 * its way adds up, so all of it is gone through. */
	if ( camNum == 0 && cl_cameraSkip > 0 ) {
		const int	skip = cl_cameraSkip;
		vec3_t		origin, angles;
		float		fov;
		int			at;

		cl_cameraSkip = 0;
		cl_cameraTo = time;
		startCamera( camNum, time - skip );
		for ( at = time - skip; at < time; at += 16 )
			if ( !getCameraInfo( camNum, at, &origin, &angles, &fov ) )
				break;
		cl_cameraTo = 0;
	}
}

void Cam_Skip( int msec )
{
	cl_cameraSkip = msec;
}

/* qfalse when its time is over, or something stops it */
qboolean getCameraInfo( int camNum, int time, vec3_t *origin, vec3_t *angles, float *fov )
{
	camera_t	*cam;
	camEvent_t	*ev;
	vec3_t		pos, dir;
	int			i;

	if ( camNum < 0 || camNum >= MAX_CAMERAS )
		return qfalse;
	cam = &cl_cameras[camNum];
	if ( ( time - cam->startTime ) / 1000 > cam->totalTime )
		return qfalse;

	ev = cam->events.data;
	for ( i = 0; i < cam->events.num; i++ ) {
		float	first = 0, second = 0;
		char	name[CAMERA_NAME] = "";
		int		num;

		if ( ev[i].triggered || time < cam->startTime + ev[i].time )
			continue;
		ev[i].triggered = qtrue;
		switch ( ev[i].type ) {
		case EVENT_TARGET:
			Cam_TargetByName( cam, ev[i].param );
			if ( cam->activeTarget < cam->targets.num )
				Cam_StartPath( (camPath_t *)cam->targets.data + cam->activeTarget, cam->startTime + ev[i].time );
			break;
		case EVENT_FOV:
			first = 90;
			sscanf( ev[i].param, "%f%*[ \t,]%f", &first, &second );
			Cam_SetFov( cam, Cam_Fov( cam, time ), first, time, second );
			break;
		case EVENT_FADEIN:
		case EVENT_FADEOUT:
			first = atof( ev[i].param );
			if ( cl_cameraTo )		/* what is left of it */
				first = MAX( 0, first - ( cl_cameraTo - cam->startTime - ev[i].time ) / 1000.0f );
			Cbuf_AddText( va( "fade 0 0 0 %d %f\n", ev[i].type == EVENT_FADEIN ? 0 : 255, first ) );
			Cbuf_Execute();
			break;
		case EVENT_CAMERA:
			if ( sscanf( ev[i].param, "%d%*[ \t,]%63s", &num, name ) != 2 ) {
				num = 0;
				Q_strncpyz( name, ev[i].param, sizeof( name ) );
			}
			loadCamera( num, va( "cameras/%s.camera", name ) );
			startCamera( camNum, time );
			return qtrue;
		case EVENT_STOP:
			return qfalse;
		default:
			break;
		}
	}

	Cam_Position( &cam->position, time, pos );
	*fov = Cam_Fov( cam, time );
	VectorClear( dir );
	if ( cam->activeTarget < cam->targets.num ) {
		Cam_Position( (camPath_t *)cam->targets.data + cam->activeTarget, time, dir );
		VectorSubtract( dir, pos, dir );
		VectorNormalize( dir );
	}
	VectorCopy( pos, *origin );
	( *angles )[YAW] = atan2( dir[1], dir[0] ) * 180 / 3.14159;
	( *angles )[PITCH] = asin( dir[2] ) * 180 / 3.14159;
	return qtrue;
}

/*
=============================================================================

the files

=============================================================================
*/

/* ( x y z ), after the first bracket or before it */
static void Cam_ParseVector( char **text, qboolean opened, vec3_t v )
{
	int i;

	if ( !opened )
		COM_ParseExt( text, qtrue );
	for ( i = 0; i < 3; i++ )
		v[i] = atof( COM_ParseExt( text, qtrue ) );
	COM_ParseExt( text, qtrue );
}

static void Cam_ParsePath( char **text, camPath_t *path, camPathType_t type )
{
	int depth = 0;

	path->type = type;
	path->granularity = 0.025f;
	for ( ;; ) {
		char	key[CAMERA_NAME];
		char	*token = COM_ParseExt( text, qtrue );

		if ( !token[0] )
			return;
		if ( token[0] == '{' ) {
			depth++;
		} else if ( token[0] == '}' ) {
			if ( --depth <= 0 )
				return;
		} else if ( token[0] == '(' ) {
			Cam_ParseVector( text, qtrue, Cam_Append( &path->control, sizeof( vec3_t ) ) );
		} else {
			Q_strncpyz( key, token, sizeof( key ) );
			if ( !Q_stricmp( key, "target" ) ) {
				continue;
			} else if ( !Q_stricmp( key, "pos" ) || !Q_stricmp( key, "startPos" ) ) {
				Cam_ParseVector( text, qfalse, path->from );
				continue;
			} else if ( !Q_stricmp( key, "endPos" ) ) {
				Cam_ParseVector( text, qfalse, path->to );
				continue;
			}
			token = COM_ParseExt( text, qfalse );	/* there may be none */
			if ( !Q_stricmp( key, "time" ) ) {
				path->time = atoi( token );
			} else if ( !Q_stricmp( key, "name" ) && depth == 1 ) {
				Q_strncpyz( path->name, token, sizeof( path->name ) );
			} else if ( !Q_stricmp( key, "baseVelocity" ) ) {
				path->baseVelocity = atof( token );
			} else if ( !Q_stricmp( key, "granularity" ) ) {
				path->granularity = atof( token );
				if ( !( path->granularity >= 0.001f ) )
					path->granularity = 0.025f;
			} else if ( !Q_stricmp( key, "velocity" ) ) {
				const int	start = atoi( token );
				const int	time = atoi( COM_ParseExt( text, qfalse ) );

				Cam_AddVelocity( path, start, time, atof( COM_ParseExt( text, qfalse ) ) );
			}
		}
	}
}

qboolean loadCamera( int camNum, const char *name )
{
	camera_t	*cam;
	void		*file;
	char		*text, *token;
	qboolean	placed = qfalse;

	if ( camNum < 0 || camNum >= MAX_CAMERAS )
		return qfalse;
	cam = &cl_cameras[camNum];
	Cam_Clear( cam );
	FS_ReadFile( name, &file );
	if ( !file )
		return qfalse;

	text = file;
	COM_BeginParseSession( name );
	while ( ( token = COM_ParseExt( &text, qtrue ) )[0] ) {
		const char *kind = strchr( token, '_' );

		if ( !Q_stricmp( token, "time" ) ) {
			cam->baseTime = atof( COM_ParseExt( &text, qtrue ) );
		} else if ( kind && ( !Q_stricmpn( token, "camera_", 7 ) || !Q_stricmpn( token, "target_", 7 ) ) ) {
			const camPathType_t type = !Q_stricmp( kind, "_fixed" ) ? PATH_FIXED
				: !Q_stricmp( kind, "_interpolated" ) ? PATH_INTERPOLATED : PATH_SPLINE;

			if ( token[0] == 't' || token[0] == 'T' ) {
				Cam_ParsePath( &text, Cam_Append( &cam->targets, sizeof( camPath_t ) ), type );
			} else {
				Cam_FreePath( &cam->position );
				Com_Memset( &cam->position, 0, sizeof( cam->position ) );
				Cam_ParsePath( &text, &cam->position, type );
				placed = qtrue;
			}
		} else if ( !Q_stricmp( token, "event" ) || !Q_stricmp( token, "fov" ) ) {
			camEvent_t *ev = !Q_stricmp( token, "event" ) ? Cam_Append( &cam->events, sizeof( *ev ) ) : NULL;

			COM_ParseExt( &text, qtrue );
			while ( ( token = COM_ParseExt( &text, qtrue ) )[0] && token[0] != '}' ) {
				char key[CAMERA_NAME];

				Q_strncpyz( key, token, sizeof( key ) );
				token = COM_ParseExt( &text, qfalse );
				if ( ev ) {
					if ( !Q_stricmp( key, "type" ) )
						ev->type = atoi( token );
					else if ( !Q_stricmp( key, "param" ) )
						Q_strncpyz( ev->param, token, sizeof( ev->param ) );
					else if ( !Q_stricmp( key, "time" ) )
						ev->time = atoi( token );
				} else if ( !Q_stricmp( key, "fov" ) ) {
					cam->fov = atof( token );
				}
			}
		}
	}
	FS_FreeFile( file );
	if ( !placed )
		Com_Printf( "no camera position specified\n" );
	return qtrue;
}
