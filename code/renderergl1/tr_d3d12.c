/*
===========================================================================
Direct3D 12 backend of renderergl1. See tr_hwr.h.

The frontend owns the device and the queue. With version 2 of the libretro
D3D12 interface the core keeps a texture per frontend sync index and hands
each frame over with set_texture_fenced: nothing is copied, and nothing
waits - the frontend reads the texture once the core's fence says it is
done. With version 1 there is one texture, which the frontend copies.

Per sync index (a "slot") there is a colour texture, a command allocator
and list, and two rings - vertexes and indexes - in CPU-visible memory the
GPU reads straight from: write-back where the adapter allows it, since the
stages read their colours and texture coordinates back as they compute
them. Every image's view is in one shader-visible heap and every sampler
in another, so a draw names its texture by a descriptor table offset.
Pipeline states are made when a shader is loaded, from a pipeline library
kept in the save directory, never mid-game. Mip chains are made on the
GPU, a compute pass per level. Shaders are DXIL, built ahead of time.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_D3D12

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <initguid.h>
#include <libretro.h>
#include <libretro_d3d12.h>
#include <streams/file_stream.h>

#ifdef D3D12R_TEST_DXBC
/* Test builds only (D3D12_TEST_DXBC=1): the Direct3D 11 backend's DXBC,
 * which every Direct3D 12 also takes, for runtimes that have no DXIL (Wine's
 * vkd3d). Every other build draws with the DXIL. */
#include "tr_d3d_dxbc.h"
#define d3d_dxil_vs        d3d_dxbc_vs
#define d3d_dxil_vs_light  d3d_dxbc_vs_light
#define d3d_dxil_vs_fog    d3d_dxbc_vs_fog
#define d3d_dxil_vs_lightmapped d3d_dxbc_vs_lightmapped
#define d3d_dxil_vs_model  d3d_dxbc_vs_model
#define d3d_dxil_vs_model_fog d3d_dxbc_vs_model_fog
#define d3d_dxil_vs_bones  d3d_dxbc_vs_bones
#define d3d_dxil_vs_bones_fog d3d_dxbc_vs_bones_fog
#define d3d_dxil_ps_lightmapped_atest0 d3d_dxbc_ps_lightmapped_atest0
#define d3d_dxil_ps_lightmapped_atest1 d3d_dxbc_ps_lightmapped_atest1
#define d3d_dxil_ps_lightmapped_atest2 d3d_dxbc_ps_lightmapped_atest2
#define d3d_dxil_ps_lightmapped_atest3 d3d_dxbc_ps_lightmapped_atest3
#define d3d_dxil_ps_atest0 d3d_dxbc_ps_atest0
#define d3d_dxil_ps_atest1 d3d_dxbc_ps_atest1
#define d3d_dxil_ps_atest2 d3d_dxbc_ps_atest2
#define d3d_dxil_ps_atest3 d3d_dxbc_ps_atest3
#define d3d_dxil_cs_mip    d3d_dxbc_cs_mip
#define d3d_dxil_mv_vs_camera d3d_dxbc_mv_vs_camera
#define d3d_dxil_mv_ps_camera d3d_dxbc_mv_ps_camera
#define d3d_dxil_mv_vs_entity d3d_dxbc_mv_vs_entity
#define d3d_dxil_mv_ps_entity d3d_dxbc_mv_ps_entity
#define d3d_dxil_mv_vs_model d3d_dxbc_mv_vs_model
#define d3d_dxil_mv_vs_bones d3d_dxbc_mv_vs_bones
#else
#include "tr_d3d_dxil.h"
#endif

/* Headers older than the pipeline library (MinGW's among them) lack it:
 * its interface, as the Windows SDK has it. */
#ifndef __ID3D12PipelineLibrary_INTERFACE_DEFINED__
#define __ID3D12PipelineLibrary_INTERFACE_DEFINED__
DEFINE_GUID( IID_ID3D12PipelineLibrary, 0xc64226a8, 0x9201, 0x46af, 0xb4, 0xcc, 0x53, 0xfb, 0x9f, 0xf7, 0x41, 0x4f );
typedef struct ID3D12PipelineLibrary ID3D12PipelineLibrary;
typedef struct ID3D12PipelineLibraryVtbl
{
	HRESULT ( STDMETHODCALLTYPE *QueryInterface )( ID3D12PipelineLibrary *This, REFIID riid, void **ppvObject );
	ULONG   ( STDMETHODCALLTYPE *AddRef )( ID3D12PipelineLibrary *This );
	ULONG   ( STDMETHODCALLTYPE *Release )( ID3D12PipelineLibrary *This );
	HRESULT ( STDMETHODCALLTYPE *GetPrivateData )( ID3D12PipelineLibrary *This, REFGUID guid, UINT *size, void *data );
	HRESULT ( STDMETHODCALLTYPE *SetPrivateData )( ID3D12PipelineLibrary *This, REFGUID guid, UINT size, const void *data );
	HRESULT ( STDMETHODCALLTYPE *SetPrivateDataInterface )( ID3D12PipelineLibrary *This, REFGUID guid, const IUnknown *data );
	HRESULT ( STDMETHODCALLTYPE *SetName )( ID3D12PipelineLibrary *This, LPCWSTR name );
	HRESULT ( STDMETHODCALLTYPE *GetDevice )( ID3D12PipelineLibrary *This, REFIID riid, void **device );
	HRESULT ( STDMETHODCALLTYPE *StorePipeline )( ID3D12PipelineLibrary *This, LPCWSTR name, ID3D12PipelineState *pso );
	HRESULT ( STDMETHODCALLTYPE *LoadGraphicsPipeline )( ID3D12PipelineLibrary *This, LPCWSTR name,
		const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, REFIID riid, void **pso );
	HRESULT ( STDMETHODCALLTYPE *LoadComputePipeline )( ID3D12PipelineLibrary *This, LPCWSTR name,
		const D3D12_COMPUTE_PIPELINE_STATE_DESC *desc, REFIID riid, void **pso );
	SIZE_T  ( STDMETHODCALLTYPE *GetSerializedSize )( ID3D12PipelineLibrary *This );
	HRESULT ( STDMETHODCALLTYPE *Serialize )( ID3D12PipelineLibrary *This, void *data, SIZE_T size );
} ID3D12PipelineLibraryVtbl;
struct ID3D12PipelineLibrary { const ID3D12PipelineLibraryVtbl *lpVtbl; };
#define ID3D12PipelineLibrary_StorePipeline( p, a, b )              ( p )->lpVtbl->StorePipeline( p, a, b )
#define ID3D12PipelineLibrary_LoadGraphicsPipeline( p, a, b, c, d ) ( p )->lpVtbl->LoadGraphicsPipeline( p, a, b, c, d )
#define ID3D12PipelineLibrary_GetSerializedSize( p )                ( p )->lpVtbl->GetSerializedSize( p )
#define ID3D12PipelineLibrary_Serialize( p, a, b )                  ( p )->lpVtbl->Serialize( p, a, b )
#endif

/* D3D12SerializeRootSignature, found in the d3d12.dll the frontend loaded */
typedef HRESULT ( WINAPI *d3d12r_serialize_root_signature_t )( const D3D12_ROOT_SIGNATURE_DESC *desc,
	D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob **blob, ID3DBlob **errors );

#define D3D12R_MAX_SLOTS        16
#define D3D12R_RING_SIZE        ( 16u << 20 )
#define D3D12R_INDEX_RING_SIZE  ( 4u << 20 )
#define D3D12R_STAGING_SIZE     ( 32u << 20 )
#define D3D12R_PIPELINE_TABLE   4096
#define D3D12R_MAX_DEFERRED     64
#define D3D12R_MIP_DESCRIPTORS  512     /* a source and a target per level made */
#define D3D12R_MIP_FIRST        ( HWR_MAX_IMAGES + D3D12R_MAX_DEFERRED )
/* a frontend's temporal upscaler: each slot's depth copy, last */
#define D3D12R_MOTION_FIRST     ( D3D12R_MIP_FIRST + D3D12R_MIP_DESCRIPTORS )
#define D3D12R_SRV_COUNT        ( D3D12R_MOTION_FIRST + D3D12R_MAX_SLOTS )
/* the samplers: plain, and two places for a temporal upscaler's level of
 * detail bias, one written while the other may still be in flight */
#define D3D12R_SAMPLER_TABLES   3
#define D3D12R_MOTION_FORMAT    DXGI_FORMAT_R16G16_FLOAT
#define D3D12R_SHADER_READ      ( D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE )
#define D3D12R_CACHE_NAME       "vitaquake3_d3d12_pipelines.bin"

/* the frame's buffers: committed, persistently mapped */
typedef struct
{
	ID3D12Resource          *buffer;
	D3D12_GPU_VIRTUAL_ADDRESS address;
	hwr_ring_t               r;
} d3d12r_ring_t;

typedef struct
{
	ID3D12Resource             *color;
	D3D12_CPU_DESCRIPTOR_HANDLE rtv;
	ID3D12CommandAllocator     *allocator;
	ID3D12GraphicsCommandList  *list;
	UINT64                      fenceValue;    /* its last frame's */
	d3d12r_ring_t               vring;
	d3d12r_ring_t               iring;

	/* for a frontend's temporal upscaler, made once it asks: this frame's
	 * motion vectors and a copy of its depth, which the upscaler reads
	 * after the depth has gone on to the next frame */
	ID3D12Resource             *motion;
	D3D12_CPU_DESCRIPTOR_HANDLE motionRtv;
	ID3D12Resource             *depthCopy;
} d3d12r_slot_t;

typedef struct
{
	ID3D12Resource  *texture;
	int              width, height;
	int              levels;
	int              components;
	qboolean         mipmap;
	unsigned         srv;            /* its view's place in the heap */
} d3d12r_image_t;

typedef struct
{
	UINT64           fenceValue;     /* gone once the GPU is past this */
	ID3D12Resource  *resource;
	unsigned         srv;            /* the view's place, free again then */
} d3d12r_deferred_t;

typedef struct
{
	uint32_t             key;
	ID3D12PipelineState *pso;
} d3d12r_pipeline_slot_t;

typedef struct
{
	float mvp[16];
	float tcScale[4];
	float tcPlane[4];
	float fogEye[4];
} d3d12r_constants_t;

static struct
{
	struct retro_hw_render_interface_d3d12 *di;
	ID3D12Device             *device;
	ID3D12CommandQueue       *queue;
	qboolean                  v2;

	int                       width, height;
	d3d12r_slot_t             slots[D3D12R_MAX_SLOTS];
	unsigned                  slotMask;
	d3d12r_slot_t            *slot;
	qboolean                  recording;

	ID3D12Fence              *fence;
	UINT64                    fenceValue;
	HANDLE                    fenceEvent;

	ID3D12DescriptorHeap     *rtvHeap;
	ID3D12DescriptorHeap     *dsvHeap;
	ID3D12DescriptorHeap     *srvHeap;
	ID3D12DescriptorHeap     *samplerHeap;
	UINT                      rtvStep, srvStep, samplerStep;
	D3D12_CPU_DESCRIPTOR_HANDLE srvCpu;
	D3D12_GPU_DESCRIPTOR_HANDLE srvGpu;
	D3D12_GPU_DESCRIPTOR_HANDLE samplerGpu;
	unsigned                  srvFree[D3D12R_SRV_COUNT];
	unsigned                  numSrvFree;

	ID3D12Resource           *depth;
	D3D12_CPU_DESCRIPTOR_HANDLE dsv;
	D3D12_CPU_DESCRIPTOR_HANDLE dsvReadOnly;
	DXGI_FORMAT               depthFormat;       /* the view's */
	DXGI_FORMAT               depthTypeless;     /* the resource's */
	DXGI_FORMAT               depthSrvFormat;    /* read as a texture */

	ID3D12RootSignature      *rootSignature;
	d3d12r_pipeline_slot_t    pipelines[D3D12R_PIPELINE_TABLE];
	unsigned                  numPipelines;
	ID3D12PipelineLibrary    *library;
	qboolean                  libraryDirty;
	char                      cacheDir[MAX_OSPATH];

	d3d12r_image_t            images[HWR_MAX_IMAGES];
	d3d12r_deferred_t         deferred[D3D12R_MAX_DEFERRED];
	unsigned                  numDeferred;

	/* uploads: a staging buffer, recorded into a list that goes before the
	 * frame that draws with what it uploads */
	ID3D12Resource           *staging;
	byte                     *stagingMapped;
	size_t                    stagingUsed;
	UINT64                    stagingFence;     /* the GPU is past it: reusable */
	ID3D12CommandAllocator   *uploadAllocator;
	ID3D12GraphicsCommandList *uploadList;
	qboolean                  uploadOpen;

	/* mip chains: a compute pass per level, its views in the heap's last
	 * places, used again once the upload list that used them has run */
	ID3D12RootSignature      *mipRootSignature;
	ID3D12PipelineState      *mipPso;
	unsigned                  mipDescriptorsUsed;

	ID3D12Resource           *worldVbo;
	UINT64                    worldVboSize;
	ID3D12Resource           *modelVbo;
	UINT64                    modelVboSize;
	qboolean                  modelVboRead;      /* its state is the draws', not the copies' */

	/* the samplers this frame draws with (a table, D3D12R_SAMPLER_TABLES)
	 * and the bias each biased one has, and the last frame that used it */
	int                       samplerTable;
	float                     tableBias[D3D12R_SAMPLER_TABLES];
	UINT64                    tableFence[D3D12R_SAMPLER_TABLES];

