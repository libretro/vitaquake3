/*
===========================================================================
The non-GL backends of renderergl1: what they share. See tr_hwr.h.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_HWR

qboolean             hwr_active;
hwr_state_t          hwr;
const hwr_backend_t *hwr_backend;

/*
===============================================================================
matrices
===============================================================================
*/

/* out = a * b, column-major as GL keeps them */
static void HWR_MatMul( const float *a, const float *b, float *out )
{
	int r, c;

	for ( c = 0; c < 4; c++ )
		for ( r = 0; r < 4; r++ )
			out[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1] +
				a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
}

static qboolean HWR_MatInvert( const float *m, float *out )
{
	float inv[16], det;
	int i;

	inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
	inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
	inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
	inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
	inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
	inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
	inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
	inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
	inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
	inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
	inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
	inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];
	inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
	inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
	inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
	inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];

	det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if ( det == 0.0f )
		return qfalse;
	det = 1.0f / det;
	for ( i = 0; i < 16; i++ )
		out[i] = inv[i] * det;
	return qtrue;
}

void HWR_ComputeMvp( const float *correction, float *mvp )
{
	float proj[16], apiProj[16];

	memcpy( proj, hwr.proj, sizeof( proj ) );

	/* GL's user clip plane, as an oblique near plane (Lengyel): no device
	 * feature needed. Only for perspective views with the eye behind the
	 * plane, which is what a portal or mirror gives. */
	if ( hwr.clipEnabled && proj[11] != 0.0f && hwr.clipPlane[3] < 0.0f )
	{
		const float *c = hwr.clipPlane;
		float q[4], d, s;

		q[0] = ( ( c[0] > 0.0f ? 1.0f : c[0] < 0.0f ? -1.0f : 0.0f ) + proj[8] ) / proj[0];
		q[1] = ( ( c[1] > 0.0f ? 1.0f : c[1] < 0.0f ? -1.0f : 0.0f ) + proj[9] ) / proj[5];
		q[2] = -1.0f;
		q[3] = ( 1.0f + proj[10] ) / proj[14];
		d = c[0] * q[0] + c[1] * q[1] + c[2] * q[2] + c[3] * q[3];
		if ( d != 0.0f )
		{
			s = 2.0f / d;
			proj[2]  = c[0] * s;
			proj[6]  = c[1] * s;
			proj[10] = c[2] * s + 1.0f;
			proj[14] = c[3] * s;
		}
	}

	/* a frontend's temporal upscaler: this frame's jitter */
	UPS_ApplyJitter( proj );

	if ( correction )
	{
		HWR_MatMul( correction, proj, apiProj );
		HWR_MatMul( apiProj, hwr.modelview, mvp );
	}
	else
		HWR_MatMul( proj, hwr.modelview, mvp );
}

void HWR_TopDownRect( const int *gl, int *px, int *py, int *pw, int *ph )
{
	int x = gl[0], y = hwr.height - ( gl[1] + gl[3] ), w = gl[2], h = gl[3];
	int x0, y0, x1, y1;

	/* the GL rectangle, flipped, within the frame */
	if ( x < 0 ) { w += x; x = 0; }
	if ( y < 0 ) { h += y; y = 0; }
	if ( x + w > hwr.width )  w = hwr.width - x;
	if ( y + h > hwr.height ) h = hwr.height - y;
	if ( w < 0 ) w = 0;
	if ( h < 0 ) h = 0;
	if ( hwr.renderWidth == hwr.width && hwr.renderHeight == hwr.height )
	{
		*px = x;
		*py = y;
		*pw = w;
		*ph = h;
		return;
	}
	/* in render pixels: edges that meet in the game's meet in these */
	x0 = (int)( x * hwr.renderScale[0] + 0.5f );
	x1 = (int)( ( x + w ) * hwr.renderScale[0] + 0.5f );
	y0 = (int)( y * hwr.renderScale[1] + 0.5f );
	y1 = (int)( ( y + h ) * hwr.renderScale[1] + 0.5f );
	*px = x0;
	*py = y0;
	*pw = x1 - x0;
	*ph = y1 - y0;
}

void HWR_TopDownViewport( float *v )
{
	v[0] = (float)hwr.viewport[0] * hwr.renderScale[0];
	v[1] = (float)( hwr.height - ( hwr.viewport[1] + hwr.viewport[3] ) ) * hwr.renderScale[1];
	v[2] = (float)hwr.viewport[2] * hwr.renderScale[0];
	v[3] = (float)hwr.viewport[3] * hwr.renderScale[1];
}

void HWR_FrameSize( int *width, int *height )
{
	if ( !hwr_active || hwr.renderWidth <= 0 || hwr.renderHeight <= 0 )
		return;
	*width  = hwr.renderWidth;
	*height = hwr.renderHeight;
}

/*
===============================================================================
state
===============================================================================
*/

void HWR_ResetState( int width, int height )
{
	memset( &hwr, 0, sizeof( hwr ) );
	hwr.width  = width;
	hwr.height = height;
	hwr.renderWidth    = width;
	hwr.renderHeight   = height;
	hwr.renderScale[0] = hwr.renderScale[1] = 1.0f;
	hwr.tcScale[0] = hwr.tcScale[1] = 1.0f;
	hwr.depthRange[1] = 1.0f;
	hwr.viewport[2] = hwr.scissor[2] = width;
	hwr.viewport[3] = hwr.scissor[3] = height;
	hwr.textureMode = 3;
	hwr.dirty = HWR_DIRTY_ALL;
}

void HWR_SetProjection( const float *m )
{
	memcpy( hwr.proj, m, sizeof( hwr.proj ) );
	hwr.dirty |= HWR_DIRTY_MVP;
}

void HWR_SetModelview( const float *m )
{
	memcpy( hwr.modelview, m, sizeof( hwr.modelview ) );
	hwr.dirty |= HWR_DIRTY_MVP;
}

void HWR_GetModelview( float *m )
{
	memcpy( m, hwr.modelview, sizeof( hwr.modelview ) );
}

void HWR_GetProjection( float *m )
{
	memcpy( m, hwr.proj, sizeof( hwr.proj ) );
}

void HWR_TranslateModelview( float x, float y, float z )
{
	float *m = hwr.modelview;
	int r;

	for ( r = 0; r < 4; r++ )
		m[12 + r] += m[r] * x + m[4 + r] * y + m[8 + r] * z;
	hwr.dirty |= HWR_DIRTY_MVP;
}

