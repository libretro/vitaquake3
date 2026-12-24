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
/* tr_glfog.c -- Wolfenstein's fog: everything fades to a colour with its
 * distance, all over the map or under water, apart from the fog volumes that
 * it has as well.
 *
 * The game has this from OpenGL's GL_FOG, which no other API has. It is drawn as
 * the fog volumes are here, a pass over what is drawn already, from a texture
 * with how much of it there is at a distance. That is right for each pixel and
 * for any number of stages below; and what is blended fades out instead. The
 * GLSL renderer has no texture for it: its fragment shader works it out. */

#ifdef RENDERER_GL2
#include "../renderergl2/tr_local.h"
#else
#include "../renderergl1/tr_local.h"
#endif

glfog_t			glfogsettings[NUM_FOGS];
glfogType_t		glfogNum = FOG_NONE;

/* what it takes for the drawing that goes on: see RB_GlFogBegin */
static struct {
	qboolean	on;
	qboolean	exponential;
	float		start, scale;		/* of the distance */
	byte		color[4];
} rb_glfog;

/* the texture's exponential half goes as far as this */
#define GLFOG_EXP_MAX	6.0f

/*
==============
R_SetFog

  if fogvar == FOG_CMD_SWITCHFOG {
	fogvar is the command
	var1 is the fog to switch to
	var2 is the time to transition
  }
  else {
	fogvar is the fog that's being set
	var1 is the near fog z value
	var2 is the far fog z value
	rgb = color
	density is density, and is used to derive the values of 'mode', 'drawsky', and 'clearscreen'
  }
==============
*/
void R_SetFog( int fogvar, int var1, int var2, float r, float g, float b, float density ) {
	if ( fogvar != FOG_CMD_SWITCHFOG ) {   // just set the parameters and return

		if ( var1 == 0 && var2 == 0 ) {    // clear this fog
			glfogsettings[fogvar].registered = qfalse;
			return;
		}

		glfogsettings[fogvar].color[0]      = r;
		glfogsettings[fogvar].color[1]      = g;
		glfogsettings[fogvar].color[2]      = b;
		glfogsettings[fogvar].color[3]      = 1;
		glfogsettings[fogvar].start         = var1;
		glfogsettings[fogvar].end           = var2;
		if ( density >= 1 ) {
			glfogsettings[fogvar].mode          = GL_LINEAR;
			glfogsettings[fogvar].drawsky       = qfalse;
			glfogsettings[fogvar].clearscreen   = qtrue;
			glfogsettings[fogvar].density       = 1.0;
		} else
		{
			glfogsettings[fogvar].mode          = GL_EXP;
			glfogsettings[fogvar].drawsky       = qtrue;
			glfogsettings[fogvar].clearscreen   = qfalse;
			glfogsettings[fogvar].density       = density;
		}
		glfogsettings[fogvar].hint          = GL_DONT_CARE;
		glfogsettings[fogvar].registered    = qtrue;

		return;
	}

	// FOG_MAP now used to mean 'no fog'
	if ( var1 == FOG_MAP ) {

		// transitioning from...
		if ( glfogsettings[FOG_CURRENT].registered ) {
			Com_Memcpy( &glfogsettings[FOG_LAST], &glfogsettings[FOG_CURRENT], sizeof( glfog_t ) );
		}

		Com_Memcpy( &glfogsettings[FOG_TARGET], &glfogsettings[glfogNum], sizeof( glfog_t ) );


		// clear, clear, clear
		Com_Memset( &glfogsettings[FOG_MAP], 0, sizeof( glfog_t ) );
//		Com_Memset(&glfogsettings[FOG_CURRENT], 0, sizeof(glfog_t));
		Com_Memset( &glfogsettings[FOG_TARGET], 0, sizeof( glfog_t ) );
//		glfogsettings[FOG_CURRENT].registered = qfalse;
//		glfogsettings[FOG_TARGET].registered = qfalse;
		glfogNum = FOG_NONE;
		return;
	}

	// don't switch to invalid fogs
	if ( glfogsettings[var1].registered != qtrue ) {
		return;
	}


	glfogNum = var1;

	// transitioning to new fog, store the current values as the 'from'

	if ( glfogsettings[FOG_CURRENT].registered ) {
		Com_Memcpy( &glfogsettings[FOG_LAST], &glfogsettings[FOG_CURRENT], sizeof( glfog_t ) );
	} else {
		// if no current fog fall back to world fog
		// FIXME: handle transition if there is no FOG_MAP fog
//		Com_Memcpy(&glfogsettings[FOG_LAST], &glfogsettings[FOG_MAP], sizeof(glfog_t));
		Com_Memcpy( &glfogsettings[FOG_LAST], &glfogsettings[glfogNum], sizeof( glfog_t ) );
	}

	Com_Memcpy( &glfogsettings[FOG_TARGET], &glfogsettings[glfogNum], sizeof( glfog_t ) );

	if ( !var2 ) { // instant
		glfogsettings[FOG_TARGET].startTime = 0;
		glfogsettings[FOG_TARGET].finishTime = 0;
		glfogsettings[FOG_TARGET].dirty = 1;
		glfogsettings[FOG_CURRENT].dirty = 1;
	} else {
		// setup transition times
		glfogsettings[FOG_TARGET].startTime = tr.refdef.time;
		glfogsettings[FOG_TARGET].finishTime = tr.refdef.time + var2;
	}
}