	/* the motion vector pass, made when a frontend's upscaler first asks */
	qboolean                  motionReady;
	qboolean                  motionFailed;
	ID3D12RootSignature      *motionRootSignature;
	ID3D12PipelineState      *cameraPso;
	ID3D12PipelineState      *entityPsos[HWR_MOTION_KINDS][3][2];   /* by HWR_MOTION_*, cull, polygon offset */

	/* what the list has bound */
	ID3D12PipelineState      *boundPso;
	int                       boundSrv;
	int                       boundSampler;
	int                       boundLightmap;
	int                       boundLightmapSampler;
	D3D12_VERTEX_BUFFER_VIEW  boundViews[4];
	int                       boundIndexSrc;    /* HWR_SRC_* */
	unsigned                  boundBones;       /* hwr.bonesSerial, or 0 */
	int                       boundTopology;
} d3d;

/*
===============================================================================
helpers
===============================================================================
*/

#define D3D12R_RELEASE( p ) do { if ( p ) { IUnknown_Release( (IUnknown *)(p) ); (p) = NULL; } } while ( 0 )

static void D3D12R_Fail( const char *what, HRESULT hr )
{
	Com_RefPrintf( PRINT_WARNING, "Direct3D 12: %s failed (0x%08lx)\n", what, (unsigned long)hr );
}

/* The C bindings of these return their struct through a pointer. */
static D3D12_CPU_DESCRIPTOR_HANDLE D3D12R_CpuStart( ID3D12DescriptorHeap *heap )
{
	D3D12_CPU_DESCRIPTOR_HANDLE h;
	heap->lpVtbl->GetCPUDescriptorHandleForHeapStart( heap, &h );
	return h;
}

static D3D12_GPU_DESCRIPTOR_HANDLE D3D12R_GpuStart( ID3D12DescriptorHeap *heap )
{
	D3D12_GPU_DESCRIPTOR_HANDLE h;
	heap->lpVtbl->GetGPUDescriptorHandleForHeapStart( heap, &h );
	return h;
}

static ID3D12Resource *D3D12R_MakeBuffer( UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
		qboolean cpuRead )
{
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	ID3D12Resource *res = NULL;
	HRESULT hr;

	memset( &heap, 0, sizeof( heap ) );
	heap.Type = type;
	if ( cpuRead )
	{
		/* system memory the CPU caches: the stages read back what they
		 * write */
		heap.Type                 = D3D12_HEAP_TYPE_CUSTOM;
		heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
		heap.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
	}
	memset( &desc, 0, sizeof( desc ) );
	desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width            = size;
	desc.Height           = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels        = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	hr = ID3D12Device_CreateCommittedResource( d3d.device, &heap, D3D12_HEAP_FLAG_NONE, &desc, state, NULL,
		&IID_ID3D12Resource, (void **)&res );
	if ( FAILED( hr ) )
	{
		if ( cpuRead )
			return D3D12R_MakeBuffer( size, type, state, qfalse );
		D3D12R_Fail( "CreateCommittedResource", hr );
		return NULL;
	}
	return res;
}

static void D3D12R_Barrier( ID3D12GraphicsCommandList *list, ID3D12Resource *res,
		D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after )
{
	D3D12_RESOURCE_BARRIER b;

	if ( before == after )
		return;
	memset( &b, 0, sizeof( b ) );
	b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b.Transition.pResource   = res;
	b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	b.Transition.StateBefore = before;
	b.Transition.StateAfter  = after;
	ID3D12GraphicsCommandList_ResourceBarrier( list, 1, &b );
}

/* Blocks until the GPU is past value: only at load, teardown, and for a
 * staging buffer that filled up mid-load - never on a frame's path. */
static void D3D12R_WaitFence( UINT64 value )
{
	if ( ID3D12Fence_GetCompletedValue( d3d.fence ) >= value )
		return;
	if ( SUCCEEDED( ID3D12Fence_SetEventOnCompletion( d3d.fence, value, d3d.fenceEvent ) ) )
		WaitForSingleObject( d3d.fenceEvent, INFINITE );
}

static UINT64 D3D12R_Signal( void )
{
	d3d.fenceValue++;
	ID3D12CommandQueue_Signal( d3d.queue, d3d.fence, d3d.fenceValue );
	return d3d.fenceValue;
}

static void D3D12R_WaitIdle( void )
{
	D3D12R_WaitFence( D3D12R_Signal() );
}

/*
===============================================================================
uploads
===============================================================================
*/

static qboolean D3D12R_UploadBegin( void )
{
	if ( d3d.uploadOpen )
		return qtrue;
	/* the last upload list has run: its allocator is free */
	D3D12R_WaitFence( d3d.stagingFence );
	ID3D12CommandAllocator_Reset( d3d.uploadAllocator );
	if ( FAILED( ID3D12GraphicsCommandList_Reset( d3d.uploadList, d3d.uploadAllocator, d3d.mipPso ) ) )
		return qfalse;
	ID3D12GraphicsCommandList_SetDescriptorHeaps( d3d.uploadList, 1, &d3d.srvHeap );
	ID3D12GraphicsCommandList_SetComputeRootSignature( d3d.uploadList, d3d.mipRootSignature );
	d3d.mipDescriptorsUsed = 0;
	d3d.uploadOpen = qtrue;
	return qtrue;
}

/* Hands the uploads to the queue, ahead of anything submitted after. */
static void D3D12R_FlushUploads( void )
{
	ID3D12CommandList *lists[1];

	if ( !d3d.uploadOpen )
		return;
	ID3D12GraphicsCommandList_Close( d3d.uploadList );
	lists[0] = (ID3D12CommandList *)d3d.uploadList;
	ID3D12CommandQueue_ExecuteCommandLists( d3d.queue, 1, lists );
	d3d.stagingFence = D3D12R_Signal();
	d3d.uploadOpen = qfalse;
}

/* Room in the staging buffer, aligned for texture copies */
static byte *D3D12R_StagingAlloc( size_t size, UINT64 *offset )
{
	size_t at = ( d3d.stagingUsed + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1 ) &
		~(size_t)( D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1 );

	if ( size > D3D12R_STAGING_SIZE )
		return NULL;
	if ( at + size > D3D12R_STAGING_SIZE )
	{
		/* full: what was recorded runs, and the buffer starts over once it
		 * has (loading only) */
		D3D12R_FlushUploads();
		D3D12R_WaitFence( d3d.stagingFence );
		d3d.stagingUsed = 0;
		at = 0;
	}
	if ( !D3D12R_UploadBegin() )
		return NULL;
	d3d.stagingUsed = at + size;
	*offset = at;
	return d3d.stagingMapped + at;
}

/*
===============================================================================
rings
===============================================================================
*/

static qboolean D3D12R_MakeRing( d3d12r_ring_t *ring, size_t size )
{
	D3D12_RANGE none = { 0, 0 };
	void *mapped = NULL;

	ring->buffer = D3D12R_MakeBuffer( size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, qtrue );
	if ( !ring->buffer || FAILED( ID3D12Resource_Map( ring->buffer, 0, &none, &mapped ) ) )
	{
		D3D12R_RELEASE( ring->buffer );
		HWR_RingReset( &ring->r, NULL, 0 );
		return qfalse;
	}
	ring->address = ID3D12Resource_GetGPUVirtualAddress( ring->buffer );
	HWR_RingReset( &ring->r, (byte *)mapped, size );
	return qtrue;
}

static void D3D12R_FreeRing( d3d12r_ring_t *ring )
{
	D3D12R_RELEASE( ring->buffer );
	memset( ring, 0, sizeof( *ring ) );
}

/* A ring that ran out last time this slot drew comes back twice the size;
 * the slot's last frame has finished with the old one. */
static void D3D12R_RenewRing( d3d12r_ring_t *ring, size_t initial )
{
	if ( ring->r.overflowed )
	{
		size_t size = ring->r.size * 2;

		D3D12R_FreeRing( ring );
		if ( !D3D12R_MakeRing( ring, size ) )
			D3D12R_MakeRing( ring, initial );
	}
	HWR_RingReset( &ring->r, ring->r.mapped, ring->r.size );
}

/*
===============================================================================
pipelines
===============================================================================
*/

static const D3D12_BLEND d3d12r_blendFactors[] = {
	D3D12_BLEND_ZERO, D3D12_BLEND_ONE,
	D3D12_BLEND_SRC_COLOR, D3D12_BLEND_INV_SRC_COLOR,
	D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_DEST_COLOR,
	D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA,
	D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_DEST_ALPHA,
	D3D12_BLEND_SRC_ALPHA_SAT
};

static D3D12_BLEND D3D12R_AlphaFactor( D3D12_BLEND b )
{
	switch ( b )
	{
	case D3D12_BLEND_SRC_COLOR:      return D3D12_BLEND_SRC_ALPHA;
	case D3D12_BLEND_INV_SRC_COLOR:  return D3D12_BLEND_INV_SRC_ALPHA;
	case D3D12_BLEND_DEST_COLOR:     return D3D12_BLEND_DEST_ALPHA;
	case D3D12_BLEND_INV_DEST_COLOR: return D3D12_BLEND_INV_DEST_ALPHA;
	case D3D12_BLEND_SRC_ALPHA_SAT:  return D3D12_BLEND_ONE;
	default:                         return b;
	}
}

static void D3D12R_PipelineName( uint32_t key, WCHAR *name )
{
	static const char hex[] = "0123456789abcdef";
	int i;

	/* another letter where a pipeline of an earlier build's library has the
	 * same key and another root signature or shader */
	name[0] = 'r';
	for ( i = 0; i < 8; i++ )
		name[1 + i] = (WCHAR)hex[( key >> ( 28 - i * 4 ) ) & 15];
	name[9] = 0;
}