void HWR_SetOrtho( float left, float right, float bottom, float top, float zNear, float zFar )
{
	float m[16];

	memset( m, 0, sizeof( m ) );
	m[0]  = 2.0f / ( right - left );
	m[5]  = 2.0f / ( top - bottom );
	m[10] = -2.0f / ( zFar - zNear );
	m[12] = -( right + left ) / ( right - left );
	m[13] = -( top + bottom ) / ( top - bottom );
	m[14] = -( zFar + zNear ) / ( zFar - zNear );
	m[15] = 1.0f;
	HWR_SetProjection( m );
}

void HWR_SetClipPlane( const double *plane )
{
	float inv[16];
	int j;

	hwr.dirty |= HWR_DIRTY_MVP;
	if ( !plane || !HWR_MatInvert( hwr.modelview, inv ) )
	{
		hwr.clipEnabled = qfalse;
		return;
	}
	/* to eye space, as glClipPlane does: the plane times the inverse */
	for ( j = 0; j < 4; j++ )
		hwr.clipPlane[j] = (float)( plane[0] * inv[j * 4 + 0] + plane[1] * inv[j * 4 + 1] +
			plane[2] * inv[j * 4 + 2] + plane[3] * inv[j * 4 + 3] );
	hwr.clipEnabled = qtrue;
}

void HWR_SetViewport( int x, int y, int width, int height )
{
	hwr.viewport[0] = x;
	hwr.viewport[1] = y;
	hwr.viewport[2] = width;
	hwr.viewport[3] = height;
	hwr.dirty |= HWR_DIRTY_VIEWPORT;
}

void HWR_SetScissor( int x, int y, int width, int height )
{
	hwr.scissor[0] = x;
	hwr.scissor[1] = y;
	hwr.scissor[2] = width;
	hwr.scissor[3] = height;
	hwr.dirty |= HWR_DIRTY_SCISSOR;
}

void HWR_SetDepthRange( float zNear, float zFar )
{
	hwr.depthRange[0] = zNear;
	hwr.depthRange[1] = zFar;
	hwr.dirty |= HWR_DIRTY_VIEWPORT;
}

void HWR_SetState( unsigned long stateBits )
{
	hwr.stateBits = stateBits;
}

void HWR_SetCull( int cull )
{
	hwr.cull = cull;
}

void HWR_SetPolygonOffset( qboolean enable, float factor, float units )
{
	hwr.polygonOffset = enable;
	if ( enable && ( factor != hwr.offsetFactor || units != hwr.offsetUnits ) )
	{
		hwr.offsetFactor = factor;
		hwr.offsetUnits  = units;
		hwr.dirty |= HWR_DIRTY_BIAS;
	}
}

void HWR_BindImage( int texnum )
{
	hwr.texnum = texnum;
}

void HWR_SetTexCoordScale( float s, float t )
{
	if ( hwr.tcOther || s != hwr.tcScale[0] || t != hwr.tcScale[1] )
	{
		hwr.tcOther = qfalse;
		hwr.tcScale[0] = s;
		hwr.tcScale[1] = t;
		hwr.tcScale[2] = hwr.tcScale[3] = 0.0f;
		memset( hwr.tcPlane, 0, sizeof( hwr.tcPlane ) );
		hwr.dirty |= HWR_DIRTY_TCSCALE;
	}
}

void HWR_SetTexCoordScaleOffset( const float *scale, const float *offset )
{
	HWR_SetTexCoordScale( scale[0], scale[1] );
	if ( offset[0] || offset[1] )
	{
		/* as HWR_SetTexCoordPlane, the same for each position */
		hwr.tcOther    = qtrue;
		hwr.tcPlane[3] = offset[0];
		hwr.tcScale[3] = offset[1];
		hwr.dirty |= HWR_DIRTY_TCSCALE;
	}
}

void HWR_SetTexCoordPlane( const float *plane, float t )
{
	hwr.tcOther = qtrue;
	hwr.tcScale[0] = hwr.tcScale[1] = hwr.tcScale[2] = 0.0f;
	hwr.tcScale[3] = t;
	memcpy( hwr.tcPlane, plane, sizeof( hwr.tcPlane ) );
	hwr.dirty |= HWR_DIRTY_TCSCALE;
}

void HWR_TextureMode( int mode )
{
	if ( mode >= 0 && mode < 6 )
		hwr.textureMode = mode;
}

void HWR_SetImageClamp( int texnum, qboolean clamp )
{
	if ( texnum > 0 && texnum < HWR_MAX_IMAGES )
		hwr.clamp[texnum] = clamp;
}

int HWR_Sampler( int texnum, qboolean mipmapped )
{
	int sampler = mipmapped ? hwr.textureMode : HWR_FILTERS - 1;

	if ( texnum > 0 && texnum < HWR_MAX_IMAGES && hwr.clamp[texnum] )
		sampler += HWR_FILTERS;
	return sampler;
}

/*
===============================================================================
pipeline keys
===============================================================================
*/

int HWR_BlendFactor( uint32_t key, qboolean src )
{
	if ( src )
	{
		switch ( key & GLS_SRCBLEND_BITS )
		{
		case GLS_SRCBLEND_ZERO:                return HWR_BLEND_ZERO;
		case GLS_SRCBLEND_ONE:                 return HWR_BLEND_ONE;
		case GLS_SRCBLEND_DST_COLOR:           return HWR_BLEND_DST_COLOR;
		case GLS_SRCBLEND_ONE_MINUS_DST_COLOR: return HWR_BLEND_ONE_MINUS_DST_COLOR;
		case GLS_SRCBLEND_SRC_ALPHA:           return HWR_BLEND_SRC_ALPHA;
		case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA: return HWR_BLEND_ONE_MINUS_SRC_ALPHA;
		case GLS_SRCBLEND_DST_ALPHA:           return HWR_BLEND_DST_ALPHA;
		case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA: return HWR_BLEND_ONE_MINUS_DST_ALPHA;
		case GLS_SRCBLEND_ALPHA_SATURATE:      return HWR_BLEND_SRC_ALPHA_SATURATE;
		default:                               return HWR_BLEND_ONE;
		}
	}
	switch ( key & GLS_DSTBLEND_BITS )
	{
	case GLS_DSTBLEND_ZERO:                return HWR_BLEND_ZERO;
	case GLS_DSTBLEND_ONE:                 return HWR_BLEND_ONE;
	case GLS_DSTBLEND_SRC_COLOR:           return HWR_BLEND_SRC_COLOR;
	case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR: return HWR_BLEND_ONE_MINUS_SRC_COLOR;
	case GLS_DSTBLEND_SRC_ALPHA:           return HWR_BLEND_SRC_ALPHA;
	case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA: return HWR_BLEND_ONE_MINUS_SRC_ALPHA;
	case GLS_DSTBLEND_DST_ALPHA:           return HWR_BLEND_DST_ALPHA;
	case GLS_DSTBLEND_ONE_MINUS_DST_ALPHA: return HWR_BLEND_ONE_MINUS_DST_ALPHA;
	default:                               return HWR_BLEND_ZERO;
	}
}

