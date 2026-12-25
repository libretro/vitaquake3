/*
===========================================================================
deko3d backend of renderergl1 (Nintendo Switch, and drako3d on the Switch 2).
See tr_hwr.h.

The frontend owns the device; the core draws on a queue of its own. Per
frontend sync index (a "slot") there is a colour image, a command buffer
and its memory, and two rings - vertexes and indexes - in CPU-cached memory
the GPU reads straight from, flushed from the CPU's cache once a frame as
it is submitted. The frame is handed over with set_image and the slot's
fence: nothing is copied and nothing waits.

deko3d has no pipeline objects: state is bound as it changes, so nothing
is ever compiled mid-game. GL's alpha test is the hardware's own. Image
and sampler descriptors are in memory the GPU reads, every image's at its
texnum, so a draw names its texture by a handle. Mip chains are made on the
GPU by blits, as glGenerateMipmap makes them.

The frontend's device has depth 0..1, clip space's y up and the origin upper
left (libretro_deko3d.h): a frame's top row is its first, and the viewport and
the scissor, GL's, are counted from the other side.

The library is the frontend's, as the device is. Its functions are referred
to weakly: a frontend without it has the core all the same (DKR_HaveLibrary).

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_DEKO3D

#include <libretro.h>
#include <libretro_deko3d.h>

/* the same shaders for either console's GPU */
#ifdef __SWITCH2__
#include "tr_dk_dksh2.h"
#else
#include "tr_dk_dksh.h"
#endif

/* Every function of the library's that is called here */
#define DKR_LIBRARY( F ) \
	F(dkCmdBufAddMemory) F(dkCmdBufBarrier) F(dkCmdBufBindBlendStates) F(dkCmdBufBindColorState) \
	F(dkCmdBufBindColorWriteState) F(dkCmdBufBindDepthStencilState) F(dkCmdBufBindIdxBuffer) \
	F(dkCmdBufBindImageDescriptorSet) F(dkCmdBufBindMultisampleState) F(dkCmdBufBindRasterizerState) \
	F(dkCmdBufBindRenderTargets) F(dkCmdBufBindSamplerDescriptorSet) F(dkCmdBufBindShaders) \
	F(dkCmdBufBindTextures) F(dkCmdBufBindUniformBuffers) F(dkCmdBufBindVtxAttribState) \
	F(dkCmdBufBindVtxBufferState) F(dkCmdBufBindVtxBuffers) F(dkCmdBufBlitImage) F(dkCmdBufClear) \
	F(dkCmdBufClearColor) F(dkCmdBufClearDepthStencil) F(dkCmdBufCopyBufferToImage) F(dkCmdBufCreate) \
	F(dkCmdBufDestroy) F(dkCmdBufDrawIndexed) F(dkCmdBufFinishList) F(dkCmdBufPushConstants) \
	F(dkCmdBufPushData) F(dkCmdBufSetAlphaRef) F(dkCmdBufSetDepthBias) F(dkCmdBufSetScissors) F(dkCmdBufSetViewports) \
	F(dkFenceWait) F(dkImageDescriptorInitialize) F(dkImageInitialize) F(dkImageLayoutGetAlignment) \
	F(dkImageLayoutGetSize) F(dkImageLayoutInitialize) F(dkMemBlockCreate) F(dkMemBlockDestroy) \
	F(dkMemBlockFlushCpuCache) F(dkMemBlockGetCpuAddr) F(dkMemBlockGetGpuAddr) F(dkQueueCreate) \
	F(dkQueueDestroy) F(dkQueueFlush) F(dkQueueSignalFence) F(dkQueueSubmitCommands) F(dkQueueWaitIdle) \
	F(dkSamplerDescriptorInitialize) F(dkShaderInitialize) F(dkShaderIsValid)

#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindIdxBuffer
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindMultisampleState
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufBlitImage
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufCopyBufferToImage
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufDrawIndexed
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufPushConstants
#pragma weak dkCmdBufPushData
#pragma weak dkCmdBufSetAlphaRef
#pragma weak dkCmdBufSetDepthBias
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufSetViewports
#pragma weak dkFenceWait
#pragma weak dkImageDescriptorInitialize
#pragma weak dkImageInitialize
#pragma weak dkImageLayoutGetAlignment
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutInitialize
#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockFlushCpuCache
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueFlush
#pragma weak dkQueueSignalFence
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueWaitIdle
#pragma weak dkSamplerDescriptorInitialize
#pragma weak dkShaderInitialize
#pragma weak dkShaderIsValid

#define DKR_MAX_SLOTS          8
#define DKR_RING_SIZE          ( 16u << 20 )
#define DKR_INDEX_RING_SIZE    ( 4u << 20 )
#define DKR_CMD_SIZE           ( 1u << 20 )
#define DKR_CMD_CHUNKS         16
#define DKR_STAGING_SIZE       ( 16u << 20 )
/* (one more than a frontend has frames on their way, which is three at most) */
#define DKR_UPLOADS            4
#define DKR_IMAGE_BLOCK_SIZE   ( 32u << 20 )
#define DKR_MAX_IMAGE_BLOCKS   32
#define DKR_MAX_DEFERRED       64
#define DKR_MAX_FILLED         512
#define DKR_IMAGE_DESCRIPTORS  ( HWR_MAX_IMAGES + DKR_MAX_DEFERRED )

#define DKR_ALIGN( x, a )      ( ( (x) + (a) - 1 ) & ~(uint32_t)( (a) - 1 ) )

typedef struct
{
	DkMemBlock      block;
	DkGpuAddr       address;
	hwr_ring_t      r;
} dkr_ring_t;

/* A command buffer and its memory: a chunk, and more when a frame has more to
 * say. deko3d ends the process when it is given none. */
typedef struct
{
	DkCmdBuf        cmd;
	DkMemBlock      memory[DKR_CMD_CHUNKS];
	unsigned        used;
} dkr_commands_t;

typedef struct
{
	DkMemBlock      colorMemory;
	DkImage         color;
	dkr_commands_t  commands;
	DkCmdBuf        cmd;            /* commands' */
	DkFence         fence;
	qboolean        fenceValid;
	dkr_ring_t      vring;
	dkr_ring_t      iring;
} dkr_slot_t;

/* Where an image is in one of the blocks */
typedef struct
{
	DkMemBlock      block;
	unsigned        at, size;
} dkr_room_t;

typedef struct
{
	DkImage         image;
	qboolean        valid;
	int             width, height;
	int             levels;
	int             components;
	qboolean        mipmap;
	qboolean        filled;         /* one of dk.filled */
	dkr_room_t      room;
} dkr_image_t;

typedef struct
{
	DkMemBlock      block;
	hwr_heap_t      heap;
} dkr_image_block_t;

/* What is uploaded between two frames: commands, and the part of the staging
 * ring that they copy from */
typedef struct
{
	dkr_commands_t  commands;
	uint64_t        from;
	DkFence         fence;
	qboolean        fenceValid;     /* the GPU may not be done with it */
} dkr_upload_t;

typedef struct
{
	unsigned        frame;
	dkr_room_t      room;
} dkr_deferred_t;

/* dk.shaders: vertex shaders but for the second and the sixth */
#define DKR_SHADERS 10

typedef struct
{
	float mvp[16];
	float tcScale[4];
	float tcPlane[4];
	float fogEye[4];
	float model[HWR_MODEL_VECTORS][4];
} dkr_constants_t;

static struct
{
	const struct retro_hw_render_interface_deko3d *di;
	DkDevice                  device;
	DkQueue                   queue;

	int                       width, height;
	dkr_slot_t                slots[DKR_MAX_SLOTS];
	uint32_t                  slotMask;
	dkr_slot_t               *slot;
	qboolean                  recording;
	unsigned                  frameCount;

	DkMemBlock                depthMemory;
	DkImage                   depth;

	DkMemBlock                codeMemory;
	/* vertex, fragment; the light's and the fog's vertex shaders; the texture
	 * with its lightmap's two */
	DkShader                  shaders[DKR_SHADERS];
	DkMemBlock                dataMemory;      /* constants, descriptors */
	DkGpuAddr                 uboAddress;
	DkGpuAddr                 bonesAddress;
	unsigned                  boundBones;      /* hwr.bonesSerial, or 0 */
	int                       boundIndexSrc;   /* HWR_SRC_* */
	DkGpuAddr                 imageDescriptorAddress;
	DkSamplerDescriptor      *samplerDescriptors;
	DkGpuAddr                 samplerDescriptorAddress;