static ID3D12PipelineState *D3D12R_CreatePipeline( uint32_t key )
{
	D3D12_INPUT_ELEMENT_DESC elements[3] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    2, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
	};
	/* md3XyzNormal_t, md3St_t, and a model draw's vectors */
	D3D12_INPUT_ELEMENT_DESC elementsModel[5 + HWR_MODEL_VECTORS] = {
		{ "POSITION", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "NORMAL",   0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, 4, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       2, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "POSITION", 1, DXGI_FORMAT_R16G16B16A16_SNORM, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "NORMAL",   1, DXGI_FORMAT_R8G8B8A8_UNORM,     1, 4, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
	};
	/* hwr_skin_t and the vectors */
	D3D12_INPUT_ELEMENT_DESC elementsBones[7 + HWR_MODEL_VECTORS] = {
		{ "WEIGHT",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "WEIGHT",   1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "WEIGHT",   2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "WEIGHT",   3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof( hwr_skin_t, normal ), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof( hwr_skin_t, st ),     D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "BONES",    0, DXGI_FORMAT_R8G8B8A8_UINT,      0, offsetof( hwr_skin_t, bones ),  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
	};
	static const struct { const void *code; size_t size; } psLightmapped[4] = {
		{ d3d_dxil_ps_lightmapped_atest0, sizeof( d3d_dxil_ps_lightmapped_atest0 ) },
		{ d3d_dxil_ps_lightmapped_atest1, sizeof( d3d_dxil_ps_lightmapped_atest1 ) },
		{ d3d_dxil_ps_lightmapped_atest2, sizeof( d3d_dxil_ps_lightmapped_atest2 ) },
		{ d3d_dxil_ps_lightmapped_atest3, sizeof( d3d_dxil_ps_lightmapped_atest3 ) }
	};
	static const struct { const void *code; size_t size; } ps[4] = {
		{ d3d_dxil_ps_atest0, sizeof( d3d_dxil_ps_atest0 ) },
		{ d3d_dxil_ps_atest1, sizeof( d3d_dxil_ps_atest1 ) },
		{ d3d_dxil_ps_atest2, sizeof( d3d_dxil_ps_atest2 ) },
		{ d3d_dxil_ps_atest3, sizeof( d3d_dxil_ps_atest3 ) }
	};
	D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
	int i;
	D3D12_RENDER_TARGET_BLEND_DESC *rt = &desc.BlendState.RenderTarget[0];
	ID3D12PipelineState *pso = NULL;
	WCHAR name[16];
	int cull = HWR_KEY_CULL( key );
	HRESULT hr;

	memset( &desc, 0, sizeof( desc ) );
	desc.pRootSignature        = d3d.rootSignature;
	desc.VS.pShaderBytecode    = d3d_dxil_vs;
	desc.VS.BytecodeLength     = sizeof( d3d_dxil_vs );
	if ( HWR_KEY_LAYOUT( key ) == HWR_LAYOUT_WORLD_LIGHT )
	{
		desc.VS.pShaderBytecode = d3d_dxil_vs_light;
		desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_light );
	}
	else if ( key & HWR_KEY_FOG )
	{
		desc.VS.pShaderBytecode = d3d_dxil_vs_fog;
		desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_fog );
	}
	desc.PS.pShaderBytecode    = ps[HWR_KEY_ATEST( key )].code;
	desc.PS.BytecodeLength     = ps[HWR_KEY_ATEST( key )].size;
	if ( key & HWR_KEY_LIGHTMAPPED )
	{
		desc.VS.pShaderBytecode = d3d_dxil_vs_lightmapped;
		desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_lightmapped );
		desc.PS.pShaderBytecode = psLightmapped[HWR_KEY_ATEST( key )].code;
		desc.PS.BytecodeLength  = psLightmapped[HWR_KEY_ATEST( key )].size;
		elements[2].Format      = DXGI_FORMAT_R32G32B32A32_FLOAT;
	}
	else if ( key & HWR_KEY_MODEL )
	{
		desc.VS.pShaderBytecode = d3d_dxil_vs_model;
		desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_model );
		if ( key & HWR_KEY_FOG )
		{
			desc.VS.pShaderBytecode = d3d_dxil_vs_model_fog;
			desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_model_fog );
		}
		if ( key & HWR_KEY_BONES )
		{
			desc.VS.pShaderBytecode = d3d_dxil_vs_bones;
			desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_bones );
			if ( key & HWR_KEY_FOG )
			{
				desc.VS.pShaderBytecode = d3d_dxil_vs_bones_fog;
				desc.VS.BytecodeLength  = sizeof( d3d_dxil_vs_bones_fog );
			}
		}
		for ( i = 0; i < HWR_MODEL_VECTORS; i++ )
		{
			D3D12_INPUT_ELEMENT_DESC *e = &elementsModel[5 + i];

			memset( e, 0, sizeof( *e ) );
			e->SemanticName         = "MODEL";
			e->SemanticIndex        = (UINT)i;
			e->Format               = DXGI_FORMAT_R32G32B32A32_FLOAT;
			e->InputSlot            = 3;
			e->AlignedByteOffset    = (UINT)( i * 16 );
			e->InputSlotClass       = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
			e->InstanceDataStepRate = 1;
			elementsBones[7 + i]    = *e;
		}
	}
	desc.SampleMask            = 0xffffffffu;
	rt->RenderTargetWriteMask  = D3D12_COLOR_WRITE_ENABLE_ALL;
	rt->LogicOp                = D3D12_LOGIC_OP_NOOP;
	if ( key & HWR_KEY_BLEND_MASK )
	{
		rt->BlendEnable    = TRUE;
		rt->SrcBlend       = d3d12r_blendFactors[HWR_BlendFactor( key, qtrue )];
		rt->DestBlend      = d3d12r_blendFactors[HWR_BlendFactor( key, qfalse )];
		rt->BlendOp        = D3D12_BLEND_OP_ADD;
		rt->SrcBlendAlpha  = D3D12R_AlphaFactor( rt->SrcBlend );
		rt->DestBlendAlpha = D3D12R_AlphaFactor( rt->DestBlend );
		rt->BlendOpAlpha   = D3D12_BLEND_OP_ADD;
	}
	else
	{
		rt->SrcBlend = rt->SrcBlendAlpha = D3D12_BLEND_ONE;
		rt->DestBlend = rt->DestBlendAlpha = D3D12_BLEND_ZERO;
		rt->BlendOp = rt->BlendOpAlpha = D3D12_BLEND_OP_ADD;
	}
	desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	desc.RasterizerState.CullMode = cull == HWR_CULL_FRONT ? D3D12_CULL_MODE_FRONT
		: cull == HWR_CULL_BACK ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
	/* GL's counter-clockwise front faces: D3D's clip space has y up as
	 * GL's does, so a triangle winds the same way */
	desc.RasterizerState.FrontCounterClockwise = TRUE;
	if ( key & HWR_KEY_POLYOFFSET )
	{
		/* r_offsetFactor and r_offsetUnits, as when the pipeline was made:
		 * D3D12 bakes them in; changed from the console, the pipelines go
		 * (D3D12R_Draw) */
		desc.RasterizerState.DepthBias            = (INT)hwr.offsetUnits;
		desc.RasterizerState.SlopeScaledDepthBias = hwr.offsetFactor;
	}
	desc.RasterizerState.DepthClipEnable = TRUE;
	desc.DepthStencilState.DepthEnable    = ( key & HWR_KEY_NODEPTHTEST ) ? FALSE : TRUE;
	desc.DepthStencilState.DepthWriteMask = ( key & HWR_KEY_DEPTHMASK ) ? D3D12_DEPTH_WRITE_MASK_ALL
		: D3D12_DEPTH_WRITE_MASK_ZERO;
	desc.DepthStencilState.DepthFunc      = ( key & HWR_KEY_DEPTHEQUAL ) ? D3D12_COMPARISON_FUNC_EQUAL
		: D3D12_COMPARISON_FUNC_LESS_EQUAL;
	if ( key & HWR_KEY_TC_LIGHTMAP )
		elements[2].AlignedByteOffset = (UINT)HWR_TC_LIGHTMAP_SHIFT;
	desc.InputLayout.pInputElementDescs = ( key & HWR_KEY_BONES ) ? elementsBones : ( key & HWR_KEY_MODEL ) ? elementsModel
		: elements;
	desc.InputLayout.NumElements        = ( key & HWR_KEY_BONES ) ? 7 + HWR_MODEL_VECTORS
		: ( key & HWR_KEY_MODEL ) ? 5 + HWR_MODEL_VECTORS : 3;
	desc.PrimitiveTopologyType = ( key & HWR_KEY_LINES ) ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE
		: D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	desc.NumRenderTargets = 1;
	desc.RTVFormats[0]    = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.DSVFormat        = d3d.depthFormat;
	desc.SampleDesc.Count = 1;

	D3D12R_PipelineName( key, name );
	if ( d3d.library && !( key & HWR_KEY_POLYOFFSET ) &&
		SUCCEEDED( ID3D12PipelineLibrary_LoadGraphicsPipeline( d3d.library, name, &desc,
			&IID_ID3D12PipelineState, (void **)&pso ) ) )
		return pso;
	hr = ID3D12Device_CreateGraphicsPipelineState( d3d.device, &desc, &IID_ID3D12PipelineState, (void **)&pso );
	if ( FAILED( hr ) )
	{
		D3D12R_Fail( "CreateGraphicsPipelineState", hr );
		return NULL;
	}
	if ( d3d.library && !( key & HWR_KEY_POLYOFFSET ) &&
		SUCCEEDED( ID3D12PipelineLibrary_StorePipeline( d3d.library, name, pso ) ) )
		d3d.libraryDirty = qtrue;
	return pso;
}

static ID3D12PipelineState *D3D12R_Pipeline( uint32_t key )
{
	uint32_t h = ( key * 2654435761u ) >> 20;   /* 12 bits */
	unsigned n;

	for ( n = 0; n < D3D12R_PIPELINE_TABLE; n++, h = ( h + 1 ) & ( D3D12R_PIPELINE_TABLE - 1 ) )
	{
		d3d12r_pipeline_slot_t *s = &d3d.pipelines[h];

		if ( s->pso && s->key == key )
			return s->pso;
		if ( !s->pso )
		{
			if ( d3d.numPipelines >= D3D12R_PIPELINE_TABLE * 3 / 4 )
				return NULL;
			s->pso = D3D12R_CreatePipeline( key );
			if ( !s->pso )
				return NULL;
			s->key = key;
			d3d.numPipelines++;
			return s->pso;
		}
	}
	return NULL;
}

static void D3D12R_Precreate( uint32_t key )
{
	D3D12R_Pipeline( key );
}

/* The polygon offset values the offset pipelines were made with changed:
 * they go, and are made again as drawn. Only from the console. */
static float d3d12r_offsetFactor, d3d12r_offsetUnits;

static void D3D12R_CheckOffset( void )
{
	unsigned i;

	if ( hwr.offsetFactor == d3d12r_offsetFactor && hwr.offsetUnits == d3d12r_offsetUnits )
		return;
	d3d12r_offsetFactor = hwr.offsetFactor;
	d3d12r_offsetUnits  = hwr.offsetUnits;
	for ( i = 0; i < D3D12R_PIPELINE_TABLE; i++ )
	{
		d3d12r_pipeline_slot_t *s = &d3d.pipelines[i];

		if ( s->pso && ( s->key & HWR_KEY_POLYOFFSET ) )
		{
			/* the list may still use it: it goes with the frame */
			if ( d3d.numDeferred < D3D12R_MAX_DEFERRED )
			{
				d3d12r_deferred_t *d = &d3d.deferred[d3d.numDeferred++];
				d->fenceValue = d3d.fenceValue + 1;
				d->resource   = (ID3D12Resource *)s->pso;
				d->srv        = ~0u;
			}
			else
				ID3D12PipelineState_Release( s->pso );
			s->pso = NULL;
			d3d.numPipelines--;
		}
	}
	/* rehash what stayed */
	{
		d3d12r_pipeline_slot_t kept[D3D12R_PIPELINE_TABLE];
		unsigned n = 0;

		for ( i = 0; i < D3D12R_PIPELINE_TABLE; i++ )
			if ( d3d.pipelines[i].pso )
				kept[n++] = d3d.pipelines[i];
		memset( d3d.pipelines, 0, sizeof( d3d.pipelines ) );
		d3d.numPipelines = 0;
		for ( i = 0; i < n; i++ )
		{
			uint32_t h = ( kept[i].key * 2654435761u ) >> 20;

			while ( d3d.pipelines[h].pso )
				h = ( h + 1 ) & ( D3D12R_PIPELINE_TABLE - 1 );
			d3d.pipelines[h] = kept[i];
			d3d.numPipelines++;
		}
	}
	d3d.boundPso = NULL;
}

/* what the pipeline library was made from: kept for as long as it is */
static void *d3d12r_libraryBlob;

static void D3D12R_LoadPipelineLibrary( void )
{
	ID3D12Device1 *device1 = NULL;
	char path[MAX_OSPATH + 64];
	void *data = NULL;
	int64_t len = 0;

	if ( FAILED( ID3D12Device_QueryInterface( d3d.device, &IID_ID3D12Device1, (void **)&device1 ) ) )
		return;
	if ( d3d.cacheDir[0] )
	{
		Com_sprintf( path, sizeof( path ), "%s/%s", d3d.cacheDir, D3D12R_CACHE_NAME );
		filestream_read_file( path, &data, &len );
	}
	/* the blob must outlive the library: it is kept until shutdown */
	if ( !data || len <= 0 || FAILED( ID3D12Device1_CreatePipelineLibrary( device1, data, (SIZE_T)len,
			&IID_ID3D12PipelineLibrary, (void **)&d3d.library ) ) )
	{
		free( data );
		data = NULL;
		/* none, or one from another driver or device: a new one */
		if ( FAILED( ID3D12Device1_CreatePipelineLibrary( device1, NULL, 0,
				&IID_ID3D12PipelineLibrary, (void **)&d3d.library ) ) )
			d3d.library = NULL;
	}
	d3d12r_libraryBlob = data;
	ID3D12Device1_Release( device1 );
	d3d.libraryDirty = qfalse;
}

static void D3D12R_SavePipelineCache( void )
{
	char path[MAX_OSPATH + 64];
	SIZE_T size;
	void *data;

	if ( !d3d.library || !d3d.libraryDirty || !d3d.cacheDir[0] )
		return;
	size = ID3D12PipelineLibrary_GetSerializedSize( d3d.library );
	if ( !size || !( data = malloc( size ) ) )
		return;
	if ( SUCCEEDED( ID3D12PipelineLibrary_Serialize( d3d.library, data, size ) ) )
	{
		Com_sprintf( path, sizeof( path ), "%s/%s", d3d.cacheDir, D3D12R_CACHE_NAME );
		if ( filestream_write_file( path, data, (int64_t)size ) )
			d3d.libraryDirty = qfalse;
	}
	free( data );
}

/*
===============================================================================
images
===============================================================================
*/

static void D3D12R_RunDeferred( qboolean all )
{
	UINT64 done = ID3D12Fence_GetCompletedValue( d3d.fence );
	unsigned i = 0;

	while ( i < d3d.numDeferred )
	{
		d3d12r_deferred_t *d = &d3d.deferred[i];

		if ( !all && d->fenceValue > done )
		{
			i++;
			continue;
		}
		D3D12R_RELEASE( d->resource );
		if ( d->srv != ~0u )
			d3d.srvFree[d3d.numSrvFree++] = d->srv;
		*d = d3d.deferred[--d3d.numDeferred];
	}
}

static void D3D12R_Defer( ID3D12Resource *res, unsigned srv )
{
	d3d12r_deferred_t *d;

	if ( d3d.numDeferred == D3D12R_MAX_DEFERRED )
	{
		/* never at the rates images are remade; better a stall than a leak */
		D3D12R_FlushUploads();
		D3D12R_WaitIdle();
		D3D12R_RunDeferred( qtrue );
	}
	d = &d3d.deferred[d3d.numDeferred++];
	/* what is recorded now is submitted with the next frame at the latest */
	d->fenceValue = d3d.fenceValue + 2;
	d->resource   = res;
	d->srv        = srv;
}

static void D3D12R_SubresourceBarrier( ID3D12Resource *res, UINT sub,
		D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after )
{
	D3D12_RESOURCE_BARRIER b;

	memset( &b, 0, sizeof( b ) );
	b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b.Transition.pResource   = res;
	b.Transition.Subresource = sub;
	b.Transition.StateBefore = before;
	b.Transition.StateAfter  = after;
	ID3D12GraphicsCommandList_ResourceBarrier( d3d.uploadList, 1, &b );
}

/* Level l of img from level l - 1, on the GPU: the source level is made a
 * shader resource, the level an unordered access target, then a shader
 * resource too. */
