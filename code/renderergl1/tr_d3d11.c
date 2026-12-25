/*
===========================================================================
Direct3D 11 backend of renderergl1. See tr_hwr.h.

The frontend owns the device. With version 2 of the libretro D3D11
interface the core keeps a texture per frontend sync index, draws into it
holding the context lock, and names it with set_texture: nothing is
copied. With version 1 it has one texture and leaves it bound at pixel
shader slot 0, as that version asks.

A D3D11 buffer cannot be drawn from while it is mapped, so the frame's
rings are memory of the core's own, and its draws are kept with the state
that each needs. At the end of the frame, or before something that they use
changes, the rings go into a dynamic buffer of the same layout in one map
and the draws are made (D3D11R_Submit): one map a frame, not one a draw,
and the context is held only for that. Everything
else - state objects for every pipeline key, shaders (DXBC, built ahead of
time) - is made at load, not mid-game.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_D3D11

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <libretro.h>
#include <libretro_d3d11.h>

#include "tr_d3d_dxbc.h"

#define D3D11R_MAX_SLOTS        16
#define D3D11R_RING_SIZE        ( 16u << 20 )
#define D3D11R_INDEX_RING_SIZE  ( 4u << 20 )
#define D3D11R_STATE_TABLE      1024
#define D3D11R_MAX_DRAWS        4096        /* kept before they are made */
#define D3D11R_MAX_SETUPS       1024

typedef struct
{
	ID3D11Texture2D          *color;
	ID3D11RenderTargetView   *rtv;
	ID3D11ShaderResourceView *srv;
} d3d11r_slot_t;

/* The vertex and index rings: one block of memory and the one dynamic
 * buffer it goes into, vertexes first, so that a draw maps once */
typedef struct
{
	hwr_ring_t     vring;
	hwr_ring_t     iring;
	byte          *memory;
	ID3D11Buffer  *buffer;
	size_t         indexBase;      /* where the index ring starts in both */
	qboolean       discarded;      /* mapped once this frame */
} d3d11r_rings_t;

typedef struct
{
	ID3D11Texture2D          *texture;
	ID3D11ShaderResourceView *srv;
	int                       width, height;
	int                       levels;
	int                       components;
	qboolean                  mipmap;
} d3d11r_image_t;

/* the state objects a pipeline key comes to */
typedef struct
{
	uint32_t                  key;
	qboolean                  used;
	ID3D11BlendState         *blend;
	ID3D11DepthStencilState  *depth;
	ID3D11RasterizerState    *raster;
	ID3D11PixelShader        *ps;
	ID3D11VertexShader       *vs;
	ID3D11InputLayout        *layout;
} d3d11r_state_t;

typedef struct
{
	float mvp[16];
	float tcScale[4];
	float tcPlane[4];
	float fogEye[4];
} d3d11r_constants_t;

/* what changes less often than from draw to draw */
typedef struct
{
	D3D11_VIEWPORT            viewport;
	D3D11_RECT                scissor;
	d3d11r_constants_t        constants;
} d3d11r_setup_t;

typedef struct
{
	const d3d11r_state_t     *state;
	ID3D11ShaderResourceView *srv;
	ID3D11SamplerState       *sampler;
	ID3D11ShaderResourceView *lightmap;          /* NULL without one */
	ID3D11SamplerState       *lightmapSampler;
	ID3D11Buffer             *buffers[4];
	UINT                      offsets[4];
	UINT                      strides[4];
	int                       indexSrc;          /* HWR_SRC_* */
	UINT                      firstIndex;
	UINT                      numIndexes;
	int                       topology;
	int                       setup;
	unsigned                  bones;             /* hwr.bonesSerial, or 0 for none */
	size_t                    bonesOffset;       /* in the ring */
	int                       numBones;
} d3d11r_draw_t;

static struct
{
	struct retro_hw_render_interface_d3d11 *di;
	ID3D11Device             *device;
	ID3D11DeviceContext      *ctx;
	qboolean                  v2;
	qboolean                  locked;

	int                       width, height;
	d3d11r_slot_t             slots[D3D11R_MAX_SLOTS];
	unsigned                  slotMask;
	d3d11r_slot_t            *slot;
	qboolean                  recording;

	ID3D11Texture2D          *depth;
	ID3D11DepthStencilView   *dsv;

	d3d11r_rings_t            rings;

	ID3D11VertexShader       *vs;
	ID3D11PixelShader        *ps[4];
	ID3D11VertexShader       *vsLight;
	ID3D11VertexShader       *vsFog;
	ID3D11VertexShader       *vsLightmapped;
	ID3D11PixelShader        *psLightmapped[4];
	ID3D11InputLayout        *layoutLightmapped;
	ID3D11VertexShader       *vsModel;
	ID3D11VertexShader       *vsModelFog;
	ID3D11InputLayout        *layoutModel;
	ID3D11VertexShader       *vsBones;
	ID3D11VertexShader       *vsBonesFog;
	ID3D11InputLayout        *layoutBones;
	ID3D11InputLayout        *layout;
	ID3D11Buffer             *constants;
	ID3D11Buffer             *bones;
	unsigned                  boundBones;       /* hwr.bonesSerial, or 0 */
	int                       boundIndexSrc;    /* HWR_SRC_* */
	ID3D11SamplerState       *samplers[HWR_SAMPLERS];
	ID3D11BlendState         *blendStates[256];
	ID3D11DepthStencilState  *depthStates[8];
	ID3D11RasterizerState    *rasterStates[3][2];
	float                     rasterFactor, rasterUnits;

	d3d11r_state_t            states[D3D11R_STATE_TABLE];
	unsigned                  numStates;
	d3d11r_state_t            clearStates[4];
	const d3d11r_state_t     *overrideState;    /* a rectangle clear's */

	d3d11r_image_t            images[HWR_MAX_IMAGES];

	ID3D11Buffer             *worldVbo;
	ID3D11Buffer             *modelVbo;

	/* the draws that are yet to be made */
	d3d11r_draw_t            *draws;
	d3d11r_setup_t           *setups;
	int                       numDraws;
	int                       numSetups;        /* the last is the next draw's */
	qboolean                  clearPending;     /* the frame's own clear, before them */

	/* what the context has bound; forgotten when the frontend has had it */
	const d3d11r_state_t     *boundState;
	ID3D11ShaderResourceView *boundSrv;
	ID3D11SamplerState       *boundSampler;
	ID3D11ShaderResourceView *boundLightmap;
	ID3D11SamplerState       *boundLightmapSampler;
	ID3D11Buffer             *boundBuffers[4];
	UINT                      boundOffsets[4];
	UINT                      boundStrides[4];
	int                       boundTopology;
	d3d11r_setup_t            boundSetup;
	qboolean                  boundSetupValid;
	qboolean                  boundTargets;
} d3d;

static void D3D11R_Submit( void );

/*
===============================================================================
the context lock
===============================================================================
*/

static void D3D11R_ForgetBindings( void )
{
	d3d.boundState    = NULL;
	d3d.boundSrv      = NULL;
	d3d.boundSampler  = NULL;
	d3d.boundLightmap = NULL;
	d3d.boundLightmapSampler = NULL;
	memset( d3d.boundBuffers, 0, sizeof( d3d.boundBuffers ) );
	d3d.boundTopology = -1;
	d3d.boundTargets  = qfalse;
	d3d.boundSetupValid = qfalse;
}

/* The context is the core's from here until D3D11R_Unlock. */
static void D3D11R_Lock( void )
{
	if ( d3d.locked )
		return;
	d3d.locked = qtrue;
	if ( !d3d.v2 )
		return;
	if ( d3d.di->lock_context( d3d.di->handle ) )
	{
		/* the frontend has used it: everything is as it left it */
		D3D11R_ForgetBindings();
	}
}

static void D3D11R_Unlock( void )
{
	if ( !d3d.locked )
		return;
	D3D11R_Submit();
	d3d.locked = qfalse;
	if ( d3d.v2 )
		d3d.di->unlock_context( d3d.di->handle );
}

/*
===============================================================================
helpers
===============================================================================
*/

#define D3D11R_RELEASE( p ) do { if ( p ) { IUnknown_Release( (IUnknown *)(p) ); (p) = NULL; } } while ( 0 )

static void D3D11R_Fail( const char *what, HRESULT hr )
{
	ri.Printf( PRINT_WARNING, "Direct3D 11: %s failed (0x%08lx)\n", what, (unsigned long)hr );
}

