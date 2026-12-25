/*
===========================================================================
Direct3D 9 backend of renderergl1. See tr_hwr.h.

The frontend owns the device (RETRO_HW_CONTEXT_D3D9, libretro_d3d9.h) and
draws with it too, maybe from a thread of its own: the core uses it only
between lock_context and unlock_context, takes it when a frame starts or a
texture is made, and gives it back before video_refresh and before
retro_run returns. Whenever the frontend has had it, every state the
renderer relies on is set again. Per frontend sync index there is a frame
texture, a render target handed over with set_texture as it is.

A Direct3D 9 buffer cannot be drawn from while it is locked, so the
frame's rings are memory of the core's own: before each draw what was
written to them since the last one goes into dynamic vertex and index
buffers, locked NOOVERWRITE (the frame's first lock discards), as the
Direct3D 11 backend does. GL's alpha test is Direct3D 9's own render
state; the shaders (shader model 2, built ahead of time) are one pixel
shader and two vertex shaders: colour per vertex, or one for the draw.
Textures are made in the default pool, their mip chains on the CPU, and
copied in from system memory, so a Direct3D9Ex device (no managed pool)
takes them as a plain one does. A plain device loses them when it is
reset: the frontend then destroys the context and resets it, and the
renderer starts again, as with the other backends.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_D3D9

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d9.h>
#include <libretro.h>
#include <libretro_d3d9.h>

/* IID_IDirect3DDevice9Ex, here so that no library need be linked for it */
static const GUID d3d9r_iidDevice9Ex =
	{ 0xb18b10ce, 0x2649, 0x405a, { 0x87, 0x0f, 0x95, 0xf7, 0x77, 0xd4, 0x31, 0x3a } };

#include "tr_d3d9_sm2.h"

#define D3D9R_MAX_SLOTS         16
#define D3D9R_RING_SIZE         ( 16u << 20 )
#define D3D9R_INDEX_RING_SIZE   ( 4u << 20 )
/* the render states known: up to the last one set */
#define D3D9R_RENDER_STATES     ( D3DRS_BLENDOPALPHA + 1 )
#define D3D9R_UNKNOWN           0xfefefefeu

typedef struct
{
	IDirect3DTexture9   *texture;
	IDirect3DSurface9   *surface;
} d3d9r_slot_t;

/* the rings: memory of the core's own, and the dynamic buffers they go into */
typedef struct
{
	hwr_ring_t               vring;
	hwr_ring_t               iring;
	IDirect3DVertexBuffer9  *vbuffer;
	IDirect3DIndexBuffer9   *ibuffer;
	qboolean                 discarded;     /* locked once this frame */
} d3d9r_rings_t;

typedef struct
{
	IDirect3DTexture9   *texture;
	IDirect3DTexture9   *staging;          /* kept for images drawn into again */
	int                  width, height;
	int                  levels;
	int                  components;
	qboolean             mipmap;
} d3d9r_image_t;

static struct
{
	struct retro_hw_render_interface_d3d9 *di;
	IDirect3DDevice9          *device;
	qboolean                   ex;
	qboolean                   locked;
	qboolean                   inScene;
	qboolean                   separateAlpha;
	qboolean                   depthBias;     /* polygon offset in the rasterizer */
	float                      depthUnit;     /* a unit of polygon offset, in depth */

	int                        width, height;
	d3d9r_slot_t               slots[D3D9R_MAX_SLOTS];
	unsigned                   slotMask;
	d3d9r_slot_t              *slot;
	qboolean                   recording;
	qboolean                   frameCleared;  /* the frame's target and depth, at its start */

	IDirect3DSurface9         *depth;
	D3DFORMAT                  depthFormat;

	d3d9r_rings_t              rings;

	IDirect3DVertexShader9    *vs;
	IDirect3DVertexShader9    *vsConst;
	IDirect3DPixelShader9     *ps;
	IDirect3DVertexDeclaration9 *decl;        /* position, colour, coordinates */
	IDirect3DVertexDeclaration9 *declConst;   /* position, coordinates */

	d3d9r_image_t              images[HWR_MAX_IMAGES];
	IDirect3DVertexBuffer9    *worldVbo;
	UINT                       worldVboSize;
	IDirect3DVertexBuffer9    *modelVbo;
	UINT                       modelVboSize;

	/* what the device has, as far as this knows; forgotten when the
	 * frontend has had it */
	DWORD                      renderState[D3D9R_RENDER_STATES];
	uint32_t                   boundKey;
	qboolean                   boundKeySet;
	IDirect3DBaseTexture9     *boundTexture;
	int                        boundSampler[2];    /* the lightmap's second */
	IDirect3DVertexBuffer9    *boundBuffers[3];
	UINT                       boundOffsets[3];
	UINT                       boundStrides[3];
	IDirect3DVertexDeclaration9 *boundDecl;
	IDirect3DVertexShader9     *boundVs;
	IDirect3DVertexShader9     *vsLight;
	IDirect3DVertexShader9     *vsFog;
	IDirect3DVertexShader9     *vsModel;
	IDirect3DVertexShader9     *vsModelFog;
	IDirect3DVertexDeclaration9 *declModel;
	IDirect3DVertexShader9     *vsBones;
	IDirect3DVertexShader9     *vsBonesFog;
	IDirect3DVertexDeclaration9 *declBones;
	unsigned                   boundBones;     /* hwr.bonesSerial, or 0 */
	IDirect3DVertexShader9     *vsLightmapped;
	IDirect3DVertexShader9     *vsLightmappedConst;
	IDirect3DPixelShader9      *psLightmapped;
	IDirect3DVertexDeclaration9 *declLightmapped;
	IDirect3DVertexDeclaration9 *declLightmappedConst;
	IDirect3DPixelShader9      *boundPs;
	IDirect3DBaseTexture9      *boundLightmap;
	qboolean                   boundFrame;     /* targets, shaders, indexes */
	float                      boundColor[4];
} d9;

/*
===============================================================================
the device lock
===============================================================================
*/

static void D3D9R_ForgetBindings( void )
{
	int i;

	for ( i = 0; i < D3D9R_RENDER_STATES; i++ )
		d9.renderState[i] = D3D9R_UNKNOWN;
	d9.boundKeySet  = qfalse;
	d9.boundTexture = NULL;
	d9.boundLightmap = NULL;
	d9.boundSampler[0] = d9.boundSampler[1] = -1;
	d9.boundPs      = NULL;
	memset( d9.boundBuffers, 0, sizeof( d9.boundBuffers ) );
	d9.boundDecl    = NULL;
	d9.boundVs      = NULL;
	d9.boundFrame   = qfalse;
	d9.boundColor[0] = -1.0f;
	d9.boundBones   = 0;
	hwr.dirty |= HWR_DIRTY_ALL;
}

/* The device is the core's from here until D3D9R_Unlock. */
static void D3D9R_Lock( void )
{
	if ( d9.locked )
		return;
	d9.locked = qtrue;
	if ( d9.di->lock_context( d9.di->handle ) )
	{
		/* the frontend has used it: everything is as it left it */
		D3D9R_ForgetBindings();
	}
}

static void D3D9R_Unlock( void )
{
	if ( !d9.locked )
		return;
	if ( d9.inScene )
	{
		IDirect3DDevice9_EndScene( d9.device );
		d9.inScene = qfalse;
	}
	d9.locked = qfalse;
	d9.di->unlock_context( d9.di->handle );
}

static void D3D9R_BeginScene( void )
{
	if ( d9.inScene )
		return;
	if ( SUCCEEDED( IDirect3DDevice9_BeginScene( d9.device ) ) )
		d9.inScene = qtrue;
}

/*
===============================================================================
helpers
===============================================================================
*/