static void D3D12R_MakeMip( d3d12r_image_t *img, int l, int w, int h )
{
	D3D12_SHADER_RESOURCE_VIEW_DESC srv;
	D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	float texel[2];
	unsigned at;

	if ( d3d.mipDescriptorsUsed + 2 > D3D12R_MIP_DESCRIPTORS )
	{
		/* the views run out mid-load: what was recorded runs first */
		D3D12R_FlushUploads();
		D3D12R_UploadBegin();
	}
	at = D3D12R_MIP_FIRST + d3d.mipDescriptorsUsed;
	d3d.mipDescriptorsUsed += 2;

	memset( &srv, 0, sizeof( srv ) );
	srv.Format                    = DXGI_FORMAT_R8G8B8A8_UNORM;
	srv.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping   = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MostDetailedMip = (UINT)( l - 1 );
	srv.Texture2D.MipLevels       = 1;
	cpu.ptr = d3d.srvCpu.ptr + (SIZE_T)at * d3d.srvStep;
	ID3D12Device_CreateShaderResourceView( d3d.device, img->texture, &srv, cpu );
	memset( &uav, 0, sizeof( uav ) );
	uav.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
	uav.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE2D;
	uav.Texture2D.MipSlice = (UINT)l;
	cpu.ptr += d3d.srvStep;
	ID3D12Device_CreateUnorderedAccessView( d3d.device, img->texture, NULL, &uav, cpu );

	D3D12R_SubresourceBarrier( img->texture, (UINT)( l - 1 ), l == 1 ? D3D12_RESOURCE_STATE_COPY_DEST
		: D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE );
	D3D12R_SubresourceBarrier( img->texture, (UINT)l, D3D12_RESOURCE_STATE_COPY_DEST,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS );
	gpu.ptr = d3d.srvGpu.ptr + (UINT64)at * d3d.srvStep;
	ID3D12GraphicsCommandList_SetComputeRootDescriptorTable( d3d.uploadList, 1, gpu );
	texel[0] = 1.0f / (float)w;
	texel[1] = 1.0f / (float)h;
	ID3D12GraphicsCommandList_SetComputeRoot32BitConstants( d3d.uploadList, 0, 2, texel, 0 );
	ID3D12GraphicsCommandList_Dispatch( d3d.uploadList, (UINT)( w + 7 ) / 8, (UINT)( h + 7 ) / 8, 1 );
}

static void D3D12R_FillImage( d3d12r_image_t *img, const byte *rgba, qboolean defined )
{
	D3D12_TEXTURE_COPY_LOCATION dst, src;
	UINT pitch = ( (UINT)img->width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1 ) &
		~(UINT)( D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1 );
	UINT64 offset;
	byte *dstp = D3D12R_StagingAlloc( (size_t)pitch * img->height, &offset );
	int l, y, w, h;

	if ( !dstp )
		return;
	/* every level is a copy target until it is made */
	if ( defined )
		D3D12R_Barrier( d3d.uploadList, img->texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
			D3D12_RESOURCE_STATE_COPY_DEST );
	for ( y = 0; y < img->height; y++ )
		memcpy( dstp + (size_t)y * pitch, rgba + (size_t)y * img->width * 4, (size_t)img->width * 4 );
	memset( &dst, 0, sizeof( dst ) );
	dst.pResource        = img->texture;
	dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	dst.SubresourceIndex = 0;
	memset( &src, 0, sizeof( src ) );
	src.pResource = d3d.staging;
	src.Type      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	src.PlacedFootprint.Offset             = offset;
	src.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
	src.PlacedFootprint.Footprint.Width    = (UINT)img->width;
	src.PlacedFootprint.Footprint.Height   = (UINT)img->height;
	src.PlacedFootprint.Footprint.Depth    = 1;
	src.PlacedFootprint.Footprint.RowPitch = pitch;
	ID3D12GraphicsCommandList_CopyTextureRegion( d3d.uploadList, &dst, 0, 0, 0, &src, NULL );

	if ( img->levels == 1 )
	{
		D3D12R_Barrier( d3d.uploadList, img->texture, D3D12_RESOURCE_STATE_COPY_DEST,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE );
		return;
	}
	w = img->width;
	h = img->height;
	for ( l = 1; l < img->levels; l++ )
	{
		w = w > 1 ? w >> 1 : 1;
		h = h > 1 ? h >> 1 : 1;
		D3D12R_MakeMip( img, l, w, h );
	}
	/* the last level made, then all of them, for drawing */
	D3D12R_SubresourceBarrier( img->texture, (UINT)( img->levels - 1 ), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE );
	D3D12R_Barrier( d3d.uploadList, img->texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE );
}

static qboolean D3D12R_MakeImage( d3d12r_image_t *img )
{
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	D3D12_SHADER_RESOURCE_VIEW_DESC view;
	D3D12_CPU_DESCRIPTOR_HANDLE where;
	HRESULT hr;

	if ( !d3d.numSrvFree )
	{
		Com_RefPrintf( PRINT_WARNING, "Direct3D 12: out of image views\n" );
		return qfalse;
	}
	memset( &heap, 0, sizeof( heap ) );
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	memset( &desc, 0, sizeof( desc ) );
	desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width            = (UINT64)img->width;
	desc.Height           = (UINT)img->height;
	desc.DepthOrArraySize = 1;
	desc.MipLevels        = (UINT16)img->levels;
	desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	/* the mip levels are written by a compute pass */
	if ( img->levels > 1 )
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	hr = ID3D12Device_CreateCommittedResource( d3d.device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
		D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&img->texture );
	if ( FAILED( hr ) )
	{
		D3D12R_Fail( "creating an image", hr );
		return qfalse;
	}
	img->srv = d3d.srvFree[--d3d.numSrvFree];
	memset( &view, 0, sizeof( view ) );
	view.Format                    = DXGI_FORMAT_R8G8B8A8_UNORM;
	view.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels       = (UINT)img->levels;
	/* GL_RGB reads alpha as 1, GL_LUMINANCE also spreads red */
	if ( img->components == 1 )
		view.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING( 0, 0, 0,
			D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1 );
	else if ( img->components == 3 )
		view.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING( 0, 1, 2,
			D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1 );
	else
		view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	where.ptr = d3d.srvCpu.ptr + (SIZE_T)img->srv * d3d.srvStep;
	ID3D12Device_CreateShaderResourceView( d3d.device, img->texture, &view, where );
	return qtrue;
}

static void D3D12R_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	d3d12r_image_t *img = &d3d.images[texnum];
	int levels = 1;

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
		D3D12R_FillImage( img, rgba, qtrue );
		return;
	}
	if ( img->texture )
		D3D12R_Defer( img->texture, img->srv );
	img->texture    = NULL;
	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	if ( !D3D12R_MakeImage( img ) )
	{
		D3D12R_RELEASE( img->texture );
		memset( img, 0, sizeof( *img ) );
		return;
	}
	D3D12R_FillImage( img, rgba, qfalse );
}

static void D3D12R_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	d3d12r_image_t *img = &d3d.images[texnum];

	if ( !img->texture || img->width != width || img->height != height )
	{
		D3D12R_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	D3D12R_FillImage( img, rgba, qtrue );
}

static void D3D12R_ResetSrvFree( void )
{
	unsigned i;

	d3d.numSrvFree = 0;
	for ( i = D3D12R_MIP_FIRST; i-- > 0; )
		d3d.srvFree[d3d.numSrvFree++] = i;
}

static void D3D12R_DestroyImages( const byte *keep )
{
	int i;

	D3D12R_FlushUploads();
	D3D12R_WaitIdle();
	D3D12R_RunDeferred( qtrue );
	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
	{
		if ( !d3d.images[i].texture || ( keep && keep[i] ) )
			continue;
		D3D12R_RELEASE( d3d.images[i].texture );
		d3d.srvFree[d3d.numSrvFree++] = d3d.images[i].srv;
		memset( &d3d.images[i], 0, sizeof( d3d.images[i] ) );
	}
	d3d.boundSrv = d3d.boundLightmap = -1;
}

/*
===============================================================================
world VBO
===============================================================================
*/

static void D3D12R_DestroyWorldVbo( void )
{
	if ( !d3d.worldVbo )
		return;
	/* only at a map change or shutdown, the frame dropped first */
	D3D12R_FlushUploads();
	D3D12R_WaitIdle();
	D3D12R_RELEASE( d3d.worldVbo );
}

/* What goes into a buffer of the GPU's own, a piece at a time */
static qboolean D3D12R_FillBuffer( ID3D12Resource *buffer, int at, const void *data, int size )
{
	int done, n;

	for ( done = 0; done < size; done += n )
	{
		UINT64 offset;
		byte *dst;

		n = size - done;
		if ( n > (int)( D3D12R_STAGING_SIZE / 2 ) )
			n = (int)( D3D12R_STAGING_SIZE / 2 );
		dst = D3D12R_StagingAlloc( (size_t)n, &offset );
		if ( !dst )
			return qfalse;
		memcpy( dst, (const byte *)data + done, (size_t)n );
		ID3D12GraphicsCommandList_CopyBufferRegion( d3d.uploadList, buffer, (UINT64)( at + done ),
			d3d.staging, offset, (UINT64)n );
	}
	return qtrue;
}

static qboolean D3D12R_CreateWorldVbo( const void *data, int size )
{
	D3D12R_DestroyWorldVbo();
	d3d.worldVbo = D3D12R_MakeBuffer( (UINT64)size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST, qfalse );
	if ( !d3d.worldVbo )
		return qfalse;
	d3d.worldVboSize = (UINT64)size;
	if ( !D3D12R_FillBuffer( d3d.worldVbo, 0, data, size ) )
		return qfalse;
	D3D12R_Barrier( d3d.uploadList, d3d.worldVbo, D3D12_RESOURCE_STATE_COPY_DEST,
		D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER );
	return qtrue;
}

static qboolean D3D12R_HaveWorldVbo( void )
{
	return d3d.worldVbo != NULL;
}

/* Vertexes, and the triangles that they are in */
#define D3D12R_MODEL_READ	( D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER )

static void D3D12R_DestroyModelVbo( void )
{
	if ( !d3d.modelVbo )
		return;
	/* only at a map change or shutdown, the frame dropped first */
	D3D12R_FlushUploads();
	D3D12R_WaitIdle();
	D3D12R_RELEASE( d3d.modelVbo );
	d3d.boundIndexSrc = -1;
}

static qboolean D3D12R_CreateModelVbo( int size )
{
	D3D12R_DestroyModelVbo();
	d3d.modelVbo     = D3D12R_MakeBuffer( (UINT64)size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST, qfalse );
	d3d.modelVboSize = (UINT64)size;
	d3d.modelVboRead = qfalse;
	return d3d.modelVbo != NULL;
}

static void D3D12R_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	int i;

	if ( !D3D12R_UploadBegin() )
		return;
	if ( d3d.modelVboRead )
		D3D12R_Barrier( d3d.uploadList, d3d.modelVbo, D3D12R_MODEL_READ,
			D3D12_RESOURCE_STATE_COPY_DEST );
	for ( i = 0; i < numParts; i++ )
		D3D12R_FillBuffer( d3d.modelVbo, parts[i].at, parts[i].data, parts[i].size );
	if ( !D3D12R_UploadBegin() )
		return;
	D3D12R_Barrier( d3d.uploadList, d3d.modelVbo, D3D12_RESOURCE_STATE_COPY_DEST, D3D12R_MODEL_READ );
	d3d.modelVboRead = qtrue;
}

/*
===============================================================================
frames
===============================================================================
*/

static void D3D12R_DestroyMotionSlot( d3d12r_slot_t *s );
static qboolean D3D12R_MakeMotionSlot( unsigned i );
static void D3D12R_MotionPass( d3d12r_slot_t *s, unsigned index );
static void D3D12R_PickSamplers( float bias );
static void D3D12R_WriteSamplers( int table, float bias );

static void D3D12R_DestroySlots( void )
{
	unsigned i;

	for ( i = 0; i < D3D12R_MAX_SLOTS; i++ )
	{
		d3d12r_slot_t *s = &d3d.slots[i];

		D3D12R_RELEASE( s->list );
		D3D12R_RELEASE( s->allocator );
		D3D12R_RELEASE( s->color );
		D3D12R_FreeRing( &s->vring );
		D3D12R_FreeRing( &s->iring );
		D3D12R_DestroyMotionSlot( s );
		s->fenceValue = 0;
	}
	d3d.slot     = NULL;
	d3d.slotMask = 0;
}

static qboolean D3D12R_MakeSlots( unsigned mask )
{
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	D3D12_CLEAR_VALUE clear;
	D3D12_CPU_DESCRIPTOR_HANDLE rtv = D3D12R_CpuStart( d3d.rtvHeap );
	unsigned i;
	HRESULT hr;

	memset( &heap, 0, sizeof( heap ) );
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	memset( &desc, 0, sizeof( desc ) );
	desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width            = (UINT64)d3d.width;
	desc.Height           = (UINT)d3d.height;
	desc.DepthOrArraySize = 1;
	desc.MipLevels        = 1;
	desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	memset( &clear, 0, sizeof( clear ) );
	clear.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
	clear.Color[3] = 1.0f;
	for ( i = 0; i < D3D12R_MAX_SLOTS; i++ )
	{
		d3d12r_slot_t *s = &d3d.slots[i];

		if ( !( mask & ( 1u << i ) ) )
			continue;
		hr = ID3D12Device_CreateCommittedResource( d3d.device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
			d3d.di->required_state, &clear, &IID_ID3D12Resource, (void **)&s->color );
		if ( SUCCEEDED( hr ) )
		{
			s->rtv.ptr = rtv.ptr + (SIZE_T)i * d3d.rtvStep;
			ID3D12Device_CreateRenderTargetView( d3d.device, s->color, NULL, s->rtv );
			hr = ID3D12Device_CreateCommandAllocator( d3d.device, D3D12_COMMAND_LIST_TYPE_DIRECT,
				&IID_ID3D12CommandAllocator, (void **)&s->allocator );
		}
		if ( SUCCEEDED( hr ) )
			hr = ID3D12Device_CreateCommandList( d3d.device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, s->allocator,
				NULL, &IID_ID3D12GraphicsCommandList, (void **)&s->list );
		if ( FAILED( hr ) )
		{
			D3D12R_Fail( "making the frame resources", hr );
			return qfalse;
		}
		ID3D12GraphicsCommandList_Close( s->list );
		if ( !D3D12R_MakeRing( &s->vring, D3D12R_RING_SIZE ) ||
			!D3D12R_MakeRing( &s->iring, D3D12R_INDEX_RING_SIZE ) )
			return qfalse;
		if ( d3d.motionReady && !D3D12R_MakeMotionSlot( i ) )
			return qfalse;
	}
	d3d.slotMask = mask;
	return qtrue;
}