static ID3D11Buffer *D3D11R_MakeBuffer( UINT size, UINT bind, D3D11_USAGE usage, const void *data )
{
	D3D11_BUFFER_DESC desc;
	D3D11_SUBRESOURCE_DATA init;
	ID3D11Buffer *buffer = NULL;
	HRESULT hr;

	memset( &desc, 0, sizeof( desc ) );
	desc.ByteWidth      = size;
	desc.Usage          = usage;
	desc.BindFlags      = bind;
	desc.CPUAccessFlags = usage == D3D11_USAGE_DYNAMIC ? D3D11_CPU_ACCESS_WRITE : 0;
	init.pSysMem          = data;
	init.SysMemPitch      = 0;
	init.SysMemSlicePitch = 0;
	hr = ID3D11Device_CreateBuffer( d3d.device, &desc, data ? &init : NULL, &buffer );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "CreateBuffer", hr );
		return NULL;
	}
	return buffer;
}

/*
===============================================================================
rings
===============================================================================
*/

static qboolean D3D11R_MakeRings( size_t vertexSize, size_t indexSize )
{
	d3d11r_rings_t *r = &d3d.rings;
	byte *mem = (byte *)malloc( vertexSize + indexSize );

	if ( !mem )
		return qfalse;
	r->buffer = D3D11R_MakeBuffer( (UINT)( vertexSize + indexSize ),
		D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DYNAMIC, NULL );
	if ( !r->buffer )
	{
		free( mem );
		return qfalse;
	}
	r->memory    = mem;
	r->indexBase = vertexSize;
	r->discarded = qfalse;
	HWR_RingReset( &r->vring, mem, vertexSize );
	HWR_RingReset( &r->iring, mem + vertexSize, indexSize );
	return qtrue;
}

static void D3D11R_FreeRings( void )
{
	D3D11R_RELEASE( d3d.rings.buffer );
	free( d3d.rings.memory );
	memset( &d3d.rings, 0, sizeof( d3d.rings ) );
}

/* A ring that ran out comes back twice the size for the next frame. */
static void D3D11R_RenewRings( void )
{
	d3d11r_rings_t *r = &d3d.rings;

	if ( r->vring.overflowed || r->iring.overflowed )
	{
		size_t vertexSize = r->vring.size << ( r->vring.overflowed ? 1 : 0 );
		size_t indexSize  = r->iring.size << ( r->iring.overflowed ? 1 : 0 );

		D3D11R_FreeRings();
		if ( !D3D11R_MakeRings( vertexSize, indexSize ) )
			D3D11R_MakeRings( D3D11R_RING_SIZE, D3D11R_INDEX_RING_SIZE );
		return;
	}
	HWR_RingReset( &r->vring, r->vring.mapped, r->vring.size );
	HWR_RingReset( &r->iring, r->iring.mapped, r->iring.size );
	r->discarded = qfalse;
}

/* What was written to the rings since the last time goes to the GPU, both
 * in one map. */
static qboolean D3D11R_FlushRings( void )
{
	d3d11r_rings_t *r = &d3d.rings;
	D3D11_MAPPED_SUBRESOURCE map;
	size_t vfrom = r->vring.flushed, vto = HWR_RingDataEnd( &r->vring );
	size_t ifrom = r->iring.flushed, ito = HWR_RingDataEnd( &r->iring );
	HRESULT hr;

	if ( vfrom > vto )
		vfrom = vto;
	if ( ifrom > ito )
		ifrom = ito;
	if ( vfrom == vto && ifrom == ito && r->discarded )
		return qtrue;
	if ( !r->discarded )
		vfrom = ifrom = 0;
	hr = ID3D11DeviceContext_Map( d3d.ctx, (ID3D11Resource *)r->buffer, 0,
		r->discarded ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &map );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "Map", hr );
		return qfalse;
	}
	memcpy( (byte *)map.pData + vfrom, r->vring.mapped + vfrom, vto - vfrom );
	memcpy( (byte *)map.pData + r->indexBase + ifrom, r->iring.mapped + ifrom, ito - ifrom );
	ID3D11DeviceContext_Unmap( d3d.ctx, (ID3D11Resource *)r->buffer, 0 );
	r->vring.flushed = vto;
	r->iring.flushed = ito;
	r->discarded     = qtrue;
	return qtrue;
}

/*
===============================================================================
state objects
===============================================================================
*/

static const D3D11_BLEND d3d11r_blendFactors[] = {
	D3D11_BLEND_ZERO, D3D11_BLEND_ONE,
	D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR,
	D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR,
	D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
	D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA,
	D3D11_BLEND_SRC_ALPHA_SAT
};

/* the alpha channel's factors: colour ones become their alpha twins */
static D3D11_BLEND D3D11R_AlphaFactor( D3D11_BLEND b )
{
	switch ( b )
	{
	case D3D11_BLEND_SRC_COLOR:      return D3D11_BLEND_SRC_ALPHA;
	case D3D11_BLEND_INV_SRC_COLOR:  return D3D11_BLEND_INV_SRC_ALPHA;
	case D3D11_BLEND_DEST_COLOR:     return D3D11_BLEND_DEST_ALPHA;
	case D3D11_BLEND_INV_DEST_COLOR: return D3D11_BLEND_INV_DEST_ALPHA;
	case D3D11_BLEND_SRC_ALPHA_SAT:  return D3D11_BLEND_ONE;
	default:                         return b;
	}
}

static ID3D11BlendState *D3D11R_BlendState( uint32_t key )
{
	unsigned bits = key & HWR_KEY_BLEND_MASK;
	D3D11_BLEND_DESC desc;
	D3D11_RENDER_TARGET_BLEND_DESC *rt = &desc.RenderTarget[0];
	HRESULT hr;

	if ( d3d.blendStates[bits] )
		return d3d.blendStates[bits];
	memset( &desc, 0, sizeof( desc ) );
	rt->RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if ( bits )
	{
		rt->BlendEnable    = TRUE;
		rt->SrcBlend       = d3d11r_blendFactors[HWR_BlendFactor( key, qtrue )];
		rt->DestBlend      = d3d11r_blendFactors[HWR_BlendFactor( key, qfalse )];
		rt->BlendOp        = D3D11_BLEND_OP_ADD;
		rt->SrcBlendAlpha  = D3D11R_AlphaFactor( rt->SrcBlend );
		rt->DestBlendAlpha = D3D11R_AlphaFactor( rt->DestBlend );
		rt->BlendOpAlpha   = D3D11_BLEND_OP_ADD;
	}
	else
	{
		rt->SrcBlend = rt->SrcBlendAlpha = D3D11_BLEND_ONE;
		rt->DestBlend = rt->DestBlendAlpha = D3D11_BLEND_ZERO;
		rt->BlendOp = rt->BlendOpAlpha = D3D11_BLEND_OP_ADD;
	}
	hr = ID3D11Device_CreateBlendState( d3d.device, &desc, &d3d.blendStates[bits] );
	if ( FAILED( hr ) )
		D3D11R_Fail( "CreateBlendState", hr );
	return d3d.blendStates[bits];
}

static ID3D11DepthStencilState *D3D11R_DepthState( uint32_t key )
{
	unsigned bits = ( ( key & HWR_KEY_DEPTHMASK ) ? 1 : 0 ) | ( ( key & HWR_KEY_NODEPTHTEST ) ? 2 : 0 ) |
		( ( key & HWR_KEY_DEPTHEQUAL ) ? 4 : 0 );
	D3D11_DEPTH_STENCIL_DESC desc;
	HRESULT hr;

	if ( d3d.depthStates[bits] )
		return d3d.depthStates[bits];
	memset( &desc, 0, sizeof( desc ) );
	/* GL writes no depth with the test off either */
	desc.DepthEnable    = ( bits & 2 ) ? FALSE : TRUE;
	desc.DepthWriteMask = ( bits & 1 ) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	desc.DepthFunc      = ( bits & 4 ) ? D3D11_COMPARISON_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
	hr = ID3D11Device_CreateDepthStencilState( d3d.device, &desc, &d3d.depthStates[bits] );
	if ( FAILED( hr ) )
		D3D11R_Fail( "CreateDepthStencilState", hr );
	return d3d.depthStates[bits];
}

/* Polygon offset is part of D3D11's rasterizer state: the offset ones are
 * made again when r_offsetFactor or r_offsetUnits change, which they do
 * only from the console. */