uint32_t HWR_Key( unsigned long stateBits, int cull, qboolean polygonOffset, int layout,
		qboolean lines )
{
	uint32_t key = (uint32_t)( stateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) );

	if ( stateBits & GLS_DEPTHMASK_TRUE )
		key |= HWR_KEY_DEPTHMASK;
	if ( stateBits & GLS_DEPTHTEST_DISABLE )
		key |= HWR_KEY_NODEPTHTEST;
	if ( stateBits & GLS_DEPTHFUNC_EQUAL )
		key |= HWR_KEY_DEPTHEQUAL;
	switch ( stateBits & GLS_ATEST_BITS )
	{
	case GLS_ATEST_GT_0:  key |= 1u << HWR_KEY_ATEST_SHIFT; break;
	case GLS_ATEST_LT_80: key |= 2u << HWR_KEY_ATEST_SHIFT; break;
	case GLS_ATEST_GE_80: key |= 3u << HWR_KEY_ATEST_SHIFT; break;
	default: break;
	}
	key |= (uint32_t)cull << HWR_KEY_CULL_SHIFT;
	if ( polygonOffset )
		key |= HWR_KEY_POLYOFFSET;
	key |= (uint32_t)HWR_LAYOUT_BASE( layout ) << HWR_KEY_LAYOUT_SHIFT;
	if ( layout & HWR_LAYOUT_TC_LIGHTMAP )
		key |= HWR_KEY_TC_LIGHTMAP;
	if ( layout & HWR_LAYOUT_FOG )
		key |= HWR_KEY_FOG;
	if ( layout & HWR_LAYOUT_LIGHTMAPPED )
		key |= HWR_KEY_LIGHTMAPPED;
	if ( layout & HWR_LAYOUT_MODEL )
		key |= HWR_KEY_MODEL;
	if ( layout & HWR_LAYOUT_BONES )
		key |= HWR_KEY_BONES;
	if ( lines )
		key |= HWR_KEY_LINES;
	return key;
}

static void HWR_PrecreateBits( unsigned long bits, int cullType, qboolean polygonOffset, int layout )
{
	if ( cullType == CT_TWO_SIDED )
	{
		hwr_backend->Precreate( HWR_Key( bits, HWR_CULL_NONE, polygonOffset, layout, qfalse ) );
		return;
	}
	/* a mirror view culls the other side */
	hwr_backend->Precreate( HWR_Key( bits, HWR_CULL_FRONT, polygonOffset, layout, qfalse ) );
	hwr_backend->Precreate( HWR_Key( bits, HWR_CULL_BACK, polygonOffset, layout, qfalse ) );
}

/* Whether shaders get the pipelines for models that bones move as well: from
 * the first such model on (HWR_PrecreateBones) */
static qboolean hwr_bonesPrecreated;

static unsigned long HWR_FogBits( const shader_t *shader )
{
	return GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
		( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 );
}

static void HWR_PrecreateBonesOf( const shader_t *shader )
{
	int i;

	if ( !shader->modelGpu || shader->lightmapIndex != LIGHTMAP_NONE )
		return;
	for ( i = 0; i < MAX_SHADER_STAGES && shader->stages[i] && shader->stages[i]->active; i++ )
		HWR_PrecreateBits( shader->stages[i]->stateBits, shader->cullType, shader->polygonOffset,
			HWR_LAYOUT_MODEL | HWR_LAYOUT_BONES );
	if ( shader->fogPass )
	{
#ifdef WOLF
		HWR_PrecreateBits( HWR_FogBits( shader ), shader->cullType, shader->polygonOffset,
			HWR_LAYOUT_MODEL | HWR_LAYOUT_BONES );
#endif
		HWR_PrecreateBits( HWR_FogBits( shader ), shader->cullType, shader->polygonOffset,
			HWR_LAYOUT_MODEL | HWR_LAYOUT_BONES | HWR_LAYOUT_FOG );
	}
}

void HWR_PrecreateBones( void )
{
	int i;

	if ( hwr_bonesPrecreated || !hwr_active || !hwr_backend || !hwr_backend->CreateModelVbo )
		return;
	hwr_bonesPrecreated = qtrue;
	/* any of them can be a skin of it */
	for ( i = 0; i < tr.numShaders; i++ )
		HWR_PrecreateBonesOf( tr.shaders[i] );
}

void HWR_PrecreatePipelines( const shader_t *shader )
{
	int i;

	if ( !hwr_active || !hwr_backend || !shader )
		return;

	if ( shader->optimalStageIteratorFunc == RB_StageIteratorLightmappedMultitexture )
	{
		HWR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse, HWR_LAYOUT_STREAM );
		if ( shader->staticVbo )
		{
			HWR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse, HWR_LAYOUT_WORLD_CONST );
			HWR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse,
				HWR_LAYOUT_WORLD_CONST | HWR_LAYOUT_TC_LIGHTMAP );
		}
	}

	for ( i = 0; i < MAX_SHADER_STAGES; i++ )
	{
		const shaderStage_t *stage = shader->stages[i];

		if ( !stage || !stage->active )
			break;
		HWR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
		if ( shader->lightmappedPair && i < 2 )
		{
			/* RB_VboLightmapped draws both */
			if ( i == 0 )
				HWR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_LIGHTMAPPED |
					( stage->vboVertexColor || shader->stages[1]->vboVertexColor ? HWR_LAYOUT_WORLD : HWR_LAYOUT_WORLD_CONST ) );
		}
		else if ( shader->staticVbo )
		{
			int layout = stage->vboVertexColor ? HWR_LAYOUT_WORLD : HWR_LAYOUT_WORLD_CONST;
			int b;

			/* each bundle drawn reads its own coordinates */
			for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ )
				if ( b == 0 || stage->bundle[b].image[0] )
					HWR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset,
						layout | ( stage->bundle[b].tcGen == TCGEN_LIGHTMAP ? HWR_LAYOUT_TC_LIGHTMAP : 0 ) );
		}
	}

	/* the models that have it: those of the world have lightmaps */
	if ( shader->modelGpu && shader->lightmapIndex == LIGHTMAP_NONE && hwr_backend->CreateModelVbo )
	{
		for ( i = 0; i < MAX_SHADER_STAGES && shader->stages[i] && shader->stages[i]->active; i++ )
			HWR_PrecreateBits( shader->stages[i]->stateBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_MODEL );
		if ( shader->fogPass )
		{
			const unsigned long fogBits = HWR_FogBits( shader );

#ifdef WOLF
			HWR_PrecreateBits( fogBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_MODEL );
#endif
			HWR_PrecreateBits( fogBits, shader->cullType, shader->polygonOffset, HWR_LAYOUT_MODEL | HWR_LAYOUT_FOG );
		}
		if ( hwr_bonesPrecreated )
			HWR_PrecreateBonesOf( shader );
	}

	/* the dynamic light and fog passes drawn over it */
	if ( shader->sort <= SS_OPAQUE )
	{
		HWR_PrecreateBits( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
		HWR_PrecreateBits( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
		if ( shader->staticVbo )
		{
			HWR_PrecreateBits( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
				shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_LIGHT );
			HWR_PrecreateBits( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
				shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_LIGHT );
		}
	}
	if ( shader->fogPass )
		HWR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_STREAM );
	if ( shader->fogPass && shader->staticVboFog )
		HWR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_CONST | HWR_LAYOUT_FOG );