#define D3D9R_RELEASE( p ) do { if ( p ) { IUnknown_Release( (IUnknown *)(p) ); (p) = NULL; } } while ( 0 )

static void D3D9R_Fail( const char *what, HRESULT hr )
{
	ri.Printf( PRINT_WARNING, "Direct3D 9: %s failed (0x%08lx)\n", what, (unsigned long)hr );
}

/* A render state, set only when it is not what the device has */
static void D3D9R_State( D3DRENDERSTATETYPE state, DWORD value )
{
	if ( (int)state < D3D9R_RENDER_STATES && d9.renderState[state] == value )
		return;
	IDirect3DDevice9_SetRenderState( d9.device, state, value );
	if ( (int)state < D3D9R_RENDER_STATES )
		d9.renderState[state] = value;
}

static DWORD D3D9R_FloatBits( float f )
{
	DWORD d;

	memcpy( &d, &f, sizeof( d ) );
	return d;
}

/* What the renderer relies on and never changes, set again whenever the
 * frontend has had the device */
static void D3D9R_BaseState( void )
{
	static const DWORD states[][2] = {
		{ D3DRS_FILLMODE, D3DFILL_SOLID },
		{ D3DRS_SHADEMODE, D3DSHADE_GOURAUD },
		{ D3DRS_LIGHTING, FALSE },
		{ D3DRS_FOGENABLE, FALSE },
		{ D3DRS_SPECULARENABLE, FALSE },
		{ D3DRS_CLIPPING, TRUE },
		{ D3DRS_CLIPPLANEENABLE, 0 },
		{ D3DRS_SRGBWRITEENABLE, FALSE },
		{ D3DRS_MULTISAMPLEANTIALIAS, FALSE },
		{ D3DRS_STENCILENABLE, FALSE },
		{ D3DRS_TWOSIDEDSTENCILMODE, FALSE },
		{ D3DRS_BLENDOP, D3DBLENDOP_ADD },
		{ D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD },
		{ D3DRS_SCISSORTESTENABLE, TRUE },
		{ D3DRS_COLORWRITEENABLE, 0xf },
		{ D3DRS_WRAP0, 0 },
		{ D3DRS_DITHERENABLE, FALSE },
		{ D3DRS_POINTSPRITEENABLE, FALSE },
		{ D3DRS_ANTIALIASEDLINEENABLE, FALSE }
	};
	size_t i;

	for ( i = 0; i < sizeof( states ) / sizeof( states[0] ); i++ )
		D3D9R_State( (D3DRENDERSTATETYPE)states[i][0], states[i][1] );
	for ( i = 0; i < 2; i++ )
	{
		IDirect3DDevice9_SetSamplerState( d9.device, (DWORD)i, D3DSAMP_ADDRESSW, D3DTADDRESS_WRAP );
		IDirect3DDevice9_SetSamplerState( d9.device, (DWORD)i, D3DSAMP_MAXANISOTROPY, 1 );
		IDirect3DDevice9_SetSamplerState( d9.device, (DWORD)i, D3DSAMP_MIPMAPLODBIAS, 0 );
		IDirect3DDevice9_SetSamplerState( d9.device, (DWORD)i, D3DSAMP_SRGBTEXTURE, FALSE );
		IDirect3DDevice9_SetSamplerState( d9.device, (DWORD)i, D3DSAMP_MAXMIPLEVEL, 0 );
	}
}

/*
===============================================================================
rings
===============================================================================
*/

static qboolean D3D9R_MakeRings( size_t vertexSize, size_t indexSize )
{
	d3d9r_rings_t *r = &d9.rings;
	byte *mem = (byte *)malloc( vertexSize + indexSize );
	HRESULT hr;

	if ( !mem )
		return qfalse;
	hr = IDirect3DDevice9_CreateVertexBuffer( d9.device, (UINT)vertexSize, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
		0, D3DPOOL_DEFAULT, &r->vbuffer, NULL );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateIndexBuffer( d9.device, (UINT)indexSize, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
			D3DFMT_INDEX32, D3DPOOL_DEFAULT, &r->ibuffer, NULL );
	if ( FAILED( hr ) )
	{
		D3D9R_Fail( "making the frame's buffers", hr );
		D3D9R_RELEASE( r->vbuffer );
		free( mem );
		return qfalse;
	}
	r->discarded = qfalse;
	HWR_RingReset( &r->vring, mem, vertexSize );
	HWR_RingReset( &r->iring, mem + vertexSize, indexSize );
	return qtrue;
}

static void D3D9R_FreeRings( void )
{
	D3D9R_RELEASE( d9.rings.vbuffer );
	D3D9R_RELEASE( d9.rings.ibuffer );
	free( d9.rings.vring.mapped );
	memset( &d9.rings, 0, sizeof( d9.rings ) );
}

/* A ring that ran out comes back twice the size for the next frame. */
static void D3D9R_RenewRings( void )
{
	d3d9r_rings_t *r = &d9.rings;

	if ( r->vring.overflowed || r->iring.overflowed )
	{
		size_t vertexSize = r->vring.size << ( r->vring.overflowed ? 1 : 0 );
		size_t indexSize  = r->iring.size << ( r->iring.overflowed ? 1 : 0 );

		D3D9R_FreeRings();
		if ( !D3D9R_MakeRings( vertexSize, indexSize ) )
			D3D9R_MakeRings( D3D9R_RING_SIZE, D3D9R_INDEX_RING_SIZE );
		memset( d9.boundBuffers, 0, sizeof( d9.boundBuffers ) );
		d9.boundFrame = qfalse;
		return;
	}
	HWR_RingReset( &r->vring, r->vring.mapped, r->vring.size );
	HWR_RingReset( &r->iring, r->iring.mapped, r->iring.size );
	r->discarded = qfalse;
}

/* What was written to one ring since the last draw goes to its buffer */
static qboolean D3D9R_FlushRing( hwr_ring_t *ring, IUnknown *buffer, qboolean index )
{
	size_t from = ring->flushed, to = HWR_RingDataEnd( ring );
	DWORD flags = d9.rings.discarded ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD;
	void *data = NULL;
	HRESULT hr;

	if ( from > to )
		from = to;
	if ( !d9.rings.discarded )
		from = 0;
	if ( from == to )
		return qtrue;
	if ( index )
		hr = IDirect3DIndexBuffer9_Lock( (IDirect3DIndexBuffer9 *)buffer, (UINT)from, (UINT)( to - from ), &data, flags );
	else
		hr = IDirect3DVertexBuffer9_Lock( (IDirect3DVertexBuffer9 *)buffer, (UINT)from, (UINT)( to - from ), &data, flags );
	if ( FAILED( hr ) )
	{
		D3D9R_Fail( "Lock", hr );
		return qfalse;
	}
	memcpy( data, ring->mapped + from, to - from );
	if ( index )
		IDirect3DIndexBuffer9_Unlock( (IDirect3DIndexBuffer9 *)buffer );
	else
		IDirect3DVertexBuffer9_Unlock( (IDirect3DVertexBuffer9 *)buffer );
	ring->flushed = to;
	return qtrue;
}

static qboolean D3D9R_FlushRings( void )
{
	d3d9r_rings_t *r = &d9.rings;

	if ( !D3D9R_FlushRing( &r->vring, (IUnknown *)r->vbuffer, qfalse ) ||
		!D3D9R_FlushRing( &r->iring, (IUnknown *)r->ibuffer, qtrue ) )
		return qfalse;
	r->discarded = qtrue;
	return qtrue;
}

/*
===============================================================================
state
===============================================================================
*/

static const DWORD d3d9r_blendFactors[] = {
	D3DBLEND_ZERO, D3DBLEND_ONE,
	D3DBLEND_SRCCOLOR, D3DBLEND_INVSRCCOLOR,
	D3DBLEND_DESTCOLOR, D3DBLEND_INVDESTCOLOR,
	D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA,
	D3DBLEND_DESTALPHA, D3DBLEND_INVDESTALPHA,
	D3DBLEND_SRCALPHASAT
};