static ID3D11RasterizerState *D3D11R_RasterState( uint32_t key )
{
	int cull = HWR_KEY_CULL( key ), offset = ( key & HWR_KEY_POLYOFFSET ) ? 1 : 0;
	D3D11_RASTERIZER_DESC desc;
	HRESULT hr;

	if ( offset && ( hwr.offsetFactor != d3d.rasterFactor || hwr.offsetUnits != d3d.rasterUnits ) )
	{
		int c;

		D3D11R_Submit();
		for ( c = 0; c < 3; c++ )
			D3D11R_RELEASE( d3d.rasterStates[c][1] );
		d3d.rasterFactor = hwr.offsetFactor;
		d3d.rasterUnits  = hwr.offsetUnits;
	}
	if ( d3d.rasterStates[cull][offset] )
		return d3d.rasterStates[cull][offset];
	memset( &desc, 0, sizeof( desc ) );
	desc.FillMode = D3D11_FILL_SOLID;
	desc.CullMode = cull == HWR_CULL_FRONT ? D3D11_CULL_FRONT : cull == HWR_CULL_BACK ? D3D11_CULL_BACK
		: D3D11_CULL_NONE;
	/* GL's counter-clockwise front faces: D3D's clip space has y up as
	 * GL's does, so a triangle winds the same way */
	desc.FrontCounterClockwise = TRUE;
	if ( offset )
	{
		desc.DepthBias            = (INT)hwr.offsetUnits;
		desc.SlopeScaledDepthBias = hwr.offsetFactor;
	}
	desc.DepthClipEnable = TRUE;
	desc.ScissorEnable   = TRUE;
	hr = ID3D11Device_CreateRasterizerState( d3d.device, &desc, &d3d.rasterStates[cull][offset] );
	if ( FAILED( hr ) )
		D3D11R_Fail( "CreateRasterizerState", hr );
	return d3d.rasterStates[cull][offset];
}

static const d3d11r_state_t *D3D11R_State( uint32_t key )
{
	uint32_t h = ( key * 2654435761u ) >> 22;   /* 10 bits */
	unsigned n;

	for ( n = 0; n < D3D11R_STATE_TABLE; n++, h = ( h + 1 ) & ( D3D11R_STATE_TABLE - 1 ) )
	{
		d3d11r_state_t *s = &d3d.states[h];

		if ( s->used && s->key == key )
		{
			/* polygon offset values changed since it was made */
			if ( ( key & HWR_KEY_POLYOFFSET ) &&
				( hwr.offsetFactor != d3d.rasterFactor || hwr.offsetUnits != d3d.rasterUnits ) )
				s->raster = D3D11R_RasterState( key );
			return s;
		}
		if ( !s->used )
		{
			if ( d3d.numStates >= D3D11R_STATE_TABLE * 3 / 4 )
				return NULL;
			s->blend  = D3D11R_BlendState( key );
			s->depth  = D3D11R_DepthState( key );
			s->raster = D3D11R_RasterState( key );
			s->ps     = d3d.ps[HWR_KEY_ATEST( key )];
			s->vs     = ( key & HWR_KEY_FOG ) ? d3d.vsFog
				: HWR_KEY_LAYOUT( key ) == HWR_LAYOUT_WORLD_LIGHT ? d3d.vsLight : d3d.vs;
			s->layout = d3d.layout;
			if ( key & HWR_KEY_LIGHTMAPPED )
			{
				s->ps     = d3d.psLightmapped[HWR_KEY_ATEST( key )];
				s->vs     = d3d.vsLightmapped;
				s->layout = d3d.layoutLightmapped;
			}
			else if ( key & HWR_KEY_MODEL )
			{
				s->vs     = ( key & HWR_KEY_FOG ) ? d3d.vsModelFog : d3d.vsModel;
				s->layout = d3d.layoutModel;
				if ( key & HWR_KEY_BONES )
				{
					s->vs     = ( key & HWR_KEY_FOG ) ? d3d.vsBonesFog : d3d.vsBones;
					s->layout = d3d.layoutBones;
				}
			}
			if ( !s->blend || !s->depth || !s->raster || !s->ps )
				return NULL;
			s->key  = key;
			s->used = qtrue;
			d3d.numStates++;
			return s;
		}
	}
	return NULL;
}

static void D3D11R_Precreate( uint32_t key )
{
	D3D11R_Lock();
	/* its input layout is bound apart: the coordinates move with the binding */
	D3D11R_State( key & ~HWR_KEY_TC_LIGHTMAP );
}

/* D3D11 keeps no pipeline cache: its state objects are cheap to make and
 * the shaders come built. */
static void D3D11R_SavePipelineCache( void )
{
}

/*
===============================================================================
images
===============================================================================
*/

/* Before an image changes or goes: the draws of what it was */
static void D3D11R_SubmitImage( const d3d11r_image_t *img )
{
	int i;

	for ( i = 0; img->srv && i < d3d.numDraws; i++ )
		if ( d3d.draws[i].srv == img->srv || d3d.draws[i].lightmap == img->srv )
		{
			D3D11R_Submit();
			return;
		}
}

static void D3D11R_FreeImage( d3d11r_image_t *img )
{
	D3D11R_SubmitImage( img );
	if ( d3d.boundSrv == img->srv )
		d3d.boundSrv = NULL;
	if ( d3d.boundLightmap == img->srv )
		d3d.boundLightmap = NULL;
	D3D11R_RELEASE( img->srv );
	D3D11R_RELEASE( img->texture );
}

/* GL_RGB reads alpha as 1 and GL_LUMINANCE spreads red; D3D11 views have
 * no swizzle, so the pixels are made so. */
static const byte *D3D11R_Expand( const byte *rgba, int width, int height, int components, byte **scratch )
{
	size_t i, n = (size_t)width * height;
	byte *out;

	*scratch = NULL;
	if ( components == 4 )
		return rgba;
	for ( i = 0; i < n; i++ )
		if ( rgba[i * 4 + 3] != 255 || ( components == 1 &&
				( rgba[i * 4 + 1] != rgba[i * 4] || rgba[i * 4 + 2] != rgba[i * 4] ) ) )
			break;
	if ( i == n )
		return rgba;
	out = (byte *)ri.Hunk_AllocateTempMemory( (int)( n * 4 ) );
	for ( i = 0; i < n; i++ )
	{
		out[i * 4 + 0] = rgba[i * 4 + 0];
		out[i * 4 + 1] = components == 1 ? rgba[i * 4] : rgba[i * 4 + 1];
		out[i * 4 + 2] = components == 1 ? rgba[i * 4] : rgba[i * 4 + 2];
		out[i * 4 + 3] = 255;
	}
	*scratch = out;
	return out;
}

static void D3D11R_FillImage( d3d11r_image_t *img, const byte *rgba )
{
	byte *scratch;
	const byte *pixels = D3D11R_Expand( rgba, img->width, img->height, img->components, &scratch );

	D3D11R_SubmitImage( img );
	ID3D11DeviceContext_UpdateSubresource( d3d.ctx, (ID3D11Resource *)img->texture, 0, NULL,
		pixels, (UINT)img->width * 4, 0 );
	if ( img->levels > 1 )
		ID3D11DeviceContext_GenerateMips( d3d.ctx, img->srv );
	if ( scratch )
		ri.Hunk_FreeTempMemory( scratch );
}

static qboolean D3D11R_MakeImage( d3d11r_image_t *img )
{
	D3D11_TEXTURE2D_DESC desc;
	HRESULT hr;

	memset( &desc, 0, sizeof( desc ) );
	desc.Width            = (UINT)img->width;
	desc.Height           = (UINT)img->height;
	desc.MipLevels        = (UINT)img->levels;
	desc.ArraySize        = 1;
	desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage            = D3D11_USAGE_DEFAULT;
	desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
	if ( img->levels > 1 )
	{
		/* GenerateMips draws the chain */
		desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
		desc.MiscFlags  = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	}
	hr = ID3D11Device_CreateTexture2D( d3d.device, &desc, NULL, &img->texture );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "CreateTexture2D", hr );
		return qfalse;
	}
	hr = ID3D11Device_CreateShaderResourceView( d3d.device, (ID3D11Resource *)img->texture, NULL, &img->srv );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "CreateShaderResourceView", hr );
		return qfalse;
	}
	return qtrue;
}