	dkr_image_t               images[HWR_MAX_IMAGES];
	dkr_image_block_t         imageBlocks[DKR_MAX_IMAGE_BLOCKS];
	unsigned                  numImageBlocks;
	dkr_deferred_t            deferred[DKR_MAX_DEFERRED];
	unsigned                  numDeferred;

	/* uploads: staging memory, copied from by the frame that follows */
	DkMemBlock                stagingMemory;
	byte                     *staging;
	uint64_t                  stagingHead;     /* bytes given out, ever */
	dkr_upload_t              uploads[DKR_UPLOADS];
	unsigned                  uploadIndex;     /* the open one, or the next */
	DkCmdBuf                  uploadCmd;       /* the open one's */
	qboolean                  uploadOpen;
	/* copied into by the open upload commands: a barrier is still to come, and
	 * the levels below the first */
	dkr_image_t              *filled[DKR_MAX_FILLED];
	unsigned                  numFilled;
	qboolean                  descriptorsChanged;   /* by the open one */

	DkMemBlock                worldVbo;
	uint32_t                  worldVboSize;
	DkMemBlock                modelVbo;
	uint32_t                  modelVboSize;

	/* what the command buffer has bound */
	DkResHandle               boundTexture;
	DkResHandle               boundLightmap;
	uint32_t                  boundKey;
	qboolean                  boundKeyValid;
	DkBufExtents              boundBuffers[3];
	uint32_t                  boundStrides[3];
} dk;

/* Pictures that the frontend may still be reading as they are let go of, on a
 * queue of its own: they go once it has been handed enough others, or with the
 * context. Outlives dk, for a renderer that starts again on the same device. */
static struct
{
	DkMemBlock      memory;
	unsigned        frames;
} dkr_leaving[DKR_MAX_SLOTS * 4];

/* Every block, and the storage it is on, from malloc(): deko3d ends the
 * process where it can't allocate any itself. Outlives dk with those. */
typedef struct dkr_memory_s
{
	struct dkr_memory_s *next;
	DkMemBlock      block;
	void            *storage;
} dkr_memory_t;

static dkr_memory_t *dkr_memory;

/*
===============================================================================
memory
===============================================================================
*/

static DkMemBlock DKR_MakeBlock( uint32_t size, uint32_t flags )
{
	const size_t page = DK_MEMBLOCK_ALIGNMENT;
	dkr_memory_t *m = (dkr_memory_t *)malloc( sizeof( *m ) );
	DkMemBlockMaker maker;

	if ( !m )
		return NULL;
	size = DKR_ALIGN( size, DK_MEMBLOCK_ALIGNMENT );
	m->storage = malloc( (size_t)size + page - 1 );
	if ( !m->storage )
	{
		free( m );
		return NULL;
	}
	dkMemBlockMakerDefaults( &maker, dk.device, size );
	maker.flags   = flags;
	maker.storage = (void *)( ( (size_t)m->storage + page - 1 ) & ~( page - 1 ) );
	m->block = dkMemBlockCreate( &maker );
	if ( !m->block )
	{
		free( m->storage );
		free( m );
		return NULL;
	}
	m->next = dkr_memory;
	dkr_memory = m;
	return m->block;
}

static void DKR_FreeBlock( DkMemBlock block )
{
	dkr_memory_t **at = &dkr_memory, *m;

	while ( *at && (*at)->block != block )
		at = &(*at)->next;
	m = *at;
	if ( !block || !m )
		return;
	*at = m->next;
	dkMemBlockDestroy( block );
	free( m->storage );
	free( m );
}

/* deko3d's call for more command memory */
static void DKR_AddCommandMemory( void *user, DkCmdBuf cmd, size_t least )
{
	dkr_commands_t *c = (dkr_commands_t *)user;

	(void)least;
	if ( c->used == DKR_CMD_CHUNKS )
		return;
	if ( !c->memory[c->used] )
		c->memory[c->used] = DKR_MakeBlock( DKR_CMD_SIZE, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached );
	if ( c->memory[c->used] )
		dkCmdBufAddMemory( cmd, c->memory[c->used++], 0, DKR_CMD_SIZE );
}

static DkCmdBuf DKR_MakeCommands( dkr_commands_t *c )
{
	DkCmdBufMaker maker;

	dkCmdBufMakerDefaults( &maker, dk.device );
	maker.userData = c;
	maker.cbAddMem = DKR_AddCommandMemory;
	c->memory[0] = DKR_MakeBlock( DKR_CMD_SIZE, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached );
	if ( c->memory[0] )
		c->cmd = dkCmdBufCreate( &maker );
	return c->cmd;
}

/* Over from the start: the GPU has run what was recorded last */
static void DKR_RestartCommands( dkr_commands_t *c )
{
	dkCmdBufClear( c->cmd );
	dkCmdBufAddMemory( c->cmd, c->memory[0], 0, DKR_CMD_SIZE );
	c->used = 1;
}

static void DKR_FreeCommands( dkr_commands_t *c )
{
	unsigned i;

	if ( c->cmd )
		dkCmdBufDestroy( c->cmd );
	for ( i = 0; i < DKR_CMD_CHUNKS; i++ )
		if ( c->memory[i] )
			DKR_FreeBlock( c->memory[i] );
	memset( c, 0, sizeof( *c ) );
}

/* A picture the frontend was handed goes, when it is safe to */
static void DKR_Leave( DkMemBlock memory )
{
	unsigned i, oldest = 0;

	for ( i = 0; i < ARRAY_LEN( dkr_leaving ); i++ )
	{
		if ( !dkr_leaving[i].memory )
		{
			oldest = i;
			break;
		}
		if ( dkr_leaving[i].frames < dkr_leaving[oldest].frames )
			oldest = i;
	}
	if ( dkr_leaving[oldest].memory )
		DKR_FreeBlock( dkr_leaving[oldest].memory );
	dkr_leaving[oldest].memory = memory;
	dkr_leaving[oldest].frames = DKR_MAX_SLOTS + 1;
}

/* With each picture handed over; with the context, all */
static void DKR_RunLeaving( qboolean all )
{
	unsigned i;

	for ( i = 0; i < ARRAY_LEN( dkr_leaving ); i++ )
		if ( dkr_leaving[i].memory && ( all || !--dkr_leaving[i].frames ) )
		{
			DKR_FreeBlock( dkr_leaving[i].memory );
			dkr_leaving[i].memory = NULL;
		}
}

/* Room for an image in one of the big image blocks */
static qboolean DKR_ImageAlloc( uint32_t size, uint32_t align, dkr_room_t *room )
{
	unsigned i;

	for ( i = 0; i < dk.numImageBlocks; i++ )
	{
		dkr_image_block_t *b = &dk.imageBlocks[i];

		if ( HWR_HeapTake( &b->heap, size, align, &room->at ) )
		{
			room->block = b->block;
			room->size  = size;
			return qtrue;
		}
	}
	if ( dk.numImageBlocks == DKR_MAX_IMAGE_BLOCKS || size > DKR_IMAGE_BLOCK_SIZE )
		return qfalse;
	dk.imageBlocks[i].block = DKR_MakeBlock( DKR_IMAGE_BLOCK_SIZE, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image );
	if ( !dk.imageBlocks[i].block )
		return qfalse;
	dk.numImageBlocks++;
	HWR_HeapInit( &dk.imageBlocks[i].heap, DKR_IMAGE_BLOCK_SIZE );
	room->block = dk.imageBlocks[i].block;
	room->size  = size;
	return HWR_HeapTake( &dk.imageBlocks[i].heap, size, align, &room->at );
}

static void DKR_ImageFree( const dkr_room_t *room )
{
	unsigned i;

	for ( i = 0; i < dk.numImageBlocks; i++ )
		if ( dk.imageBlocks[i].block == room->block )
		{
			HWR_HeapGive( &dk.imageBlocks[i].heap, room->at, room->size );
			return;
		}
}

/*
===============================================================================
uploads
===============================================================================
*/

/* The GPU is done with a batch's staging memory and commands. Only a level's
 * load comes to wait: in play there are more batches than frames on their way. */
static void DKR_WaitUploads( dkr_upload_t *u )
{
	if ( u->fenceValid && dkFenceWait( &u->fence, 0 ) != DkResult_Success )
	{
		/* (one the queue was not flushed of never comes) */
		dkQueueFlush( dk.queue );
		dkFenceWait( &u->fence, -1 );
	}
	u->fenceValid = qfalse;
}