#ifdef WOLF
	if ( shader->fogPass && shader->staticVbo )
		HWR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, HWR_LAYOUT_WORLD_CONST );
#endif
}

/* The ones drawn outside any shader's stages */
static void HWR_PrecreateFixedPipelines( void )
{
	/* 2D, cinematics, the image list */
	HWR_PrecreateBits( GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA,
		CT_TWO_SIDED, qfalse, HWR_LAYOUT_STREAM );
	/* the sky box */
	HWR_PrecreateBits( 0, CT_FRONT_SIDED, qfalse, HWR_LAYOUT_STREAM );
}

void HWR_SavePipelineCache( void )
{
	if ( hwr_active && hwr_backend )
		hwr_backend->SavePipelineCache();
}

/*
===============================================================================
the frame and its memory
===============================================================================
*/

void HWR_RingReset( hwr_ring_t *ring, byte *mapped, size_t size )
{
	ring->mapped     = mapped;
	ring->size       = mapped ? size : 0;
	ring->used       = 0;
	ring->flushed    = 0;
	ring->overflowed = qfalse;
}

/* Nothing of tess may stay in a frame's memory once the frame is gone. */
static void HWR_ForgetFrameMemory( void )
{
	tess.xyz     = tess.xyzStorage;
	tess.indexes = tess.indexStorage;
	memset( &hwr.xyz, 0, sizeof( hwr.xyz ) );
	memset( &hwr.tessIndexes, 0, sizeof( hwr.tessIndexes ) );
	memset( &hwr.scratchIndexes, 0, sizeof( hwr.scratchIndexes ) );
	hwr.streamColors = hwr.streamTexCoords = NULL;
	hwr.worldColorSet = qfalse;
}

static qboolean HWR_Ready( void )
{
	if ( !hwr_active || !hwr_backend )
		return qfalse;
	if ( !hwr.frameOpen )
	{
		UPS_BeginFrame();
		hwr_backend->BeginFrame();
		if ( !hwr.frameOpen )
			return qfalse;
		hwr.batch++;
		hwr.drawn  = qfalse;
		hwr.dirty  = HWR_DIRTY_ALL;
		hwr.src[0] = hwr.src[1] = hwr.src[2] = -1;
		HWR_ForgetFrameMemory();
	}
	return qtrue;
}

static byte *HWR_RingTake( hwr_ring_t *ring, size_t size, size_t align, size_t *offset,
	const char *what )
{
	size_t at = ( ring->used + align - 1 ) & ~( align - 1 );

	if ( at + size > ring->size )
	{
		/* the backend grows it before this ring's next frame; this one
		 * loses the draw */
		if ( !ring->overflowed )
			ri.Printf( PRINT_DEVELOPER, "%s: %s ring full (%u KB)\n", hwr_backend->name, what,
				(unsigned)( ring->size >> 10 ) );
		ring->overflowed = qtrue;
		return NULL;
	}
	ring->used = at + size;
	*offset = at;
	return ring->mapped + at;
}

byte *HWR_RingVertexes( size_t size, size_t align, size_t *offset )
{
	return HWR_RingTake( hwr.vring, size, align, offset, "vertex" );
}

static byte *HWR_VertexAlloc( size_t size, size_t *offset )
{
	return HWR_RingTake( hwr.vring, size, 16, offset, "vertex" );
}

/* The ring's head goes back to "to": what is written there next must be
 * handed over again. */
static void HWR_RingGiveBack( hwr_ring_t *ring, size_t to )
{
	ring->used = to;
	if ( ring->flushed > to )
		ring->flushed = to;
}

size_t HWR_RingDataEnd( const hwr_ring_t *ring )
{
	const hwr_room_t *rooms[3];
	size_t end = ring->used;
	int i, n = 0, again;

	if ( ring == hwr.vring )
		rooms[n++] = &hwr.xyz;
	else if ( ring == hwr.iring )
	{
		rooms[n++] = &hwr.tessIndexes;
		rooms[n++] = &hwr.scratchIndexes;
	}
	do
	{
		again = 0;
		for ( i = 0; i < n; i++ )
			if ( rooms[i]->ptr && !rooms[i]->trimmed && rooms[i]->end == end &&
				rooms[i]->offset < end )
			{
				end   = rooms[i]->offset;
				again = 1;
			}
	} while ( again );
	return end;
}

/* Room for up to "count" things of "unit" bytes; a room before it that
 * nothing used, still at the ring's head, goes back first. */
static byte *HWR_Room( hwr_ring_t *ring, hwr_room_t *r, int count, size_t unit, size_t align,
	const char *what )
{
	size_t offset = 0;
	byte *dst;

	if ( r->ptr && !r->trimmed && ring->used == r->end )
		HWR_RingGiveBack( ring, r->offset );
	dst = HWR_RingTake( ring, (size_t)count * unit, align, &offset, what );
	r->ptr     = dst;
	r->offset  = offset;
	r->end     = dst ? offset + (size_t)count * unit : 0;
	r->room    = dst ? count : 0;
	r->trimmed = qfalse;
	return dst;
}

/* The first use of a room gives back what it did not use; later ones fit
 * in what is left. */