static void D3D11R_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	d3d11r_image_t *img = &d3d.images[texnum];
	int levels = 1;

	D3D11R_Lock();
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
		D3D11R_FillImage( img, rgba );
		return;
	}
	/* D3D11 keeps what the context still uses alive itself */
	D3D11R_FreeImage( img );
	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	if ( !D3D11R_MakeImage( img ) )
	{
		D3D11R_FreeImage( img );
		memset( img, 0, sizeof( *img ) );
		return;
	}
	D3D11R_FillImage( img, rgba );
}

static void D3D11R_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	d3d11r_image_t *img = &d3d.images[texnum];

	if ( !img->texture || img->width != width || img->height != height )
	{
		D3D11R_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	D3D11R_Lock();
	D3D11R_FillImage( img, rgba );
}

static void D3D11R_DestroyImages( const byte *keep )
{
	int i;

	D3D11R_Lock();
	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
	{
		if ( keep && keep[i] )
			continue;
		D3D11R_FreeImage( &d3d.images[i] );
		memset( &d3d.images[i], 0, sizeof( d3d.images[i] ) );
	}
	d3d.boundSrv = NULL;
	d3d.boundLightmap = NULL;
}

/*
===============================================================================
world VBO
===============================================================================
*/

static void D3D11R_DestroyWorldVbo( void )
{
	D3D11R_Lock();
	D3D11R_Submit();
	D3D11R_RELEASE( d3d.worldVbo );
	memset( d3d.boundBuffers, 0, sizeof( d3d.boundBuffers ) );
}

static qboolean D3D11R_CreateWorldVbo( const void *data, int size )
{
	D3D11R_DestroyWorldVbo();
	d3d.worldVbo = D3D11R_MakeBuffer( (UINT)size, D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_IMMUTABLE, data );
	return d3d.worldVbo != NULL;
}

static qboolean D3D11R_HaveWorldVbo( void )
{
	return d3d.worldVbo != NULL;
}

static void D3D11R_DestroyModelVbo( void )
{
	D3D11R_Lock();
	D3D11R_Submit();
	D3D11R_RELEASE( d3d.modelVbo );
	d3d.boundIndexSrc = -1;
	memset( d3d.boundBuffers, 0, sizeof( d3d.boundBuffers ) );
}

static qboolean D3D11R_CreateModelVbo( int size )
{
	D3D11R_DestroyModelVbo();
	d3d.modelVbo = D3D11R_MakeBuffer( (UINT)size, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER,
		D3D11_USAGE_DEFAULT, NULL );
	return d3d.modelVbo != NULL;
}

static void D3D11R_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	D3D11_BOX box;
	int i;

	D3D11R_Lock();
	box.top = box.front = 0;
	box.bottom = box.back = 1;
	for ( i = 0; i < numParts; i++ )
	{
		box.left  = (UINT)parts[i].at;
		box.right = (UINT)( parts[i].at + parts[i].size );
		ID3D11DeviceContext_UpdateSubresource( d3d.ctx, (ID3D11Resource *)d3d.modelVbo, 0, &box,
			parts[i].data, 0, 0 );
	}
}

/*
===============================================================================
frames
===============================================================================
*/

static void D3D11R_DestroySlots( void )
{
	unsigned i;

	for ( i = 0; i < D3D11R_MAX_SLOTS; i++ )
	{
		D3D11R_RELEASE( d3d.slots[i].srv );
		D3D11R_RELEASE( d3d.slots[i].rtv );
		D3D11R_RELEASE( d3d.slots[i].color );
	}
	d3d.slot     = NULL;
	d3d.slotMask = 0;
}

static qboolean D3D11R_MakeSlots( unsigned mask )
{
	D3D11_TEXTURE2D_DESC desc;
	unsigned i;
	HRESULT hr;

	memset( &desc, 0, sizeof( desc ) );
	desc.Width            = (UINT)d3d.width;
	desc.Height           = (UINT)d3d.height;
	desc.MipLevels        = 1;
	desc.ArraySize        = 1;
	desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage            = D3D11_USAGE_DEFAULT;
	desc.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	for ( i = 0; i < D3D11R_MAX_SLOTS; i++ )
	{
		d3d11r_slot_t *s = &d3d.slots[i];

		if ( !( mask & ( 1u << i ) ) )
			continue;
		hr = ID3D11Device_CreateTexture2D( d3d.device, &desc, NULL, &s->color );
		if ( SUCCEEDED( hr ) )
			hr = ID3D11Device_CreateRenderTargetView( d3d.device, (ID3D11Resource *)s->color, NULL, &s->rtv );
		if ( SUCCEEDED( hr ) )
			hr = ID3D11Device_CreateShaderResourceView( d3d.device, (ID3D11Resource *)s->color, NULL, &s->srv );
		if ( FAILED( hr ) )
		{
			D3D11R_Fail( "making the frame textures", hr );
			return qfalse;
		}
	}
	d3d.slotMask = mask;
	return qtrue;
}

static void D3D11R_BeginFrame( void )
{
	unsigned index = 0, mask = 1;

	if ( d3d.v2 )
	{
		mask  = d3d.di->get_sync_index_mask( d3d.di->handle );
		index = d3d.di->get_sync_index( d3d.di->handle );
	}
	if ( mask != d3d.slotMask )
	{
		D3D11R_Lock();
		D3D11R_DestroySlots();
		if ( !D3D11R_MakeSlots( mask ) )
		{
			D3D11R_DestroySlots();
			return;
		}
	}
	if ( index >= D3D11R_MAX_SLOTS || !d3d.slots[index].color )
		return;
	if ( d3d.v2 )
	{
		/* the frontend is done with this index's texture; never waited on
		 * with the lock held, which its thread needs to finish */
		D3D11R_Unlock();
		d3d.di->wait_sync_index( d3d.di->handle );
	}

	d3d.slot = &d3d.slots[index];
	D3D11R_RenewRings();
	if ( !d3d.rings.buffer )
		return;

	d3d.clearPending = qtrue;
	D3D11R_ForgetBindings();
	d3d.recording = qtrue;
	hwr.vring     = &d3d.rings.vring;
	hwr.iring     = &d3d.rings.iring;
	hwr.frameOpen = qtrue;
}

static qboolean D3D11R_Present( void )
{
	ID3D11ShaderResourceView *none = NULL;

	if ( !d3d.recording )
		return qfalse;
	D3D11R_Submit();
	d3d.recording = qfalse;
	D3D11R_Lock();
	/* the frame texture is read now, not written */
	ID3D11DeviceContext_OMSetRenderTargets( d3d.ctx, 0, NULL, NULL );
	d3d.boundTargets = qfalse;
	if ( d3d.v2 )
	{
		d3d.di->set_texture( d3d.di->handle, d3d.slot->color );
		/* video_refresh comes next; it must not be called holding it */
		D3D11R_Unlock();
		return qtrue;
	}
	ID3D11DeviceContext_PSSetShaderResources( d3d.ctx, 0, 1, &none );
	ID3D11DeviceContext_PSSetShaderResources( d3d.ctx, 0, 1, &d3d.slot->srv );
	d3d.boundSrv = d3d.slot->srv;
	D3D11R_Unlock();
	return qtrue;
}

static void D3D11R_DiscardFrame( void )
{
	d3d.numDraws     = 0;
	d3d.numSetups    = 0;
	d3d.clearPending = qfalse;
	d3d.recording    = qfalse;
}

/* retro_run returns: the frontend may have the context */
static void D3D11R_EndRun( void )
{
	D3D11R_Unlock();
}

/*
===============================================================================
drawing
===============================================================================
*/

static void D3D11R_Viewport( D3D11_VIEWPORT *v )
{
	v->TopLeftX = (FLOAT)hwr.viewport[0];
	v->TopLeftY = (FLOAT)( hwr.height - ( hwr.viewport[1] + hwr.viewport[3] ) );
	v->Width    = (FLOAT)hwr.viewport[2];
	v->Height   = (FLOAT)hwr.viewport[3];
	v->MinDepth = hwr.depthRange[0];
	v->MaxDepth = hwr.depthRange[1];
}

static void D3D11R_Scissor( D3D11_RECT *r )
{
	int x, y, w, h;

	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	r->left   = x;
	r->top    = y;
	r->right  = x + w;
	r->bottom = y + h;
}

/* GL's clip space to D3D's: depth 0..1 */
static const float d3d11r_clipCorrection[16] = {
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f, 1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f
};

static void D3D11R_Constants( d3d11r_constants_t *c )
{
	HWR_ComputeMvp( d3d11r_clipCorrection, c->mvp );
	memcpy( c->tcScale, hwr.tcScale, sizeof( c->tcScale ) );
	memcpy( c->tcPlane, hwr.tcPlane, sizeof( c->tcPlane ) );
	memcpy( c->fogEye, hwr.fogEye, sizeof( c->fogEye ) );
}