static void DKR_UploadBegin( void )
{
	dkr_upload_t *u = &dk.uploads[dk.uploadIndex];

	if ( dk.uploadOpen )
		return;
	DKR_WaitUploads( u );
	DKR_RestartCommands( &u->commands );
	dk.uploadCmd = u->commands.cmd;
	/* after what the frames before it read */
	dkCmdBufBarrier( dk.uploadCmd, DkBarrier_Full, 0 );
	u->from       = dk.stagingHead;
	dk.uploadOpen = qtrue;
}

static uint32_t DKR_LevelSize( int size, int level )
{
	return size >> level ? (uint32_t)( size >> level ) : 1;
}

/* The levels below the first of the images copied into, each blitted from the
 * one above. A level of all of them at a time: a barrier that lets one be read
 * is then one for them all, where one for each level of each image had the GPU
 * empty itself hundreds of times over a level's load (and deko3d keep a kilobyte
 * for good for every 30 or so barriers in a list). */
static void DKR_FinishImages( void )
{
	unsigned i;
	int level, levels = 1;

	if ( !dk.numFilled && !dk.descriptorsChanged )
		return;
	for ( i = 0; i < dk.numFilled; i++ )
		if ( dk.filled[i]->levels > levels )
			levels = dk.filled[i]->levels;
	for ( level = 1; level < levels; level++ )
	{
		dkCmdBufBarrier( dk.uploadCmd, DkBarrier_Full, DkInvalidateFlags_Image );
		for ( i = 0; i < dk.numFilled; i++ )
		{
			dkr_image_t *img = dk.filled[i];
			DkImageView from, to;
			DkImageRect fromRect, toRect;

			if ( level >= img->levels )
				continue;
			dkImageViewDefaults( &from, &img->image );
			from.mipLevelOffset = (uint8_t)( level - 1 );
			from.mipLevelCount  = 1;
			dkImageViewDefaults( &to, &img->image );
			to.mipLevelOffset = (uint8_t)level;
			to.mipLevelCount  = 1;
			memset( &fromRect, 0, sizeof( fromRect ) );
			fromRect.width  = DKR_LevelSize( img->width, level - 1 );
			fromRect.height = DKR_LevelSize( img->height, level - 1 );
			fromRect.depth  = 1;
			memset( &toRect, 0, sizeof( toRect ) );
			toRect.width  = DKR_LevelSize( img->width, level );
			toRect.height = DKR_LevelSize( img->height, level );
			toRect.depth  = 1;
			dkCmdBufBlitImage( dk.uploadCmd, &from, &fromRect, &to, &toRect, DkBlitFlag_FilterLinear, 0 );
		}
	}
	dkCmdBufBarrier( dk.uploadCmd, DkBarrier_Full, DkInvalidateFlags_Image
		| ( dk.descriptorsChanged ? DkInvalidateFlags_Descriptors : 0 ) );
	dk.descriptorsChanged = qfalse;
	for ( i = 0; i < dk.numFilled; i++ )
		dk.filled[i]->filled = qfalse;
	dk.numFilled = 0;
}

/* Hands the uploads to the queue, ahead of anything submitted after. */
static void DKR_FlushUploads( void )
{
	if ( !dk.uploadOpen )
		return;
	DKR_FinishImages();
	dkQueueSubmitCommands( dk.queue, dkCmdBufFinishList( dk.uploadCmd ) );
	dkQueueSignalFence( dk.queue, &dk.uploads[dk.uploadIndex].fence, true );
	dk.uploads[dk.uploadIndex].fenceValid = qtrue;
	dk.uploadIndex = ( dk.uploadIndex + 1 ) % DKR_UPLOADS;
	dk.uploadOpen  = qfalse;
}

/* Where the staging memory still in use begins: that of the oldest batch the
 * GPU may be reading */
static dkr_upload_t *DKR_OldestUpload( void )
{
	unsigned i;

	for ( i = dk.uploadOpen ? 1 : 0; i < DKR_UPLOADS; i++ )
	{
		dkr_upload_t *u = &dk.uploads[( dk.uploadIndex + i ) % DKR_UPLOADS];

		if ( u->fenceValid )
			return u;
	}
	return NULL;
}

/* Out of a ring: what the frames before this one upload stays where it is, and
 * nobody waits for it until the ring has gone round */
static byte *DKR_StagingAlloc( uint32_t size, DkGpuAddr *address )
{
	uint64_t at;

	if ( size > DKR_STAGING_SIZE )
		return NULL;
	for ( ;; )
	{
		dkr_upload_t *oldest = DKR_OldestUpload();
		uint64_t tail = oldest ? oldest->from : dk.uploadOpen ? dk.uploads[dk.uploadIndex].from : dk.stagingHead;

		at = ( dk.stagingHead + 255 ) & ~(uint64_t)255;
		if ( at % DKR_STAGING_SIZE + size > DKR_STAGING_SIZE )
			at += DKR_STAGING_SIZE - at % DKR_STAGING_SIZE;
		if ( at + size - tail <= DKR_STAGING_SIZE )
			break;
		if ( oldest )
			DKR_WaitUploads( oldest );
		else if ( dk.uploadOpen )
			DKR_FlushUploads();
		else
			dk.stagingHead = 0;     /* nobody has any of it */
	}
	DKR_UploadBegin();
	dk.stagingHead = at + size;
	at %= DKR_STAGING_SIZE;
	*address = dkMemBlockGetGpuAddr( dk.stagingMemory ) + at;
	return dk.staging + at;
}

/*
===============================================================================
images
===============================================================================
*/

static void DKR_Defer( const dkr_room_t *room )
{
	dkr_deferred_t *d;

	if ( dk.numDeferred == DKR_MAX_DEFERRED )
	{
		/* never at the rates images are remade; better a stall than a leak */
		DKR_FlushUploads();
		dkQueueWaitIdle( dk.queue );
		while ( dk.numDeferred )
			DKR_ImageFree( &dk.deferred[--dk.numDeferred].room );
	}
	d = &dk.deferred[dk.numDeferred++];
	d->frame = dk.frameCount + DKR_MAX_SLOTS + 1;
	d->room  = *room;
}

static void DKR_RunDeferred( void )
{
	unsigned i = 0;

	while ( i < dk.numDeferred )
	{
		if ( (int)( dk.frameCount - dk.deferred[i].frame ) < 0 )
		{
			i++;
			continue;
		}
		DKR_ImageFree( &dk.deferred[i].room );
		dk.deferred[i] = dk.deferred[--dk.numDeferred];
	}
}

/* Written by the GPU, in its turn: a frame on its way may still draw with the
 * one that is there */
static void DKR_WriteDescriptor( int texnum )
{
	dkr_image_t *img = &dk.images[texnum];
	DkImageView view;
	DkImageDescriptor descriptor;

	dkImageViewDefaults( &view, &img->image );
	/* GL_RGB reads alpha as 1, GL_LUMINANCE also spreads red */
	if ( img->components == 1 )
		view.swizzle[1] = view.swizzle[2] = DkImageSwizzle_Red;
	if ( img->components != 4 )
		view.swizzle[3] = DkImageSwizzle_One;
	dkImageDescriptorInitialize( &descriptor, &view, false, false );
	DKR_UploadBegin();
	dkCmdBufPushData( dk.uploadCmd, dk.imageDescriptorAddress + (uint32_t)texnum * sizeof( descriptor ),
		&descriptor, sizeof( descriptor ) );
	dk.descriptorsChanged = qtrue;
}

static void DKR_FillImage( dkr_image_t *img, const byte *rgba )
{
	DkImageView view;
	DkImageRect rect;
	DkCopyBuf src;
	DkGpuAddr address;
	byte *dst;
	uint32_t size = (uint32_t)img->width * img->height * 4;

	/* again before what is in it was made whole */
	if ( img->filled )
		DKR_FinishImages();
	if ( dk.numFilled == DKR_MAX_FILLED )
		DKR_FlushUploads();
	dst = DKR_StagingAlloc( size, &address );
	if ( !dst )
		return;
	memcpy( dst, rgba, size );
	dkImageViewDefaults( &view, &img->image );
	view.mipLevelOffset = 0;
	view.mipLevelCount  = 1;
	src.addr        = address;
	src.rowLength   = 0;
	src.imageHeight = 0;
	memset( &rect, 0, sizeof( rect ) );
	rect.width  = (uint32_t)img->width;
	rect.height = (uint32_t)img->height;
	rect.depth  = 1;
	dkCmdBufCopyBufferToImage( dk.uploadCmd, &src, &view, &rect, 0 );
	dk.filled[dk.numFilled++] = img;
	img->filled = qtrue;
}