/*
==============
R_SetFrameFog

What it is in this frame, on its way from one to another; and nothing is to be
seen behind it
==============
*/
void R_SetFrameFog( void ) {

	if ( r_speeds->integer == 5 ) {
		if ( !glfogsettings[FOG_TARGET].registered ) {
			ri.Printf( PRINT_ALL, "no fog - calc zFar: %0.1f\n", tr.viewParms.zFar );
			return;
		}
	}

	// still fading
	if ( glfogsettings[FOG_TARGET].finishTime && glfogsettings[FOG_TARGET].finishTime >= tr.refdef.time ) {
		float lerpPos;
		int fadeTime;

		// transitioning from density to distance
		if ( glfogsettings[FOG_LAST].mode == GL_EXP && glfogsettings[FOG_TARGET].mode == GL_LINEAR ) {
			// for now just fast transition to the target when dissimilar fogs are
			Com_Memcpy( &glfogsettings[FOG_CURRENT], &glfogsettings[FOG_TARGET], sizeof( glfog_t ) );
			glfogsettings[FOG_TARGET].finishTime = 0;
		}
		// transitioning from distance to density
		else if ( glfogsettings[FOG_LAST].mode == GL_LINEAR && glfogsettings[FOG_TARGET].mode == GL_EXP ) {
			Com_Memcpy( &glfogsettings[FOG_CURRENT], &glfogsettings[FOG_TARGET], sizeof( glfog_t ) );
			glfogsettings[FOG_TARGET].finishTime = 0;
		}
		// transitioning like fog modes
		else {

			fadeTime = glfogsettings[FOG_TARGET].finishTime - glfogsettings[FOG_TARGET].startTime;
			if ( fadeTime <= 0 ) {
				fadeTime = 1;   // avoid divide by zero


			}
			lerpPos = (float)( tr.refdef.time - glfogsettings[FOG_TARGET].startTime ) / (float)fadeTime;
			if ( lerpPos > 1 ) {
				lerpPos = 1;
			}

			// lerp near/far
			glfogsettings[FOG_CURRENT].start        = glfogsettings[FOG_LAST].start + ( ( glfogsettings[FOG_TARGET].start - glfogsettings[FOG_LAST].start ) * lerpPos );
			glfogsettings[FOG_CURRENT].end          = glfogsettings[FOG_LAST].end + ( ( glfogsettings[FOG_TARGET].end - glfogsettings[FOG_LAST].end ) * lerpPos );

			// lerp color
			glfogsettings[FOG_CURRENT].color[0]     = glfogsettings[FOG_LAST].color[0] + ( ( glfogsettings[FOG_TARGET].color[0] - glfogsettings[FOG_LAST].color[0] ) * lerpPos );
			glfogsettings[FOG_CURRENT].color[1]     = glfogsettings[FOG_LAST].color[1] + ( ( glfogsettings[FOG_TARGET].color[1] - glfogsettings[FOG_LAST].color[1] ) * lerpPos );
			glfogsettings[FOG_CURRENT].color[2]     = glfogsettings[FOG_LAST].color[2] + ( ( glfogsettings[FOG_TARGET].color[2] - glfogsettings[FOG_LAST].color[2] ) * lerpPos );

			glfogsettings[FOG_CURRENT].density      = glfogsettings[FOG_TARGET].density;
			glfogsettings[FOG_CURRENT].mode         = glfogsettings[FOG_TARGET].mode;
			glfogsettings[FOG_CURRENT].registered   = qtrue;

			// if either fog in the transition clears the screen, clear the background this frame to avoid hall of mirrors
			glfogsettings[FOG_CURRENT].clearscreen  = ( glfogsettings[FOG_TARGET].clearscreen || glfogsettings[FOG_LAST].clearscreen );
		}

		glfogsettings[FOG_CURRENT].dirty = 1;
	} else {
		// potential FIXME: since this is the most common occurance, diff first and only set changes
//		if(glfogsettings[FOG_CURRENT].dirty) {
		Com_Memcpy( &glfogsettings[FOG_CURRENT], &glfogsettings[FOG_TARGET], sizeof( glfog_t ) );
		glfogsettings[FOG_CURRENT].dirty = 0;
//		}
	}


	// shorten the far clip if the fog opaque distance is closer than the procedural farcip dist

	if ( glfogsettings[FOG_CURRENT].mode == GL_LINEAR ) {
		if ( glfogsettings[FOG_CURRENT].end < tr.viewParms.zFar ) {
			tr.viewParms.zFar = glfogsettings[FOG_CURRENT].end;
		}
		if ( tr.refdef.rdflags & RDF_SNOOPERVIEW ) {
			tr.viewParms.zFar += 1000;  // zfar out slightly further for snooper.  this works fine with our maps, but could be 'funky' with later maps

		}
	}
//	else
//		glfogsettings[FOG_CURRENT].end = 5;


	if ( r_speeds->integer == 5 ) {
		if ( glfogsettings[FOG_CURRENT].mode == GL_LINEAR ) {
			ri.Printf( PRINT_ALL, "farclip fog - den: %0.1f  calc zFar: %0.1f  fog zfar: %0.1f\n", glfogsettings[FOG_CURRENT].density, tr.viewParms.zFar, glfogsettings[FOG_CURRENT].end );
		} else {
			ri.Printf( PRINT_ALL, "density fog - den: %0.6f  calc zFar: %0.1f  fog zFar: %0.1f\n", glfogsettings[FOG_CURRENT].density, tr.viewParms.zFar, glfogsettings[FOG_CURRENT].end );
		}
	}
}