static qboolean HWR_RoomUse( hwr_ring_t *ring, hwr_room_t *r, int count, size_t unit )
{
	if ( count > r->room )
		return qfalse;
	if ( !r->trimmed )
	{
		if ( ring->used == r->end )
		{
			HWR_RingGiveBack( ring, r->offset + (size_t)count * unit );
			r->room = count;
		}
		r->trimmed = qtrue;
	}
	return qtrue;
}

void HWR_DropRooms( void )
{
	if ( hwr.xyz.ptr && !hwr.xyz.trimmed && tess.xyz == hwr.xyz.ptr )
	{
		if ( hwr.vring->used == hwr.xyz.end )
			HWR_RingGiveBack( hwr.vring, hwr.xyz.offset );
		memset( &hwr.xyz, 0, sizeof( hwr.xyz ) );
		tess.xyz = tess.xyzStorage;
	}
	if ( hwr.tessIndexes.ptr && !hwr.tessIndexes.trimmed && tess.indexes == hwr.tessIndexes.ptr )
	{
		/* (a list drawn once before may have left its room there) */
		if ( hwr.scratchIndexes.ptr && !hwr.scratchIndexes.trimmed && hwr.iring->used == hwr.scratchIndexes.end )
		{
			HWR_RingGiveBack( hwr.iring, hwr.scratchIndexes.offset );
			memset( &hwr.scratchIndexes, 0, sizeof( hwr.scratchIndexes ) );
		}
		if ( hwr.iring->used == hwr.tessIndexes.end )
			HWR_RingGiveBack( hwr.iring, hwr.tessIndexes.offset );
		memset( &hwr.tessIndexes, 0, sizeof( hwr.tessIndexes ) );
		tess.indexes = tess.indexStorage;
	}
}

qboolean HWR_Present( void )
{
	qboolean presented;

	if ( !hwr_active || !hwr_backend )
		return qfalse;
	if ( !HWR_Ready() )
		return qfalse;
	presented = hwr_backend->Present();
	hwr.frameOpen = qfalse;
	/* tess must not go on writing into this frame's memory */
	HWR_ForgetFrameMemory();
	return presented;
}

static void HWR_DiscardFrame( void )
{
	if ( !hwr.frameOpen )
		return;
	hwr_backend->DiscardFrame();
	hwr.frameOpen = qfalse;
	HWR_ForgetFrameMemory();
}

/*
===============================================================================
vertex arrays
===============================================================================
*/

void HWR_ArrayXyz( const float *xyz, int stride, int count )
{
	size_t offset;
	float *dst;
	int i;

	if ( !HWR_Ready() || count <= 0 )
		return;
	/* the stage iterators start here, after deforms and the sky have
	 * rebuilt tess: its indexes are copied afresh */
	if ( xyz == tess.xyz[0] )
		hwr.batch++;
	if ( xyz == hwr.xyz.ptr && stride == 16 && HWR_RoomUse( hwr.vring, &hwr.xyz, count, 16 ) )
	{
		/* written in place */
		hwr.layout = HWR_LAYOUT_STREAM;
		hwr.src[0] = HWR_SRC_RING;
		hwr.offset[0] = hwr.xyz.offset;
		return;
	}
	dst = (float *)HWR_VertexAlloc( (size_t)count * 16, &offset );
	if ( !dst )
		return;
	if ( stride == 16 )
		memcpy( dst, xyz, (size_t)count * 16 );
	else
		for ( i = 0; i < count; i++, dst += 4, xyz = (const float *)( (const byte *)xyz + stride ) )
		{
			dst[0] = xyz[0];
			dst[1] = xyz[1];
			dst[2] = xyz[2];
		}
	hwr.layout = HWR_LAYOUT_STREAM;
	hwr.src[0] = HWR_SRC_RING;
	hwr.offset[0] = offset;
}

void *HWR_ReserveXyz( void )
{
	if ( !HWR_Ready() )
		return NULL;
	return HWR_Room( hwr.vring, &hwr.xyz, SHADER_MAX_VERTEXES, 16, 16, "vertex" );
}

glIndex_t *HWR_ReserveIndexes( void )
{
	if ( !HWR_Ready() )
		return NULL;
	return (glIndex_t *)HWR_Room( hwr.iring, &hwr.tessIndexes, SHADER_MAX_INDEXES, 4, 4, "index" );
}

glIndex_t *HWR_ScratchIndexes( int count )
{
	if ( !HWR_Ready() || count <= 0 )
		return NULL;
	return (glIndex_t *)HWR_Room( hwr.iring, &hwr.scratchIndexes, count, 4, 4, "index" );
}

void *HWR_StreamColors( int count )
{
	size_t offset = 0;
	void *dst;

	if ( !HWR_Ready() || count <= 0 )
		return NULL;
	dst = HWR_VertexAlloc( (size_t)count * 4, &offset );
	hwr.streamColors       = dst;
	hwr.streamColorsOffset = offset;
	return dst;
}

void *HWR_StreamTexCoords( int count )
{
	size_t offset = 0;
	void *dst;

	if ( !HWR_Ready() || count <= 0 )
		return NULL;
	dst = HWR_VertexAlloc( (size_t)count * 8, &offset );
	hwr.streamTexCoords       = dst;
	hwr.streamTexCoordsOffset = offset;
	return dst;
}

void HWR_ArrayColors( const byte *rgba, int count )
{
	size_t offset;
	byte *dst;

	if ( !HWR_Ready() || count <= 0 )
		return;
	if ( rgba == hwr.streamColors )
	{
		/* computed in place: nothing to copy */
		hwr.src[1] = HWR_SRC_RING;
		hwr.offset[1] = hwr.streamColorsOffset;
		return;
	}
	dst = HWR_VertexAlloc( (size_t)count * 4, &offset );
	if ( !dst )
		return;
	memcpy( dst, rgba, (size_t)count * 4 );
	hwr.src[1] = HWR_SRC_RING;
	hwr.offset[1] = offset;
}

void HWR_ArrayColorConst( const byte *rgba, int count )
{
	size_t offset;
	uint32_t *dst, c;
	int i;

	if ( !HWR_Ready() || count <= 0 )
		return;
	dst = (uint32_t *)HWR_VertexAlloc( (size_t)count * 4, &offset );
	if ( !dst )
		return;
	memcpy( &c, rgba, 4 );
	for ( i = 0; i < count; i++ )
		dst[i] = c;
	hwr.src[1] = HWR_SRC_RING;
	hwr.offset[1] = offset;
}