static qboolean DKR_MakeImage( dkr_image_t *img )
{
	DkImageLayoutMaker maker;
	DkImageLayout layout;
	uint32_t size, align;

	dkImageLayoutMakerDefaults( &maker, dk.device );
	maker.flags         = DkImageFlags_Usage2DEngine;
	maker.format        = DkImageFormat_RGBA8_Unorm;
	maker.dimensions[0] = (uint32_t)img->width;
	maker.dimensions[1] = (uint32_t)img->height;
	maker.mipLevels     = (uint32_t)img->levels;
	dkImageLayoutInitialize( &layout, &maker );
	size  = (uint32_t)dkImageLayoutGetSize( &layout );
	align = dkImageLayoutGetAlignment( &layout );
	if ( !DKR_ImageAlloc( size, align, &img->room ) )
	{
		ri.Printf( PRINT_WARNING, "deko3d: out of image memory\n" );
		return qfalse;
	}
	dkImageInitialize( &img->image, &layout, img->room.block, img->room.at );
	img->valid = qtrue;
	return qtrue;
}

static void DKR_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	dkr_image_t *img = &dk.images[texnum];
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
	if ( img->valid && img->width == width && img->height == height && img->levels == levels &&
		img->components == components )
	{
		DKR_FillImage( img, rgba );
		return;
	}
	if ( img->valid )
	{
		if ( img->filled )
			DKR_FinishImages();
		DKR_Defer( &img->room );
	}
	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	if ( !DKR_MakeImage( img ) )
	{
		memset( img, 0, sizeof( *img ) );
		return;
	}
	DKR_WriteDescriptor( texnum );
	DKR_FillImage( img, rgba );
}

static void DKR_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	dkr_image_t *img = &dk.images[texnum];

	if ( !img->valid || img->width != width || img->height != height )
	{
		DKR_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	DKR_FillImage( img, rgba );
}

/* With the queue idle */
static void DKR_FreeImages( const byte *keep )
{
	unsigned i;

	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
	{
		if ( !dk.images[i].valid || ( keep && keep[i] ) )
			continue;
		DKR_ImageFree( &dk.images[i].room );
		memset( &dk.images[i], 0, sizeof( dk.images[i] ) );
	}
	while ( dk.numDeferred )
		DKR_ImageFree( &dk.deferred[--dk.numDeferred].room );
	i = 0;
	while ( i < dk.numImageBlocks )
	{
		if ( dk.imageBlocks[i].heap.numUsed )
		{
			i++;
			continue;
		}
		DKR_FreeBlock( dk.imageBlocks[i].block );
		dk.imageBlocks[i] = dk.imageBlocks[--dk.numImageBlocks];
	}
}

static void DKR_DestroyImages( const byte *keep )
{
	DKR_FlushUploads();
	dkQueueWaitIdle( dk.queue );
	DKR_FreeImages( keep );
	dk.boundTexture = dk.boundLightmap = ~(DkResHandle)0;
}

/*
===============================================================================
world VBO
===============================================================================
*/

static void DKR_DestroyWorldVbo( void )
{
	if ( !dk.worldVbo )
		return;
	/* only at a map change or shutdown, the frame dropped first */
	DKR_FlushUploads();
	dkQueueWaitIdle( dk.queue );
	DKR_FreeBlock( dk.worldVbo );
	dk.worldVbo = NULL;
}

static qboolean DKR_CreateWorldVbo( const void *data, int size )
{
	DKR_DestroyWorldVbo();
	/* written once by the CPU, read from then on by the GPU only */
	dk.worldVbo = DKR_MakeBlock( (uint32_t)size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached );
	if ( !dk.worldVbo )
		return qfalse;
	memcpy( dkMemBlockGetCpuAddr( dk.worldVbo ), data, (size_t)size );
	dk.worldVboSize = (uint32_t)size;
	return qtrue;
}

static qboolean DKR_HaveWorldVbo( void )
{
	return dk.worldVbo != NULL;
}

static void DKR_DestroyModelVbo( void )
{
	if ( !dk.modelVbo )
		return;
	/* only at a map change or shutdown, the frame dropped first */
	DKR_FlushUploads();
	dkQueueWaitIdle( dk.queue );
	DKR_FreeBlock( dk.modelVbo );
	dk.modelVbo = NULL;
	dk.boundIndexSrc = -1;
}

static qboolean DKR_CreateModelVbo( int size )
{
	DKR_DestroyModelVbo();
	dk.modelVbo     = DKR_MakeBlock( (uint32_t)size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached );
	dk.modelVboSize = (uint32_t)size;
	return dk.modelVbo != NULL;
}

static void DKR_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	byte *dst = (byte *)dkMemBlockGetCpuAddr( dk.modelVbo );
	int i;

	for ( i = 0; i < numParts; i++ )
		memcpy( dst + parts[i].at, parts[i].data, (size_t)parts[i].size );
	/* the GPU may have what lay next to it, and with that the start of this */
	DKR_UploadBegin();
	dkCmdBufBarrier( dk.uploadCmd, DkBarrier_Full, DkInvalidateFlags_L2Cache );
}

/*
===============================================================================
frames
===============================================================================
*/

static qboolean DKR_MakeRing( dkr_ring_t *ring, uint32_t size )
{
	/* cached: the stages compute their colours and texture coordinates in
	 * it and read them back as they go; flushed at submit */
	ring->block = DKR_MakeBlock( size, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached );
	if ( !ring->block )
	{
		HWR_RingReset( &ring->r, NULL, 0 );
		return qfalse;
	}
	ring->address = dkMemBlockGetGpuAddr( ring->block );
	HWR_RingReset( &ring->r, (byte *)dkMemBlockGetCpuAddr( ring->block ), size );
	return qtrue;
}

static void DKR_FreeRing( dkr_ring_t *ring )
{
	if ( ring->block )
		DKR_FreeBlock( ring->block );
	memset( ring, 0, sizeof( *ring ) );
}

static void DKR_RenewRing( dkr_ring_t *ring, uint32_t initial )
{
	if ( ring->r.overflowed )
	{
		uint32_t size = (uint32_t)ring->r.size * 2;

		DKR_FreeRing( ring );
		if ( !DKR_MakeRing( ring, size ) )
			DKR_MakeRing( ring, initial );
	}
	HWR_RingReset( &ring->r, ring->r.mapped, ring->r.size );
}

static void DKR_DestroySlots( void )
{
	unsigned i;

	/* the frontend shows the last picture again until it has another */
	if ( dk.slotMask && dk.di )
		dk.di->set_image( dk.di->handle, NULL, NULL );
	for ( i = 0; i < DKR_MAX_SLOTS; i++ )
	{
		dkr_slot_t *s = &dk.slots[i];

		DKR_FreeCommands( &s->commands );
		if ( s->colorMemory )
			DKR_Leave( s->colorMemory );
		DKR_FreeRing( &s->vring );
		DKR_FreeRing( &s->iring );
	}
	memset( dk.slots, 0, sizeof( dk.slots ) );
	dk.slot     = NULL;
	dk.slotMask = 0;
}

static qboolean DKR_MakeSlots( uint32_t mask )
{
	DkImageLayoutMaker maker;
	DkImageLayout layout;
	unsigned i;

	dkImageLayoutMakerDefaults( &maker, dk.device );
	maker.flags         = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression;
	maker.format        = DkImageFormat_RGBA8_Unorm;
	maker.dimensions[0] = (uint32_t)dk.width;
	maker.dimensions[1] = (uint32_t)dk.height;
	dkImageLayoutInitialize( &layout, &maker );
	for ( i = 0; i < DKR_MAX_SLOTS; i++ )
	{
		dkr_slot_t *s = &dk.slots[i];

		if ( !( mask & ( 1u << i ) ) )
			continue;
		s->colorMemory = DKR_MakeBlock( (uint32_t)dkImageLayoutGetSize( &layout ),
			DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image );
		if ( !s->colorMemory )
			return qfalse;
		dkImageInitialize( &s->color, &layout, s->colorMemory, 0 );
		if ( !( s->cmd = DKR_MakeCommands( &s->commands ) ) )
			return qfalse;
		if ( !DKR_MakeRing( &s->vring, DKR_RING_SIZE ) || !DKR_MakeRing( &s->iring, DKR_INDEX_RING_SIZE ) )
			return qfalse;
	}
	dk.slotMask = mask;
	return qtrue;
}