/* the alpha channel's factors: colour ones become their alpha twins */
static DWORD D3D9R_AlphaFactor( DWORD b )
{
	switch ( b )
	{
	case D3DBLEND_SRCCOLOR:     return D3DBLEND_SRCALPHA;
	case D3DBLEND_INVSRCCOLOR:  return D3DBLEND_INVSRCALPHA;
	case D3DBLEND_DESTCOLOR:    return D3DBLEND_DESTALPHA;
	case D3DBLEND_INVDESTCOLOR: return D3DBLEND_INVDESTALPHA;
	case D3DBLEND_SRCALPHASAT:  return D3DBLEND_ONE;
	default:                    return b;
	}
}

/* The render states of a pipeline key: blending, depth, GL's alpha test,
 * culling and polygon offset */
static void D3D9R_KeyStates( uint32_t key )
{
	int cull = HWR_KEY_CULL( key );

	if ( d9.boundKeySet && d9.boundKey == key )
		return;
	if ( key & HWR_KEY_BLEND_MASK )
	{
		DWORD src = d3d9r_blendFactors[HWR_BlendFactor( key, qtrue )];
		DWORD dst = d3d9r_blendFactors[HWR_BlendFactor( key, qfalse )];

		D3D9R_State( D3DRS_ALPHABLENDENABLE, TRUE );
		D3D9R_State( D3DRS_SRCBLEND, src );
		D3D9R_State( D3DRS_DESTBLEND, dst );
		if ( d9.separateAlpha )
		{
			D3D9R_State( D3DRS_SEPARATEALPHABLENDENABLE, TRUE );
			D3D9R_State( D3DRS_SRCBLENDALPHA, D3D9R_AlphaFactor( src ) );
			D3D9R_State( D3DRS_DESTBLENDALPHA, D3D9R_AlphaFactor( dst ) );
		}
	}
	else
		D3D9R_State( D3DRS_ALPHABLENDENABLE, FALSE );

	/* GL writes no depth with the test off either */
	D3D9R_State( D3DRS_ZENABLE, ( key & HWR_KEY_NODEPTHTEST ) ? D3DZB_FALSE : D3DZB_TRUE );
	D3D9R_State( D3DRS_ZWRITEENABLE, ( key & HWR_KEY_DEPTHMASK ) ? TRUE : FALSE );
	D3D9R_State( D3DRS_ZFUNC, ( key & HWR_KEY_DEPTHEQUAL ) ? D3DCMP_EQUAL : D3DCMP_LESSEQUAL );

	/* GL's alpha test: alpha > 0, < 0.5, >= 0.5 (128 of 255 is the first
	 * 8-bit alpha at or past a half) */
	switch ( HWR_KEY_ATEST( key ) )
	{
	case 1:
		D3D9R_State( D3DRS_ALPHATESTENABLE, TRUE );
		D3D9R_State( D3DRS_ALPHAFUNC, D3DCMP_GREATER );
		D3D9R_State( D3DRS_ALPHAREF, 0 );
		break;
	case 2:
		D3D9R_State( D3DRS_ALPHATESTENABLE, TRUE );
		D3D9R_State( D3DRS_ALPHAFUNC, D3DCMP_LESS );
		D3D9R_State( D3DRS_ALPHAREF, 128 );
		break;
	case 3:
		D3D9R_State( D3DRS_ALPHATESTENABLE, TRUE );
		D3D9R_State( D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL );
		D3D9R_State( D3DRS_ALPHAREF, 128 );
		break;
	default:
		D3D9R_State( D3DRS_ALPHATESTENABLE, FALSE );
		break;
	}

	/* GL's counter-clockwise front faces, as Direct3D 11's backend has
	 * them: the faces wound clockwise on screen are the back ones */
	D3D9R_State( D3DRS_CULLMODE, cull == HWR_CULL_BACK ? D3DCULL_CW
		: cull == HWR_CULL_FRONT ? D3DCULL_CCW : D3DCULL_NONE );

	if ( ( key & HWR_KEY_POLYOFFSET ) && d9.depthBias )
	{
		D3D9R_State( D3DRS_DEPTHBIAS, D3D9R_FloatBits( hwr.offsetUnits * d9.depthUnit ) );
		D3D9R_State( D3DRS_SLOPESCALEDEPTHBIAS, D3D9R_FloatBits( hwr.offsetFactor ) );
	}
	else
	{
		D3D9R_State( D3DRS_DEPTHBIAS, 0 );
		D3D9R_State( D3DRS_SLOPESCALEDEPTHBIAS, 0 );
	}
	d9.boundKey    = key;
	d9.boundKeySet = qtrue;
}

/* GL_TextureMode's six filters, then linear without mips; each also
 * clamped (HWR_Sampler) */
static void D3D9R_Sampler( DWORD stage, int sampler )
{
	static const DWORD modes[HWR_FILTERS][3] = {
		{ D3DTEXF_POINT,  D3DTEXF_POINT,  D3DTEXF_NONE },
		{ D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_NONE },
		{ D3DTEXF_POINT,  D3DTEXF_POINT,  D3DTEXF_POINT },
		{ D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_POINT },
		{ D3DTEXF_POINT,  D3DTEXF_POINT,  D3DTEXF_LINEAR },
		{ D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_LINEAR },
		{ D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_NONE }
	};
	int filter = sampler % HWR_FILTERS;
	DWORD address = sampler >= HWR_FILTERS ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;

	if ( sampler == d9.boundSampler[stage] )
		return;
	IDirect3DDevice9_SetSamplerState( d9.device, stage, D3DSAMP_MINFILTER, modes[filter][0] );
	IDirect3DDevice9_SetSamplerState( d9.device, stage, D3DSAMP_MAGFILTER, modes[filter][1] );
	IDirect3DDevice9_SetSamplerState( d9.device, stage, D3DSAMP_MIPFILTER, modes[filter][2] );
	IDirect3DDevice9_SetSamplerState( d9.device, stage, D3DSAMP_ADDRESSU, address );
	IDirect3DDevice9_SetSamplerState( d9.device, stage, D3DSAMP_ADDRESSV, address );
	d9.boundSampler[stage] = sampler;
}

static void D3D9R_Precreate( uint32_t key )
{
	/* Direct3D 9 has render states, not pipelines */
	(void)key;
}

static void D3D9R_SavePipelineCache( void )
{
}

/*
===============================================================================
images
===============================================================================
*/

static void D3D9R_FreeImage( d3d9r_image_t *img )
{
	if ( d9.boundTexture == (IDirect3DBaseTexture9 *)img->texture )
	{
		if ( d9.locked )
			IDirect3DDevice9_SetTexture( d9.device, 0, NULL );
		d9.boundTexture = NULL;
	}
	if ( d9.boundLightmap == (IDirect3DBaseTexture9 *)img->texture )
	{
		if ( d9.locked )
			IDirect3DDevice9_SetTexture( d9.device, 1, NULL );
		d9.boundLightmap = NULL;
	}
	D3D9R_RELEASE( img->staging );
	D3D9R_RELEASE( img->texture );
}

/* A level of the image in the staging texture, BGRA as A8R8G8B8 is, GL's
 * one- and three-component formats made as GL reads them */