static void D3D11R_BindConstants( const d3d11r_constants_t *c )
{
	D3D11_MAPPED_SUBRESOURCE map;

	if ( FAILED( ID3D11DeviceContext_Map( d3d.ctx, (ID3D11Resource *)d3d.constants, 0,
			D3D11_MAP_WRITE_DISCARD, 0, &map ) ) )
		return;
	memcpy( map.pData, c, sizeof( *c ) );
	ID3D11DeviceContext_Unmap( d3d.ctx, (ID3D11Resource *)d3d.constants, 0 );
}

/* The setup of the next draw. */
static int D3D11R_Setup( void )
{
	uint32_t dirty = d3d.numSetups ? hwr.dirty : (uint32_t)HWR_DIRTY_ALL;
	d3d11r_setup_t *s;

	/* polygon offset is in the rasterizer state */
	hwr.dirty = 0;
	if ( !( dirty & ( HWR_DIRTY_VIEWPORT | HWR_DIRTY_SCISSOR | HWR_DIRTY_MVP | HWR_DIRTY_TCSCALE ) ) )
		return d3d.numSetups - 1;
	s = &d3d.setups[d3d.numSetups];
	if ( d3d.numSetups )
		*s = s[-1];
	if ( dirty & HWR_DIRTY_VIEWPORT )
		D3D11R_Viewport( &s->viewport );
	if ( dirty & HWR_DIRTY_SCISSOR )
		D3D11R_Scissor( &s->scissor );
	if ( dirty & ( HWR_DIRTY_MVP | HWR_DIRTY_TCSCALE ) )
		D3D11R_Constants( &s->constants );
	return d3d.numSetups++;
}

static void D3D11R_BindSetup( const d3d11r_setup_t *s )
{
	d3d11r_setup_t *bound = &d3d.boundSetup;
	const qboolean all = d3d.boundSetupValid ? qfalse : qtrue;

	if ( all || memcmp( &s->viewport, &bound->viewport, sizeof( s->viewport ) ) )
		ID3D11DeviceContext_RSSetViewports( d3d.ctx, 1, &s->viewport );
	if ( all || memcmp( &s->scissor, &bound->scissor, sizeof( s->scissor ) ) )
		ID3D11DeviceContext_RSSetScissorRects( d3d.ctx, 1, &s->scissor );
	if ( all || memcmp( &s->constants, &bound->constants, sizeof( s->constants ) ) )
		D3D11R_BindConstants( &s->constants );
	*bound = *s;
	d3d.boundSetupValid = qtrue;
}

static void D3D11R_MakeDraw( const d3d11r_draw_t *d )
{
	const d3d11r_state_t *state = d->state;

	if ( state != d3d.boundState )
	{
		static const FLOAT blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

		if ( !d3d.boundState || state->blend != d3d.boundState->blend )
			ID3D11DeviceContext_OMSetBlendState( d3d.ctx, state->blend, blendFactor, 0xffffffffu );
		if ( !d3d.boundState || state->depth != d3d.boundState->depth )
			ID3D11DeviceContext_OMSetDepthStencilState( d3d.ctx, state->depth, 0 );
		if ( !d3d.boundState || state->raster != d3d.boundState->raster )
			ID3D11DeviceContext_RSSetState( d3d.ctx, state->raster );
		if ( !d3d.boundState || state->ps != d3d.boundState->ps )
			ID3D11DeviceContext_PSSetShader( d3d.ctx, state->ps, NULL, 0 );
		if ( !d3d.boundState || state->vs != d3d.boundState->vs )
			ID3D11DeviceContext_VSSetShader( d3d.ctx, state->vs, NULL, 0 );
		if ( !d3d.boundState || state->layout != d3d.boundState->layout )
			ID3D11DeviceContext_IASetInputLayout( d3d.ctx, state->layout );
		d3d.boundState = state;
	}
	if ( d->topology != d3d.boundTopology )
	{
		ID3D11DeviceContext_IASetPrimitiveTopology( d3d.ctx, (D3D11_PRIMITIVE_TOPOLOGY)d->topology );
		d3d.boundTopology = d->topology;
	}
	if ( d->srv != d3d.boundSrv )
	{
		ID3D11DeviceContext_PSSetShaderResources( d3d.ctx, 0, 1, &d->srv );
		d3d.boundSrv = d->srv;
	}
	if ( d->sampler != d3d.boundSampler )
	{
		ID3D11DeviceContext_PSSetSamplers( d3d.ctx, 0, 1, &d->sampler );
		d3d.boundSampler = d->sampler;
	}
	if ( d->lightmap && d->lightmap != d3d.boundLightmap )
	{
		ID3D11DeviceContext_PSSetShaderResources( d3d.ctx, 1, 1, &d->lightmap );
		d3d.boundLightmap = d->lightmap;
	}
	if ( d->lightmap && d->lightmapSampler != d3d.boundLightmapSampler )
	{
		ID3D11DeviceContext_PSSetSamplers( d3d.ctx, 1, 1, &d->lightmapSampler );
		d3d.boundLightmapSampler = d->lightmapSampler;
	}
	if ( memcmp( d->buffers, d3d.boundBuffers, sizeof( d->buffers ) ) ||
		memcmp( d->offsets, d3d.boundOffsets, sizeof( d->offsets ) ) ||
		memcmp( d->strides, d3d.boundStrides, sizeof( d->strides ) ) )
	{
		ID3D11DeviceContext_IASetVertexBuffers( d3d.ctx, 0, 4, d->buffers, d->strides, d->offsets );
		memcpy( d3d.boundBuffers, d->buffers, sizeof( d->buffers ) );
		memcpy( d3d.boundOffsets, d->offsets, sizeof( d->offsets ) );
		memcpy( d3d.boundStrides, d->strides, sizeof( d->strides ) );
	}
	if ( d->bones && d->bones != d3d.boundBones )
	{
		D3D11_MAPPED_SUBRESOURCE map;

		if ( FAILED( ID3D11DeviceContext_Map( d3d.ctx, (ID3D11Resource *)d3d.bones, 0, D3D11_MAP_WRITE_DISCARD, 0, &map ) ) )
			return;
		memcpy( map.pData, d3d.rings.vring.mapped + d->bonesOffset, (size_t)d->numBones * 48 );
		ID3D11DeviceContext_Unmap( d3d.ctx, (ID3D11Resource *)d3d.bones, 0 );
		d3d.boundBones = d->bones;
	}
	if ( d->indexSrc != d3d.boundIndexSrc )
	{
		d3d.boundIndexSrc = d->indexSrc;
		if ( d->indexSrc == HWR_SRC_MODEL )
			ID3D11DeviceContext_IASetIndexBuffer( d3d.ctx, d3d.modelVbo, DXGI_FORMAT_R32_UINT, 0 );
		else
			ID3D11DeviceContext_IASetIndexBuffer( d3d.ctx, d3d.rings.buffer, DXGI_FORMAT_R32_UINT,
				(UINT)d3d.rings.indexBase );
	}
	ID3D11DeviceContext_DrawIndexed( d3d.ctx, d->numIndexes, d->firstIndex, 0 );
}

/* The draws kept so far, made. */
static void D3D11R_Submit( void )
{
	const int numDraws = d3d.numDraws;
	int i, setup = -1;

	if ( !numDraws && !d3d.clearPending )
		return;
	d3d.numDraws  = 0;
	d3d.numSetups = 0;
	D3D11R_Lock();
	if ( d3d.clearPending )
	{
		static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

		d3d.clearPending = qfalse;
		ID3D11DeviceContext_ClearRenderTargetView( d3d.ctx, d3d.slot->rtv, black );
		ID3D11DeviceContext_ClearDepthStencilView( d3d.ctx, d3d.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0 );
	}
	if ( !numDraws || !D3D11R_FlushRings() )
		return;
	if ( !d3d.boundTargets )
	{
		/* everything that does not change in a frame */
		ID3D11DeviceContext_OMSetRenderTargets( d3d.ctx, 1, &d3d.slot->rtv, d3d.dsv );
		ID3D11DeviceContext_IASetIndexBuffer( d3d.ctx, d3d.rings.buffer, DXGI_FORMAT_R32_UINT,
			(UINT)d3d.rings.indexBase );
		d3d.boundIndexSrc = HWR_SRC_RING;
		/* the stages this renderer has no shader for: a frontend that
		 * draws with a geometry shader (RetroArch's, for its text and
		 * menu) leaves it bound, and every draw would go through it */
		ID3D11DeviceContext_GSSetShader( d3d.ctx, NULL, NULL, 0 );
		ID3D11DeviceContext_HSSetShader( d3d.ctx, NULL, NULL, 0 );
		ID3D11DeviceContext_DSSetShader( d3d.ctx, NULL, NULL, 0 );
		ID3D11DeviceContext_VSSetConstantBuffers( d3d.ctx, 0, 1, &d3d.constants );
		ID3D11DeviceContext_VSSetConstantBuffers( d3d.ctx, 1, 1, &d3d.bones );
		d3d.boundTargets = qtrue;
	}
	for ( i = 0; i < numDraws; i++ )
	{
		if ( d3d.draws[i].setup != setup )
		{
			setup = d3d.draws[i].setup;
			D3D11R_BindSetup( &d3d.setups[setup] );
		}
		D3D11R_MakeDraw( &d3d.draws[i] );
	}
}