void HWR_ArrayTexCoords( const float *st, int stride, int count )
{
	size_t offset;
	float *dst;
	int i;

	if ( !HWR_Ready() || count <= 0 )
		return;
	if ( st == hwr.streamTexCoords && stride == 8 )
	{
		hwr.src[2] = HWR_SRC_RING;
		hwr.offset[2] = hwr.streamTexCoordsOffset;
		return;
	}
	dst = (float *)HWR_VertexAlloc( (size_t)count * 8, &offset );
	if ( !dst )
		return;
	if ( stride == 8 )
		memcpy( dst, st, (size_t)count * 8 );
	else
		for ( i = 0; i < count; i++, dst += 2, st = (const float *)( (const byte *)st + stride ) )
		{
			dst[0] = st[0];
			dst[1] = st[1];
		}
	hwr.src[2] = HWR_SRC_RING;
	hwr.offset[2] = offset;
}

void HWR_ArrayTexCoordConst( int count )
{
	size_t offset;
	byte *dst;

	if ( !HWR_Ready() || count <= 0 )
		return;
	dst = HWR_VertexAlloc( (size_t)count * 8, &offset );
	if ( !dst )
		return;
	memset( dst, 0, (size_t)count * 8 );
	hwr.src[2] = HWR_SRC_RING;
	hwr.offset[2] = offset;
}

void HWR_ArrayWorld( qboolean lightmapTc, const byte *constColor )
{
	if ( !HWR_Ready() || !hwr_backend->HaveWorldVbo() )
		return;
	hwr.src[0] = HWR_SRC_WORLD;
	hwr.offset[0] = offsetof( worldVert_t, xyz );
	hwr.src[2] = HWR_SRC_WORLD;
	hwr.offset[2] = offsetof( worldVert_t, st );
	if ( constColor )
	{
		uint32_t c;

		memcpy( &c, constColor, 4 );
		if ( !hwr.worldColorSet || c != hwr.worldColor )
		{
			size_t offset;
			byte *dst = HWR_VertexAlloc( 4, &offset );

			if ( !dst )
				return;
			memcpy( dst, &c, 4 );
			hwr.worldColor       = c;
			hwr.worldColorOffset = offset;
			hwr.worldColorSet    = qtrue;
		}
		hwr.src[1] = HWR_SRC_RING;
		hwr.offset[1] = hwr.worldColorOffset;
		hwr.layout = HWR_LAYOUT_WORLD_CONST;
	}
	else
	{
		hwr.src[1] = HWR_SRC_WORLD;
		hwr.offset[1] = offsetof( worldVert_t, color );
		hwr.layout = HWR_LAYOUT_WORLD;
	}
	if ( lightmapTc )
		hwr.layout |= HWR_LAYOUT_TC_LIGHTMAP;
}

void HWR_ArrayWorldLightmapped( const byte *constColor )
{
	HWR_ArrayWorld( qfalse, constColor );
	hwr.layout |= HWR_LAYOUT_LIGHTMAPPED;
	hwr.lightmapTexnum = hwr.texnum;
}

void HWR_ArrayWorldFog( const float *distance, const float *depth, float eyeDepth, const byte *color )
{
	HWR_ArrayWorld( qfalse, color );
	hwr.layout |= HWR_LAYOUT_FOG;

	hwr.tcOther = qtrue;
	memcpy( hwr.tcScale, distance, sizeof( hwr.tcScale ) );
	memcpy( hwr.tcPlane, depth, sizeof( hwr.tcPlane ) );
	hwr.fogEye[0] = eyeDepth;
	hwr.fogEye[1] = eyeDepth < 0 ? 1.0f : 0.0f;
	hwr.dirty |= HWR_DIRTY_TCSCALE;
}

void HWR_ArrayModel( const float *vectors, int numVectors, int newer, int older, int st, qboolean fog )
{
	size_t offset;
	byte *dst;

	if ( !HWR_Ready() )
		return;
	hwr.layout = HWR_LAYOUT_MODEL | ( fog ? HWR_LAYOUT_FOG : 0 );
	dst = HWR_VertexAlloc( (size_t)numVectors * 16, &offset );
	if ( !dst )
	{
		hwr.src[0] = -1;	/* nothing is drawn */
		return;
	}
	memcpy( dst, vectors, (size_t)numVectors * 16 );
	hwr.src[0] = hwr.src[1] = hwr.src[2] = HWR_SRC_MODEL;
	hwr.src[3]       = HWR_SRC_RING;
	hwr.offset[0]    = (size_t)newer;
	hwr.offset[1]    = (size_t)older;
	hwr.offset[2]    = (size_t)st;
	hwr.offset[3]    = offset;
	hwr.modelVectors = vectors;
}

qboolean HWR_ModelBones( const float *bones, int numBones )
{
	byte *dst;

	if ( !HWR_Ready() )
		return qfalse;
	/* (aligned as a constant buffer has to be everywhere, and all of one, which
	 * is what a backend binds) */
	dst = HWR_RingTake( hwr.vring, HWR_BONES_SIZE, 256, &hwr.bonesOffset, "vertex" );
	if ( !dst )
		return qfalse;
	memcpy( dst, bones, (size_t)numBones * 48 );
	hwr.bones    = bones;
	hwr.numBones = numBones;
	hwr.bonesSerial++;
	return qtrue;
}

void HWR_ArrayAnim( const float *vectors, int numVectors, int at, qboolean fog )
{
	HWR_ArrayModel( vectors, numVectors, at, at, at, fog );
	hwr.layout |= HWR_LAYOUT_BONES;
}

void HWR_ArrayWorldLight( const float *origin, float radius, const float *color )
{
	int i;

	if ( !HWR_Ready() || !hwr_backend->HaveWorldVbo() )
		return;
	for ( i = 0; i < 3; i++ )
		hwr.src[i] = HWR_SRC_WORLD;
	hwr.offset[0] = offsetof( worldVert_t, xyz );
	hwr.offset[1] = offsetof( worldVert_t, color );
	hwr.offset[2] = offsetof( worldVert_t, st );
	hwr.layout = HWR_LAYOUT_WORLD_LIGHT;

	hwr.tcOther = qtrue;
	for ( i = 0; i < 3; i++ )
	{
		hwr.tcScale[i] = origin[i];
		hwr.tcPlane[i] = color[i] * 255.0f;
	}
	hwr.tcScale[3] = 1.0f / radius;
	hwr.tcPlane[3] = 0.0f;
	hwr.dirty |= HWR_DIRTY_TCSCALE;
}

/*
===============================================================================
drawing
===============================================================================
*/

void HWR_NewBatch( void )
{
	hwr.batch++;
}