/*
==============
RB_GlFogBegin

Which one is for what is drawn next, or none
==============
*/
void RB_GlFogBegin( void ) {
	const glfog_t	*fog = NULL;
	float			start, end;

	rb_glfog.on = qfalse;
	if ( !r_wolffog->integer || backEnd.projection2D || ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) )
		return;

	if ( backEnd.refdef.rdflags & RDF_DRAWINGSKY )
		fog = &glfogsettings[FOG_SKY];
	else if ( skyboxportal && ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL ) )
		fog = &glfogsettings[FOG_PORTALVIEW];
	else if ( glfogNum > FOG_NONE )
		fog = &glfogsettings[FOG_CURRENT];
	if ( !fog || !fog->registered )
		return;

	rb_glfog.exponential = fog->mode == GL_EXP;
	if ( rb_glfog.exponential ) {
		rb_glfog.start = 0;
		rb_glfog.scale = ( fog->density ? fog->density : 1.0f ) / GLFOG_EXP_MAX;
	} else {
		/* the snooper scope sees further */
		start = ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) ? fog->end : fog->start;
		end = r_zfar->value ? r_zfar->value
			: ( backEnd.refdef.rdflags & RDF_SNOOPERVIEW ) ? fog->end + 1000 : fog->end;
		rb_glfog.start = start;
		rb_glfog.scale = end - start > 0.01f ? 1.0f / ( end - start ) : 100.0f;
	}
	rb_glfog.color[0] = (byte)( Com_Clamp( 0, 1, fog->color[0] ) * 255 );
	rb_glfog.color[1] = (byte)( Com_Clamp( 0, 1, fog->color[1] ) * 255 );
	rb_glfog.color[2] = (byte)( Com_Clamp( 0, 1, fog->color[2] ) * 255 );
	rb_glfog.color[3] = 255;
	rb_glfog.on = qtrue;
}

/*
==============
RB_GlFogOnShader

Whether what this shader draws is in it: a shader can say that it is not, and
that some of its stages are all the same
==============
*/
qboolean RB_GlFogOnShader( const shader_t *shader ) {
	int i;

	if ( !rb_glfog.on )
		return qfalse;
	if ( !shader->noFog )
		return qtrue;
	for ( i = 0 ; i < MAX_SHADER_STAGES && shader->stages[i] ; i++ )
		if ( shader->stages[i]->isFogged )
			return qtrue;
	return qfalse;
}

#ifndef RENDERER_GL2
/*
==============
R_GlFogImage

At s how much of it there is: along the upper half to 1, below 1 - e^-x
==============
*/
#define GLFOG_IMAGE	256