static void D3D11R_Draw( size_t indexOffset, int numIndexes, qboolean lines )
{
	const d3d11r_state_t *state;
	d3d11r_image_t *img;
	d3d11r_draw_t *d;
	int i;

	if ( !d3d.recording )
		return;
	state = d3d.overrideState ? d3d.overrideState
		: D3D11R_State( HWR_Key( hwr.stateBits, hwr.cull, hwr.polygonOffset, hwr.layout, lines )
			& ~HWR_KEY_TC_LIGHTMAP );
	if ( !state )
		return;
	i = hwr.texnum > 0 && hwr.texnum < HWR_MAX_IMAGES ? hwr.texnum : 0;
	if ( !d3d.images[i].srv )
		i = tr.defaultImage ? tr.defaultImage->texnum : 0;
	img = &d3d.images[i];
	if ( !img->srv )
		return;
	if ( d3d.numDraws == D3D11R_MAX_DRAWS || d3d.numSetups == D3D11R_MAX_SETUPS )
		D3D11R_Submit();

	d = &d3d.draws[d3d.numDraws];
	d->state      = state;
	d->srv        = img->srv;
	d->sampler    = d3d.samplers[HWR_Sampler( i, img->mipmap )];
	d->lightmap   = NULL;
	d->lightmapSampler = NULL;
	if ( hwr.layout & HWR_LAYOUT_LIGHTMAPPED )
	{
		i = hwr.lightmapTexnum > 0 && hwr.lightmapTexnum < HWR_MAX_IMAGES ? hwr.lightmapTexnum : 0;
		if ( !d3d.images[i].srv )
			i = tr.whiteImage->texnum;
		d->lightmap        = d3d.images[i].srv;
		d->lightmapSampler = d3d.samplers[HWR_Sampler( i, d3d.images[i].mipmap )];
	}
	d->topology   = lines ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	d->indexSrc   = hwr.indexSrc;
	d->firstIndex = (UINT)( indexOffset >> 2 );
	d->numIndexes = (UINT)numIndexes;
	d->setup      = D3D11R_Setup();
	for ( i = 0; i < 3; i++ )
	{
		d->buffers[i] = hwr.src[i] == HWR_SRC_WORLD ? d3d.worldVbo : hwr.src[i] == HWR_SRC_MODEL ? d3d.modelVbo
			: d3d.rings.buffer;
		d->offsets[i] = (UINT)hwr.offset[i];
	}
	/* the fourth is a model's: the ring's to the others, whatever is there */
	d->buffers[3] = d3d.rings.buffer;
	d->offsets[3] = 0;
	d->strides[3] = 0;
	d->bones       = ( hwr.layout & HWR_LAYOUT_BONES ) ? hwr.bonesSerial : 0;
	d->bonesOffset = hwr.bonesOffset;
	d->numBones    = hwr.numBones;
	if ( hwr.layout & HWR_LAYOUT_TC_LIGHTMAP )
		d->offsets[2] += (UINT)HWR_TC_LIGHTMAP_SHIFT;
	if ( hwr.layout & HWR_LAYOUT_MODEL )
	{
		d->strides[0] = d->strides[1] = d->strides[2] = ( hwr.layout & HWR_LAYOUT_BONES ) ? sizeof( hwr_skin_t ) : 8;
		d->offsets[3] = (UINT)hwr.offset[3];
	}
	else if ( hwr.layout == HWR_LAYOUT_STREAM )
	{
		d->strides[0] = 16;
		d->strides[1] = 4;
		d->strides[2] = 8;
	}
	else
	{
		d->strides[0] = sizeof( worldVert_t );
		d->strides[1] = HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_WORLD ? sizeof( worldVert_t ) : 0;
		d->strides[2] = sizeof( worldVert_t );
	}
	d3d.numDraws++;
}

/* The state a rectangle clear draws with: no blending, colour written or
 * not, depth always passing and written or not, no culling. */
static const d3d11r_state_t *D3D11R_ClearState( qboolean color, qboolean depth )
{
	d3d11r_state_t *s = &d3d.clearStates[( color ? 1 : 0 ) | ( depth ? 2 : 0 )];
	D3D11_BLEND_DESC blend;
	D3D11_DEPTH_STENCIL_DESC ds;
	HRESULT hr;

	if ( s->used )
		return s;
	memset( &blend, 0, sizeof( blend ) );
	blend.RenderTarget[0].SrcBlend = blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	blend.RenderTarget[0].DestBlend = blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
	blend.RenderTarget[0].BlendOp = blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blend.RenderTarget[0].RenderTargetWriteMask = color ? D3D11_COLOR_WRITE_ENABLE_ALL : 0;
	memset( &ds, 0, sizeof( ds ) );
	ds.DepthEnable    = depth ? TRUE : FALSE;
	ds.DepthWriteMask = depth ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	ds.DepthFunc      = D3D11_COMPARISON_ALWAYS;
	hr = ID3D11Device_CreateBlendState( d3d.device, &blend, &s->blend );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateDepthStencilState( d3d.device, &ds, &s->depth );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "making the clear state", hr );
		return NULL;
	}
	s->raster = D3D11R_RasterState( HWR_Key( 0, HWR_CULL_NONE, qfalse, HWR_LAYOUT_STREAM, qfalse ) );
	s->ps     = d3d.ps[0];
	s->vs     = d3d.vs;
	s->layout = d3d.layout;
	s->used   = qtrue;
	return s;
}

static void D3D11R_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	static const float identity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
	/* at the far plane: z 1 in GL's clip space is depth 1 */
	static const float quad[4][4] = { { -1, -1, 1, 0 }, { 1, -1, 1, 0 }, { 1, 1, 1, 0 }, { -1, 1, 1, 0 } };
	static const glIndex_t quadIndexes[6] = { 0, 1, 2, 0, 2, 3 };
	float proj[16], view[16];
	int x, y, w, h, viewport[4], src[4], layout, texnum;
	size_t offset[4];
	qboolean clip;
	float depthRange[2];
	glIndex_t *idx;
	byte rgba[4];

	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	/* D3D11 clears whole views; GL what the scissor lets through */
	if ( x == 0 && y == 0 && w == d3d.width && h == d3d.height )
	{
		/* the first view's, of what is cleared already */
		if ( d3d.clearPending && !d3d.numDraws && !color )
			return;
		D3D11R_Submit();
		D3D11R_Lock();
		if ( color )
		{
			FLOAT c[4];

			c[0] = r; c[1] = g; c[2] = b; c[3] = a;
			ID3D11DeviceContext_ClearRenderTargetView( d3d.ctx, d3d.slot->rtv, c );
		}
		if ( depth )
			ID3D11DeviceContext_ClearDepthStencilView( d3d.ctx, d3d.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0 );
		return;
	}

	/* a rectangle (a view smaller than the frame, as the menus' models
	 * are): a quad over all of the frame, cut by the scissor */
	d3d.overrideState = D3D11R_ClearState( color, depth );
	if ( !d3d.overrideState )
		return;
	HWR_GetProjection( proj );
	HWR_GetModelview( view );
	clip = hwr.clipEnabled;
	memcpy( viewport, hwr.viewport, sizeof( viewport ) );
	memcpy( depthRange, hwr.depthRange, sizeof( depthRange ) );
	memcpy( src, hwr.src, sizeof( src ) );
	memcpy( offset, hwr.offset, sizeof( offset ) );
	layout = hwr.layout;
	texnum = hwr.texnum;

	HWR_SetProjection( identity );
	HWR_SetModelview( identity );
	hwr.clipEnabled = qfalse;
	HWR_SetViewport( 0, 0, d3d.width, d3d.height );
	HWR_SetDepthRange( 0.0f, 1.0f );
	hwr.texnum = tr.whiteImage ? tr.whiteImage->texnum : 0;
	rgba[0] = (byte)( r * 255.0f + 0.5f );
	rgba[1] = (byte)( g * 255.0f + 0.5f );
	rgba[2] = (byte)( b * 255.0f + 0.5f );
	rgba[3] = (byte)( a * 255.0f + 0.5f );
	HWR_ArrayXyz( quad[0], 16, 4 );
	HWR_ArrayColorConst( rgba, 4 );
	HWR_ArrayTexCoordConst( 4 );
	idx = HWR_ScratchIndexes( 6 );
	if ( idx )
	{
		memcpy( idx, quadIndexes, sizeof( quadIndexes ) );
		HWR_DrawElements( 6, idx );
	}

	d3d.overrideState = NULL;
	HWR_SetProjection( proj );
	HWR_SetModelview( view );
	hwr.clipEnabled = clip;
	hwr.dirty |= HWR_DIRTY_MVP;
	HWR_SetViewport( viewport[0], viewport[1], viewport[2], viewport[3] );
	HWR_SetDepthRange( depthRange[0], depthRange[1] );
	memcpy( hwr.src, src, sizeof( src ) );
	memcpy( hwr.offset, offset, sizeof( offset ) );
	hwr.layout = layout;
	hwr.texnum = texnum;
}