static void D3D9R_WriteLevel( IDirect3DTexture9 *staging, int level, const byte *rgba, int w, int h,
	int components )
{
	D3DLOCKED_RECT rect;
	int x, y;

	if ( FAILED( IDirect3DTexture9_LockRect( staging, (UINT)level, &rect, NULL, 0 ) ) )
		return;
	for ( y = 0; y < h; y++ )
	{
		const byte *src = rgba + (size_t)y * w * 4;
		byte *dst = (byte *)rect.pBits + (size_t)y * rect.Pitch;

		for ( x = 0; x < w; x++, src += 4, dst += 4 )
		{
			dst[0] = components == 1 ? src[0] : src[2];
			dst[1] = components == 1 ? src[0] : src[1];
			dst[2] = src[0];
			dst[3] = components == 4 ? src[3] : 255;
		}
	}
	IDirect3DTexture9_UnlockRect( staging, (UINT)level );
}

/* The next level of a chain, each pixel the mean of four (of what there is
 * at an odd edge) */
static void D3D9R_HalveLevel( const byte *in, int w, int h, byte *out, int ow, int oh )
{
	int x, y, c;

	for ( y = 0; y < oh; y++ )
		for ( x = 0; x < ow; x++ )
		{
			int x0 = x * 2, y0 = y * 2;
			int x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;

			for ( c = 0; c < 4; c++ )
				out[( (size_t)y * ow + x ) * 4 + c] = (byte)( ( in[( (size_t)y0 * w + x0 ) * 4 + c] +
					in[( (size_t)y0 * w + x1 ) * 4 + c] + in[( (size_t)y1 * w + x0 ) * 4 + c] +
					in[( (size_t)y1 * w + x1 ) * 4 + c] + 2 ) >> 2 );
		}
}

static qboolean D3D9R_MakeTextures( d3d9r_image_t *img, qboolean keepStaging )
{
	HRESULT hr;

	hr = IDirect3DDevice9_CreateTexture( d9.device, (UINT)img->width, (UINT)img->height, (UINT)img->levels, 0,
		D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &img->texture, NULL );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateTexture( d9.device, (UINT)img->width, (UINT)img->height, (UINT)img->levels, 0,
			D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &img->staging, NULL );
	if ( FAILED( hr ) )
	{
		D3D9R_Fail( "CreateTexture", hr );
		return qfalse;
	}
	(void)keepStaging;
	return qtrue;
}

/* The pixels into the staging texture, a chain made of them, and all of it
 * copied into the texture drawn with */
static void D3D9R_FillImage( d3d9r_image_t *img, const byte *rgba )
{
	byte *scratch = NULL, *a, *b;
	int level, w = img->width, h = img->height;

	D3D9R_WriteLevel( img->staging, 0, rgba, w, h, img->components );
	if ( img->levels > 1 )
	{
		scratch = (byte *)ri.Hunk_AllocateTempMemory( (int)( (size_t)w * h * 2 ) );
		a = (byte *)rgba;
		b = scratch;
		for ( level = 1; level < img->levels; level++ )
		{
			int nw = w > 1 ? w >> 1 : 1, nh = h > 1 ? h >> 1 : 1;

			/* (the halves take turns in the scratch, the first from the image) */
			if ( a == b )
				b = scratch + (size_t)img->width * img->height;
			D3D9R_HalveLevel( a, w, h, b, nw, nh );
			D3D9R_WriteLevel( img->staging, level, b, nw, nh, img->components );
			a = b;
			b = b == scratch ? scratch + (size_t)img->width * img->height : scratch;
			w = nw;
			h = nh;
		}
	}
	IDirect3DDevice9_UpdateTexture( d9.device, (IDirect3DBaseTexture9 *)img->staging,
		(IDirect3DBaseTexture9 *)img->texture );
	if ( scratch )
		ri.Hunk_FreeTempMemory( scratch );
}

static void D3D9R_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	d3d9r_image_t *img = &d9.images[texnum];
	int levels = 1;

	D3D9R_Lock();
	if ( mipmap )
	{
		int m = width > height ? width : height;
		while ( m > 1 )
		{
			m >>= 1;
			levels++;
		}
	}
	if ( img->texture && img->width == width && img->height == height && img->levels == levels &&
		img->components == components )
	{
		D3D9R_FillImage( img, rgba );
		return;
	}
	D3D9R_FreeImage( img );
	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	if ( !D3D9R_MakeTextures( img, qfalse ) )
	{
		D3D9R_FreeImage( img );
		memset( img, 0, sizeof( *img ) );
		return;
	}
	D3D9R_FillImage( img, rgba );
}

static void D3D9R_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	d3d9r_image_t *img = &d9.images[texnum];

	if ( !img->texture || img->width != width || img->height != height )
	{
		D3D9R_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	D3D9R_Lock();
	D3D9R_FillImage( img, rgba );
}

static void D3D9R_DestroyImages( const byte *keep )
{
	int i;

	D3D9R_Lock();
	IDirect3DDevice9_SetTexture( d9.device, 0, NULL );
	IDirect3DDevice9_SetTexture( d9.device, 1, NULL );
	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
	{
		if ( keep && keep[i] )
			continue;
		D3D9R_FreeImage( &d9.images[i] );
		memset( &d9.images[i], 0, sizeof( d9.images[i] ) );
	}
	d9.boundTexture = NULL;
	d9.boundLightmap = NULL;
}

/*
===============================================================================
world VBO
===============================================================================
*/

static void D3D9R_UnbindBuffer( const IDirect3DVertexBuffer9 *buffer )
{
	int i;

	D3D9R_Lock();
	for ( i = 0; i < 3; i++ )
		if ( d9.boundBuffers[i] && d9.boundBuffers[i] == buffer )
		{
			IDirect3DDevice9_SetStreamSource( d9.device, (UINT)i, NULL, 0, 0 );
			d9.boundBuffers[i] = NULL;
		}
}

static void D3D9R_DestroyWorldVbo( void )
{
	D3D9R_UnbindBuffer( d9.worldVbo );
	D3D9R_RELEASE( d9.worldVbo );
}

static qboolean D3D9R_CreateWorldVbo( const void *data, int size )
{
	void *dst = NULL;
	HRESULT hr;

	D3D9R_DestroyWorldVbo();
	hr = IDirect3DDevice9_CreateVertexBuffer( d9.device, (UINT)size, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT,
		&d9.worldVbo, NULL );
	if ( FAILED( hr ) )
	{
		D3D9R_Fail( "CreateVertexBuffer", hr );
		return qfalse;
	}
	if ( FAILED( IDirect3DVertexBuffer9_Lock( d9.worldVbo, 0, 0, &dst, 0 ) ) )
	{
		D3D9R_RELEASE( d9.worldVbo );
		return qfalse;
	}
	memcpy( dst, data, (size_t)size );
	IDirect3DVertexBuffer9_Unlock( d9.worldVbo );
	d9.worldVboSize = (UINT)size;
	return qtrue;
}

static qboolean D3D9R_HaveWorldVbo( void )
{
	return d9.worldVbo != NULL;
}

static void D3D9R_DestroyModelVbo( void )
{
	D3D9R_UnbindBuffer( d9.modelVbo );
	D3D9R_RELEASE( d9.modelVbo );
}

static qboolean D3D9R_CreateModelVbo( int size )
{
	HRESULT hr;

	D3D9R_DestroyModelVbo();
	hr = IDirect3DDevice9_CreateVertexBuffer( d9.device, (UINT)size, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT,
		&d9.modelVbo, NULL );
	if ( FAILED( hr ) )
	{
		D3D9R_Fail( "CreateVertexBuffer", hr );
		return qfalse;
	}
	d9.modelVboSize = (UINT)size;
	return qtrue;
}

static void D3D9R_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	const int from = parts[0].at, to = parts[numParts - 1].at + parts[numParts - 1].size;
	void *dst = NULL;
	int i;

	D3D9R_Lock();
	/* (they come one after another) */
	if ( FAILED( IDirect3DVertexBuffer9_Lock( d9.modelVbo, (UINT)from, (UINT)( to - from ), &dst, 0 ) ) )
		return;
	for ( i = 0; i < numParts; i++ )
		memcpy( (byte *)dst + ( parts[i].at - from ), parts[i].data, (size_t)parts[i].size );
	IDirect3DVertexBuffer9_Unlock( d9.modelVbo );
}