void R_GlFogImage( byte *data, int *width, int *height ) {
	int x, y;

	for ( y = 0 ; y < 4 ; y++ ) {
		for ( x = 0 ; x < GLFOG_IMAGE ; x++, data += 4 ) {
			const float s = x / (float)( GLFOG_IMAGE - 1 );

			data[0] = data[1] = data[2] = 255;
			data[3] = (byte)( ( y < 2 ? s : 1.0 - exp( -s * GLFOG_EXP_MAX ) ) * 255 + 0.5 );
		}
	}
	*width = GLFOG_IMAGE;
	*height = 4;
}
#endif

/* so much of the distance is in it at v */
static void RB_GlFogVector( vec4_t vec ) {
	vec[0] = -backEnd.or.modelMatrix[2] * rb_glfog.scale;
	vec[1] = -backEnd.or.modelMatrix[6] * rb_glfog.scale;
	vec[2] = -backEnd.or.modelMatrix[10] * rb_glfog.scale;
	vec[3] = ( -backEnd.or.modelMatrix[14] - rb_glfog.start ) * rb_glfog.scale;
}

#ifdef RENDERER_GL2
/*
==============
RB_GlFogOnStage

Whether a stage is to fade itself: there is no pass over what is blended
==============
*/
qboolean RB_GlFogOnStage( const shaderStage_t *pStage ) {
	return tess.glFogged && !tess.shader->fogPass && ( !tess.shader->noFog || pStage->isFogged );
}

void RB_GlFogUniforms( shaderProgram_t *sp, qboolean on ) {
	vec4_t	vec = { 0, 0, 0, 0 };

	if ( on ) {
		RB_GlFogVector( vec );
		if ( rb_glfog.exponential ) {
			VectorScale4( vec, GLFOG_EXP_MAX, vec );
		}
	}
	GLSL_SetUniformVec4( sp, UNIFORM_GLFOGDISTANCE, vec );
	GLSL_SetUniformInt( sp, UNIFORM_FOGMODE, !on ? 0 : rb_glfog.exponential ? 2 : 1 );
}

void RB_GlFogColor( vec4_t color ) {
	int i;

	for ( i = 0 ; i < 4 ; i++ )
		color[i] = rb_glfog.color[i] / 255.0f;
}
#else
/*
==============
RB_GlFogTexCoords

For the pass over what is not blended, and its colour
==============
*/
void RB_GlFogTexCoords( float *st, byte *colors ) {
	const float	t = rb_glfog.exponential ? 0.75f : 0.25f;
	const float	*v = tess.xyz[0];
	vec4_t		vec;
	int			i;

	RB_GlFogVector( vec );
	for ( i = 0 ; i < tess.numVertexes ; i++, v += 4, st += 2, colors += 4 ) {
		/* from the middle of the first texel to that of the last */
		st[0] = ( DotProduct( v, vec ) + vec[3] ) * ( ( GLFOG_IMAGE - 1.0f ) / GLFOG_IMAGE ) + 0.5f / GLFOG_IMAGE;
		st[1] = t;
		Com_Memcpy( colors, rb_glfog.color, 4 );
	}
}

/*
==============
RB_GlFogPlane

The same where the vertexes are in a buffer already: s is a plane's distance,
which the texture matrix or the vertex shader works out
==============
*/
const byte *RB_GlFogPlane( vec4_t plane, float *t ) {
	const float	scale = ( GLFOG_IMAGE - 1.0f ) / GLFOG_IMAGE;

	RB_GlFogVector( plane );
	plane[0] *= scale;
	plane[1] *= scale;
	plane[2] *= scale;
	plane[3] = plane[3] * scale + 0.5f / GLFOG_IMAGE;
	*t = rb_glfog.exponential ? 0.75f : 0.25f;
	return rb_glfog.color;
}

/*
==============
RB_GlFogModulate

What is blended is less there the more of it there is
==============
*/
void RB_GlFogModulate( byte *colors, acff_t adjust ) {
	const float	*v = tess.xyz[0];
	vec4_t		vec;
	int			i;

	if ( adjust == ACFF_NONE )
		return;
	RB_GlFogVector( vec );
	for ( i = 0 ; i < tess.numVertexes ; i++, v += 4, colors += 4 ) {
		float	f = DotProduct( v, vec ) + vec[3];

		if ( f <= 0 )
			continue;
		if ( rb_glfog.exponential )
			f = exp( -f * GLFOG_EXP_MAX );
		else
			f = f < 1 ? 1 - f : 0;
		if ( adjust != ACFF_MODULATE_ALPHA ) {
			colors[0] *= f;
			colors[1] *= f;
			colors[2] *= f;
		}
		if ( adjust != ACFF_MODULATE_RGB )
			colors[3] *= f;
	}
}
#endif