/*
===============================================================================
init and shutdown
===============================================================================
*/

void D3D11R_SetInterface( struct retro_hw_render_interface_d3d11 *iface )
{
	d3d.di = iface;
}

qboolean D3D11R_HaveInterface( void )
{
	return d3d.di != NULL;
}

static qboolean D3D11R_MakeDepth( void )
{
	D3D11_TEXTURE2D_DESC desc;
	HRESULT hr;

	memset( &desc, 0, sizeof( desc ) );
	desc.Width            = (UINT)d3d.width;
	desc.Height           = (UINT)d3d.height;
	desc.MipLevels        = 1;
	desc.ArraySize        = 1;
	desc.Format           = DXGI_FORMAT_D24_UNORM_S8_UINT;
	desc.SampleDesc.Count = 1;
	desc.Usage            = D3D11_USAGE_DEFAULT;
	desc.BindFlags        = D3D11_BIND_DEPTH_STENCIL;
	hr = ID3D11Device_CreateTexture2D( d3d.device, &desc, NULL, &d3d.depth );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateDepthStencilView( d3d.device, (ID3D11Resource *)d3d.depth, NULL, &d3d.dsv );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "making the depth buffer", hr );
		return qfalse;
	}
	return qtrue;
}

static qboolean D3D11R_MakeShaders( void )
{
	static const D3D11_INPUT_ELEMENT_DESC elements[3] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    2, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }
	};
	static const struct { const void *code; size_t size; } ps[4] = {
		{ d3d_dxbc_ps_atest0, sizeof( d3d_dxbc_ps_atest0 ) },
		{ d3d_dxbc_ps_atest1, sizeof( d3d_dxbc_ps_atest1 ) },
		{ d3d_dxbc_ps_atest2, sizeof( d3d_dxbc_ps_atest2 ) },
		{ d3d_dxbc_ps_atest3, sizeof( d3d_dxbc_ps_atest3 ) }
	};
	static const struct { const void *code; size_t size; } psLightmapped[4] = {
		{ d3d_dxbc_ps_lightmapped_atest0, sizeof( d3d_dxbc_ps_lightmapped_atest0 ) },
		{ d3d_dxbc_ps_lightmapped_atest1, sizeof( d3d_dxbc_ps_lightmapped_atest1 ) },
		{ d3d_dxbc_ps_lightmapped_atest2, sizeof( d3d_dxbc_ps_lightmapped_atest2 ) },
		{ d3d_dxbc_ps_lightmapped_atest3, sizeof( d3d_dxbc_ps_lightmapped_atest3 ) }
	};
	/* md3XyzNormal_t, md3St_t, and a model draw's vectors */
	D3D11_INPUT_ELEMENT_DESC elementsModel[5 + HWR_MODEL_VECTORS] = {
		{ "POSITION", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL",   0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, 4, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       2, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "POSITION", 1, DXGI_FORMAT_R16G16B16A16_SNORM, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL",   1, DXGI_FORMAT_R8G8B8A8_UNORM,     1, 4, D3D11_INPUT_PER_VERTEX_DATA, 0 }
	};
	/* hwr_skin_t and the vectors */
	D3D11_INPUT_ELEMENT_DESC elementsBones[7 + HWR_MODEL_VECTORS] = {
		{ "WEIGHT",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "WEIGHT",   1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "WEIGHT",   2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "WEIGHT",   3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof( hwr_skin_t, normal ), D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof( hwr_skin_t, st ),     D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "BONES",    0, DXGI_FORMAT_R8G8B8A8_UINT,      0, offsetof( hwr_skin_t, bones ),  D3D11_INPUT_PER_VERTEX_DATA, 0 }
	};
	/* the last with the lightmap's coordinates */
	D3D11_INPUT_ELEMENT_DESC elementsLightmapped[3];
	HRESULT hr;
	int i;

	hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs, sizeof( d3d_dxbc_vs ), NULL, &d3d.vs );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_light, sizeof( d3d_dxbc_vs_light ), NULL,
			&d3d.vsLight );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_fog, sizeof( d3d_dxbc_vs_fog ), NULL, &d3d.vsFog );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_lightmapped, sizeof( d3d_dxbc_vs_lightmapped ),
			NULL, &d3d.vsLightmapped );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_model, sizeof( d3d_dxbc_vs_model ), NULL,
			&d3d.vsModel );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_model_fog, sizeof( d3d_dxbc_vs_model_fog ), NULL,
			&d3d.vsModelFog );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_bones, sizeof( d3d_dxbc_vs_bones ), NULL,
			&d3d.vsBones );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateVertexShader( d3d.device, d3d_dxbc_vs_bones_fog, sizeof( d3d_dxbc_vs_bones_fog ), NULL,
			&d3d.vsBonesFog );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "CreateVertexShader", hr );
		return qfalse;
	}
	for ( i = 0; i < 4; i++ )
	{
		hr = ID3D11Device_CreatePixelShader( d3d.device, ps[i].code, ps[i].size, NULL, &d3d.ps[i] );
		if ( SUCCEEDED( hr ) )
			hr = ID3D11Device_CreatePixelShader( d3d.device, psLightmapped[i].code, psLightmapped[i].size, NULL,
				&d3d.psLightmapped[i] );
		if ( FAILED( hr ) )
		{
			D3D11R_Fail( "CreatePixelShader", hr );
			return qfalse;
		}
	}
	hr = ID3D11Device_CreateInputLayout( d3d.device, elements, 3, d3d_dxbc_vs, sizeof( d3d_dxbc_vs ),
		&d3d.layout );
	memcpy( elementsLightmapped, elements, sizeof( elementsLightmapped ) );
	elementsLightmapped[2].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateInputLayout( d3d.device, elementsLightmapped, 3, d3d_dxbc_vs_lightmapped,
			sizeof( d3d_dxbc_vs_lightmapped ), &d3d.layoutLightmapped );
	for ( i = 0; i < HWR_MODEL_VECTORS; i++ )
	{
		D3D11_INPUT_ELEMENT_DESC *e = &elementsModel[5 + i];

		memset( e, 0, sizeof( *e ) );
		e->SemanticName         = "MODEL";
		e->SemanticIndex        = (UINT)i;
		e->Format               = DXGI_FORMAT_R32G32B32A32_FLOAT;
		e->InputSlot            = 3;
		e->AlignedByteOffset    = (UINT)( i * 16 );
		e->InputSlotClass       = D3D11_INPUT_PER_INSTANCE_DATA;
		e->InstanceDataStepRate = 1;
		elementsBones[7 + i]    = *e;
	}
	/* (vs_model_fog has the same input) */
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateInputLayout( d3d.device, elementsModel, 5 + HWR_MODEL_VECTORS, d3d_dxbc_vs_model,
			sizeof( d3d_dxbc_vs_model ), &d3d.layoutModel );
	if ( SUCCEEDED( hr ) )
		hr = ID3D11Device_CreateInputLayout( d3d.device, elementsBones, 7 + HWR_MODEL_VECTORS, d3d_dxbc_vs_bones,
			sizeof( d3d_dxbc_vs_bones ), &d3d.layoutBones );
	if ( FAILED( hr ) )
	{
		D3D11R_Fail( "CreateInputLayout", hr );
		return qfalse;
	}
	d3d.constants = D3D11R_MakeBuffer( sizeof( d3d11r_constants_t ), D3D11_BIND_CONSTANT_BUFFER,
		D3D11_USAGE_DYNAMIC, NULL );
	d3d.bones = D3D11R_MakeBuffer( HWR_BONES_SIZE, D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, NULL );
	return d3d.constants != NULL && d3d.bones != NULL;
}