/*
===============================================================================
frames
===============================================================================
*/

static void D3D9R_DestroySlots( void )
{
	unsigned i;

	for ( i = 0; i < D3D9R_MAX_SLOTS; i++ )
	{
		D3D9R_RELEASE( d9.slots[i].surface );
		D3D9R_RELEASE( d9.slots[i].texture );
	}
	d9.slot     = NULL;
	d9.slotMask = 0;
}

static qboolean D3D9R_MakeSlots( unsigned mask )
{
	unsigned i;
	HRESULT hr;

	for ( i = 0; i < D3D9R_MAX_SLOTS; i++ )
	{
		d3d9r_slot_t *s = &d9.slots[i];

		if ( !( mask & ( 1u << i ) ) )
			continue;
		hr = IDirect3DDevice9_CreateTexture( d9.device, (UINT)d9.width, (UINT)d9.height, 1, D3DUSAGE_RENDERTARGET,
			D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s->texture, NULL );
		if ( SUCCEEDED( hr ) )
			hr = IDirect3DTexture9_GetSurfaceLevel( s->texture, 0, &s->surface );
		if ( FAILED( hr ) )
		{
			D3D9R_Fail( "making the frame textures", hr );
			return qfalse;
		}
	}
	d9.slotMask = mask;
	return qtrue;
}

static void D3D9R_BeginFrame( void )
{
	unsigned index, mask;

	mask  = d9.di->get_sync_index_mask( d9.di->handle );
	index = d9.di->get_sync_index( d9.di->handle );
	if ( mask != d9.slotMask )
	{
		D3D9R_Lock();
		/* (the frontend drops the frame it has of these) */
		d9.di->set_texture( d9.di->handle, NULL );
		D3D9R_DestroySlots();
		if ( !D3D9R_MakeSlots( mask ) )
		{
			D3D9R_DestroySlots();
			return;
		}
	}
	if ( index >= D3D9R_MAX_SLOTS || !d9.slots[index].texture )
		return;
	/* the frontend is done with this index's texture; never waited on with
	 * the device held, which the frontend needs to finish */
	D3D9R_Unlock();
	d9.di->wait_sync_index( d9.di->handle );
	D3D9R_Lock();

	d9.slot = &d9.slots[index];
	D3D9R_RenewRings();
	if ( !d9.rings.vbuffer )
		return;
	/* the frame's target, before anything is cleared or drawn */
	d9.boundFrame   = qfalse;
	d9.frameCleared = qfalse;
	d9.recording    = qtrue;
	hwr.vring     = &d9.rings.vring;
	hwr.iring     = &d9.rings.iring;
	hwr.frameOpen = qtrue;
}

/* Everything that does not change in a frame, again when the frontend has
 * had the device */
static void D3D9R_BindFrame( void )
{
	if ( d9.boundFrame )
		return;
	if ( d9.renderState[D3DRS_FILLMODE] == D3D9R_UNKNOWN )
		D3D9R_BaseState();
	IDirect3DDevice9_SetRenderTarget( d9.device, 0, d9.slot->surface );
	IDirect3DDevice9_SetDepthStencilSurface( d9.device, d9.depth );
	IDirect3DDevice9_SetIndices( d9.device, d9.rings.ibuffer );
	D3D9R_BeginScene();
	if ( !d9.frameCleared )
	{
		/* black, and the depth at its farthest, as the other backends
		 * start a frame: all of the target, past any scissor */
		D3DVIEWPORT9 full;

		full.X = full.Y = 0;
		full.Width  = (DWORD)d9.width;
		full.Height = (DWORD)d9.height;
		full.MinZ   = 0.0f;
		full.MaxZ   = 1.0f;
		IDirect3DDevice9_SetViewport( d9.device, &full );
		D3D9R_State( D3DRS_SCISSORTESTENABLE, FALSE );
		IDirect3DDevice9_Clear( d9.device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER,
			D3DCOLOR_ARGB( 255, 0, 0, 0 ), 1.0f, 0 );
		D3D9R_State( D3DRS_SCISSORTESTENABLE, TRUE );
		d9.frameCleared = qtrue;
	}
	d9.boundFrame = qtrue;
	/* (setting a target sets the viewport and scissor to all of it) */
	hwr.dirty |= HWR_DIRTY_VIEWPORT | HWR_DIRTY_SCISSOR;
}

static qboolean D3D9R_Present( void )
{
	if ( !d9.recording )
		return qfalse;
	d9.recording = qfalse;
	D3D9R_Lock();
	D3D9R_BindFrame();
	if ( d9.inScene )
	{
		IDirect3DDevice9_EndScene( d9.device );
		d9.inScene = qfalse;
	}
	d9.di->set_texture( d9.di->handle, d9.slot->texture );
	/* video_refresh comes next; it must not be called holding the device */
	D3D9R_Unlock();
	return qtrue;
}

static void D3D9R_DiscardFrame( void )
{
	d9.recording = qfalse;
}

/* retro_run returns: the frontend may have the device */
static void D3D9R_EndRun( void )
{
	D3D9R_Unlock();
}

/*
===============================================================================
drawing
===============================================================================
*/

static void D3D9R_Viewport( void )
{
	D3DVIEWPORT9 v;
	float r[4], pixel[4];
	int x0, y0, x1, y1;

	HWR_TopDownViewport( r );
	x0 = (int)( r[0] + 0.5f );
	y0 = (int)( r[1] + 0.5f );
	x1 = (int)( r[0] + r[2] + 0.5f );
	y1 = (int)( r[1] + r[3] + 0.5f );
	/* Direct3D 9's viewport is within the target */
	if ( x0 < 0 ) x0 = 0;
	if ( y0 < 0 ) y0 = 0;
	if ( x1 > d9.width ) x1 = d9.width;
	if ( y1 > d9.height ) y1 = d9.height;
	if ( x1 <= x0 || y1 <= y0 )
		return;
	v.X      = (DWORD)x0;
	v.Y      = (DWORD)y0;
	v.Width  = (DWORD)( x1 - x0 );
	v.Height = (DWORD)( y1 - y0 );
	v.MinZ   = hwr.depthRange[0];
	v.MaxZ   = hwr.depthRange[1];
	IDirect3DDevice9_SetViewport( d9.device, &v );
	/* half a pixel, so that pixels are sampled at their centres as GL's */
	pixel[0] = -1.0f / (float)v.Width;
	pixel[1] =  1.0f / (float)v.Height;
	pixel[2] = pixel[3] = 0.0f;
	IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 5, pixel, 1 );
}

static void D3D9R_Scissor( void )
{
	RECT r;
	int x, y, w, h;

	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	r.left   = x;
	r.top    = y;
	r.right  = x + w;
	r.bottom = y + h;
	IDirect3DDevice9_SetScissorRect( d9.device, &r );
}

/* GL's clip space to Direct3D's: depth 0..1 */
static const float d3d9r_clipCorrection[16] = {
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f, 1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f
};

static void D3D9R_Constants( void )
{
	float c[20];

	HWR_ComputeMvp( d3d9r_clipCorrection, c );
	memcpy( c + 16, hwr.tcScale, sizeof( hwr.tcScale ) );
	IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 0, c, 5 );
	IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 7, hwr.tcPlane, 1 );
	IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 8, hwr.fogEye, 1 );
}

static IDirect3DVertexBuffer9 *D3D9R_Source( int src, UINT *size )
{
	if ( src == HWR_SRC_WORLD )
	{
		*size = d9.worldVboSize;
		return d9.worldVbo;
	}
	if ( src == HWR_SRC_MODEL )
	{
		*size = d9.modelVboSize;
		return d9.modelVbo;
	}
	*size = (UINT)d9.rings.vring.size;
	return d9.rings.vbuffer;
}