static void HWR_DrawIndexed( const glIndex_t *indexes, int numIndexes, qboolean lines )
{
	size_t offset;
	byte *dst;

	if ( !HWR_Ready() || numIndexes <= 0 || hwr.src[0] < 0 )
		return;
	if ( indexes && indexes == hwr.tessIndexes.ptr &&
		HWR_RoomUse( hwr.iring, &hwr.tessIndexes, numIndexes, 4 ) )
		offset = hwr.tessIndexes.offset;	/* written in place */
	else if ( indexes && indexes == hwr.scratchIndexes.ptr &&
		HWR_RoomUse( hwr.iring, &hwr.scratchIndexes, numIndexes, 4 ) )
		offset = hwr.scratchIndexes.offset;
	else if ( indexes == tess.indexes && hwr.indexBatch == hwr.batch && hwr.indexCount == numIndexes )
		offset = hwr.indexOffset;
	else
	{
		dst = HWR_RingTake( hwr.iring, (size_t)numIndexes * 4, 4, &offset, "index" );
		if ( !dst )
			return;
		memcpy( dst, indexes, (size_t)numIndexes * 4 );
		if ( indexes == tess.indexes )
		{
			hwr.indexBatch  = hwr.batch;
			hwr.indexCount  = numIndexes;
			hwr.indexOffset = offset;
		}
	}
	hwr_backend->Draw( offset, numIndexes, lines );
	hwr.drawn = qtrue;
	if ( !lines )
		UPS_RecordDraw( offset, numIndexes );
}

void HWR_DrawElements( int numIndexes, const glIndex_t *indexes )
{
	HWR_DrawIndexed( indexes, numIndexes, qfalse );
}

qboolean HWR_ModelIndexes( void )
{
	return hwr_active && hwr_backend && hwr_backend->modelIndexes;
}

void HWR_DrawModelElements( int numIndexes, int at )
{
	if ( !HWR_Ready() || numIndexes <= 0 || hwr.src[0] < 0 )
		return;
	hwr.indexSrc = HWR_SRC_MODEL;
	hwr_backend->Draw( (size_t)at, numIndexes, qfalse );
	hwr.drawn = qtrue;
	UPS_RecordDraw( (size_t)at, numIndexes );
	hwr.indexSrc = HWR_SRC_RING;
}

/* Strips and fans become lists: every pipeline draws lists, and a handful
 * of draws use them. */
void HWR_DrawStrip( int numIndexes, const glIndex_t *indexes )
{
	glIndex_t *list;
	int i, n = 0;

	if ( numIndexes < 3 || !( list = HWR_ScratchIndexes( ( numIndexes - 2 ) * 3 ) ) )
		return;
	for ( i = 2; i < numIndexes; i++ )
	{
		/* keep the winding of every other triangle as GL does */
		if ( i & 1 )
		{
			list[n++] = indexes[i - 1];
			list[n++] = indexes[i - 2];
		}
		else
		{
			list[n++] = indexes[i - 2];
			list[n++] = indexes[i - 1];
		}
		list[n++] = indexes[i];
	}
	HWR_DrawIndexed( list, n, qfalse );
}

void HWR_DrawFan( int numVertexes )
{
	glIndex_t *list;
	int i, n = 0;

	if ( numVertexes < 3 || !( list = HWR_ScratchIndexes( ( numVertexes - 2 ) * 3 ) ) )
		return;
	for ( i = 2; i < numVertexes; i++ )
	{
		list[n++] = 0;
		list[n++] = (glIndex_t)( i - 1 );
		list[n++] = (glIndex_t)i;
	}
	HWR_DrawIndexed( list, n, qfalse );
}

void HWR_DrawLines( int numIndexes, const glIndex_t *indexes )
{
	glIndex_t *list;
	int i;

	if ( indexes )
	{
		HWR_DrawIndexed( indexes, numIndexes, qtrue );
		return;
	}
	if ( !( list = HWR_ScratchIndexes( numIndexes ) ) )
		return;
	for ( i = 0; i < numIndexes; i++ )
		list[i] = (glIndex_t)i;
	HWR_DrawIndexed( list, numIndexes, qtrue );
}

void HWR_DrawTriangleEdges( int numIndexes, const glIndex_t *indexes )
{
	glIndex_t *list;
	int i, n = 0;

	if ( numIndexes < 3 || !( list = HWR_ScratchIndexes( numIndexes / 3 * 6 ) ) )
		return;
	for ( i = 0; i + 2 < numIndexes; i += 3 )
	{
		list[n++] = indexes[i];     list[n++] = indexes[i + 1];
		list[n++] = indexes[i + 1]; list[n++] = indexes[i + 2];
		list[n++] = indexes[i + 2]; list[n++] = indexes[i];
	}
	HWR_DrawIndexed( list, n, qtrue );
}

void HWR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	int x, y, w, h;

	if ( !HWR_Ready() )
		return;
	/* every frame starts cleared to black and far depth: with nothing
	 * drawn since, a clear to the same over all of it is done */
	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	if ( !hwr.drawn && x == 0 && y == 0 && w == hwr.width && h == hwr.height )
	{
		depth = qfalse;
		if ( r == 0.0f && g == 0.0f && b == 0.0f && a == 1.0f )
			color = qfalse;
	}
	if ( ( color || depth ) && w > 0 && h > 0 )
		hwr_backend->Clear( color, depth, r, g, b, a );
}

/*
===============================================================================
images and the world VBO
===============================================================================
*/

void HWR_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	if ( hwr_active && hwr_backend && texnum > 0 && texnum < HWR_MAX_IMAGES )
		hwr_backend->UploadImage( texnum, rgba, width, height, mipmap, components );
}

void HWR_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	if ( hwr_active && hwr_backend && texnum > 0 && texnum < HWR_MAX_IMAGES )
		hwr_backend->UpdateImage( texnum, rgba, width, height );
}

void HWR_DestroyImages( const byte *keep )
{
	if ( !hwr_active || !hwr_backend )
		return;
	HWR_DiscardFrame();
	hwr_backend->DestroyImages( keep );
}

void HWR_HeapInit( hwr_heap_t *heap, unsigned size )
{
	heap->numUsed      = 0;
	heap->numRanges      = 1;
	heap->ranges[0].at   = 0;
	heap->ranges[0].size = size;
}