static qboolean D3D11R_MakeSamplers( void )
{
	/* GL_NEAREST .. GL_LINEAR_MIPMAP_LINEAR as minifying filters, the
	 * magnifying one from GL_TextureMode's table, then plain linear */
	static const struct { D3D11_FILTER filter; qboolean mips; } modes[HWR_FILTERS] = {
		{ D3D11_FILTER_MIN_MAG_MIP_POINT,        qfalse },
		{ D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, qfalse },
		{ D3D11_FILTER_MIN_MAG_MIP_POINT,        qtrue  },
		{ D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, qtrue  },
		{ D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR, qtrue  },
		{ D3D11_FILTER_MIN_MAG_MIP_LINEAR,       qtrue  },
		{ D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, qfalse }
	};
	D3D11_SAMPLER_DESC desc;
	int i, clamp;
	HRESULT hr;

	for ( clamp = 0; clamp < 2; clamp++ )
		for ( i = 0; i < HWR_FILTERS; i++ )
		{
			D3D11_TEXTURE_ADDRESS_MODE mode = clamp ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;

			memset( &desc, 0, sizeof( desc ) );
			desc.Filter         = modes[i].filter;
			desc.AddressU       = mode;
			desc.AddressV       = mode;
			desc.AddressW       = mode;
			desc.MaxAnisotropy  = 1;
			desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
			desc.MinLOD         = 0.0f;
			desc.MaxLOD         = modes[i].mips ? D3D11_FLOAT32_MAX : 0.25f;
			hr = ID3D11Device_CreateSamplerState( d3d.device, &desc, &d3d.samplers[clamp * HWR_FILTERS + i] );
			if ( FAILED( hr ) )
			{
				D3D11R_Fail( "CreateSamplerState", hr );
				return qfalse;
			}
		}
	return qtrue;
}

static void D3D11R_Destroy( void )
{
	int i, j;

	if ( !d3d.device )
		return;
	D3D11R_DiscardFrame();
	D3D11R_Lock();
	if ( d3d.ctx )
	{
		ID3D11DeviceContext_ClearState( d3d.ctx );
		ID3D11DeviceContext_Flush( d3d.ctx );
	}
	D3D11R_DestroySlots();
	D3D11R_DestroyImages( NULL );
	D3D11R_RELEASE( d3d.worldVbo );
	D3D11R_RELEASE( d3d.modelVbo );
	D3D11R_FreeRings();
	free( d3d.draws );
	free( d3d.setups );
	for ( i = 0; i < 256; i++ )
		D3D11R_RELEASE( d3d.blendStates[i] );
	for ( i = 0; i < 4; i++ )
	{
		D3D11R_RELEASE( d3d.clearStates[i].blend );
		D3D11R_RELEASE( d3d.clearStates[i].depth );
	}
	for ( i = 0; i < 8; i++ )
		D3D11R_RELEASE( d3d.depthStates[i] );
	for ( i = 0; i < 3; i++ )
		for ( j = 0; j < 2; j++ )
			D3D11R_RELEASE( d3d.rasterStates[i][j] );
	for ( i = 0; i < HWR_SAMPLERS; i++ )
		D3D11R_RELEASE( d3d.samplers[i] );
	for ( i = 0; i < 4; i++ )
		D3D11R_RELEASE( d3d.ps[i] );
	D3D11R_RELEASE( d3d.vs );
	D3D11R_RELEASE( d3d.vsLight );
	D3D11R_RELEASE( d3d.vsFog );
	D3D11R_RELEASE( d3d.vsLightmapped );
	D3D11R_RELEASE( d3d.layoutLightmapped );
	D3D11R_RELEASE( d3d.vsModel );
	D3D11R_RELEASE( d3d.vsModelFog );
	D3D11R_RELEASE( d3d.layoutModel );
	D3D11R_RELEASE( d3d.vsBones );
	D3D11R_RELEASE( d3d.vsBonesFog );
	D3D11R_RELEASE( d3d.layoutBones );
	D3D11R_RELEASE( d3d.bones );
	for ( i = 0; i < 4; i++ )
		D3D11R_RELEASE( d3d.psLightmapped[i] );
	D3D11R_RELEASE( d3d.layout );
	D3D11R_RELEASE( d3d.constants );
	D3D11R_RELEASE( d3d.dsv );
	D3D11R_RELEASE( d3d.depth );
	D3D11R_Unlock();
	{
		struct retro_hw_render_interface_d3d11 *di = d3d.di;

		memset( &d3d, 0, sizeof( d3d ) );
		d3d.di = di;
	}
}

static void D3D11R_Shutdown( void )
{
	D3D11R_Destroy();
}

static const hwr_backend_t d3d11r_backend = {
	"Direct3D 11",
	D3D11R_BeginFrame,
	D3D11R_Present,
	D3D11R_DiscardFrame,
	D3D11R_Draw,
	D3D11R_Clear,
	D3D11R_UploadImage,
	D3D11R_UpdateImage,
	D3D11R_DestroyImages,
	D3D11R_CreateWorldVbo,
	D3D11R_DestroyWorldVbo,
	D3D11R_HaveWorldVbo,
	D3D11R_CreateModelVbo,
	D3D11R_WriteModelVbo,
	D3D11R_DestroyModelVbo,
	D3D11R_Precreate,
	D3D11R_SavePipelineCache,
	D3D11R_Shutdown,
	D3D11R_EndRun,
	NULL,
	NULL,
	0.0f,
	qtrue
};

const hwr_backend_t *D3D11R_Init( int width, int height )
{
	if ( d3d.device )
		return &d3d11r_backend;
	if ( !d3d.di || !d3d.di->device || !d3d.di->context )
	{
		ri.Printf( PRINT_WARNING, "Direct3D 11: the frontend gave no D3D11 interface\n" );
		return NULL;
	}
	d3d.device = d3d.di->device;
	d3d.ctx    = d3d.di->context;
	d3d.v2     = d3d.di->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
	d3d.width  = width;
	d3d.height = height;

	d3d.draws  = (d3d11r_draw_t *)malloc( D3D11R_MAX_DRAWS * sizeof( *d3d.draws ) );
	d3d.setups = (d3d11r_setup_t *)malloc( D3D11R_MAX_SETUPS * sizeof( *d3d.setups ) );

	D3D11R_Lock();
	if ( !d3d.draws || !d3d.setups || !D3D11R_MakeDepth() || !D3D11R_MakeShaders() || !D3D11R_MakeSamplers() ||
		!D3D11R_MakeRings( D3D11R_RING_SIZE, D3D11R_INDEX_RING_SIZE ) )
	{
		ri.Printf( PRINT_WARNING, "Direct3D 11: creating the renderer's objects failed\n" );
		D3D11R_Unlock();
		D3D11R_Destroy();
		return NULL;
	}
	D3D11R_Unlock();

	Q_strncpyz( glConfig.renderer_string, "Direct3D 11", sizeof( glConfig.renderer_string ) );
	Com_sprintf( glConfig.version_string, sizeof( glConfig.version_string ), "feature level %x, interface %u",
		(unsigned)d3d.di->featureLevel, d3d.di->interface_version );
	Q_strncpyz( glConfig.vendor_string, "Direct3D", sizeof( glConfig.vendor_string ) );
	glConfig.maxTextureSize = 4096;
	ri.Printf( PRINT_ALL, "Direct3D 11 renderer, interface version %u\n", d3d.di->interface_version );
	return &d3d11r_backend;
}

void D3D11R_ContextDestroyed( void )
{
	if ( d3d.device )
	{
		HWR_Lost();
		D3D11R_Destroy();
	}
	d3d.di = NULL;
}

#endif /* HAVE_D3D11 */