static void D3D9R_Draw( size_t indexOffset, int numIndexes, qboolean lines )
{
	IDirect3DVertexBuffer9 *buffers[3];
	IDirect3DVertexDeclaration9 *decl;
	IDirect3DVertexShader9 *vs;
	IDirect3DPixelShader9 *ps;
	qboolean lightmapped;
	UINT offsets[3], strides[3], sizes[3], vertexes;
	d3d9r_image_t *img;
	qboolean constColor;
	int i, streams;

	if ( !d9.recording )
		return;
	D3D9R_Lock();
	i = hwr.texnum > 0 && hwr.texnum < HWR_MAX_IMAGES ? hwr.texnum : 0;
	if ( !d9.images[i].texture )
		i = tr.defaultImage ? tr.defaultImage->texnum : 0;
	img = &d9.images[i];
	if ( !img->texture )
		return;
	if ( !D3D9R_FlushRings() )
		return;
	D3D9R_BindFrame();

	D3D9R_KeyStates( HWR_Key( hwr.stateBits, hwr.cull, hwr.polygonOffset, hwr.layout, lines ) );
	if ( (IDirect3DBaseTexture9 *)img->texture != d9.boundTexture )
	{
		IDirect3DDevice9_SetTexture( d9.device, 0, (IDirect3DBaseTexture9 *)img->texture );
		d9.boundTexture = (IDirect3DBaseTexture9 *)img->texture;
	}
	D3D9R_Sampler( 0, HWR_Sampler( i, img->mipmap ) );
	lightmapped = ( hwr.layout & HWR_LAYOUT_LIGHTMAPPED ) != 0;
	if ( lightmapped )
	{
		i = hwr.lightmapTexnum > 0 && hwr.lightmapTexnum < HWR_MAX_IMAGES ? hwr.lightmapTexnum : 0;
		if ( !d9.images[i].texture )
			i = tr.whiteImage->texnum;
		img = &d9.images[i];
		if ( (IDirect3DBaseTexture9 *)img->texture != d9.boundLightmap )
		{
			IDirect3DDevice9_SetTexture( d9.device, 1, (IDirect3DBaseTexture9 *)img->texture );
			d9.boundLightmap = (IDirect3DBaseTexture9 *)img->texture;
		}
		D3D9R_Sampler( 1, HWR_Sampler( i, img->mipmap ) );
	}
	ps = lightmapped ? d9.psLightmapped : d9.ps;
	if ( ps != d9.boundPs )
	{
		IDirect3DDevice9_SetPixelShader( d9.device, ps );
		d9.boundPs = ps;
	}

	if ( hwr.dirty )
	{
		if ( hwr.dirty & HWR_DIRTY_VIEWPORT )
			D3D9R_Viewport();
		if ( hwr.dirty & HWR_DIRTY_SCISSOR )
			D3D9R_Scissor();
		if ( hwr.dirty & ( HWR_DIRTY_MVP | HWR_DIRTY_TCSCALE ) )
			D3D9R_Constants();
		/* polygon offset is in the render states */
		hwr.dirty = 0;
	}

	/* a world surface with one colour: the colour from the ring, where it
	 * was written, as a constant */
	constColor = HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_WORLD_CONST;
	if ( constColor )
	{
		const byte *rgba = hwr.src[1] == HWR_SRC_RING ? d9.rings.vring.mapped + hwr.offset[1] : NULL;
		float color[4];

		if ( !rgba )
			return;
		color[0] = rgba[0] / 255.0f;
		color[1] = rgba[1] / 255.0f;
		color[2] = rgba[2] / 255.0f;
		color[3] = rgba[3] / 255.0f;
		if ( memcmp( color, d9.boundColor, sizeof( color ) ) )
		{
			IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 6, color, 1 );
			memcpy( d9.boundColor, color, sizeof( color ) );
		}
	}
	if ( hwr.layout & HWR_LAYOUT_MODEL )
	{
		float v[HWR_MODEL_VECTORS][4];

		/* the positions are not read as -1..1 here */
		memcpy( v, hwr.modelVectors, sizeof( v ) );
		if ( !( hwr.layout & HWR_LAYOUT_BONES ) )
		{
			v[0][0] *= 1.0f / 32767.0f;
			v[0][1] *= 1.0f / 32767.0f;
		}
		IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 9, v[0], HWR_MODEL_VECTORS );
		decl = d9.declModel;
		if ( hwr.layout & HWR_LAYOUT_BONES )
		{
			decl = d9.declBones;
			if ( hwr.bonesSerial != d9.boundBones )
			{
				IDirect3DDevice9_SetVertexShaderConstantF( d9.device, 18, hwr.bones, (UINT)hwr.numBones * 3 );
				d9.boundBones = hwr.bonesSerial;
			}
		}
	}
	else if ( lightmapped )
		decl = constColor ? d9.declLightmappedConst : d9.declLightmapped;
	else
		decl = constColor ? d9.declConst : d9.decl;
	if ( decl != d9.boundDecl )
	{
		IDirect3DDevice9_SetVertexDeclaration( d9.device, decl );
		d9.boundDecl = decl;
	}
	vs = ( hwr.layout & HWR_LAYOUT_FOG ) ? d9.vsFog : constColor ? d9.vsConst : HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_WORLD_LIGHT ? d9.vsLight : d9.vs;
	if ( lightmapped )
		vs = constColor ? d9.vsLightmappedConst : d9.vsLightmapped;
	if ( hwr.layout & HWR_LAYOUT_MODEL )
		vs = ( hwr.layout & HWR_LAYOUT_FOG ) ? d9.vsModelFog : d9.vsModel;
	if ( hwr.layout & HWR_LAYOUT_BONES )
		vs = ( hwr.layout & HWR_LAYOUT_FOG ) ? d9.vsBonesFog : d9.vsBones;
	if ( vs != d9.boundVs )
	{
		IDirect3DDevice9_SetVertexShader( d9.device, vs );
		d9.boundVs = vs;
	}

	for ( i = 0; i < 3; i++ )
	{
		buffers[i] = D3D9R_Source( hwr.src[i], &sizes[i] );
		offsets[i] = (UINT)hwr.offset[i];
	}
	if ( hwr.layout & HWR_LAYOUT_TC_LIGHTMAP )
		offsets[2] += (UINT)HWR_TC_LIGHTMAP_SHIFT;
	if ( hwr.layout & HWR_LAYOUT_MODEL )
		strides[0] = strides[1] = strides[2] = ( hwr.layout & HWR_LAYOUT_BONES ) ? sizeof( hwr_skin_t ) : 8;
	else if ( hwr.layout == HWR_LAYOUT_STREAM )
	{
		strides[0] = 16;
		strides[1] = 4;
		strides[2] = 8;
	}
	else
	{
		strides[0] = sizeof( worldVert_t );
		strides[1] = sizeof( worldVert_t );
		strides[2] = sizeof( worldVert_t );
	}
	if ( !buffers[0] || !buffers[2] || ( !constColor && !buffers[1] ) )
		return;
	/* the colour stream is not read without a colour per vertex */
	streams = constColor ? 2 : 3;
	for ( i = 0; i < 3; i++ )
	{
		int stream = i;

		if ( constColor && i == 1 )
			continue;
		if ( constColor && i == 2 )
			stream = 1;
		if ( buffers[i] != d9.boundBuffers[stream] || offsets[i] != d9.boundOffsets[stream] ||
			strides[i] != d9.boundStrides[stream] )
		{
			IDirect3DDevice9_SetStreamSource( d9.device, (UINT)stream, buffers[i], offsets[i], strides[i] );
			d9.boundBuffers[stream] = buffers[i];
			d9.boundOffsets[stream] = offsets[i];
			d9.boundStrides[stream] = strides[i];
		}
	}
	(void)streams;

	/* the vertexes the draw may reach: as many as stream 0 holds past its
	 * start */
	vertexes = sizes[0] > offsets[0] ? ( sizes[0] - offsets[0] ) / strides[0] : 0;
	if ( !vertexes )
		return;
	IDirect3DDevice9_DrawIndexedPrimitive( d9.device, lines ? D3DPT_LINELIST : D3DPT_TRIANGLELIST, 0, 0,
		vertexes, (UINT)( indexOffset >> 2 ), (UINT)( lines ? numIndexes / 2 : numIndexes / 3 ) );
}