qboolean HWR_HeapTake( hwr_heap_t *heap, unsigned size, unsigned align, unsigned *at )
{
	unsigned i;

	/* there can be one range free after each that is taken, and one before
	 * them all: with this there is always room to note them */
	if ( heap->numUsed == HWR_HEAP_RANGES - 1 )
		return qfalse;
	for ( i = 0; i < heap->numRanges; i++ )
	{
		hwr_range_t *range = &heap->ranges[i];
		unsigned before    = ( 0u - range->at ) & ( align - 1 );
		unsigned after;

		if ( range->size < before || range->size - before < size )
			continue;
		*at   = range->at + before;
		after = range->size - before - size;
		if ( before && after )
		{
			memmove( range + 2, range + 1, ( heap->numRanges - i - 1 ) * sizeof( *range ) );
			heap->numRanges++;
			range[0].size = before;
			range[1].at   = *at + size;
			range[1].size = after;
		}
		else if ( before )
			range->size = before;
		else if ( after )
		{
			range->at  += size;
			range->size = after;
		}
		else
		{
			heap->numRanges--;
			memmove( range, range + 1, ( heap->numRanges - i ) * sizeof( *range ) );
		}
		heap->numUsed++;
		return qtrue;
	}
	return qfalse;
}

void HWR_HeapGive( hwr_heap_t *heap, unsigned at, unsigned size )
{
	hwr_range_t *range;
	unsigned i = 0;
	qboolean before, after;

	while ( i < heap->numRanges && heap->ranges[i].at < at )
		i++;
	range  = &heap->ranges[i];
	before = i > 0 && range[-1].at + range[-1].size == at;
	after  = i < heap->numRanges && at + size == range->at;
	if ( before && after )
	{
		range[-1].size += size + range->size;
		heap->numRanges--;
		memmove( range, range + 1, ( heap->numRanges - i ) * sizeof( *range ) );
	}
	else if ( before )
		range[-1].size += size;
	else if ( after )
	{
		range->at    = at;
		range->size += size;
	}
	else
	{
		memmove( range + 1, range, ( heap->numRanges - i ) * sizeof( *range ) );
		heap->numRanges++;
		range->at   = at;
		range->size = size;
	}
	heap->numUsed--;
}

qboolean HWR_CreateWorldVbo( const void *data, int size )
{
	if ( !hwr_active || !hwr_backend )
		return qfalse;
	/* a VBO replaced goes once the GPU is done with it: no frame may be
	 * recorded with it meanwhile */
	if ( hwr_backend->HaveWorldVbo() )
		HWR_DiscardFrame();
	return hwr_backend->CreateWorldVbo( data, size );
}

void HWR_DestroyWorldVbo( void )
{
	if ( hwr_active && hwr_backend && hwr_backend->HaveWorldVbo() )
	{
		HWR_DiscardFrame();
		hwr_backend->DestroyWorldVbo();
	}
}

qboolean HWR_CreateModelVbo( int size )
{
	if ( !hwr_active || !hwr_backend || !hwr_backend->CreateModelVbo )
		return qfalse;
	HWR_DiscardFrame();
	return hwr_backend->CreateModelVbo( size );
}

void HWR_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	if ( hwr_active && hwr_backend && hwr_backend->WriteModelVbo )
		hwr_backend->WriteModelVbo( parts, numParts );
}

void HWR_DestroyModelVbo( void )
{
	if ( !hwr_active || !hwr_backend || !hwr_backend->DestroyModelVbo )
		return;
	HWR_DiscardFrame();
	hwr_backend->DestroyModelVbo();
}

/*
===============================================================================
life
===============================================================================
*/

void HWR_EndRun( void )
{
	if ( hwr_active && hwr_backend && hwr_backend->EndRun )
		hwr_backend->EndRun();
}

qboolean HWR_HaveInterface( void )
{
#ifdef HAVE_VULKAN
	if ( VKR_HaveInterface() )
		return qtrue;
#endif
#ifdef HAVE_D3D9
	if ( D3D9R_HaveInterface() )
		return qtrue;
#endif
#ifdef HAVE_D3D11
	if ( D3D11R_HaveInterface() )
		return qtrue;
#endif
#ifdef HAVE_D3D12
	if ( D3D12R_HaveInterface() )
		return qtrue;
#endif
#ifdef HAVE_DEKO3D
	if ( DKR_HaveInterface() )
		return qtrue;
#endif
#ifdef HAVE_METAL
	if ( MTLR_HaveInterface() )
		return qtrue;
#endif
	return qfalse;
}

qboolean HWR_Init( int width, int height )
{
	const hwr_backend_t *b = NULL;

	if ( hwr_active && hwr_backend )
		return qtrue;
	HWR_ResetState( width, height );
#ifdef HAVE_VULKAN
	if ( !b && VKR_HaveInterface() )
		b = VKR_Init( width, height );
#endif
#ifdef HAVE_D3D9
	if ( !b && D3D9R_HaveInterface() )
		b = D3D9R_Init( width, height );
#endif
#ifdef HAVE_D3D11
	if ( !b && D3D11R_HaveInterface() )
		b = D3D11R_Init( width, height );
#endif
#ifdef HAVE_D3D12
	if ( !b && D3D12R_HaveInterface() )
		b = D3D12R_Init( width, height );
#endif
#ifdef HAVE_DEKO3D
	if ( !b && DKR_HaveInterface() )
		b = DKR_Init( width, height );
#endif
#ifdef HAVE_METAL
	if ( !b && MTLR_HaveInterface() )
		b = MTLR_Init( width, height );
#endif
	if ( !b )
		return qfalse;
	hwr_backend = b;
	hwr_active  = qtrue;
	/* Wolfenstein's and Elite Force's have skeletons, nearly all; another
	 * game's when a mod brings one */
#ifdef WOLF
	hwr_bonesPrecreated = qtrue;
#else
	hwr_bonesPrecreated = com_stef != 0;
#endif
	HWR_PrecreateFixedPipelines();
	return qtrue;
}

void HWR_Shutdown( void )
{
	if ( !hwr_active )
		return;
	if ( hwr_backend )
	{
		HWR_DiscardFrame();
		hwr_backend->SavePipelineCache();
		hwr_backend->Shutdown();
	}
	hwr_backend = NULL;
	hwr_active  = qfalse;
	HWR_ForgetFrameMemory();
}

void HWR_Lost( void )
{
	/* images of it that wait for the next level are gone */
	glimp_context_count++;
	/* the backend releases its device itself after this */
	if ( hwr_backend )
	{
		HWR_DiscardFrame();
		hwr_backend->SavePipelineCache();
	}
	/* still in this mode, with nothing to draw with */
	hwr_backend = NULL;
	HWR_ForgetFrameMemory();
}

#endif /* HAVE_HWR */