/* Position, colour, texture coordinates: one buffer each. With the lightmap's
 * coordinates the last has four. A model's are md3XyzNormal_t of two frames and
 * md3St_t, or hwr_skin_t. "of" is what of a pipeline key they are for. */
#define DKR_KEY_ATTRIBS ( HWR_KEY_LIGHTMAPPED | HWR_KEY_MODEL | HWR_KEY_BONES )

static void DKR_BindAttribs( DkCmdBuf cmd, uint32_t of )
{
	const qboolean lightmapped = ( of & HWR_KEY_LIGHTMAPPED ) != 0;
	DkVtxAttribState attribs[7];

	memset( attribs, 0, sizeof( attribs ) );
	if ( of & HWR_KEY_BONES )
	{
		int i;

		for ( i = 0; i < 4; i++ )
		{
			attribs[i].size   = DkVtxAttribSize_4x32;
			attribs[i].type   = DkVtxAttribType_Float;
			attribs[i].offset = i * 16;
		}
		attribs[4].size = DkVtxAttribSize_3x32; attribs[4].type = DkVtxAttribType_Float; attribs[4].offset = offsetof( hwr_skin_t, normal );
		attribs[5].size = DkVtxAttribSize_2x32; attribs[5].type = DkVtxAttribType_Float; attribs[5].offset = offsetof( hwr_skin_t, st );
		attribs[6].size = DkVtxAttribSize_4x8;  attribs[6].type = DkVtxAttribType_Uint;  attribs[6].offset = offsetof( hwr_skin_t, bones );
		dkCmdBufBindVtxAttribState( cmd, attribs, 7 );
		return;
	}
	if ( of & HWR_KEY_MODEL )
	{
		attribs[0].bufferId = attribs[1].bufferId = 0;
		attribs[3].bufferId = attribs[4].bufferId = 1;
		attribs[0].size = attribs[3].size = DkVtxAttribSize_4x16;
		attribs[0].type = attribs[3].type = DkVtxAttribType_Snorm;
		attribs[1].size = attribs[4].size = DkVtxAttribSize_4x8;
		attribs[1].type = attribs[4].type = DkVtxAttribType_Unorm;
		attribs[1].offset = attribs[4].offset = 4;
		attribs[2].bufferId = 2; attribs[2].size = DkVtxAttribSize_2x32; attribs[2].type = DkVtxAttribType_Float;
		dkCmdBufBindVtxAttribState( cmd, attribs, 5 );
		return;
	}
	attribs[0].bufferId = 0; attribs[0].size = DkVtxAttribSize_3x32; attribs[0].type = DkVtxAttribType_Float;
	attribs[1].bufferId = 1; attribs[1].size = DkVtxAttribSize_4x8;  attribs[1].type = DkVtxAttribType_Unorm;
	attribs[2].bufferId = 2; attribs[2].size = lightmapped ? DkVtxAttribSize_4x32 : DkVtxAttribSize_2x32;
	attribs[2].type     = DkVtxAttribType_Float;
	dkCmdBufBindVtxAttribState( cmd, attribs, 3 );
}

static void DKR_BeginFrame( void )
{
	DkImageView colorView, depthView;
	uint32_t index, mask;
	dkr_slot_t *s;
	DkShader const *shaders[2];
	DkMultisampleState ms;

	mask = dk.di->get_sync_index_mask( dk.di->handle );
	if ( mask != dk.slotMask )
	{
		dkQueueWaitIdle( dk.queue );
		DKR_DestroySlots();
		if ( !DKR_MakeSlots( mask ) )
		{
			ri.Printf( PRINT_WARNING, "deko3d: making the frame resources failed\n" );
			DKR_DestroySlots();
			return;
		}
	}
	index = dk.di->get_sync_index( dk.di->handle );
	if ( index >= DKR_MAX_SLOTS || !dk.slots[index].cmd )
		return;
	s = &dk.slots[index];
	/* the frontend is done with this slot's image, and the GPU with what
	 * drew it: usually long since */
	dk.di->wait_sync_index( dk.di->handle );
	if ( s->fenceValid )
		dkFenceWait( &s->fence, -1 );
	dk.frameCount++;
	DKR_RunDeferred();

	DKR_RenewRing( &s->vring, DKR_RING_SIZE );
	DKR_RenewRing( &s->iring, DKR_INDEX_RING_SIZE );
	if ( !s->vring.block || !s->iring.block )
		return;

	DKR_RestartCommands( &s->commands );
	dkImageViewDefaults( &colorView, &s->color );
	dkImageViewDefaults( &depthView, &dk.depth );
	dkCmdBufBindRenderTarget( s->cmd, &colorView, &depthView );
	{
		DkViewport v = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
		DkScissor sc = { 0, 0, 0, 0 };

		v.width   = (float)dk.width;
		v.height  = (float)dk.height;
		sc.width  = (uint32_t)dk.width;
		sc.height = (uint32_t)dk.height;
		dkCmdBufSetViewports( s->cmd, 0, &v, 1 );
		dkCmdBufSetScissors( s->cmd, 0, &sc, 1 );
	}
	dkCmdBufClearColorFloat( s->cmd, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f );
	dkCmdBufClearDepthStencil( s->cmd, true, 1.0f, 0xff, 0 );
	shaders[0] = &dk.shaders[0];
	shaders[1] = &dk.shaders[1];
	dkCmdBufBindShaders( s->cmd, DkStageFlag_GraphicsMask, shaders, 2 );
	dkCmdBufBindUniformBuffer( s->cmd, DkStage_Vertex, 0, dk.uboAddress, DKR_ALIGN( sizeof( dkr_constants_t ), DK_UNIFORM_BUF_ALIGNMENT ) );
	dkCmdBufBindUniformBuffer( s->cmd, DkStage_Vertex, 1, dk.bonesAddress, HWR_BONES_SIZE );
	dkCmdBufBindImageDescriptorSet( s->cmd, dk.imageDescriptorAddress, DKR_IMAGE_DESCRIPTORS );
	dkCmdBufBindSamplerDescriptorSet( s->cmd, dk.samplerDescriptorAddress, HWR_SAMPLERS );
	dkMultisampleStateDefaults( &ms );
	dkCmdBufBindMultisampleState( s->cmd, &ms );
	DKR_BindAttribs( s->cmd, 0 );
	dkCmdBufBindIdxBuffer( s->cmd, DkIdxFormat_Uint32, s->iring.address );

	dk.slot          = s;
	dk.recording     = qtrue;
	dk.boundTexture  = dk.boundLightmap = ~(DkResHandle)0;
	dk.boundKeyValid = qfalse;
	dk.boundIndexSrc = HWR_SRC_RING;
	memset( dk.boundBuffers, 0, sizeof( dk.boundBuffers ) );
	memset( dk.boundStrides, 0xff, sizeof( dk.boundStrides ) );
	hwr.vring     = &s->vring.r;
	hwr.iring     = &s->iring.r;
	hwr.frameOpen = qtrue;
}

static qboolean DKR_Present( void )
{
	struct retro_deko3d_image frame;
	dkr_slot_t *s = dk.slot;

	if ( !dk.recording )
		return qfalse;
	dk.recording = qfalse;
	/* what the CPU wrote this frame, out of its cache for the GPU */
	if ( s->vring.r.used )
		dkMemBlockFlushCpuCache( s->vring.block, 0, (uint32_t)s->vring.r.used );
	if ( s->iring.r.used )
		dkMemBlockFlushCpuCache( s->iring.block, 0, (uint32_t)s->iring.r.used );
	/* the textures it draws with go first */
	DKR_FlushUploads();
	dkQueueSubmitCommands( dk.queue, dkCmdBufFinishList( s->cmd ) );
	dkQueueSignalFence( dk.queue, &s->fence, true );
	/* to the GPU, before the frontend's queue waits for it */
	dkQueueFlush( dk.queue );
	s->fenceValid = qtrue;
	DKR_RunLeaving( qfalse );

	frame.image        = &s->color;
	frame.x            = 0;
	frame.y            = 0;
	frame.width        = (unsigned)dk.width;
	frame.height       = (unsigned)dk.height;
	frame.image_width  = (unsigned)dk.width;
	frame.image_height = (unsigned)dk.height;
	dk.di->set_image( dk.di->handle, &frame, &s->fence );
	return qtrue;
}