static void D3D9R_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	D3DVIEWPORT9 full;
	D3DRECT rect;
	DWORD flags = 0;
	int x, y, w, h;

	if ( !d9.recording )
		return;
	D3D9R_Lock();
	D3D9R_BindFrame();
	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	if ( w <= 0 || h <= 0 )
		return;
	/* Direct3D 9 clears what the viewport takes in, and with the scissor
	 * test on, only what the device's scissor lets through: that must be
	 * this one, not one left from earlier or by the frontend */
	if ( hwr.dirty & HWR_DIRTY_SCISSOR )
	{
		D3D9R_Scissor();
		hwr.dirty &= ~HWR_DIRTY_SCISSOR;
	}
	full.X = full.Y = 0;
	full.Width  = (DWORD)d9.width;
	full.Height = (DWORD)d9.height;
	full.MinZ   = 0.0f;
	full.MaxZ   = 1.0f;
	IDirect3DDevice9_SetViewport( d9.device, &full );
	hwr.dirty |= HWR_DIRTY_VIEWPORT;
	rect.x1 = x;
	rect.y1 = y;
	rect.x2 = x + w;
	rect.y2 = y + h;
	if ( color )
		flags |= D3DCLEAR_TARGET;
	if ( depth )
		flags |= D3DCLEAR_ZBUFFER;
	IDirect3DDevice9_Clear( d9.device, 1, &rect, flags,
		D3DCOLOR_COLORVALUE( r, g, b, a ), 1.0f, 0 );
}

/*
===============================================================================
init and shutdown
===============================================================================
*/

void D3D9R_SetInterface( struct retro_hw_render_interface_d3d9 *iface )
{
	d9.di = iface;
}

qboolean D3D9R_HaveInterface( void )
{
	return d9.di != NULL;
}

/* What the backend needs of the device, and the depth format: 24 bits as
 * GL's framebuffer has, so that polygon offset units mean what they mean
 * there; 16 where there is none */
static qboolean D3D9R_CheckDevice( void )
{
	static const D3DFORMAT depths[] = { D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D16 };
	IDirect3D9 *d3d = NULL;
	D3DDEVICE_CREATION_PARAMETERS params;
	D3DDISPLAYMODE mode;
	D3DCAPS9 caps;
	IDirect3DDevice9Ex *ex = NULL;
	unsigned i;
	qboolean ok;

	if ( SUCCEEDED( IDirect3DDevice9_QueryInterface( d9.device, &d3d9r_iidDevice9Ex, (void **)&ex ) ) && ex )
	{
		d9.ex = qtrue;
		IDirect3DDevice9Ex_Release( ex );
	}
	if ( FAILED( IDirect3DDevice9_GetDeviceCaps( d9.device, &caps ) ) )
		return qfalse;
	if ( caps.VertexShaderVersion < D3DVS_VERSION( 2, 0 ) || caps.PixelShaderVersion < D3DPS_VERSION( 2, 0 ) ||
		caps.MaxVertexIndex <= 0xffff || !( caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET ) || caps.MaxStreams < 3 )
	{
		ri.Printf( PRINT_WARNING, "Direct3D 9: shader model 2, 32-bit indexes and stream offsets needed "
			"(shaders %lx/%lx, max index %lx)\n", (unsigned long)caps.VertexShaderVersion,
			(unsigned long)caps.PixelShaderVersion, (unsigned long)caps.MaxVertexIndex );
		return qfalse;
	}
	d9.separateAlpha = ( caps.PrimitiveMiscCaps & D3DPMISCCAPS_SEPARATEALPHABLEND ) ? qtrue : qfalse;
	d9.depthBias = ( caps.RasterCaps & D3DPRASTERCAPS_DEPTHBIAS ) &&
		( caps.RasterCaps & D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS ) ? qtrue : qfalse;
	glConfig.maxTextureSize = (int)( caps.MaxTextureWidth < caps.MaxTextureHeight
		? caps.MaxTextureWidth : caps.MaxTextureHeight );
	if ( glConfig.maxTextureSize > 4096 )
		glConfig.maxTextureSize = 4096;

	ok = SUCCEEDED( IDirect3DDevice9_GetDirect3D( d9.device, &d3d ) ) && d3d &&
		SUCCEEDED( IDirect3DDevice9_GetCreationParameters( d9.device, &params ) ) &&
		SUCCEEDED( IDirect3D9_GetAdapterDisplayMode( d3d, params.AdapterOrdinal, &mode ) ) &&
		SUCCEEDED( IDirect3D9_CheckDeviceFormat( d3d, params.AdapterOrdinal, params.DeviceType, mode.Format,
			D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_A8R8G8B8 ) );
	d9.depthFormat = D3DFMT_UNKNOWN;
	for ( i = 0; ok && i < sizeof( depths ) / sizeof( depths[0] ); i++ )
		if ( SUCCEEDED( IDirect3D9_CheckDeviceFormat( d3d, params.AdapterOrdinal, params.DeviceType, mode.Format,
				D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, depths[i] ) ) &&
			SUCCEEDED( IDirect3D9_CheckDepthStencilMatch( d3d, params.AdapterOrdinal, params.DeviceType, mode.Format,
				D3DFMT_A8R8G8B8, depths[i] ) ) )
		{
			d9.depthFormat = depths[i];
			break;
		}
	if ( d3d )
		IDirect3D9_Release( d3d );
	if ( !ok || d9.depthFormat == D3DFMT_UNKNOWN )
	{
		ri.Printf( PRINT_WARNING, "Direct3D 9: no render target or depth format\n" );
		return qfalse;
	}
	/* a unit of polygon offset: the depth format's smallest step */
	d9.depthUnit = d9.depthFormat == D3DFMT_D16 ? 1.0f / 65535.0f : 1.0f / 16777215.0f;
	return qtrue;
}