/* From HWR_SRC_*: the frame's ring, or the models' buffer */
static void D3D12R_BindIndexes( ID3D12GraphicsCommandList *list, const d3d12r_slot_t *s, int src )
{
	D3D12_INDEX_BUFFER_VIEW ib;

	ib.BufferLocation = s->iring.address;
	ib.SizeInBytes    = (UINT)s->iring.r.size;
	ib.Format         = DXGI_FORMAT_R32_UINT;
	if ( src == HWR_SRC_MODEL )
	{
		ib.BufferLocation = ID3D12Resource_GetGPUVirtualAddress( d3d.modelVbo );
		ib.SizeInBytes    = (UINT)d3d.modelVboSize;
	}
	ID3D12GraphicsCommandList_IASetIndexBuffer( list, &ib );
}

static void D3D12R_BeginFrame( void )
{
	static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	ID3D12DescriptorHeap *heaps[2];
	unsigned index = 0, mask = 1;
	d3d12r_slot_t *s;
	ID3D12GraphicsCommandList *list;

	if ( d3d.v2 )
	{
		mask  = d3d.di->get_sync_index_mask( d3d.di->handle );
		index = d3d.di->get_sync_index( d3d.di->handle );
	}
	if ( mask != d3d.slotMask )
	{
		/* the frontend rebuilt its swapchain; nothing of the old slots is
		 * in flight once the queue has drained */
		D3D12R_WaitIdle();
		D3D12R_DestroySlots();
		if ( !D3D12R_MakeSlots( mask ) )
		{
			D3D12R_DestroySlots();
			return;
		}
	}
	if ( index >= D3D12R_MAX_SLOTS || !d3d.slots[index].list )
		return;
	s = &d3d.slots[index];
	/* the frontend is done with this index's texture, and with it the GPU
	 * with what drew it: usually long since */
	if ( d3d.v2 )
		d3d.di->wait_sync_index( d3d.di->handle );
	D3D12R_WaitFence( s->fenceValue );
	D3D12R_RunDeferred( qfalse );

	D3D12R_RenewRing( &s->vring, D3D12R_RING_SIZE );
	D3D12R_RenewRing( &s->iring, D3D12R_INDEX_RING_SIZE );
	if ( !s->vring.buffer || !s->iring.buffer )
		return;

	list = s->list;
	ID3D12CommandAllocator_Reset( s->allocator );
	ID3D12GraphicsCommandList_Reset( list, s->allocator, NULL );
	D3D12R_Barrier( list, s->color, d3d.di->required_state, D3D12_RESOURCE_STATE_RENDER_TARGET );
	ID3D12GraphicsCommandList_ClearRenderTargetView( list, s->rtv, black, 0, NULL );
	ID3D12GraphicsCommandList_ClearDepthStencilView( list, d3d.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL );
	ID3D12GraphicsCommandList_OMSetRenderTargets( list, 1, &s->rtv, FALSE, &d3d.dsv );
	heaps[0] = d3d.srvHeap;
	heaps[1] = d3d.samplerHeap;
	ID3D12GraphicsCommandList_SetDescriptorHeaps( list, 2, heaps );
	ID3D12GraphicsCommandList_SetGraphicsRootSignature( list, d3d.rootSignature );
	/* the textures' level of detail bias, the frame's */
	D3D12R_PickSamplers( hwr.lodBias );
	D3D12R_BindIndexes( list, s, HWR_SRC_RING );
	d3d.boundIndexSrc = HWR_SRC_RING;

	d3d.slot          = s;
	d3d.recording     = qtrue;
	d3d.boundPso      = NULL;
	d3d.boundSrv      = -1;
	d3d.boundSampler  = -1;
	d3d.boundLightmap = d3d.boundLightmapSampler = -1;
	d3d.boundTopology = -1;
	memset( d3d.boundViews, 0, sizeof( d3d.boundViews ) );
	d3d.boundBones = 0;
	hwr.vring     = &s->vring.r;
	hwr.iring     = &s->iring.r;
	hwr.frameOpen = qtrue;
}

static qboolean D3D12R_Present( void )
{
	d3d12r_slot_t *s = d3d.slot;
	ID3D12CommandList *lists[1];

	if ( !d3d.recording )
		return qfalse;
	d3d.recording = qfalse;
	/* a frontend's temporal upscaler: the frame's motion vectors and depth */
	if ( UPS_Active() && d3d.motionReady )
		D3D12R_MotionPass( s, (unsigned)( s - d3d.slots ) );
	D3D12R_Barrier( s->list, s->color, D3D12_RESOURCE_STATE_RENDER_TARGET, d3d.di->required_state );
	ID3D12GraphicsCommandList_Close( s->list );
	/* the textures it draws with go first */
	D3D12R_FlushUploads();
	lists[0] = (ID3D12CommandList *)s->list;
	ID3D12CommandQueue_ExecuteCommandLists( d3d.queue, 1, lists );
	s->fenceValue = D3D12R_Signal();
	d3d.tableFence[d3d.samplerTable] = s->fenceValue;
	if ( d3d.v2 )
		d3d.di->set_texture_fenced( d3d.di->handle, s->color, DXGI_FORMAT_R8G8B8A8_UNORM, d3d.fence, s->fenceValue );
	else
		d3d.di->set_texture( d3d.di->handle, s->color, DXGI_FORMAT_R8G8B8A8_UNORM );
	return qtrue;
}

/* A frame recorded and not handed over: closed, never submitted. */
static void D3D12R_DiscardFrame( void )
{
	if ( !d3d.recording )
		return;
	ID3D12GraphicsCommandList_Close( d3d.slot->list );
	d3d.recording = qfalse;
}

/*
===============================================================================
drawing
===============================================================================
*/

/* GL's clip space to D3D's: depth 0..1 */
static const float d3d12r_clipCorrection[16] = {
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f, 1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f
};

static void D3D12R_Draw( size_t indexOffset, int numIndexes, qboolean lines )
{
	ID3D12GraphicsCommandList *list;
	ID3D12PipelineState *pso;
	d3d12r_image_t *img;
	D3D12_VERTEX_BUFFER_VIEW views[4];
	int i, sampler, topology;
	unsigned srv;

	if ( !d3d.recording )
		return;
	list = d3d.slot->list;
	if ( hwr.polygonOffset )
		D3D12R_CheckOffset();
	pso = D3D12R_Pipeline( HWR_Key( hwr.stateBits, hwr.cull, hwr.polygonOffset, hwr.layout, lines ) );
	if ( !pso )
		return;
	i = hwr.texnum > 0 && hwr.texnum < HWR_MAX_IMAGES ? hwr.texnum : 0;
	if ( !d3d.images[i].texture )
		i = ( tr.defaultImage ? tr.defaultImage->texnum : 0 );
	img = &d3d.images[i];
	if ( !img->texture )
		return;

	if ( pso != d3d.boundPso )
	{
		ID3D12GraphicsCommandList_SetPipelineState( list, pso );
		d3d.boundPso = pso;
	}
	topology = lines ? D3D_PRIMITIVE_TOPOLOGY_LINELIST : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	if ( topology != d3d.boundTopology )
	{
		ID3D12GraphicsCommandList_IASetPrimitiveTopology( list, (D3D12_PRIMITIVE_TOPOLOGY)topology );
		d3d.boundTopology = topology;
	}
	srv = img->srv;
	if ( (int)srv != d3d.boundSrv )
	{
		D3D12_GPU_DESCRIPTOR_HANDLE h;

		h.ptr = d3d.srvGpu.ptr + (UINT64)srv * d3d.srvStep;
		ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable( list, 1, h );
		d3d.boundSrv = (int)srv;
	}
	sampler = HWR_Sampler( i, img->mipmap );
	if ( sampler != d3d.boundSampler )
	{
		D3D12_GPU_DESCRIPTOR_HANDLE h;

		h.ptr = d3d.samplerGpu.ptr + (UINT64)( d3d.samplerTable * HWR_SAMPLERS + sampler ) * d3d.samplerStep;
		ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable( list, 2, h );
		d3d.boundSampler = sampler;
	}
	if ( hwr.layout & HWR_LAYOUT_LIGHTMAPPED )
	{
		D3D12_GPU_DESCRIPTOR_HANDLE h;

		i = hwr.lightmapTexnum > 0 && hwr.lightmapTexnum < HWR_MAX_IMAGES ? hwr.lightmapTexnum : 0;
		if ( !d3d.images[i].texture )
			i = ( tr.whiteImage ? tr.whiteImage->texnum : 0 );
		srv     = d3d.images[i].srv;
		sampler = HWR_Sampler( i, d3d.images[i].mipmap );
		if ( (int)srv != d3d.boundLightmap )
		{
			h.ptr = d3d.srvGpu.ptr + (UINT64)srv * d3d.srvStep;
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable( list, 3, h );
			d3d.boundLightmap = (int)srv;
		}
		if ( sampler != d3d.boundLightmapSampler )
		{
			h.ptr = d3d.samplerGpu.ptr + (UINT64)( d3d.samplerTable * HWR_SAMPLERS + sampler ) * d3d.samplerStep;
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable( list, 4, h );
			d3d.boundLightmapSampler = sampler;
		}
	}

	if ( hwr.dirty )
	{
		if ( hwr.dirty & HWR_DIRTY_VIEWPORT )
		{
			D3D12_VIEWPORT v;
			float r[4];

			HWR_TopDownViewport( r );
			v.TopLeftX = r[0];
			v.TopLeftY = r[1];
			v.Width    = r[2];
			v.Height   = r[3];
			v.MinDepth = hwr.depthRange[0];
			v.MaxDepth = hwr.depthRange[1];
			ID3D12GraphicsCommandList_RSSetViewports( list, 1, &v );
		}
		if ( hwr.dirty & HWR_DIRTY_SCISSOR )
		{
			D3D12_RECT r;
			int x, y, w, h;

			HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
			r.left = x; r.top = y; r.right = x + w; r.bottom = y + h;
			ID3D12GraphicsCommandList_RSSetScissorRects( list, 1, &r );
		}
		if ( hwr.dirty & ( HWR_DIRTY_MVP | HWR_DIRTY_TCSCALE ) )
		{
			d3d12r_constants_t c;

			HWR_ComputeMvp( d3d12r_clipCorrection, c.mvp );
			memcpy( c.tcScale, hwr.tcScale, sizeof( c.tcScale ) );
			memcpy( c.tcPlane, hwr.tcPlane, sizeof( c.tcPlane ) );
			memcpy( c.fogEye, hwr.fogEye, sizeof( c.fogEye ) );
			ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants( list, 0, sizeof( c ) / 4, &c, 0 );
		}
		/* polygon offset is in the pipeline */
		hwr.dirty = 0;
	}

	views[3] = d3d.boundViews[3];
	for ( i = 0; i < ( ( hwr.layout & HWR_LAYOUT_MODEL ) ? 4 : 3 ); i++ )
	{
		D3D12_GPU_VIRTUAL_ADDRESS base;
		UINT64 size;

		if ( hwr.src[i] == HWR_SRC_WORLD )
		{
			base = ID3D12Resource_GetGPUVirtualAddress( d3d.worldVbo );
			size = d3d.worldVboSize;
		}
		else if ( hwr.src[i] == HWR_SRC_MODEL )
		{
			base = ID3D12Resource_GetGPUVirtualAddress( d3d.modelVbo );
			size = d3d.modelVboSize;
		}
		else
		{
			base = d3d.slot->vring.address;
			size = (UINT64)d3d.slot->vring.r.size;
		}
		views[i].BufferLocation = base + hwr.offset[i];
		views[i].SizeInBytes    = (UINT)( size - hwr.offset[i] );
	}
	if ( hwr.layout & HWR_LAYOUT_MODEL )
	{
		views[0].StrideInBytes = views[1].StrideInBytes = views[2].StrideInBytes =
			( hwr.layout & HWR_LAYOUT_BONES ) ? sizeof( hwr_skin_t ) : 8;
		if ( ( hwr.layout & HWR_LAYOUT_BONES ) && hwr.bonesSerial != d3d.boundBones )
		{
			ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView( list, 5,
				d3d.slot->vring.address + hwr.bonesOffset );
			d3d.boundBones = hwr.bonesSerial;
		}
		views[3].SizeInBytes   = HWR_MODEL_VECTORS * 16;
		views[3].StrideInBytes = HWR_MODEL_VECTORS * 16;
	}
	else if ( hwr.layout == HWR_LAYOUT_STREAM )
	{
		views[0].StrideInBytes = 16;
		views[1].StrideInBytes = 4;
		views[2].StrideInBytes = 8;
	}
	else
	{
		views[0].StrideInBytes = sizeof( worldVert_t );
		views[1].StrideInBytes = HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_WORLD ? sizeof( worldVert_t ) : 0;
		views[2].StrideInBytes = sizeof( worldVert_t );
	}
	if ( memcmp( views, d3d.boundViews, sizeof( views ) ) )
	{
		ID3D12GraphicsCommandList_IASetVertexBuffers( list, 0, views[3].SizeInBytes ? 4 : 3, views );
		memcpy( d3d.boundViews, views, sizeof( views ) );
	}

	if ( hwr.indexSrc != d3d.boundIndexSrc )
	{
		D3D12R_BindIndexes( list, d3d.slot, hwr.indexSrc );
		d3d.boundIndexSrc = hwr.indexSrc;
	}
	ID3D12GraphicsCommandList_DrawIndexedInstanced( list, (UINT)numIndexes, 1, (UINT)( indexOffset >> 2 ), 0, 0 );
}