/* A frame recorded and not handed over: its commands are dropped. */
static void DKR_DiscardFrame( void )
{
	if ( !dk.recording )
		return;
	dkCmdBufClear( dk.slot->cmd );
	dk.recording = qfalse;
}

/*
===============================================================================
drawing
===============================================================================
*/

static const DkBlendFactor dkr_blendFactors[] = {
	DkBlendFactor_Zero, DkBlendFactor_One,
	DkBlendFactor_SrcColor, DkBlendFactor_InvSrcColor,
	DkBlendFactor_DstColor, DkBlendFactor_InvDstColor,
	DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha,
	DkBlendFactor_DstAlpha, DkBlendFactor_InvDstAlpha,
	DkBlendFactor_SrcAlphaSaturate
};

/* GL's clip space to the device's: depth 0..1; y is up, as GL's */
static const float dkr_clipCorrection[16] = {
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f, 1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f
};

/* Binds the state a pipeline key stands for. */
static void DKR_BindKey( DkCmdBuf cmd, uint32_t key )
{
	DkRasterizerState raster;
	DkColorState color;
	DkColorWriteState write;
	DkBlendState blend;
	DkDepthStencilState depth;
	int cull = HWR_KEY_CULL( key );

	dkRasterizerStateDefaults( &raster );
	raster.cullMode = cull == HWR_CULL_FRONT ? DkFace_Front : cull == HWR_CULL_BACK ? DkFace_Back : DkFace_None;
	/* as GL's: a face goes round as it does in the picture */
	raster.frontFace = DkFrontFace_CCW;
	raster.depthBiasEnableMask = ( key & HWR_KEY_POLYOFFSET ) ? DkPolygonFlag_All : 0;
	dkCmdBufBindRasterizerState( cmd, &raster );

	dkColorStateDefaults( &color );
	dkColorStateSetBlendEnable( &color, 0, ( key & HWR_KEY_BLEND_MASK ) != 0 );
	switch ( HWR_KEY_ATEST( key ) )
	{
	case 1:  color.alphaCompareOp = DkCompareOp_Greater; dkCmdBufSetAlphaRef( cmd, 0.0f ); break;
	case 2:  color.alphaCompareOp = DkCompareOp_Less;    dkCmdBufSetAlphaRef( cmd, 0.5f ); break;
	case 3:  color.alphaCompareOp = DkCompareOp_Gequal;  dkCmdBufSetAlphaRef( cmd, 0.5f ); break;
	default: color.alphaCompareOp = DkCompareOp_Always; break;
	}
	dkCmdBufBindColorState( cmd, &color );
	dkColorWriteStateDefaults( &write );
	dkCmdBufBindColorWriteState( cmd, &write );
	if ( key & HWR_KEY_BLEND_MASK )
	{
		DkBlendFactor src = dkr_blendFactors[HWR_BlendFactor( key, qtrue )];
		DkBlendFactor dst = dkr_blendFactors[HWR_BlendFactor( key, qfalse )];
		DkBlendFactor srcA = src == DkBlendFactor_SrcAlphaSaturate ? DkBlendFactor_One : src;

		dkBlendStateDefaults( &blend );
		dkBlendStateSetOps( &blend, DkBlendOp_Add, DkBlendOp_Add );
		dkBlendStateSetFactors( &blend, src, dst, srcA, dst );
		dkCmdBufBindBlendState( cmd, 0, &blend );
	}

	dkDepthStencilStateDefaults( &depth );
	depth.depthTestEnable  = ( key & HWR_KEY_NODEPTHTEST ) ? 0 : 1;
	depth.depthWriteEnable = ( key & HWR_KEY_DEPTHMASK ) ? 1 : 0;
	depth.depthCompareOp   = ( key & HWR_KEY_DEPTHEQUAL ) ? DkCompareOp_Equal : DkCompareOp_Lequal;
	dkCmdBufBindDepthStencilState( cmd, &depth );
}

/* Which of dk.shaders a pipeline key's vertexes go through */
static int DKR_VertexShader( uint32_t key )
{
	if ( key & HWR_KEY_BONES )
		return ( key & HWR_KEY_FOG ) ? 9 : 8;
	if ( key & HWR_KEY_MODEL )
		return ( key & HWR_KEY_FOG ) ? 7 : 6;
	return ( key & HWR_KEY_LIGHTMAPPED ) ? 4 : ( key & HWR_KEY_FOG ) ? 3 : HWR_KEY_LAYOUT( key ) == HWR_LAYOUT_WORLD_LIGHT ? 2 : 0;
}

/* GL's scissor, counted from the bottom row, within the picture */
static void DKR_SetScissor( DkCmdBuf cmd )
{
	DkScissor sc;
	int x = hwr.scissor[0], w = hwr.scissor[2], h = hwr.scissor[3];
	int y = dk.height - hwr.scissor[1] - h;

	if ( x < 0 ) { w += x; x = 0; }
	if ( y < 0 ) { h += y; y = 0; }
	if ( x + w > dk.width )  w = dk.width - x;
	if ( y + h > dk.height ) h = dk.height - y;
	sc.x      = (uint32_t)x;
	sc.y      = (uint32_t)y;
	sc.width  = (uint32_t)( w > 0 ? w : 0 );
	sc.height = (uint32_t)( h > 0 ? h : 0 );
	dkCmdBufSetScissors( cmd, 0, &sc, 1 );
}