static qboolean D3D9R_MakeObjects( void )
{
	static const D3DVERTEXELEMENT9 elements[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 1, 0, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
		{ 2, 0, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		D3DDECL_END()
	};
	static const D3DVERTEXELEMENT9 constElements[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 1, 0, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		D3DDECL_END()
	};
	/* md3XyzNormal_t, its last four bytes again for the normal, and md3St_t */
	static const D3DVERTEXELEMENT9 modelElements[] = {
		{ 0, 0, D3DDECLTYPE_SHORT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 0, 4, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
		{ 1, 0, D3DDECLTYPE_SHORT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 1 },
		{ 1, 4, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    1 },
		{ 2, 0, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		D3DDECL_END()
	};
	/* hwr_skin_t */
	static const D3DVERTEXELEMENT9 bonesElements[] = {
		{ 0, 0,  D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 0, 16, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
		{ 0, 32, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
		{ 0, 48, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
		{ 0, offsetof( hwr_skin_t, normal ), D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
		{ 0, offsetof( hwr_skin_t, st ), D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		{ 0, offsetof( hwr_skin_t, bones ), D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 },
		D3DDECL_END()
	};
	D3DVERTEXELEMENT9 lightmapped[4];
	HRESULT hr;

	hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs, &d9.vs );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_const, &d9.vsConst );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_light, &d9.vsLight );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_fog, &d9.vsFog );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_model, &d9.vsModel );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_model_fog, &d9.vsModelFog );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexDeclaration( d9.device, modelElements, &d9.declModel );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_bones, &d9.vsBones );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_bones_fog, &d9.vsBonesFog );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexDeclaration( d9.device, bonesElements, &d9.declBones );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_lightmapped, &d9.vsLightmapped );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexShader( d9.device, (const DWORD *)d3d9_sm2_vs_lightmapped_const, &d9.vsLightmappedConst );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreatePixelShader( d9.device, (const DWORD *)d3d9_sm2_ps_lightmapped, &d9.psLightmapped );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreatePixelShader( d9.device, (const DWORD *)d3d9_sm2_ps, &d9.ps );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexDeclaration( d9.device, elements, &d9.decl );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexDeclaration( d9.device, constElements, &d9.declConst );
	/* texture and lightmap coordinates */
	memcpy( lightmapped, elements, sizeof( elements ) );
	lightmapped[2].Type = D3DDECLTYPE_FLOAT4;
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexDeclaration( d9.device, lightmapped, &d9.declLightmapped );
	memcpy( lightmapped, constElements, sizeof( constElements ) );
	lightmapped[1].Type = D3DDECLTYPE_FLOAT4;
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateVertexDeclaration( d9.device, lightmapped, &d9.declLightmappedConst );
	if ( SUCCEEDED( hr ) )
		hr = IDirect3DDevice9_CreateDepthStencilSurface( d9.device, (UINT)d9.width, (UINT)d9.height,
			d9.depthFormat, D3DMULTISAMPLE_NONE, 0, TRUE, &d9.depth, NULL );
	if ( FAILED( hr ) )
	{
		D3D9R_Fail( "making the shaders and depth buffer", hr );
		return qfalse;
	}
	return D3D9R_MakeRings( D3D9R_RING_SIZE, D3D9R_INDEX_RING_SIZE );
}

static void D3D9R_Destroy( void )
{
	IDirect3DSurface9 *back = NULL;
	int i;

	if ( !d9.device )
		return;
	D3D9R_Lock();
	/* nothing of the core's left bound: a plain device is not reset while
	 * any of its default pool resources is held, the frontend's binding
	 * of the frame included */
	d9.di->set_texture( d9.di->handle, NULL );
	if ( d9.inScene )
	{
		IDirect3DDevice9_EndScene( d9.device );
		d9.inScene = qfalse;
	}
	IDirect3DDevice9_SetTexture( d9.device, 0, NULL );
	IDirect3DDevice9_SetTexture( d9.device, 1, NULL );
	for ( i = 0; i < 3; i++ )
		IDirect3DDevice9_SetStreamSource( d9.device, (UINT)i, NULL, 0, 0 );
	IDirect3DDevice9_SetIndices( d9.device, NULL );
	IDirect3DDevice9_SetVertexShader( d9.device, NULL );
	IDirect3DDevice9_SetPixelShader( d9.device, NULL );
	IDirect3DDevice9_SetVertexDeclaration( d9.device, NULL );
	if ( SUCCEEDED( IDirect3DDevice9_GetBackBuffer( d9.device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back ) ) && back )
	{
		IDirect3DDevice9_SetRenderTarget( d9.device, 0, back );
		IDirect3DSurface9_Release( back );
	}
	IDirect3DDevice9_SetDepthStencilSurface( d9.device, NULL );
	D3D9R_DestroySlots();
	D3D9R_DestroyImages( NULL );
	D3D9R_RELEASE( d9.worldVbo );
	D3D9R_RELEASE( d9.modelVbo );
	D3D9R_FreeRings();
	D3D9R_RELEASE( d9.vs );
	D3D9R_RELEASE( d9.vsLight );
	D3D9R_RELEASE( d9.vsFog );
	D3D9R_RELEASE( d9.vsModel );
	D3D9R_RELEASE( d9.vsModelFog );
	D3D9R_RELEASE( d9.declModel );
	D3D9R_RELEASE( d9.vsBones );
	D3D9R_RELEASE( d9.vsBonesFog );
	D3D9R_RELEASE( d9.declBones );
	D3D9R_RELEASE( d9.vsLightmapped );
	D3D9R_RELEASE( d9.vsLightmappedConst );
	D3D9R_RELEASE( d9.psLightmapped );
	D3D9R_RELEASE( d9.declLightmapped );
	D3D9R_RELEASE( d9.declLightmappedConst );
	D3D9R_RELEASE( d9.vsConst );
	D3D9R_RELEASE( d9.ps );
	D3D9R_RELEASE( d9.decl );
	D3D9R_RELEASE( d9.declConst );
	D3D9R_RELEASE( d9.depth );
	D3D9R_Unlock();
	D3D9R_RELEASE( d9.device );
	{
		struct retro_hw_render_interface_d3d9 *di = d9.di;

		memset( &d9, 0, sizeof( d9 ) );
		d9.di = di;
	}
}

static void D3D9R_Shutdown( void )
{
	D3D9R_Destroy();
}

static const hwr_backend_t d3d9r_backend = {
	"Direct3D 9",
	D3D9R_BeginFrame,
	D3D9R_Present,
	D3D9R_DiscardFrame,
	D3D9R_Draw,
	D3D9R_Clear,
	D3D9R_UploadImage,
	D3D9R_UpdateImage,
	D3D9R_DestroyImages,
	D3D9R_CreateWorldVbo,
	D3D9R_DestroyWorldVbo,
	D3D9R_HaveWorldVbo,
	D3D9R_CreateModelVbo,
	D3D9R_WriteModelVbo,
	D3D9R_DestroyModelVbo,
	D3D9R_Precreate,
	D3D9R_SavePipelineCache,
	D3D9R_Shutdown,
	D3D9R_EndRun
};

const hwr_backend_t *D3D9R_Init( int width, int height )
{
	if ( d9.device )
		return &d3d9r_backend;
	if ( !d9.di || !d9.di->device || !d9.di->lock_context || !d9.di->unlock_context || !d9.di->set_texture ||
		!d9.di->get_sync_index || !d9.di->get_sync_index_mask || !d9.di->wait_sync_index )
	{
		ri.Printf( PRINT_WARNING, "Direct3D 9: the frontend gave no Direct3D 9 interface\n" );
		return NULL;
	}
	d9.device = d9.di->device;
	IDirect3DDevice9_AddRef( d9.device );
	d9.width  = width;
	d9.height = height;
	D3D9R_ForgetBindings();

	D3D9R_Lock();
	if ( !D3D9R_CheckDevice() || !D3D9R_MakeObjects() )
	{
		ri.Printf( PRINT_WARNING, "Direct3D 9: creating the renderer's objects failed\n" );
		D3D9R_Unlock();
		D3D9R_Destroy();
		return NULL;
	}
	D3D9R_Unlock();

	Q_strncpyz( glConfig.renderer_string, "Direct3D 9", sizeof( glConfig.renderer_string ) );
	Com_sprintf( glConfig.version_string, sizeof( glConfig.version_string ), "%s, interface %u",
		d9.ex ? "Direct3D9Ex" : "Direct3D 9", d9.di->interface_version );
	Q_strncpyz( glConfig.vendor_string, "Direct3D", sizeof( glConfig.vendor_string ) );
	ri.Printf( PRINT_ALL, "Direct3D 9 renderer (%s), interface version %u\n",
		d9.ex ? "Direct3D9Ex" : "Direct3D 9", d9.di->interface_version );
	return &d3d9r_backend;
}

void D3D9R_ContextDestroyed( void )
{
	if ( d9.device )
	{
		HWR_Lost();
		D3D9R_Destroy();
	}
	d9.di = NULL;
}

#endif /* HAVE_D3D9 */