static void D3D12R_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	D3D12_RECT rect;
	int x, y, w, h;

	/* glClear clears what the scissor lets through */
	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	rect.left = x; rect.top = y; rect.right = x + w; rect.bottom = y + h;
	if ( color )
	{
		FLOAT c[4];

		c[0] = r; c[1] = g; c[2] = b; c[3] = a;
		ID3D12GraphicsCommandList_ClearRenderTargetView( d3d.slot->list, d3d.slot->rtv, c, 1, &rect );
	}
	if ( depth )
		ID3D12GraphicsCommandList_ClearDepthStencilView( d3d.slot->list, d3d.dsv, D3D12_CLEAR_FLAG_DEPTH,
			1.0f, 0, 1, &rect );
}

/*
===============================================================================
a frontend's temporal upscaler: the motion vector pass (tr_upscaler.c)

After the frame's drawing the depth is copied into the slot's own copy,
which the upscaler reads; then the slot's RG16F motion vectors are drawn
over the depth, read-only: the camera's over the view, loading the copy,
then each entity's opaque draws. Both are handed over readable by shaders.
===============================================================================
*/

/* The samplers this frame draws with: the plain ones, or the frontend's
 * level of detail bias in the biased table not in flight */
static void D3D12R_PickSamplers( float bias )
{
	UINT64 done = ID3D12Fence_GetCompletedValue( d3d.fence );
	int t, other;

	if ( bias == 0.0f )
	{
		d3d.samplerTable = 0;
		return;
	}
	for ( t = 1; t < D3D12R_SAMPLER_TABLES; t++ )
		if ( d3d.tableBias[t] == bias )
		{
			d3d.samplerTable = t;
			return;
		}
	/* the biased table not used last; a frame still reading it: these
	 * frames go unbiased */
	other = d3d.samplerTable == 1 ? 2 : 1;
	if ( d3d.tableFence[other] > done )
	{
		d3d.samplerTable = 0;
		return;
	}
	D3D12R_WriteSamplers( other, bias );
	d3d.samplerTable = other;
}

static void D3D12R_DestroyMotionSlot( d3d12r_slot_t *s )
{
	D3D12R_RELEASE( s->motion );
	D3D12R_RELEASE( s->depthCopy );
}

static qboolean D3D12R_MakeMotionSlot( unsigned i )
{
	d3d12r_slot_t *s = &d3d.slots[i];
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	D3D12_CLEAR_VALUE clear;
	D3D12_SHADER_RESOURCE_VIEW_DESC srv;
	D3D12_CPU_DESCRIPTOR_HANDLE h;
	HRESULT hr;

	memset( &heap, 0, sizeof( heap ) );
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	memset( &desc, 0, sizeof( desc ) );
	desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width            = (UINT64)d3d.width;
	desc.Height           = (UINT)d3d.height;
	desc.DepthOrArraySize = 1;
	desc.MipLevels        = 1;
	desc.Format           = D3D12R_MOTION_FORMAT;
	desc.SampleDesc.Count = 1;
	desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	memset( &clear, 0, sizeof( clear ) );
	clear.Format = D3D12R_MOTION_FORMAT;
	hr = ID3D12Device_CreateCommittedResource( d3d.device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
		D3D12R_SHADER_READ, &clear, &IID_ID3D12Resource, (void **)&s->motion );
	if ( FAILED( hr ) )
		return qfalse;
	s->motionRtv.ptr = D3D12R_CpuStart( d3d.rtvHeap ).ptr + (SIZE_T)( D3D12R_MAX_SLOTS + i ) * d3d.rtvStep;
	ID3D12Device_CreateRenderTargetView( d3d.device, s->motion, NULL, s->motionRtv );

	/* as the depth is, so that it copies whole; read as a texture */
	desc.Format = d3d.depthTypeless;
	desc.Flags  = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	clear.Format             = d3d.depthFormat;
	clear.DepthStencil.Depth = 1.0f;
	hr = ID3D12Device_CreateCommittedResource( d3d.device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
		D3D12R_SHADER_READ, &clear, &IID_ID3D12Resource, (void **)&s->depthCopy );
	if ( FAILED( hr ) )
		return qfalse;
	memset( &srv, 0, sizeof( srv ) );
	srv.Format                  = d3d.depthSrvFormat;
	srv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels     = 1;
	h.ptr = d3d.srvCpu.ptr + (SIZE_T)( D3D12R_MOTION_FIRST + i ) * d3d.srvStep;
	ID3D12Device_CreateShaderResourceView( d3d.device, s->depthCopy, &srv, h );
	return qtrue;
}

static qboolean D3D12R_MakeMotionRoot( void )
{
	D3D12_DESCRIPTOR_RANGE range;
	D3D12_ROOT_PARAMETER params[4];
	D3D12_ROOT_SIGNATURE_DESC desc;
	ID3DBlob *blob = NULL, *errors = NULL;
	d3d12r_serialize_root_signature_t serialize;
	HMODULE dll = GetModuleHandleA( "d3d12.dll" );
	HRESULT hr;

	serialize = dll ? (d3d12r_serialize_root_signature_t)(void *)GetProcAddress( dll, "D3D12SerializeRootSignature" ) : NULL;
	if ( !serialize )
		return qfalse;
	memset( &range, 0, sizeof( range ) );
	range.RangeType      = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	range.NumDescriptors = 1;
	memset( params, 0, sizeof( params ) );
	/* two matrices (mv.hlsl) */
	params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	params[0].Constants.Num32BitValues = 32;
	params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;
	params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	params[1].DescriptorTable.NumDescriptorRanges = 1;
	params[1].DescriptorTable.pDescriptorRanges   = &range;
	params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
	/* a model's bones, this frame's and the last's */
	params[2].ParameterType             = params[3].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_CBV;
	params[2].Descriptor.ShaderRegister = 1;
	params[3].Descriptor.ShaderRegister = 2;
	params[2].ShaderVisibility          = params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
	memset( &desc, 0, sizeof( desc ) );
	desc.NumParameters = 4;
	desc.pParameters   = params;
	desc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	hr = serialize( &desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors );
	D3D12R_RELEASE( errors );
	if ( FAILED( hr ) )
		return qfalse;
	hr = ID3D12Device_CreateRootSignature( d3d.device, 0, ID3D10Blob_GetBufferPointer( blob ),
		ID3D10Blob_GetBufferSize( blob ), &IID_ID3D12RootSignature, (void **)&d3d.motionRootSignature );
	D3D12R_RELEASE( blob );
	return SUCCEEDED( hr );
}