static void DKR_Draw( size_t indexOffset, int numIndexes, qboolean lines )
{
	DkCmdBuf cmd;
	dkr_image_t *img;
	DkBufExtents buffers[3];
	uint32_t strides[3], key;
	int i;

	if ( !dk.recording )
		return;
	cmd = dk.slot->cmd;
	i = hwr.texnum > 0 && hwr.texnum < HWR_MAX_IMAGES ? hwr.texnum : 0;
	if ( !dk.images[i].valid )
		i = tr.defaultImage ? tr.defaultImage->texnum : 0;
	img = &dk.images[i];
	if ( !img->valid )
		return;

	key = HWR_Key( hwr.stateBits, hwr.cull, hwr.polygonOffset, hwr.layout, lines );
	/* the primitive is the draw's own; the rest is state */
	key &= ~( HWR_KEY_LINES | HWR_KEY_TC_LIGHTMAP );
	if ( !dk.boundKeyValid || key != dk.boundKey )
	{
		const int shader = DKR_VertexShader( key );
		const qboolean lightmapped = ( key & HWR_KEY_LIGHTMAPPED ) != 0;
		const uint32_t bound = dk.boundKeyValid ? dk.boundKey : 0;   /* (a frame starts so) */

		if ( !dk.boundKeyValid || shader != DKR_VertexShader( dk.boundKey ) )
		{
			DkShader const *vsh = &dk.shaders[shader];

			dkCmdBufBindShaders( cmd, DkStageFlag_Vertex, &vsh, 1 );
		}
		if ( ( key ^ bound ) & HWR_KEY_LIGHTMAPPED )
		{
			DkShader const *fsh = &dk.shaders[lightmapped ? 5 : 1];

			dkCmdBufBindShaders( cmd, DkStageFlag_Fragment, &fsh, 1 );
		}
		if ( ( key ^ bound ) & DKR_KEY_ATTRIBS )
			DKR_BindAttribs( cmd, key & DKR_KEY_ATTRIBS );
		DKR_BindKey( cmd, key );
		dk.boundKey      = key;
		dk.boundKeyValid = qtrue;
	}
	{
		DkResHandle handle = dkMakeTextureHandle( (uint32_t)i, (uint32_t)HWR_Sampler( i, img->mipmap ) );

		if ( handle != dk.boundTexture )
		{
			dkCmdBufBindTexture( cmd, DkStage_Fragment, 0, handle );
			dk.boundTexture = handle;
		}
	}
	if ( hwr.layout & HWR_LAYOUT_LIGHTMAPPED )
	{
		DkResHandle handle;

		i = hwr.lightmapTexnum > 0 && hwr.lightmapTexnum < HWR_MAX_IMAGES ? hwr.lightmapTexnum : 0;
		if ( !dk.images[i].valid )
			i = tr.whiteImage->texnum;
		handle = dkMakeTextureHandle( (uint32_t)i, (uint32_t)HWR_Sampler( i, dk.images[i].mipmap ) );
		if ( handle != dk.boundLightmap )
		{
			dkCmdBufBindTexture( cmd, DkStage_Fragment, 1, handle );
			dk.boundLightmap = handle;
		}
	}

	if ( hwr.dirty )
	{
		if ( hwr.dirty & HWR_DIRTY_VIEWPORT )
		{
			/* GL's is counted from the bottom row, the last here */
			DkViewport v;

			v.x      = (float)hwr.viewport[0];
			v.y      = (float)( dk.height - hwr.viewport[1] - hwr.viewport[3] );
			v.width  = (float)hwr.viewport[2];
			v.height = (float)hwr.viewport[3];
			v.near   = hwr.depthRange[0];
			v.far    = hwr.depthRange[1];
			dkCmdBufSetViewports( cmd, 0, &v, 1 );
		}
		if ( hwr.dirty & HWR_DIRTY_SCISSOR )
		{
			DKR_SetScissor( cmd );
		}
		if ( hwr.dirty & HWR_DIRTY_BIAS )
			dkCmdBufSetDepthBias( cmd, hwr.offsetUnits, 0.0f, hwr.offsetFactor );
		if ( hwr.dirty & ( HWR_DIRTY_MVP | HWR_DIRTY_TCSCALE ) )
		{
			dkr_constants_t c;

			HWR_ComputeMvp( dkr_clipCorrection, c.mvp );
			memcpy( c.tcScale, hwr.tcScale, sizeof( c.tcScale ) );
			memcpy( c.tcPlane, hwr.tcPlane, sizeof( c.tcPlane ) );
			memcpy( c.fogEye, hwr.fogEye, sizeof( c.fogEye ) );
			dkCmdBufPushConstants( cmd, dk.uboAddress, DKR_ALIGN( sizeof( c ), DK_UNIFORM_BUF_ALIGNMENT ),
				0, offsetof( dkr_constants_t, model ), &c );
		}
		hwr.dirty = 0;
	}
	if ( hwr.layout & HWR_LAYOUT_MODEL )
		dkCmdBufPushConstants( cmd, dk.uboAddress, DKR_ALIGN( sizeof( dkr_constants_t ), DK_UNIFORM_BUF_ALIGNMENT ),
			offsetof( dkr_constants_t, model ), HWR_MODEL_VECTORS * 16, hwr.modelVectors );
	if ( ( hwr.layout & HWR_LAYOUT_BONES ) && hwr.bonesSerial != dk.boundBones )
	{
		/* a few at a time: they go into the commands */
		for ( i = 0; i < hwr.numBones; i += 5 )
			dkCmdBufPushConstants( cmd, dk.bonesAddress, HWR_BONES_SIZE, (uint32_t)i * 48,
				(uint32_t)( hwr.numBones - i > 5 ? 5 : hwr.numBones - i ) * 48, hwr.bones + i * 12 );
		dk.boundBones = hwr.bonesSerial;
	}

	for ( i = 0; i < 3; i++ )
	{
		if ( hwr.src[i] == HWR_SRC_WORLD )
		{
			buffers[i].addr = dkMemBlockGetGpuAddr( dk.worldVbo ) + hwr.offset[i];
			buffers[i].size = dk.worldVboSize - (uint32_t)hwr.offset[i];
		}
		else if ( hwr.src[i] == HWR_SRC_MODEL )
		{
			buffers[i].addr = dkMemBlockGetGpuAddr( dk.modelVbo ) + hwr.offset[i];
			buffers[i].size = dk.modelVboSize - (uint32_t)hwr.offset[i];
		}
		else
		{
			buffers[i].addr = dk.slot->vring.address + hwr.offset[i];
			buffers[i].size = (uint32_t)( dk.slot->vring.r.size - hwr.offset[i] );
		}
	}
	if ( hwr.layout & HWR_LAYOUT_TC_LIGHTMAP )
	{
		/* its attribute state is bound apart: the coordinates move with the binding */
		buffers[2].addr += HWR_TC_LIGHTMAP_SHIFT;
		buffers[2].size -= (uint32_t)HWR_TC_LIGHTMAP_SHIFT;
	}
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
		strides[1] = HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_WORLD ? sizeof( worldVert_t ) : 0;
		strides[2] = sizeof( worldVert_t );
	}
	if ( memcmp( strides, dk.boundStrides, sizeof( strides ) ) )
	{
		DkVtxBufferState state[3];

		for ( i = 0; i < 3; i++ )
		{
			state[i].stride  = strides[i];
			state[i].divisor = 0;
		}
		dkCmdBufBindVtxBufferState( cmd, state, 3 );
		memcpy( dk.boundStrides, strides, sizeof( strides ) );
	}
	if ( memcmp( buffers, dk.boundBuffers, sizeof( buffers ) ) )
	{
		dkCmdBufBindVtxBuffers( cmd, 0, buffers, 3 );
		memcpy( dk.boundBuffers, buffers, sizeof( buffers ) );
	}

	if ( hwr.indexSrc != dk.boundIndexSrc )
	{
		dkCmdBufBindIdxBuffer( cmd, DkIdxFormat_Uint32,
			hwr.indexSrc == HWR_SRC_MODEL ? dkMemBlockGetGpuAddr( dk.modelVbo ) : dk.slot->iring.address );
		dk.boundIndexSrc = hwr.indexSrc;
	}
	dkCmdBufDrawIndexed( cmd, lines ? DkPrimitive_Lines : DkPrimitive_Triangles, (uint32_t)numIndexes, 1,
		(uint32_t)( indexOffset >> 2 ), 0, 0 );
}

/* Clears what the scissor lets through, as glClear does. */
static void DKR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	if ( hwr.dirty & HWR_DIRTY_SCISSOR )
	{
		DKR_SetScissor( dk.slot->cmd );
		hwr.dirty &= ~HWR_DIRTY_SCISSOR;
	}
	if ( color )
		dkCmdBufClearColorFloat( dk.slot->cmd, 0, DkColorMask_RGBA, r, g, b, a );
	if ( depth )
		dkCmdBufClearDepthStencil( dk.slot->cmd, true, 1.0f, 0, 0 );
}

/* deko3d has nothing to make ahead: state is bound as it changes. */
static void DKR_Precreate( uint32_t key )
{
	(void)key;
}

static void DKR_SavePipelineCache( void )
{
}

/*
===============================================================================
init and shutdown
===============================================================================
*/

void DKR_SetInterface( const struct retro_hw_render_interface_deko3d *iface )
{
	dk.di = iface;
}

/* Whether the frontend has deko3d for the core to call */
qboolean DKR_HaveLibrary( void )
{
#define HAVE( f ) && f
	return qtrue DKR_LIBRARY( HAVE );
#undef HAVE
}

qboolean DKR_HaveInterface( void )
{
	return dk.di != NULL;
}

static qboolean DKR_MakeShaders( void )
{
	static const struct { const unsigned char *code; uint32_t size; } dksh[DKR_SHADERS] = {
		{ dkr_dksh_vsh, sizeof( dkr_dksh_vsh ) },
		{ dkr_dksh_fsh, sizeof( dkr_dksh_fsh ) },
		{ dkr_dksh_light, sizeof( dkr_dksh_light ) },
		{ dkr_dksh_fog, sizeof( dkr_dksh_fog ) },
		{ dkr_dksh_lightmapped_vsh, sizeof( dkr_dksh_lightmapped_vsh ) },
		{ dkr_dksh_lightmapped_fsh, sizeof( dkr_dksh_lightmapped_fsh ) },
		{ dkr_dksh_model, sizeof( dkr_dksh_model ) },
		{ dkr_dksh_model_fog, sizeof( dkr_dksh_model_fog ) },
		{ dkr_dksh_bones, sizeof( dkr_dksh_bones ) },
		{ dkr_dksh_bones_fog, sizeof( dkr_dksh_bones_fog ) }
	};
	uint32_t offsets[DKR_SHADERS], total = 0;
	int i;

	for ( i = 0; i < DKR_SHADERS; i++ )
	{
		offsets[i] = total;
		total = DKR_ALIGN( total + dksh[i].size, DK_SHADER_CODE_ALIGNMENT );
	}
	/* (the GPU reads ahead of what it runs) */
	dk.codeMemory = DKR_MakeBlock( total + DK_SHADER_CODE_UNUSABLE_SIZE, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached |
		DkMemBlockFlags_Code );
	if ( !dk.codeMemory )
		return qfalse;
	for ( i = 0; i < DKR_SHADERS; i++ )
	{
		DkShaderMaker maker;

		memcpy( (byte *)dkMemBlockGetCpuAddr( dk.codeMemory ) + offsets[i], dksh[i].code, dksh[i].size );
		dkShaderMakerDefaults( &maker, dk.codeMemory, offsets[i] );
		dkShaderInitialize( &dk.shaders[i], &maker );
		if ( !dkShaderIsValid( &dk.shaders[i] ) )
			return qfalse;
	}
	return qtrue;
}

/* The constants, the image and sampler descriptors, the samplers */
static qboolean DKR_MakeData( void )
{
	/* GL_NEAREST .. GL_LINEAR_MIPMAP_LINEAR as minifying filters, the
	 * magnifying one from GL_TextureMode's table, then plain linear */
	static const struct { DkFilter min, mag; DkMipFilter mip; } modes[HWR_FILTERS] = {
		{ DkFilter_Nearest, DkFilter_Nearest, DkMipFilter_None    },
		{ DkFilter_Linear,  DkFilter_Linear,  DkMipFilter_None    },
		{ DkFilter_Nearest, DkFilter_Nearest, DkMipFilter_Nearest },
		{ DkFilter_Linear,  DkFilter_Linear,  DkMipFilter_Nearest },
		{ DkFilter_Nearest, DkFilter_Nearest, DkMipFilter_Linear  },
		{ DkFilter_Linear,  DkFilter_Linear,  DkMipFilter_Linear  },
		{ DkFilter_Linear,  DkFilter_Linear,  DkMipFilter_None    }
	};
	uint32_t ubo = DKR_ALIGN( sizeof( dkr_constants_t ), DK_UNIFORM_BUF_ALIGNMENT );
	uint32_t images = DKR_ALIGN( ubo + HWR_BONES_SIZE, DK_IMAGE_DESCRIPTOR_ALIGNMENT );
	uint32_t samplers = DKR_ALIGN( images + DKR_IMAGE_DESCRIPTORS * sizeof( DkImageDescriptor ),
		DK_SAMPLER_DESCRIPTOR_ALIGNMENT );
	uint32_t total = samplers + HWR_SAMPLERS * sizeof( DkSamplerDescriptor );
	byte *cpu;
	DkGpuAddr gpu;
	int i, clamp;

	dk.dataMemory = DKR_MakeBlock( total, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached );
	if ( !dk.dataMemory )
		return qfalse;
	cpu = (byte *)dkMemBlockGetCpuAddr( dk.dataMemory );
	gpu = dkMemBlockGetGpuAddr( dk.dataMemory );
	dk.uboAddress               = gpu;
	dk.bonesAddress             = gpu + ubo;
	dk.imageDescriptorAddress   = gpu + images;
	dk.samplerDescriptors       = (DkSamplerDescriptor *)( cpu + samplers );
	dk.samplerDescriptorAddress = gpu + samplers;
	memset( cpu, 0, total );

	for ( clamp = 0; clamp < 2; clamp++ )
		for ( i = 0; i < HWR_FILTERS; i++ )
		{
			DkSampler s;
			DkWrapMode mode = clamp ? DkWrapMode_ClampToEdge : DkWrapMode_Repeat;

			dkSamplerDefaults( &s );
			s.minFilter   = modes[i].min;
			s.magFilter   = modes[i].mag;
			s.mipFilter   = modes[i].mip;
			s.wrapMode[0] = s.wrapMode[1] = s.wrapMode[2] = mode;
			dkSamplerDescriptorInitialize( &dk.samplerDescriptors[clamp * HWR_FILTERS + i], &s );
		}
	return qtrue;
}

static qboolean DKR_MakeDepth( void )
{
	DkImageLayoutMaker maker;
	DkImageLayout layout;

	dkImageLayoutMakerDefaults( &maker, dk.device );
	maker.flags         = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
	maker.format        = DkImageFormat_Z24S8;
	maker.dimensions[0] = (uint32_t)dk.width;
	maker.dimensions[1] = (uint32_t)dk.height;
	dkImageLayoutInitialize( &layout, &maker );
	dk.depthMemory = DKR_MakeBlock( (uint32_t)dkImageLayoutGetSize( &layout ),
		DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image );
	if ( !dk.depthMemory )
		return qfalse;
	dkImageInitialize( &dk.depth, &layout, dk.depthMemory, 0 );
	return qtrue;
}

static qboolean DKR_MakeUploads( void )
{
	unsigned i;

	for ( i = 0; i < DKR_UPLOADS; i++ )
		if ( !DKR_MakeCommands( &dk.uploads[i].commands ) )
			return qfalse;
	dk.stagingMemory = DKR_MakeBlock( DKR_STAGING_SIZE, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached );
	if ( !dk.stagingMemory )
		return qfalse;
	dk.staging = (byte *)dkMemBlockGetCpuAddr( dk.stagingMemory );
	return qtrue;
}

static void DKR_Destroy( void )
{
	unsigned i;

	if ( !dk.device )
		return;
	if ( dk.queue )
	{
		DKR_FlushUploads();
		dkQueueWaitIdle( dk.queue );
	}
	DKR_DestroySlots();
	DKR_FreeImages( NULL );
	DKR_FreeBlock( dk.worldVbo );
	DKR_FreeBlock( dk.modelVbo );
	for ( i = 0; i < DKR_UPLOADS; i++ )
		DKR_FreeCommands( &dk.uploads[i].commands );
	DKR_FreeBlock( dk.stagingMemory );
	DKR_FreeBlock( dk.dataMemory );
	DKR_FreeBlock( dk.codeMemory );
	DKR_FreeBlock( dk.depthMemory );
	if ( dk.queue )
		dkQueueDestroy( dk.queue );
	{
		const struct retro_hw_render_interface_deko3d *di = dk.di;

		memset( &dk, 0, sizeof( dk ) );
		dk.di = di;
	}
}

static void DKR_Shutdown( void )
{
	DKR_Destroy();
}

static const hwr_backend_t dkr_backend = {
	"deko3d",
	DKR_BeginFrame,
	DKR_Present,
	DKR_DiscardFrame,
	DKR_Draw,
	DKR_Clear,
	DKR_UploadImage,
	DKR_UpdateImage,
	DKR_DestroyImages,
	DKR_CreateWorldVbo,
	DKR_DestroyWorldVbo,
	DKR_HaveWorldVbo,
	DKR_CreateModelVbo,
	DKR_WriteModelVbo,
	DKR_DestroyModelVbo,
	DKR_Precreate,
	DKR_SavePipelineCache,
	DKR_Shutdown,
	NULL,
	NULL,
	NULL,
	0.0f,
	qtrue
};

const hwr_backend_t *DKR_Init( int width, int height )
{
	DkQueueMaker queue;

	if ( dk.device )
		return &dkr_backend;
	if ( !dk.di || !dk.di->device )
	{
		ri.Printf( PRINT_WARNING, "deko3d: the frontend gave no deko3d interface\n" );
		return NULL;
	}
	dk.device = dk.di->device;
	dk.width  = width;
	dk.height = height;
	dkQueueMakerDefaults( &queue, dk.device );
	queue.flags = DkQueueFlags_Graphics;
	dk.queue = dkQueueCreate( &queue );
	if ( !dk.queue || !DKR_MakeShaders() || !DKR_MakeData() || !DKR_MakeDepth() || !DKR_MakeUploads() )
	{
		ri.Printf( PRINT_WARNING, "deko3d: creating the renderer's objects failed\n" );
		DKR_Destroy();
		return NULL;
	}
	Q_strncpyz( glConfig.renderer_string, "deko3d", sizeof( glConfig.renderer_string ) );
	Q_strncpyz( glConfig.version_string, "deko3d", sizeof( glConfig.version_string ) );
	Q_strncpyz( glConfig.vendor_string, "NVIDIA", sizeof( glConfig.vendor_string ) );
	glConfig.maxTextureSize = 4096;
	ri.Printf( PRINT_ALL, "deko3d renderer\n" );
	return &dkr_backend;
}

void DKR_ContextDestroyed( void )
{
	if ( dk.device )
	{
		HWR_Lost();
		DKR_Destroy();
	}
	/* the frontend reads none of them any more */
	DKR_RunLeaving( qtrue );
	dk.di = NULL;
}

#endif /* HAVE_DEKO3D */