/* The camera's pipeline (kind -1), or an entity's */
static ID3D12PipelineState *D3D12R_MakeMotionPipeline( int kind, int cull, qboolean polygonOffset )
{
	D3D12_INPUT_ELEMENT_DESC element = {
		"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0
	};
	/* two frames of a model now, two then, and one set of how much of each */
	static const D3D12_INPUT_ELEMENT_DESC model[5] = {
		{ "POSITION", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "POSITION", 1, DXGI_FORMAT_R16G16B16A16_SNORM, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "POSITION", 2, DXGI_FORMAT_R16G16B16A16_SNORM, 2, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "POSITION", 3, DXGI_FORMAT_R16G16B16A16_SNORM, 3, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "MODEL",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 }
	};
	/* hwr_skin_t */
	static const D3D12_INPUT_ELEMENT_DESC bones[5] = {
		{ "WEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "WEIGHT", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "WEIGHT", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "WEIGHT", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "BONES",  0, DXGI_FORMAT_R8G8B8A8_UINT, 0, offsetof( hwr_skin_t, bones ), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
	};
	D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
	ID3D12PipelineState *pso = NULL;
	qboolean camera = kind < 0;

	memset( &desc, 0, sizeof( desc ) );
	desc.pRootSignature     = d3d.motionRootSignature;
	desc.VS.pShaderBytecode = camera ? d3d_dxil_mv_vs_camera : d3d_dxil_mv_vs_entity;
	desc.VS.BytecodeLength  = camera ? sizeof( d3d_dxil_mv_vs_camera ) : sizeof( d3d_dxil_mv_vs_entity );
	desc.PS.pShaderBytecode = camera ? d3d_dxil_mv_ps_camera : d3d_dxil_mv_ps_entity;
	desc.PS.BytecodeLength  = camera ? sizeof( d3d_dxil_mv_ps_camera ) : sizeof( d3d_dxil_mv_ps_entity );
	desc.SampleMask         = 0xffffffffu;
	desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN;
	desc.BlendState.RenderTarget[0].SrcBlend  = desc.BlendState.RenderTarget[0].SrcBlendAlpha  = D3D12_BLEND_ONE;
	desc.BlendState.RenderTarget[0].DestBlend = desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
	desc.BlendState.RenderTarget[0].BlendOp   = desc.BlendState.RenderTarget[0].BlendOpAlpha   = D3D12_BLEND_OP_ADD;
	desc.BlendState.RenderTarget[0].LogicOp   = D3D12_LOGIC_OP_NOOP;
	/* the colour pass's rasterization, so its fragments are the same */
	desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	desc.RasterizerState.CullMode = cull == HWR_CULL_FRONT ? D3D12_CULL_MODE_FRONT
		: cull == HWR_CULL_BACK ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
	desc.RasterizerState.FrontCounterClockwise = TRUE;
	desc.RasterizerState.DepthClipEnable       = TRUE;
	/* a hair nearer than the colour pass, so that the depth it left is
	 * passed though the shader compilers order the matrix's sums apart */
	desc.RasterizerState.DepthBias            = ( polygonOffset ? (INT)hwr.offsetUnits : 0 ) - 2;
	desc.RasterizerState.SlopeScaledDepthBias = polygonOffset ? hwr.offsetFactor : 0.0f;
	desc.DepthStencilState.DepthEnable    = camera ? FALSE : TRUE;
	desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
	desc.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS_EQUAL;
	desc.InputLayout.pInputElementDescs = camera ? NULL : &element;
	desc.InputLayout.NumElements        = camera ? 0 : 1;
	if ( kind == HWR_MOTION_MODEL )
	{
		desc.VS.pShaderBytecode = d3d_dxil_mv_vs_model;
		desc.VS.BytecodeLength  = sizeof( d3d_dxil_mv_vs_model );
		desc.InputLayout.pInputElementDescs = model;
		desc.InputLayout.NumElements        = 5;
	}
	else if ( kind == HWR_MOTION_BONES )
	{
		desc.VS.pShaderBytecode = d3d_dxil_mv_vs_bones;
		desc.VS.BytecodeLength  = sizeof( d3d_dxil_mv_vs_bones );
		desc.InputLayout.pInputElementDescs = bones;
		desc.InputLayout.NumElements        = 5;
	}
	desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	desc.NumRenderTargets = 1;
	desc.RTVFormats[0]    = D3D12R_MOTION_FORMAT;
	desc.DSVFormat        = d3d.depthFormat;
	desc.SampleDesc.Count = 1;
	if ( FAILED( ID3D12Device_CreateGraphicsPipelineState( d3d.device, &desc, &IID_ID3D12PipelineState, (void **)&pso ) ) )
		return NULL;
	return pso;
}

static void D3D12R_DestroyMotion( void )
{
	unsigned i;
	int l, c, o;

	for ( i = 0; i < D3D12R_MAX_SLOTS; i++ )
		D3D12R_DestroyMotionSlot( &d3d.slots[i] );
	D3D12R_RELEASE( d3d.cameraPso );
	for ( l = 0; l < HWR_MOTION_KINDS; l++ )
		for ( c = 0; c < 3; c++ )
			for ( o = 0; o < 2; o++ )
				D3D12R_RELEASE( d3d.entityPsos[l][c][o] );
	D3D12R_RELEASE( d3d.motionRootSignature );
	d3d.motionReady = qfalse;
}

static qboolean D3D12R_MakeMotion( void )
{
	unsigned i;
	int l, c, o;

	if ( !D3D12R_MakeMotionRoot() )
		return qfalse;
	/* every pipeline now, none mid-game */
	if ( !( d3d.cameraPso = D3D12R_MakeMotionPipeline( -1, HWR_CULL_NONE, qfalse ) ) )
		return qfalse;
	for ( l = 0; l < HWR_MOTION_KINDS; l++ )
		for ( c = 0; c < 3; c++ )
			for ( o = 0; o < 2; o++ )
				if ( !( d3d.entityPsos[l][c][o] = D3D12R_MakeMotionPipeline( l, c, (qboolean)o ) ) )
					return qfalse;
	for ( i = 0; i < D3D12R_MAX_SLOTS; i++ )
		if ( d3d.slots[i].list && !D3D12R_MakeMotionSlot( i ) )
			return qfalse;
	return qtrue;
}

/* Whether frames can be drawn for a frontend's upscaler: what that needs
 * is made the first time it asks */
static qboolean D3D12R_UpscalerReady( void )
{
	if ( d3d.motionReady )
		return qtrue;
	if ( d3d.motionFailed )
		return qfalse;
	if ( !D3D12R_MakeMotion() )
	{
		Com_RefPrintf( PRINT_WARNING, "Direct3D 12: making the motion vector pass failed; no temporal upscaling\n" );
		D3D12R_DestroyMotion();
		d3d.motionFailed = qtrue;
		return qfalse;
	}
	d3d.motionReady = qtrue;
	return qtrue;
}

static D3D12_GPU_VIRTUAL_ADDRESS D3D12R_SrcAddress( int src, UINT64 *size )
{
	if ( src == HWR_SRC_WORLD && d3d.worldVbo )
	{
		*size = d3d.worldVboSize;
		return ID3D12Resource_GetGPUVirtualAddress( d3d.worldVbo );
	}
	if ( src == HWR_SRC_MODEL && d3d.modelVbo )
	{
		*size = d3d.modelVboSize;
		return ID3D12Resource_GetGPUVirtualAddress( d3d.modelVbo );
	}
	*size = (UINT64)d3d.slot->vring.r.size;
	return d3d.slot->vring.address;
}

/* At the end of the frame's drawing, before its list closes */
static void D3D12R_MotionPass( d3d12r_slot_t *s, unsigned index )
{
	static const FLOAT zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	const hwr_motion_t *m = UPS_Motion();
	ID3D12GraphicsCommandList *list = s->list;
	struct retro_hw_upscaler_image mvImage, depthImage;
	D3D12_RECT rect;
	int i;

	if ( !m || !s->motion )
		return;

	/* the depth, copied for the upscaler */
	D3D12R_Barrier( list, d3d.depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE );
	D3D12R_Barrier( list, s->depthCopy, D3D12R_SHADER_READ, D3D12_RESOURCE_STATE_COPY_DEST );
	ID3D12GraphicsCommandList_CopyResource( list, s->depthCopy, d3d.depth );
	D3D12R_Barrier( list, s->depthCopy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12R_SHADER_READ );
	D3D12R_Barrier( list, d3d.depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_READ );
	D3D12R_Barrier( list, s->motion, D3D12R_SHADER_READ, D3D12_RESOURCE_STATE_RENDER_TARGET );

	rect.left = 0; rect.top = 0; rect.right = hwr.renderWidth; rect.bottom = hwr.renderHeight;
	ID3D12GraphicsCommandList_OMSetRenderTargets( list, 1, &s->motionRtv, FALSE, &d3d.dsvReadOnly );
	ID3D12GraphicsCommandList_ClearRenderTargetView( list, s->motionRtv, zero, 1, &rect );
	if ( m->view )
	{
		D3D12_VIEWPORT v;
		D3D12_GPU_DESCRIPTOR_HANDLE h;
		float camera[32];
		int indexSrc = d3d.boundIndexSrc;

		ID3D12GraphicsCommandList_SetGraphicsRootSignature( list, d3d.motionRootSignature );
		ID3D12GraphicsCommandList_IASetPrimitiveTopology( list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST );
		v.TopLeftX = m->viewport[0];
		v.TopLeftY = m->viewport[1];
		v.Width    = m->viewport[2];
		v.Height   = m->viewport[3];
		v.MinDepth = 0.0f;
		v.MaxDepth = 1.0f;
		rect.left   = (LONG)( m->viewport[0] + 0.5f );
		rect.top    = (LONG)( m->viewport[1] + 0.5f );
		rect.right  = (LONG)( m->viewport[0] + m->viewport[2] + 0.5f );
		rect.bottom = (LONG)( m->viewport[1] + m->viewport[3] + 0.5f );
		ID3D12GraphicsCommandList_RSSetViewports( list, 1, &v );
		ID3D12GraphicsCommandList_RSSetScissorRects( list, 1, &rect );

		/* the camera's: the view in the second matrix's first row */
		memset( camera, 0, sizeof( camera ) );
		memcpy( camera, m->reproject, sizeof( m->reproject ) );
		camera[16 + 0]  = m->viewport[0];
		camera[16 + 4]  = m->viewport[1];
		camera[16 + 8]  = m->viewport[2];
		camera[16 + 12] = m->viewport[3];
		ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants( list, 0, 32, camera, 0 );
		h.ptr = d3d.srvGpu.ptr + (UINT64)( D3D12R_MOTION_FIRST + index ) * d3d.srvStep;
		ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable( list, 1, h );
		ID3D12GraphicsCommandList_SetPipelineState( list, d3d.cameraPso );
		ID3D12GraphicsCommandList_DrawInstanced( list, 3, 1, 0, 0 );

		/* then each entity's, where it is in front */
		for ( i = 0; i < m->numDraws; i++ )
		{
			const hwr_motion_draw_t *d = &m->draws[i];
			D3D12_VERTEX_BUFFER_VIEW vb[5];
			D3D12_GPU_VIRTUAL_ADDRESS base;
			UINT64 size;
			float matrices[32];
			int cull = d->cull >= 0 && d->cull < 3 ? d->cull : 0;

			v.MinDepth = d->depthRange[0];
			v.MaxDepth = d->depthRange[1];
			ID3D12GraphicsCommandList_RSSetViewports( list, 1, &v );
			ID3D12GraphicsCommandList_SetPipelineState( list,
				d3d.entityPsos[d->kind][cull][d->polygonOffset ? 1 : 0] );
			memcpy( matrices, d->mvp, sizeof( d->mvp ) );
			memcpy( matrices + 16, d->prevMvp, sizeof( d->prevMvp ) );
			ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants( list, 0, 32, matrices, 0 );
			base = D3D12R_SrcAddress( d->posSrc, &size );
			vb[0].BufferLocation = base + d->posOffset;
			vb[0].SizeInBytes    = (UINT)( size - d->posOffset );
			vb[0].StrideInBytes  = d->kind == HWR_MOTION_STREAM ? 16 : d->kind == HWR_MOTION_WORLD ? sizeof( worldVert_t )
				: d->kind == HWR_MOTION_BONES ? sizeof( hwr_skin_t ) : 8;
			if ( d->kind == HWR_MOTION_MODEL )
			{
				vb[1] = vb[2] = vb[3] = vb[0];
				vb[1].BufferLocation = base + d->olderOffset;
				vb[1].SizeInBytes    = (UINT)( size - d->olderOffset );
				vb[2].BufferLocation = base + d->thenOffset;
				vb[2].SizeInBytes    = (UINT)( size - d->thenOffset );
				vb[3].BufferLocation = base + d->thenOlderOffset;
				vb[3].SizeInBytes    = (UINT)( size - d->thenOlderOffset );
				vb[4].BufferLocation = s->vring.address + d->lerpsOffset;
				vb[4].SizeInBytes    = 16;
				vb[4].StrideInBytes  = 16;
			}
			else if ( d->kind == HWR_MOTION_BONES )
			{
				ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView( list, 2, s->vring.address + d->bonesOffset );
				ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView( list, 3, s->vring.address + d->thenBonesOffset );
			}
			ID3D12GraphicsCommandList_IASetVertexBuffers( list, 0, d->kind == HWR_MOTION_MODEL ? 5 : 1, vb );
			if ( d->indexSrc != indexSrc )
			{
				indexSrc = d->indexSrc;
				D3D12R_BindIndexes( list, s, indexSrc );
			}
			ID3D12GraphicsCommandList_DrawIndexedInstanced( list, (UINT)d->numIndexes, 1,
				(UINT)( d->indexOffset >> 2 ), 0, 0 );
		}
	}
	D3D12R_Barrier( list, s->motion, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12R_SHADER_READ );
	D3D12R_Barrier( list, d3d.depth, D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE );

	memset( &mvImage, 0, sizeof( mvImage ) );
	mvImage.image  = (uint64_t)(uintptr_t)s->motion;
	mvImage.format = D3D12R_MOTION_FORMAT;
	mvImage.state  = D3D12R_SHADER_READ;
	mvImage.width  = (unsigned)hwr.renderWidth;
	mvImage.height = (unsigned)hwr.renderHeight;
	depthImage = mvImage;
	depthImage.image  = (uint64_t)(uintptr_t)s->depthCopy;
	depthImage.format = d3d.depthSrvFormat;
	UPS_Submit( &mvImage, &depthImage );
}

/*
===============================================================================
init and shutdown
===============================================================================
*/

void D3D12R_SetInterface( struct retro_hw_render_interface_d3d12 *iface )
{
	d3d.di = iface;
}

qboolean D3D12R_HaveInterface( void )
{
	return d3d.di != NULL;
}

void D3D12R_SetCacheDir( const char *dir )
{
	Q_strncpyz( d3d.cacheDir, dir ? dir : "", sizeof( d3d.cacheDir ) );
}

static qboolean D3D12R_MakeHeap( D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, qboolean visible,
		ID3D12DescriptorHeap **heap )
{
	D3D12_DESCRIPTOR_HEAP_DESC desc;

	memset( &desc, 0, sizeof( desc ) );
	desc.Type           = type;
	desc.NumDescriptors = count;
	desc.Flags          = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
	return SUCCEEDED( ID3D12Device_CreateDescriptorHeap( d3d.device, &desc, &IID_ID3D12DescriptorHeap,
		(void **)heap ) );
}

static qboolean D3D12R_MakeDepth( void )
{
	/* typeless, so that a temporal upscaler's copy of it reads as a texture */
	static const DXGI_FORMAT formats[2]   = { DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D32_FLOAT };
	static const DXGI_FORMAT typeless[2]  = { DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R32_TYPELESS };
	static const DXGI_FORMAT srvFormat[2] = { DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_R32_FLOAT };
	D3D12_DEPTH_STENCIL_VIEW_DESC view;
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	D3D12_CLEAR_VALUE clear;
	int i;

	memset( &heap, 0, sizeof( heap ) );
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	for ( i = 0; i < 2; i++ )
	{
		memset( &desc, 0, sizeof( desc ) );
		desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width            = (UINT64)d3d.width;
		desc.Height           = (UINT)d3d.height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels        = 1;
		desc.Format           = typeless[i];
		desc.SampleDesc.Count = 1;
		desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
		memset( &clear, 0, sizeof( clear ) );
		clear.Format             = formats[i];
		clear.DepthStencil.Depth = 1.0f;
		if ( SUCCEEDED( ID3D12Device_CreateCommittedResource( d3d.device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
				D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, &IID_ID3D12Resource, (void **)&d3d.depth ) ) )
		{
			d3d.depthFormat    = formats[i];
			d3d.depthTypeless  = typeless[i];
			d3d.depthSrvFormat = srvFormat[i];
			memset( &view, 0, sizeof( view ) );
			view.Format        = formats[i];
			view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
			d3d.dsv = D3D12R_CpuStart( d3d.dsvHeap );
			ID3D12Device_CreateDepthStencilView( d3d.device, d3d.depth, &view, d3d.dsv );
			view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH |
				( i == 0 ? D3D12_DSV_FLAG_READ_ONLY_STENCIL : D3D12_DSV_FLAG_NONE );
			d3d.dsvReadOnly.ptr = d3d.dsv.ptr +
				ID3D12Device_GetDescriptorHandleIncrementSize( d3d.device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV );
			ID3D12Device_CreateDepthStencilView( d3d.device, d3d.depth, &view, d3d.dsvReadOnly );
			return qtrue;
		}
	}
	return qfalse;
}

static qboolean D3D12R_MakeRootSignature( void )
{
	D3D12_DESCRIPTOR_RANGE ranges[4];
	D3D12_ROOT_PARAMETER params[6];
	D3D12_ROOT_SIGNATURE_DESC desc;
	ID3DBlob *blob = NULL, *errors = NULL;
	d3d12r_serialize_root_signature_t serialize;
	HMODULE dll = GetModuleHandleA( "d3d12.dll" );
	HRESULT hr;

	serialize = dll ? (d3d12r_serialize_root_signature_t)(void *)GetProcAddress( dll, "D3D12SerializeRootSignature" ) : NULL;
	if ( !serialize )
		return qfalse;
	memset( ranges, 0, sizeof( ranges ) );
	ranges[0].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors     = 1;
	ranges[1].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
	ranges[1].NumDescriptors     = 1;
	/* and the lightmap's, where one is drawn with the texture */
	ranges[2] = ranges[0];
	ranges[3] = ranges[1];
	ranges[2].BaseShaderRegister = ranges[3].BaseShaderRegister = 1;
	memset( params, 0, sizeof( params ) );
	/* the view's matrix and texture coordinate scale */
	params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	params[0].Constants.Num32BitValues = sizeof( d3d12r_constants_t ) / 4;
	params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_VERTEX;
	params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	params[1].DescriptorTable.NumDescriptorRanges = 1;
	params[1].DescriptorTable.pDescriptorRanges   = &ranges[0];
	params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
	params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	params[2].DescriptorTable.NumDescriptorRanges = 1;
	params[2].DescriptorTable.pDescriptorRanges   = &ranges[1];
	params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
	params[3] = params[1];
	params[3].DescriptorTable.pDescriptorRanges = &ranges[2];
	params[4] = params[2];
	params[4].DescriptorTable.pDescriptorRanges = &ranges[3];
	/* the bones of a model that has them */
	params[5].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
	params[5].Descriptor.ShaderRegister = 1;
	params[5].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;
	memset( &desc, 0, sizeof( desc ) );
	desc.NumParameters = 6;
	desc.pParameters   = params;
	desc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	hr = serialize( &desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors );
	D3D12R_RELEASE( errors );
	if ( FAILED( hr ) )
		return qfalse;
	hr = ID3D12Device_CreateRootSignature( d3d.device, 0, ID3D10Blob_GetBufferPointer( blob ),
		ID3D10Blob_GetBufferSize( blob ), &IID_ID3D12RootSignature, (void **)&d3d.rootSignature );
	D3D12R_RELEASE( blob );
	return SUCCEEDED( hr );
}

/* The mip pass: two root constants (1 / the level's size), a table of the
 * source level's view and the target's, and a bilinear clamped sampler
 * kept in the root signature. */
static qboolean D3D12R_MakeMipPipeline( void )
{
	D3D12_DESCRIPTOR_RANGE ranges[2];
	D3D12_ROOT_PARAMETER params[2];
	D3D12_STATIC_SAMPLER_DESC sampler;
	D3D12_ROOT_SIGNATURE_DESC desc;
	D3D12_COMPUTE_PIPELINE_STATE_DESC pso;
	ID3DBlob *blob = NULL, *errors = NULL;
	d3d12r_serialize_root_signature_t serialize;
	HMODULE dll = GetModuleHandleA( "d3d12.dll" );
	HRESULT hr;

	serialize = dll ? (d3d12r_serialize_root_signature_t)(void *)GetProcAddress( dll, "D3D12SerializeRootSignature" ) : NULL;
	if ( !serialize )
		return qfalse;
	memset( ranges, 0, sizeof( ranges ) );
	ranges[0].RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors                    = 1;
	ranges[1].RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors                    = 1;
	ranges[1].OffsetInDescriptorsFromTableStart = 1;
	memset( params, 0, sizeof( params ) );
	params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	params[0].Constants.Num32BitValues = 2;
	params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;
	params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	params[1].DescriptorTable.NumDescriptorRanges = 2;
	params[1].DescriptorTable.pDescriptorRanges   = ranges;
	params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
	memset( &sampler, 0, sizeof( sampler ) );
	sampler.Filter           = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	sampler.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
	sampler.MaxLOD           = D3D12_FLOAT32_MAX;
	sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	memset( &desc, 0, sizeof( desc ) );
	desc.NumParameters     = 2;
	desc.pParameters       = params;
	desc.NumStaticSamplers = 1;
	desc.pStaticSamplers   = &sampler;
	hr = serialize( &desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors );
	D3D12R_RELEASE( errors );
	if ( FAILED( hr ) )
		return qfalse;
	hr = ID3D12Device_CreateRootSignature( d3d.device, 0, ID3D10Blob_GetBufferPointer( blob ),
		ID3D10Blob_GetBufferSize( blob ), &IID_ID3D12RootSignature, (void **)&d3d.mipRootSignature );
	D3D12R_RELEASE( blob );
	if ( FAILED( hr ) )
		return qfalse;
	memset( &pso, 0, sizeof( pso ) );
	pso.pRootSignature     = d3d.mipRootSignature;
	pso.CS.pShaderBytecode = d3d_dxil_cs_mip;
	pso.CS.BytecodeLength  = sizeof( d3d_dxil_cs_mip );
	hr = ID3D12Device_CreateComputePipelineState( d3d.device, &pso, &IID_ID3D12PipelineState, (void **)&d3d.mipPso );
	if ( FAILED( hr ) )
	{
		D3D12R_Fail( "CreateComputePipelineState", hr );
		return qfalse;
	}
	return qtrue;
}

static qboolean D3D12R_MakeSamplers( void )
{
	D3D12R_WriteSamplers( 0, 0.0f );
	return qtrue;
}

/* A table of the samplers, with a level of detail bias */
static void D3D12R_WriteSamplers( int table, float bias )
{
	static const struct { D3D12_FILTER filter; qboolean mips; } modes[HWR_FILTERS] = {
		{ D3D12_FILTER_MIN_MAG_MIP_POINT,        qfalse },
		{ D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, qfalse },
		{ D3D12_FILTER_MIN_MAG_MIP_POINT,        qtrue  },
		{ D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, qtrue  },
		{ D3D12_FILTER_MIN_MAG_POINT_MIP_LINEAR, qtrue  },
		{ D3D12_FILTER_MIN_MAG_MIP_LINEAR,       qtrue  },
		{ D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, qfalse }
	};
	D3D12_CPU_DESCRIPTOR_HANDLE where = D3D12R_CpuStart( d3d.samplerHeap );
	D3D12_SAMPLER_DESC desc;
	int i, clamp;

	for ( clamp = 0; clamp < 2; clamp++ )
		for ( i = 0; i < HWR_FILTERS; i++ )
		{
			D3D12_TEXTURE_ADDRESS_MODE mode = clamp ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
			D3D12_CPU_DESCRIPTOR_HANDLE h;

			memset( &desc, 0, sizeof( desc ) );
			desc.Filter         = modes[i].filter;
			desc.AddressU       = mode;
			desc.AddressV       = mode;
			desc.AddressW       = mode;
			desc.MaxAnisotropy  = 1;
			desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
			desc.MaxLOD         = modes[i].mips ? D3D12_FLOAT32_MAX : 0.25f;
			desc.MipLODBias     = modes[i].mips ? bias : 0.0f;
			h.ptr = where.ptr + (SIZE_T)( table * HWR_SAMPLERS + clamp * HWR_FILTERS + i ) * d3d.samplerStep;
			ID3D12Device_CreateSampler( d3d.device, &desc, h );
		}
	d3d.tableBias[table] = bias;
}

static void D3D12R_Destroy( void )
{
	unsigned i;

	if ( !d3d.device )
		return;
	if ( d3d.recording )
		D3D12R_DiscardFrame();
	if ( d3d.fence )
	{
		D3D12R_FlushUploads();
		D3D12R_WaitIdle();
	}
	D3D12R_DestroySlots();
	D3D12R_DestroyMotion();
	if ( d3d.fence )
		D3D12R_RunDeferred( qtrue );
	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
		D3D12R_RELEASE( d3d.images[i].texture );
	for ( i = 0; i < D3D12R_PIPELINE_TABLE; i++ )
		D3D12R_RELEASE( d3d.pipelines[i].pso );
	D3D12R_RELEASE( d3d.library );
	free( d3d12r_libraryBlob );
	d3d12r_libraryBlob = NULL;
	D3D12R_RELEASE( d3d.worldVbo );
	D3D12R_RELEASE( d3d.modelVbo );
	D3D12R_RELEASE( d3d.staging );
	D3D12R_RELEASE( d3d.uploadList );
	D3D12R_RELEASE( d3d.uploadAllocator );
	D3D12R_RELEASE( d3d.rootSignature );
	D3D12R_RELEASE( d3d.mipPso );
	D3D12R_RELEASE( d3d.mipRootSignature );
	D3D12R_RELEASE( d3d.depth );
	D3D12R_RELEASE( d3d.rtvHeap );
	D3D12R_RELEASE( d3d.dsvHeap );
	D3D12R_RELEASE( d3d.srvHeap );
	D3D12R_RELEASE( d3d.samplerHeap );
	D3D12R_RELEASE( d3d.fence );
	if ( d3d.fenceEvent )
		CloseHandle( d3d.fenceEvent );
	{
		struct retro_hw_render_interface_d3d12 *di = d3d.di;
		char cacheDir[MAX_OSPATH];

		Q_strncpyz( cacheDir, d3d.cacheDir, sizeof( cacheDir ) );
		memset( &d3d, 0, sizeof( d3d ) );
		d3d.di = di;
		Q_strncpyz( d3d.cacheDir, cacheDir, sizeof( d3d.cacheDir ) );
	}
}

static void D3D12R_Shutdown( void )
{
	D3D12R_Destroy();
}

static const hwr_backend_t d3d12r_backend = {
	"Direct3D 12",
	D3D12R_BeginFrame,
	D3D12R_Present,
	D3D12R_DiscardFrame,
	D3D12R_Draw,
	D3D12R_Clear,
	D3D12R_UploadImage,
	D3D12R_UpdateImage,
	D3D12R_DestroyImages,
	D3D12R_CreateWorldVbo,
	D3D12R_DestroyWorldVbo,
	D3D12R_HaveWorldVbo,
	D3D12R_CreateModelVbo,
	D3D12R_WriteModelVbo,
	D3D12R_DestroyModelVbo,
	D3D12R_Precreate,
	D3D12R_SavePipelineCache,
	D3D12R_Shutdown,
	NULL,
	D3D12R_UpscalerReady,
	d3d12r_clipCorrection,
	-1.0f,
	qtrue
};

const hwr_backend_t *D3D12R_Init( int width, int height )
{
	D3D12_RANGE none = { 0, 0 };
	void *mapped = NULL;
	HRESULT hr;

	if ( d3d.device )
		return &d3d12r_backend;
	if ( !d3d.di || !d3d.di->device || !d3d.di->queue )
	{
		Com_RefPrintf( PRINT_WARNING, "Direct3D 12: the frontend gave no D3D12 interface\n" );
		return NULL;
	}
	d3d.device = d3d.di->device;
	d3d.queue  = d3d.di->queue;
	d3d.v2     = d3d.di->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
	d3d.width  = width;
	d3d.height = height;

	hr = ID3D12Device_CreateFence( d3d.device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d3d.fence );
	d3d.fenceEvent = CreateEventA( NULL, FALSE, FALSE, NULL );
	if ( FAILED( hr ) || !d3d.fenceEvent ||
		/* the slots' pictures, then their motion vectors */
		!D3D12R_MakeHeap( D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D3D12R_MAX_SLOTS * 2, qfalse, &d3d.rtvHeap ) ||
		/* the depth, and the same read-only for the motion vector pass */
		!D3D12R_MakeHeap( D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 2, qfalse, &d3d.dsvHeap ) ||
		!D3D12R_MakeHeap( D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D3D12R_SRV_COUNT, qtrue, &d3d.srvHeap ) ||
		!D3D12R_MakeHeap( D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, HWR_SAMPLERS * D3D12R_SAMPLER_TABLES, qtrue,
			&d3d.samplerHeap ) )
		goto fail;
	d3d.rtvStep     = ID3D12Device_GetDescriptorHandleIncrementSize( d3d.device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV );
	d3d.srvStep     = ID3D12Device_GetDescriptorHandleIncrementSize( d3d.device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV );
	d3d.samplerStep = ID3D12Device_GetDescriptorHandleIncrementSize( d3d.device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER );
	d3d.srvCpu      = D3D12R_CpuStart( d3d.srvHeap );
	d3d.srvGpu      = D3D12R_GpuStart( d3d.srvHeap );
	d3d.samplerGpu  = D3D12R_GpuStart( d3d.samplerHeap );
	D3D12R_ResetSrvFree();

	if ( !D3D12R_MakeDepth() || !D3D12R_MakeRootSignature() || !D3D12R_MakeSamplers() ||
		!D3D12R_MakeMipPipeline() )
		goto fail;
	d3d.staging = D3D12R_MakeBuffer( D3D12R_STAGING_SIZE, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, qfalse );
	if ( !d3d.staging || FAILED( ID3D12Resource_Map( d3d.staging, 0, &none, &mapped ) ) )
		goto fail;
	d3d.stagingMapped = (byte *)mapped;
	if ( FAILED( ID3D12Device_CreateCommandAllocator( d3d.device, D3D12_COMMAND_LIST_TYPE_DIRECT,
			&IID_ID3D12CommandAllocator, (void **)&d3d.uploadAllocator ) ) ||
		FAILED( ID3D12Device_CreateCommandList( d3d.device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d3d.uploadAllocator,
			NULL, &IID_ID3D12GraphicsCommandList, (void **)&d3d.uploadList ) ) )
		goto fail;
	ID3D12GraphicsCommandList_Close( d3d.uploadList );
	D3D12R_LoadPipelineLibrary();
	d3d12r_offsetFactor = hwr.offsetFactor;
	d3d12r_offsetUnits  = hwr.offsetUnits;

	Q_strncpyz( glConfig.renderer_string, "Direct3D 12", MAX_STRING_CHARS );
	Com_sprintf( glConfig.version_string, MAX_STRING_CHARS, "interface %u",
		d3d.di->interface_version );
	Q_strncpyz( glConfig.vendor_string, "Direct3D", MAX_STRING_CHARS );
	glConfig.maxTextureSize = 4096;
	Com_RefPrintf( PRINT_ALL, "Direct3D 12 renderer, interface version %u\n", d3d.di->interface_version );
	return &d3d12r_backend;

fail:
	Com_RefPrintf( PRINT_WARNING, "Direct3D 12: creating the renderer's objects failed\n" );
	D3D12R_Destroy();
	return NULL;
}

void D3D12R_ContextDestroyed( void )
{
	if ( d3d.device )
	{
		HWR_Lost();
		D3D12R_Destroy();
	}
	d3d.di = NULL;
}

#endif /* HAVE_D3D12 */
