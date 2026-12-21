/*
===========================================================================
Vulkan backend of renderergl1. See tr_vk.h.

Per frontend sync index (a "slot") the core keeps a colour image, a command
buffer and two rings of host-visible memory, one for vertexes and one for
indexes, that tess and the stages write straight into. The index ring is
bound once a frame; each draw names where its indexes start. One depth image serves every slot: frames run
on one queue in order. Textures and the world VBO are uploaded through a
staging buffer in two halves, each with its own command buffer and fence,
submitted before the frame that draws with them.

Pipelines are keyed on GL1's state bits, the face culling, polygon offset,
vertex layout and primitive type. They are made when a shader is loaded and
kept in a pipeline cache saved in the save directory, so the first frame
that draws with one does not wait for it to be built.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_VULKAN

#include <vulkan/vulkan_symbol_wrapper.h>
#include <libretro_vulkan.h>
#include <streams/file_stream.h>

#include "tr_vk.h"
#include "tr_vk_spirv.h"

#define VKR_MAX_SLOTS          16
#define VKR_RING_SIZE          ( 16u << 20 )
#define VKR_INDEX_RING_SIZE    ( 4u << 20 )
#define VKR_STAGING_HALF       ( 8u << 20 )
#define VKR_BLOCK_SIZE         ( 64u << 20 )
#define VKR_MAX_BLOCKS         64
#define VKR_MAX_IMAGES         ( MAX_DRAWIMAGES + 1 )
#define VKR_PIPELINE_TABLE     4096
#define VKR_MAX_DEFERRED       64
#define VKR_FILTERS            7    /* the six GL modes, then linear without mips */
#define VKR_SAMPLERS           ( VKR_FILTERS * 2 )
#define VKR_CACHE_NAME         "vitaquake3_vulkan_pipelines.bin"

/* pipeline key */
#define VKR_KEY_BLEND_MASK     0x000000ffu
#define VKR_KEY_DEPTHMASK      0x00000100u
#define VKR_KEY_NODEPTHTEST    0x00000200u
#define VKR_KEY_DEPTHEQUAL     0x00000400u
#define VKR_KEY_ATEST_SHIFT    11
#define VKR_KEY_CULL_SHIFT     13
#define VKR_KEY_POLYOFFSET     0x00008000u
#define VKR_KEY_LAYOUT_SHIFT   16
#define VKR_KEY_LINES          0x00040000u

/* vertex layouts */
#define VKR_LAYOUT_STREAM      0    /* xyz 16, colour 4, st 8, from the ring */
#define VKR_LAYOUT_WORLD       1    /* all from worldVert_t */
#define VKR_LAYOUT_WORLD_CONST 2    /* worldVert_t, one colour */

typedef struct
{
	VkBuffer        buffer;
	VkDeviceMemory  memory;
	byte           *mapped;
	VkDeviceSize    size;
	VkDeviceSize    used;
	qboolean        overflowed;
} vkr_ring_t;

typedef struct
{
	VkCommandPool   pool;
	VkCommandBuffer cmd;
	VkImage         color;
	VkDeviceMemory  colorMemory;
	VkImageView     colorView;
	VkFramebuffer   framebuffer;
	vkr_ring_t      ring;
	vkr_ring_t      indexRing;
	struct retro_vulkan_image handoff;
} vkr_slot_t;

/* Indexes written straight into the index ring: room for up to "room",
 * given back to the ring when the first draw says how many there are. */
typedef struct
{
	const void     *ptr;
	VkDeviceSize    offset;
	VkDeviceSize    end;       /* the ring's head after reserving */
	int             room;
	qboolean        trimmed;
} vkr_index_room_t;

typedef struct
{
	VkImage          image;
	VkImageView      view;
	VkDescriptorSet  set;
	VkDeviceMemory   ownMemory;    /* remade images have their own */
	int              width, height;
	int              levels;
	int              components;
	qboolean         mipmap;
	qboolean         clamp;
	qboolean         defined;
} vkr_image_t;

typedef struct
{
	VkDeviceMemory   memory;
	VkDeviceSize     size;
	VkDeviceSize     used;
	uint32_t         type;
} vkr_block_t;

typedef struct
{
	VkCommandBuffer  cmd;
	VkFence          fence;
	VkDeviceSize     used;
	qboolean         recording;
	qboolean         pending;
} vkr_upload_t;

typedef struct
{
	unsigned         frame;
	VkImage          image;
	VkImageView      view;
	VkDescriptorSet  set;
	VkDeviceMemory   memory;
} vkr_deferred_t;

typedef struct
{
	uint32_t         key;
	VkPipeline       pipeline;
} vkr_pipeline_slot_t;

typedef struct
{
	float            mvp[16];
	float            tcScale[4];
} vkr_push_t;

#define VKR_DIRTY_VIEWPORT   1
#define VKR_DIRTY_SCISSOR    2
#define VKR_DIRTY_MVP        4
#define VKR_DIRTY_TCSCALE    8
#define VKR_DIRTY_BIAS       16

static struct
{
	const struct retro_hw_render_interface_vulkan *vi;
	VkDevice                  device;
	VkPhysicalDevice          gpu;
	VkPhysicalDeviceMemoryProperties memProps;
	VkDeviceSize              nonCoherentAtom;

	int                       width, height;
	VkFormat                  depthFormat;
	VkImage                   depth;
	VkDeviceMemory            depthMemory;
	VkImageView               depthView;
	VkRenderPass              renderPass;

	vkr_slot_t                slots[VKR_MAX_SLOTS];
	uint32_t                  slotMask;
	unsigned                  numSlots;
	vkr_slot_t               *slot;        /* this frame's */
	qboolean                  frameOpen;
	qboolean                  drawn;       /* drawn since the pass cleared */
	unsigned                  frameCount;

	VkDescriptorSetLayout     texLayout;
	VkDescriptorSetLayout     samplerLayout;
	VkPipelineLayout          pipelineLayout;
	VkDescriptorPool          descPool;
	VkSampler                 samplers[VKR_SAMPLERS];
	VkDescriptorSet           samplerSets[VKR_SAMPLERS];
	VkShaderModule            vertShader;
	VkShaderModule            fragShader;
	VkPipelineCache           pipelineCache;
	qboolean                  pipelineCacheDirty;
	char                      cacheDir[MAX_OSPATH];

	vkr_pipeline_slot_t       pipelines[VKR_PIPELINE_TABLE];
	unsigned                  numPipelines;

	vkr_image_t               images[VKR_MAX_IMAGES];
	vkr_block_t               blocks[VKR_MAX_BLOCKS];
	unsigned                  numBlocks;
	vkr_deferred_t            deferred[VKR_MAX_DEFERRED];
	unsigned                  numDeferred;
	int                       textureMode;

	/* uploads */
	VkCommandPool             uploadPool;
	VkBuffer                  staging;
	VkDeviceMemory            stagingMemory;
	byte                     *stagingMapped;
	vkr_upload_t              uploads[2];
	int                       upload;

	/* world VBO */
	VkBuffer                  worldVbo;
	VkDeviceMemory            worldVboMemory;

	/* GL-like state */
	float                     proj[16];
	float                     modelview[16];
	qboolean                  clipEnabled;
	float                     clipPlane[4];     /* in eye space */
	int                       viewport[4];
	int                       scissor[4];
	float                     depthRange[2];
	unsigned long             stateBits;
	int                       cull;
	qboolean                  polygonOffset;
	float                     offsetFactor, offsetUnits;
	int                       texnum;
	float                     tcScale[2];
	unsigned                  dirty;

	/* what the command buffer has bound */
	VkPipeline                boundPipeline;
	VkDescriptorSet           boundTex;
	VkDescriptorSet           boundSampler;
	VkBuffer                  boundVertexBuffers[3];
	VkDeviceSize              boundVertexOffsets[3];

	/* tess.indexes in the index ring, and the one-draw lists (strips, fans,
	 * lines, the dlight pass) written there too */
	vkr_index_room_t          tessIndexes;
	vkr_index_room_t          scratchIndexes;

	/* where indexes kept elsewhere went in this batch's ring, so that the
	 * stages, fog and debug passes over them share one copy */
	unsigned                  batch;
	unsigned                  indexBatch;
	int                       indexCount;
	VkDeviceSize              indexOffset;

	/* the batch's vertexes, written straight into the ring: room for
	 * SHADER_MAX_VERTEXES until the batch says how many it has */
	const void               *xyzReserved;
	VkDeviceSize              xyzReservedOffset;
	VkDeviceSize              xyzReservedEnd;     /* 0 once trimmed */

	/* colours and texture coordinates computed straight into the ring */
	const void               *streamColors;
	VkDeviceSize              streamColorsOffset;
	const void               *streamTexCoords;
	VkDeviceSize              streamTexCoordsOffset;

	/* this draw's arrays: ring offsets, or the world VBO */
	VkBuffer                  vertexBuffers[3];
	VkDeviceSize              vertexOffsets[3];
	int                       layout;
} vkr;

qboolean vkr_active;

/*
===============================================================================
helpers
===============================================================================
*/

static void VKR_Fail( const char *what, VkResult res )
{
	ri.Printf( PRINT_WARNING, "Vulkan: %s failed (%d)\n", what, (int)res );
}

static int VKR_MemoryType( uint32_t typeBits, VkMemoryPropertyFlags want )
{
	uint32_t i;

	for ( i = 0; i < vkr.memProps.memoryTypeCount; i++ )
	{
		if ( ( typeBits & ( 1u << i ) ) &&
			( vkr.memProps.memoryTypes[i].propertyFlags & want ) == want )
			return (int)i;
	}
	return -1;
}

static qboolean VKR_AllocMemory( const VkMemoryRequirements *req, VkMemoryPropertyFlags want,
		VkDeviceMemory *memory )
{
	VkMemoryAllocateInfo info;
	int type = VKR_MemoryType( req->memoryTypeBits, want );
	VkResult res;

	if ( type < 0 )
		return qfalse;
	memset( &info, 0, sizeof( info ) );
	info.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	info.allocationSize  = req->size;
	info.memoryTypeIndex = (uint32_t)type;
	res = vkAllocateMemory( vkr.device, &info, NULL, memory );
	if ( res != VK_SUCCESS )
	{
		VKR_Fail( "vkAllocateMemory", res );
		return qfalse;
	}
	return qtrue;
}

static qboolean VKR_CreateBuffer( VkDeviceSize size, VkBufferUsageFlags usage,
		VkMemoryPropertyFlags want, VkBuffer *buffer, VkDeviceMemory *memory, byte **mapped )
{
	VkBufferCreateInfo info;
	VkMemoryRequirements req;
	VkResult res;

	memset( &info, 0, sizeof( info ) );
	info.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size        = size;
	info.usage       = usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	res = vkCreateBuffer( vkr.device, &info, NULL, buffer );
	if ( res != VK_SUCCESS )
	{
		VKR_Fail( "vkCreateBuffer", res );
		return qfalse;
	}
	vkGetBufferMemoryRequirements( vkr.device, *buffer, &req );
	if ( !VKR_AllocMemory( &req, want, memory ) )
	{
		vkDestroyBuffer( vkr.device, *buffer, NULL );
		*buffer = VK_NULL_HANDLE;
		return qfalse;
	}
	vkBindBufferMemory( vkr.device, *buffer, *memory, 0 );
	if ( mapped && vkMapMemory( vkr.device, *memory, 0, size, 0, (void **)mapped ) != VK_SUCCESS )
		return qfalse;
	return qtrue;
}

static void VKR_DestroyBuffer( VkBuffer *buffer, VkDeviceMemory *memory )
{
	if ( *buffer )
		vkDestroyBuffer( vkr.device, *buffer, NULL );
	if ( *memory )
		vkFreeMemory( vkr.device, *memory, NULL );
	*buffer = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;
}

/* Device memory for images, from big blocks: images live until the
 * renderer shuts down, which frees the blocks whole. */
static qboolean VKR_BlockAlloc( const VkMemoryRequirements *req, VkDeviceMemory *memory,
		VkDeviceSize *offset )
{
	int type = VKR_MemoryType( req->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	unsigned i;
	VkDeviceSize at;
	vkr_block_t *b;
	VkMemoryRequirements blockReq;

	if ( type < 0 )
		type = VKR_MemoryType( req->memoryTypeBits, 0 );
	if ( type < 0 )
		return qfalse;

	for ( i = 0; i < vkr.numBlocks; i++ )
	{
		b = &vkr.blocks[i];
		at = ( b->used + req->alignment - 1 ) & ~( req->alignment - 1 );
		if ( b->type == (uint32_t)type && at + req->size <= b->size )
		{
			b->used = at + req->size;
			*memory = b->memory;
			*offset = at;
			return qtrue;
		}
	}
	if ( vkr.numBlocks == VKR_MAX_BLOCKS )
		return qfalse;

	b = &vkr.blocks[vkr.numBlocks];
	blockReq = *req;
	blockReq.size = req->size > VKR_BLOCK_SIZE ? req->size : VKR_BLOCK_SIZE;
	blockReq.memoryTypeBits = 1u << type;
	if ( !VKR_AllocMemory( &blockReq, 0, &b->memory ) )
		return qfalse;
	b->size = blockReq.size;
	b->used = req->size;
	b->type = (uint32_t)type;
	vkr.numBlocks++;
	*memory = b->memory;
	*offset = 0;
	return qtrue;
}

/*
===============================================================================
matrices
===============================================================================
*/

/* out = a * b, column-major as GL keeps them */
static void VKR_MatMul( const float *a, const float *b, float *out )
{
	int r, c;

	for ( c = 0; c < 4; c++ )
		for ( r = 0; r < 4; r++ )
			out[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1] +
				a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
}

static qboolean VKR_MatInvert( const float *m, float *out )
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

/* GL's clip space to Vulkan's: y down, depth 0..1 */
static const float vkr_clipCorrection[16] = {
	1.0f,  0.0f, 0.0f, 0.0f,
	0.0f, -1.0f, 0.0f, 0.0f,
	0.0f,  0.0f, 0.5f, 0.0f,
	0.0f,  0.0f, 0.5f, 1.0f
};

static void VKR_ComputeMvp( float *mvp )
{
	float proj[16], vkProj[16];

	memcpy( proj, vkr.proj, sizeof( proj ) );

	/* GL's user clip plane, as an oblique near plane (Lengyel): no device
	 * feature needed. Only for perspective views with the eye behind the
	 * plane, which is what a portal or mirror gives. */
	if ( vkr.clipEnabled && proj[11] != 0.0f && vkr.clipPlane[3] < 0.0f )
	{
		const float *c = vkr.clipPlane;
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

	VKR_MatMul( vkr_clipCorrection, proj, vkProj );
	VKR_MatMul( vkProj, vkr.modelview, mvp );
}

/*
===============================================================================
state
===============================================================================
*/

void VKR_SetProjection( const float *m )
{
	memcpy( vkr.proj, m, sizeof( vkr.proj ) );
	vkr.dirty |= VKR_DIRTY_MVP;
}

void VKR_SetModelview( const float *m )
{
	memcpy( vkr.modelview, m, sizeof( vkr.modelview ) );
	vkr.dirty |= VKR_DIRTY_MVP;
}

void VKR_GetModelview( float *m )
{
	memcpy( m, vkr.modelview, sizeof( vkr.modelview ) );
}

void VKR_GetProjection( float *m )
{
	memcpy( m, vkr.proj, sizeof( vkr.proj ) );
}

void VKR_TranslateModelview( float x, float y, float z )
{
	float *m = vkr.modelview;
	int r;

	for ( r = 0; r < 4; r++ )
		m[12 + r] += m[r] * x + m[4 + r] * y + m[8 + r] * z;
	vkr.dirty |= VKR_DIRTY_MVP;
}

void VKR_SetOrtho( float left, float right, float bottom, float top, float zNear, float zFar )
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
	VKR_SetProjection( m );
}

void VKR_SetClipPlane( const double *plane )
{
	float inv[16];
	int j;

	vkr.dirty |= VKR_DIRTY_MVP;
	if ( !plane || !VKR_MatInvert( vkr.modelview, inv ) )
	{
		vkr.clipEnabled = qfalse;
		return;
	}
	/* to eye space, as glClipPlane does: the plane times the inverse */
	for ( j = 0; j < 4; j++ )
		vkr.clipPlane[j] = (float)( plane[0] * inv[j * 4 + 0] + plane[1] * inv[j * 4 + 1] +
			plane[2] * inv[j * 4 + 2] + plane[3] * inv[j * 4 + 3] );
	vkr.clipEnabled = qtrue;
}

void VKR_SetViewport( int x, int y, int width, int height )
{
	vkr.viewport[0] = x;
	vkr.viewport[1] = y;
	vkr.viewport[2] = width;
	vkr.viewport[3] = height;
	vkr.dirty |= VKR_DIRTY_VIEWPORT;
}

void VKR_SetScissor( int x, int y, int width, int height )
{
	vkr.scissor[0] = x;
	vkr.scissor[1] = y;
	vkr.scissor[2] = width;
	vkr.scissor[3] = height;
	vkr.dirty |= VKR_DIRTY_SCISSOR;
}

void VKR_SetDepthRange( float zNear, float zFar )
{
	vkr.depthRange[0] = zNear;
	vkr.depthRange[1] = zFar;
	vkr.dirty |= VKR_DIRTY_VIEWPORT;
}

void VKR_SetState( unsigned long stateBits )
{
	vkr.stateBits = stateBits;
}

void VKR_SetCull( int cull )
{
	vkr.cull = cull;
}

void VKR_SetPolygonOffset( qboolean enable, float factor, float units )
{
	vkr.polygonOffset = enable;
	if ( enable && ( factor != vkr.offsetFactor || units != vkr.offsetUnits ) )
	{
		vkr.offsetFactor = factor;
		vkr.offsetUnits  = units;
		vkr.dirty |= VKR_DIRTY_BIAS;
	}
}

void VKR_BindImage( int texnum )
{
	vkr.texnum = texnum;
}

void VKR_SetTexCoordScale( float s, float t )
{
	if ( s != vkr.tcScale[0] || t != vkr.tcScale[1] )
	{
		vkr.tcScale[0] = s;
		vkr.tcScale[1] = t;
		vkr.dirty |= VKR_DIRTY_TCSCALE;
	}
}

void VKR_TextureMode( int mode )
{
	if ( mode >= 0 && mode < 6 )
		vkr.textureMode = mode;
}

/*
===============================================================================
pipelines
===============================================================================
*/

static VkBlendFactor VKR_BlendFactor( unsigned bits, qboolean src )
{
	if ( src )
	{
		switch ( bits & GLS_SRCBLEND_BITS )
		{
		case GLS_SRCBLEND_ZERO:                return VK_BLEND_FACTOR_ZERO;
		case GLS_SRCBLEND_ONE:                 return VK_BLEND_FACTOR_ONE;
		case GLS_SRCBLEND_DST_COLOR:           return VK_BLEND_FACTOR_DST_COLOR;
		case GLS_SRCBLEND_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
		case GLS_SRCBLEND_SRC_ALPHA:           return VK_BLEND_FACTOR_SRC_ALPHA;
		case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		case GLS_SRCBLEND_DST_ALPHA:           return VK_BLEND_FACTOR_DST_ALPHA;
		case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		case GLS_SRCBLEND_ALPHA_SATURATE:      return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
		default:                               return VK_BLEND_FACTOR_ONE;
		}
	}
	switch ( bits & GLS_DSTBLEND_BITS )
	{
	case GLS_DSTBLEND_ZERO:                return VK_BLEND_FACTOR_ZERO;
	case GLS_DSTBLEND_ONE:                 return VK_BLEND_FACTOR_ONE;
	case GLS_DSTBLEND_SRC_COLOR:           return VK_BLEND_FACTOR_SRC_COLOR;
	case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case GLS_DSTBLEND_SRC_ALPHA:           return VK_BLEND_FACTOR_SRC_ALPHA;
	case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	case GLS_DSTBLEND_DST_ALPHA:           return VK_BLEND_FACTOR_DST_ALPHA;
	case GLS_DSTBLEND_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
	default:                               return VK_BLEND_FACTOR_ZERO;
	}
}

static uint32_t VKR_Key( unsigned long stateBits, int cull, qboolean polygonOffset, int layout,
		qboolean lines )
{
	uint32_t key = (uint32_t)( stateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) );

	if ( stateBits & GLS_DEPTHMASK_TRUE )
		key |= VKR_KEY_DEPTHMASK;
	if ( stateBits & GLS_DEPTHTEST_DISABLE )
		key |= VKR_KEY_NODEPTHTEST;
	if ( stateBits & GLS_DEPTHFUNC_EQUAL )
		key |= VKR_KEY_DEPTHEQUAL;
	switch ( stateBits & GLS_ATEST_BITS )
	{
	case GLS_ATEST_GT_0:  key |= 1u << VKR_KEY_ATEST_SHIFT; break;
	case GLS_ATEST_LT_80: key |= 2u << VKR_KEY_ATEST_SHIFT; break;
	case GLS_ATEST_GE_80: key |= 3u << VKR_KEY_ATEST_SHIFT; break;
	default: break;
	}
	key |= (uint32_t)cull << VKR_KEY_CULL_SHIFT;
	if ( polygonOffset )
		key |= VKR_KEY_POLYOFFSET;
	key |= (uint32_t)layout << VKR_KEY_LAYOUT_SHIFT;
	if ( lines )
		key |= VKR_KEY_LINES;
	return key;
}

static VkPipeline VKR_CreatePipeline( uint32_t key )
{
	VkPipelineShaderStageCreateInfo        stages[2];
	VkSpecializationMapEntry               specEntry;
	VkSpecializationInfo                   spec;
	int                                    alphaTest = (int)( ( key >> VKR_KEY_ATEST_SHIFT ) & 3 );
	int                                    layout    = (int)( ( key >> VKR_KEY_LAYOUT_SHIFT ) & 3 );
	VkVertexInputBindingDescription        bindings[3];
	VkVertexInputAttributeDescription      attribs[3];
	VkPipelineVertexInputStateCreateInfo   vertexInput;
	VkPipelineInputAssemblyStateCreateInfo inputAssembly;
	VkPipelineViewportStateCreateInfo      viewportState;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo   multisample;
	VkPipelineDepthStencilStateCreateInfo  depthStencil;
	VkPipelineColorBlendAttachmentState    blendAttachment;
	VkPipelineColorBlendStateCreateInfo    blend;
	VkDynamicState                         dynamicStates[3];
	VkPipelineDynamicStateCreateInfo       dynamic;
	VkGraphicsPipelineCreateInfo           info;
	VkPipeline                             pipeline = VK_NULL_HANDLE;
	VkResult                               res;

	memset( stages, 0, sizeof( stages ) );
	specEntry.constantID = 0;
	specEntry.offset     = 0;
	specEntry.size       = sizeof( alphaTest );
	spec.mapEntryCount   = 1;
	spec.pMapEntries     = &specEntry;
	spec.dataSize        = sizeof( alphaTest );
	spec.pData           = &alphaTest;
	stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vkr.vertShader;
	stages[0].pName  = "main";
	stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = vkr.fragShader;
	stages[1].pName  = "main";
	stages[1].pSpecializationInfo = &spec;

	bindings[0].binding = 0;
	bindings[1].binding = 1;
	bindings[2].binding = 2;
	bindings[0].inputRate = bindings[1].inputRate = bindings[2].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	if ( layout == VKR_LAYOUT_STREAM )
	{
		bindings[0].stride = 16;
		bindings[1].stride = 4;
		bindings[2].stride = 8;
	}
	else
	{
		bindings[0].stride = sizeof( worldVert_t );
		bindings[1].stride = layout == VKR_LAYOUT_WORLD ? sizeof( worldVert_t ) : 0;
		bindings[2].stride = sizeof( worldVert_t );
	}
	attribs[0].location = 0; attribs[0].binding = 0; attribs[0].format = VK_FORMAT_R32G32B32_SFLOAT; attribs[0].offset = 0;
	attribs[1].location = 1; attribs[1].binding = 1; attribs[1].format = VK_FORMAT_R8G8B8A8_UNORM;   attribs[1].offset = 0;
	attribs[2].location = 2; attribs[2].binding = 2; attribs[2].format = VK_FORMAT_R32G32_SFLOAT;    attribs[2].offset = 0;
	memset( &vertexInput, 0, sizeof( vertexInput ) );
	vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertexInput.vertexBindingDescriptionCount   = 3;
	vertexInput.pVertexBindingDescriptions      = bindings;
	vertexInput.vertexAttributeDescriptionCount = 3;
	vertexInput.pVertexAttributeDescriptions    = attribs;

	memset( &inputAssembly, 0, sizeof( inputAssembly ) );
	inputAssembly.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	inputAssembly.topology = ( key & VKR_KEY_LINES ) ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
		: VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset( &viewportState, 0, sizeof( viewportState ) );
	viewportState.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewportState.viewportCount = 1;
	viewportState.scissorCount  = 1;

	memset( &raster, 0, sizeof( raster ) );
	raster.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	switch ( ( key >> VKR_KEY_CULL_SHIFT ) & 3 )
	{
	case VKR_CULL_FRONT: raster.cullMode = VK_CULL_MODE_FRONT_BIT; break;
	case VKR_CULL_BACK:  raster.cullMode = VK_CULL_MODE_BACK_BIT;  break;
	default:             raster.cullMode = VK_CULL_MODE_NONE;      break;
	}
	/* GL's counter-clockwise front faces: the y flip keeps the picture, and
	 * with it how a triangle winds on screen */
	raster.frontFace       = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.depthBiasEnable = ( key & VKR_KEY_POLYOFFSET ) ? VK_TRUE : VK_FALSE;
	raster.lineWidth       = 1.0f;

	memset( &multisample, 0, sizeof( multisample ) );
	multisample.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	memset( &depthStencil, 0, sizeof( depthStencil ) );
	depthStencil.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depthStencil.depthTestEnable  = ( key & VKR_KEY_NODEPTHTEST ) ? VK_FALSE : VK_TRUE;
	depthStencil.depthWriteEnable = ( key & VKR_KEY_DEPTHMASK ) ? VK_TRUE : VK_FALSE;
	depthStencil.depthCompareOp   = ( key & VKR_KEY_DEPTHEQUAL ) ? VK_COMPARE_OP_EQUAL
		: VK_COMPARE_OP_LESS_OR_EQUAL;
	depthStencil.maxDepthBounds   = 1.0f;

	memset( &blendAttachment, 0, sizeof( blendAttachment ) );
	blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
		VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	if ( key & VKR_KEY_BLEND_MASK )
	{
		blendAttachment.blendEnable         = VK_TRUE;
		blendAttachment.srcColorBlendFactor = VKR_BlendFactor( key, qtrue );
		blendAttachment.dstColorBlendFactor = VKR_BlendFactor( key, qfalse );
		blendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
		blendAttachment.srcAlphaBlendFactor = blendAttachment.srcColorBlendFactor;
		blendAttachment.dstAlphaBlendFactor = blendAttachment.dstColorBlendFactor;
		blendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
		/* alpha saturate is (1, 1, 1, 1) for alpha */
		if ( blendAttachment.srcAlphaBlendFactor == VK_BLEND_FACTOR_SRC_ALPHA_SATURATE )
			blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	}
	memset( &blend, 0, sizeof( blend ) );
	blend.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1;
	blend.pAttachments    = &blendAttachment;

	dynamicStates[0] = VK_DYNAMIC_STATE_VIEWPORT;
	dynamicStates[1] = VK_DYNAMIC_STATE_SCISSOR;
	dynamicStates[2] = VK_DYNAMIC_STATE_DEPTH_BIAS;
	memset( &dynamic, 0, sizeof( dynamic ) );
	dynamic.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = 3;
	dynamic.pDynamicStates    = dynamicStates;

	memset( &info, 0, sizeof( info ) );
	info.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.stageCount          = 2;
	info.pStages             = stages;
	info.pVertexInputState   = &vertexInput;
	info.pInputAssemblyState = &inputAssembly;
	info.pViewportState      = &viewportState;
	info.pRasterizationState = &raster;
	info.pMultisampleState   = &multisample;
	info.pDepthStencilState  = &depthStencil;
	info.pColorBlendState    = &blend;
	info.pDynamicState       = &dynamic;
	info.layout              = vkr.pipelineLayout;
	info.renderPass          = vkr.renderPass;
	info.subpass             = 0;

	res = vkCreateGraphicsPipelines( vkr.device, vkr.pipelineCache, 1, &info, NULL, &pipeline );
	if ( res != VK_SUCCESS )
	{
		VKR_Fail( "vkCreateGraphicsPipelines", res );
		return VK_NULL_HANDLE;
	}
	vkr.pipelineCacheDirty = qtrue;
	return pipeline;
}

static VkPipeline VKR_Pipeline( uint32_t key )
{
	uint32_t h = ( key * 2654435761u ) >> 20;   /* 12 bits */
	unsigned n;

	for ( n = 0; n < VKR_PIPELINE_TABLE; n++, h = ( h + 1 ) & ( VKR_PIPELINE_TABLE - 1 ) )
	{
		vkr_pipeline_slot_t *s = &vkr.pipelines[h];

		if ( s->pipeline && s->key == key )
			return s->pipeline;
		if ( !s->pipeline )
		{
			if ( vkr.numPipelines >= VKR_PIPELINE_TABLE * 3 / 4 )
				return VK_NULL_HANDLE;
			s->pipeline = VKR_CreatePipeline( key );
			if ( !s->pipeline )
				return VK_NULL_HANDLE;
			s->key = key;
			vkr.numPipelines++;
			return s->pipeline;
		}
	}
	return VK_NULL_HANDLE;
}

static void VKR_PrecreateBits( unsigned long bits, int cullType, qboolean polygonOffset, int layout )
{
	if ( cullType == CT_TWO_SIDED )
	{
		VKR_Pipeline( VKR_Key( bits, VKR_CULL_NONE, polygonOffset, layout, qfalse ) );
		return;
	}
	/* a mirror view culls the other side */
	VKR_Pipeline( VKR_Key( bits, VKR_CULL_FRONT, polygonOffset, layout, qfalse ) );
	VKR_Pipeline( VKR_Key( bits, VKR_CULL_BACK, polygonOffset, layout, qfalse ) );
}

void VKR_PrecreatePipelines( const shader_t *shader )
{
	int i;

	if ( !vkr_active || !vkr.device || !shader )
		return;

	if ( shader->optimalStageIteratorFunc == RB_StageIteratorLightmappedMultitexture )
	{
		VKR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse, VKR_LAYOUT_STREAM );
		if ( shader->staticVbo )
			VKR_PrecreateBits( GLS_DEFAULT, shader->cullType, qfalse, VKR_LAYOUT_WORLD_CONST );
	}

	for ( i = 0; i < MAX_SHADER_STAGES; i++ )
	{
		const shaderStage_t *stage = shader->stages[i];

		if ( !stage || !stage->active )
			break;
		VKR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset, VKR_LAYOUT_STREAM );
		if ( shader->staticVbo )
			VKR_PrecreateBits( stage->stateBits, shader->cullType, shader->polygonOffset,
				stage->vboVertexColor ? VKR_LAYOUT_WORLD : VKR_LAYOUT_WORLD_CONST );
	}

	/* the dynamic light and fog passes drawn over it */
	if ( shader->sort <= SS_OPAQUE )
	{
		VKR_PrecreateBits( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
			shader->cullType, shader->polygonOffset, VKR_LAYOUT_STREAM );
		VKR_PrecreateBits( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL,
			shader->cullType, shader->polygonOffset, VKR_LAYOUT_STREAM );
	}
	if ( shader->fogPass )
		VKR_PrecreateBits( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA |
			( shader->fogPass == FP_EQUAL ? GLS_DEPTHFUNC_EQUAL : 0 ),
			shader->cullType, shader->polygonOffset, VKR_LAYOUT_STREAM );
}

/* The ones drawn outside any shader's stages */
static void VKR_PrecreateFixedPipelines( void )
{
	/* 2D, cinematics, the image list */
	VKR_PrecreateBits( GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA,
		CT_TWO_SIDED, qfalse, VKR_LAYOUT_STREAM );
	/* the sky box */
	VKR_PrecreateBits( 0, CT_FRONT_SIDED, qfalse, VKR_LAYOUT_STREAM );
}

static void VKR_LoadPipelineCache( void )
{
	VkPipelineCacheCreateInfo info;
	void *data = NULL;
	int64_t len = 0;
	char path[MAX_OSPATH + 64];
	VkResult res;

	memset( &info, 0, sizeof( info ) );
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	if ( vkr.cacheDir[0] )
	{
		Com_sprintf( path, sizeof( path ), "%s/%s", vkr.cacheDir, VKR_CACHE_NAME );
		if ( filestream_read_file( path, &data, &len ) && len > 0 )
		{
			info.initialDataSize = (size_t)len;
			info.pInitialData    = data;
		}
	}
	/* a cache from another driver or device is ignored by it */
	res = vkCreatePipelineCache( vkr.device, &info, NULL, &vkr.pipelineCache );
	if ( res != VK_SUCCESS && info.pInitialData )
	{
		info.initialDataSize = 0;
		info.pInitialData    = NULL;
		res = vkCreatePipelineCache( vkr.device, &info, NULL, &vkr.pipelineCache );
	}
	if ( res != VK_SUCCESS )
		vkr.pipelineCache = VK_NULL_HANDLE;
	free( data );
	vkr.pipelineCacheDirty = qfalse;
}

void VKR_SavePipelineCache( void )
{
	size_t size = 0;
	void *data;
	char path[MAX_OSPATH + 64];

	if ( !vkr.device || !vkr.pipelineCache || !vkr.pipelineCacheDirty || !vkr.cacheDir[0] )
		return;
	if ( vkGetPipelineCacheData( vkr.device, vkr.pipelineCache, &size, NULL ) != VK_SUCCESS || !size )
		return;
	data = malloc( size );
	if ( !data )
		return;
	if ( vkGetPipelineCacheData( vkr.device, vkr.pipelineCache, &size, data ) == VK_SUCCESS )
	{
		Com_sprintf( path, sizeof( path ), "%s/%s", vkr.cacheDir, VKR_CACHE_NAME );
		if ( filestream_write_file( path, data, (int64_t)size ) )
			vkr.pipelineCacheDirty = qfalse;
	}
	free( data );
}

/*
===============================================================================
uploads
===============================================================================
*/

static void VKR_FlushUploads( void );

static void VKR_UploadBegin( vkr_upload_t *u )
{
	VkCommandBufferBeginInfo begin;

	if ( u->recording )
		return;
	if ( u->pending )
	{
		/* the half was last used one flush ago: long finished as a rule */
		vkWaitForFences( vkr.device, 1, &u->fence, VK_TRUE, UINT64_MAX );
		u->pending = qfalse;
	}
	vkResetFences( vkr.device, 1, &u->fence );
	vkResetCommandBuffer( u->cmd, 0 );
	memset( &begin, 0, sizeof( begin ) );
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer( u->cmd, &begin );
	u->used      = 0;
	u->recording = qtrue;
}

static void VKR_UploadSubmit( vkr_upload_t *u )
{
	VkSubmitInfo submit;

	if ( !u->recording )
		return;
	vkEndCommandBuffer( u->cmd );
	memset( &submit, 0, sizeof( submit ) );
	submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers    = &u->cmd;
	vkr.vi->lock_queue( vkr.vi->handle );
	vkQueueSubmit( vkr.vi->queue, 1, &submit, u->fence );
	vkr.vi->unlock_queue( vkr.vi->handle );
	u->recording = qfalse;
	u->pending   = qtrue;
}

static void VKR_FlushUploads( void )
{
	VKR_UploadSubmit( &vkr.uploads[vkr.upload] );
}

/* Room for size bytes in the staging buffer, in the recording upload's
 * half; *cmd is the command buffer to record the copy into. A full half is
 * submitted and the other one taken. */
static byte *VKR_StagingAlloc( VkDeviceSize size, VkDeviceSize *offset, VkCommandBuffer *cmd )
{
	vkr_upload_t *u = &vkr.uploads[vkr.upload];
	VkDeviceSize at;

	if ( u->recording && ( ( u->used + 15 ) & ~(VkDeviceSize)15 ) + size > VKR_STAGING_HALF )
	{
		VKR_UploadSubmit( u );
		vkr.upload ^= 1;
		u = &vkr.uploads[vkr.upload];
	}
	VKR_UploadBegin( u );
	at = ( u->used + 15 ) & ~(VkDeviceSize)15;
	u->used = at + size;
	*offset = (VkDeviceSize)vkr.upload * VKR_STAGING_HALF + at;
	*cmd = u->cmd;
	return vkr.stagingMapped + *offset;
}

static VkCommandBuffer VKR_UploadCmd( void )
{
	vkr_upload_t *u = &vkr.uploads[vkr.upload];

	VKR_UploadBegin( u );
	return u->cmd;
}

static void VKR_ImageBarrier( VkCommandBuffer cmd, VkImage image, uint32_t baseLevel, uint32_t levels,
		VkImageLayout from, VkImageLayout to, VkAccessFlags srcAccess, VkAccessFlags dstAccess,
		VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage )
{
	VkImageMemoryBarrier b;

	memset( &b, 0, sizeof( b ) );
	b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	b.srcAccessMask       = srcAccess;
	b.dstAccessMask       = dstAccess;
	b.oldLayout           = from;
	b.newLayout           = to;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image               = image;
	b.subresourceRange.aspectMask   = VK_IMAGE_ASPECT_COLOR_BIT;
	b.subresourceRange.baseMipLevel = baseLevel;
	b.subresourceRange.levelCount   = levels;
	b.subresourceRange.layerCount   = 1;
	vkCmdPipelineBarrier( cmd, srcStage, dstStage, 0, 0, NULL, 0, NULL, 1, &b );
}

/* Copies level 0 from rgba and makes the rest of the chain from it on the
 * GPU, as glGenerateMipmap does; leaves the image ready to sample. */
static void VKR_FillImage( vkr_image_t *img, const byte *rgba )
{
	VkDeviceSize rowBytes = (VkDeviceSize)img->width * 4;
	VkDeviceSize maxRows  = VKR_STAGING_HALF / rowBytes;
	VkCommandBuffer cmd;
	int row, rows, level, w, h;

	cmd = VKR_UploadCmd();
	if ( img->defined )
		VKR_ImageBarrier( cmd, img->image, 0, (uint32_t)img->levels,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
	else
		VKR_ImageBarrier( cmd, img->image, 0, (uint32_t)img->levels,
			VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			0, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );

	if ( maxRows < 1 )
		maxRows = 1;
	for ( row = 0; row < img->height; row += rows )
	{
		VkBufferImageCopy copy;
		VkDeviceSize offset;
		byte *dst;

		rows = img->height - row;
		if ( (VkDeviceSize)rows > maxRows )
			rows = (int)maxRows;
		dst = VKR_StagingAlloc( rowBytes * rows, &offset, &cmd );
		memcpy( dst, rgba + (size_t)row * rowBytes, (size_t)( rowBytes * rows ) );
		memset( &copy, 0, sizeof( copy ) );
		copy.bufferOffset                = offset;
		copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		copy.imageSubresource.layerCount = 1;
		copy.imageOffset.y               = row;
		copy.imageExtent.width           = (uint32_t)img->width;
		copy.imageExtent.height          = (uint32_t)rows;
		copy.imageExtent.depth           = 1;
		vkCmdCopyBufferToImage( cmd, vkr.staging, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
	}

	cmd = VKR_UploadCmd();
	w = img->width;
	h = img->height;
	for ( level = 1; level < img->levels; level++ )
	{
		VkImageBlit blit;

		VKR_ImageBarrier( cmd, img->image, (uint32_t)( level - 1 ), 1,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
		memset( &blit, 0, sizeof( blit ) );
		blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.mipLevel   = (uint32_t)( level - 1 );
		blit.srcSubresource.layerCount = 1;
		blit.srcOffsets[1].x = w;
		blit.srcOffsets[1].y = h;
		blit.srcOffsets[1].z = 1;
		w = w > 1 ? w >> 1 : 1;
		h = h > 1 ? h >> 1 : 1;
		blit.dstSubresource = blit.srcSubresource;
		blit.dstSubresource.mipLevel = (uint32_t)level;
		blit.dstOffsets[1].x = w;
		blit.dstOffsets[1].y = h;
		blit.dstOffsets[1].z = 1;
		vkCmdBlitImage( cmd, img->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR );
	}
	if ( img->levels > 1 )
		VKR_ImageBarrier( cmd, img->image, 0, (uint32_t)( img->levels - 1 ),
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT );
	VKR_ImageBarrier( cmd, img->image, (uint32_t)( img->levels - 1 ), 1,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT );
	img->defined = qtrue;
}

/*
===============================================================================
images
===============================================================================
*/

static void VKR_Defer( VkImage image, VkImageView view, VkDescriptorSet set, VkDeviceMemory memory )
{
	vkr_deferred_t *d;

	if ( vkr.numDeferred == VKR_MAX_DEFERRED )
	{
		/* never at the rates images are remade; better a stall than a leak */
		vkDeviceWaitIdle( vkr.device );
		while ( vkr.numDeferred )
		{
			d = &vkr.deferred[--vkr.numDeferred];
			vkDestroyImageView( vkr.device, d->view, NULL );
			vkDestroyImage( vkr.device, d->image, NULL );
			vkFreeDescriptorSets( vkr.device, vkr.descPool, 1, &d->set );
			if ( d->memory )
				vkFreeMemory( vkr.device, d->memory, NULL );
		}
	}
	d = &vkr.deferred[vkr.numDeferred++];
	d->frame  = vkr.frameCount + vkr.numSlots + 1;
	d->image  = image;
	d->view   = view;
	d->set    = set;
	d->memory = memory;
}

static void VKR_RunDeferred( void )
{
	unsigned i = 0;

	while ( i < vkr.numDeferred )
	{
		vkr_deferred_t *d = &vkr.deferred[i];

		if ( (int)( vkr.frameCount - d->frame ) < 0 )
		{
			i++;
			continue;
		}
		vkDestroyImageView( vkr.device, d->view, NULL );
		vkDestroyImage( vkr.device, d->image, NULL );
		vkFreeDescriptorSets( vkr.device, vkr.descPool, 1, &d->set );
		if ( d->memory )
			vkFreeMemory( vkr.device, d->memory, NULL );
		*d = vkr.deferred[--vkr.numDeferred];
	}
}

static qboolean VKR_MakeImage( vkr_image_t *img, qboolean ownMemory )
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements req;
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorImageInfo desc;
	VkWriteDescriptorSet write;
	VkDeviceMemory memory;
	VkDeviceSize offset = 0;
	VkResult res;

	memset( &info, 0, sizeof( info ) );
	info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType     = VK_IMAGE_TYPE_2D;
	info.format        = VK_FORMAT_R8G8B8A8_UNORM;
	info.extent.width  = (uint32_t)img->width;
	info.extent.height = (uint32_t)img->height;
	info.extent.depth  = 1;
	info.mipLevels     = (uint32_t)img->levels;
	info.arrayLayers   = 1;
	info.samples       = VK_SAMPLE_COUNT_1_BIT;
	info.tiling        = VK_IMAGE_TILING_OPTIMAL;
	info.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
		VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	res = vkCreateImage( vkr.device, &info, NULL, &img->image );
	if ( res != VK_SUCCESS )
	{
		VKR_Fail( "vkCreateImage", res );
		return qfalse;
	}
	vkGetImageMemoryRequirements( vkr.device, img->image, &req );
	img->ownMemory = VK_NULL_HANDLE;
	if ( ownMemory )
	{
		if ( !VKR_AllocMemory( &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &img->ownMemory ) &&
			!VKR_AllocMemory( &req, 0, &img->ownMemory ) )
			return qfalse;
		memory = img->ownMemory;
	}
	else if ( !VKR_BlockAlloc( &req, &memory, &offset ) )
	{
		ri.Printf( PRINT_WARNING, "Vulkan: out of image memory\n" );
		return qfalse;
	}
	vkBindImageMemory( vkr.device, img->image, memory, offset );

	memset( &view, 0, sizeof( view ) );
	view.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image    = img->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format   = VK_FORMAT_R8G8B8A8_UNORM;
	/* GL_RGB reads alpha as 1, GL_LUMINANCE also spreads red */
	view.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
	view.components.g = img->components == 1 ? VK_COMPONENT_SWIZZLE_R : VK_COMPONENT_SWIZZLE_IDENTITY;
	view.components.b = img->components == 1 ? VK_COMPONENT_SWIZZLE_R : VK_COMPONENT_SWIZZLE_IDENTITY;
	view.components.a = img->components == 4 ? VK_COMPONENT_SWIZZLE_IDENTITY : VK_COMPONENT_SWIZZLE_ONE;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = (uint32_t)img->levels;
	view.subresourceRange.layerCount = 1;
	res = vkCreateImageView( vkr.device, &view, NULL, &img->view );
	if ( res != VK_SUCCESS )
	{
		VKR_Fail( "vkCreateImageView", res );
		return qfalse;
	}

	memset( &alloc, 0, sizeof( alloc ) );
	alloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool     = vkr.descPool;
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts        = &vkr.texLayout;
	res = vkAllocateDescriptorSets( vkr.device, &alloc, &img->set );
	if ( res != VK_SUCCESS )
	{
		VKR_Fail( "vkAllocateDescriptorSets", res );
		return qfalse;
	}
	desc.sampler     = VK_NULL_HANDLE;
	desc.imageView   = img->view;
	desc.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset( &write, 0, sizeof( write ) );
	write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet          = img->set;
	write.descriptorCount = 1;
	write.descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	write.pImageInfo      = &desc;
	vkUpdateDescriptorSets( vkr.device, 1, &write, 0, NULL );
	img->defined = qfalse;
	return qtrue;
}

void VKR_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	vkr_image_t *img;
	int levels = 1;
	qboolean remade;

	if ( !vkr_active || !vkr.device || texnum <= 0 || texnum >= VKR_MAX_IMAGES )
		return;
	img = &vkr.images[texnum];
	if ( mipmap )
	{
		int m = width > height ? width : height;
		while ( m > 1 )
		{
			m >>= 1;
			levels++;
		}
	}

	remade = img->image != VK_NULL_HANDLE;
	if ( remade && img->width == width && img->height == height && img->levels == levels &&
		img->components == components )
	{
		VKR_FillImage( img, rgba );
		return;
	}
	if ( remade )
		VKR_Defer( img->image, img->view, img->set, img->ownMemory );

	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	/* an image made again is one that changes size, a cinematic's: its
	 * memory is its own so that it can go */
	if ( !VKR_MakeImage( img, remade ) )
	{
		memset( img, 0, sizeof( *img ) );
		return;
	}
	VKR_FillImage( img, rgba );
}

void VKR_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	vkr_image_t *img;

	if ( !vkr_active || !vkr.device || texnum <= 0 || texnum >= VKR_MAX_IMAGES )
		return;
	img = &vkr.images[texnum];
	if ( !img->image || img->width != width || img->height != height )
	{
		VKR_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	VKR_FillImage( img, rgba );
}

void VKR_SetImageClamp( int texnum, qboolean clamp )
{
	if ( texnum > 0 && texnum < VKR_MAX_IMAGES )
		vkr.images[texnum].clamp = clamp;
}

static void VKR_FreeImages( void )
{
	int i;
	unsigned b;

	for ( i = 0; i < VKR_MAX_IMAGES; i++ )
	{
		vkr_image_t *img = &vkr.images[i];

		if ( img->view )
			vkDestroyImageView( vkr.device, img->view, NULL );
		if ( img->image )
			vkDestroyImage( vkr.device, img->image, NULL );
		if ( img->ownMemory )
			vkFreeMemory( vkr.device, img->ownMemory, NULL );
	}
	memset( vkr.images, 0, sizeof( vkr.images ) );
	while ( vkr.numDeferred )
	{
		vkr_deferred_t *d = &vkr.deferred[--vkr.numDeferred];

		vkDestroyImageView( vkr.device, d->view, NULL );
		vkDestroyImage( vkr.device, d->image, NULL );
		if ( d->memory )
			vkFreeMemory( vkr.device, d->memory, NULL );
	}
	for ( b = 0; b < vkr.numBlocks; b++ )
		vkFreeMemory( vkr.device, vkr.blocks[b].memory, NULL );
	vkr.numBlocks = 0;
	/* the sets go with the pool's reset */
	if ( vkr.descPool )
		vkResetDescriptorPool( vkr.device, vkr.descPool, 0 );
}

static qboolean VKR_AllocSamplerSets( void );

/* A frame recorded and not yet handed over is dropped: what it drew with
 * is about to go. The next VKR_Present starts another. */
static void VKR_DiscardFrame( void )
{
	if ( !vkr.frameOpen )
		return;
	vkCmdEndRenderPass( vkr.slot->cmd );
	vkEndCommandBuffer( vkr.slot->cmd );
	vkr.frameOpen = qfalse;
	tess.xyz = tess.xyzStorage;
	tess.indexes = tess.indexStorage;
	vkr.xyzReserved = NULL;
	vkr.xyzReservedEnd = 0;
	memset( &vkr.tessIndexes, 0, sizeof( vkr.tessIndexes ) );
	memset( &vkr.scratchIndexes, 0, sizeof( vkr.scratchIndexes ) );
}

void VKR_DestroyImages( void )
{
	if ( !vkr_active || !vkr.device )
		return;
	VKR_DiscardFrame();
	VKR_FlushUploads();
	vkDeviceWaitIdle( vkr.device );
	VKR_FreeImages();
	VKR_AllocSamplerSets();
	vkr.boundTex = vkr.boundSampler = VK_NULL_HANDLE;
}

/*
===============================================================================
world VBO
===============================================================================
*/

qboolean VKR_CreateWorldVbo( const void *data, int size )
{
	int done, n;

	if ( !vkr_active || !vkr.device )
		return qfalse;
	VKR_DestroyWorldVbo();
	if ( !VKR_CreateBuffer( (VkDeviceSize)size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
			VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
			&vkr.worldVbo, &vkr.worldVboMemory, NULL ) )
		return qfalse;
	for ( done = 0; done < size; done += n )
	{
		VkDeviceSize offset;
		VkCommandBuffer cmd;
		VkBufferCopy copy;
		byte *dst;

		n = size - done;
		if ( n > (int)VKR_STAGING_HALF )
			n = (int)VKR_STAGING_HALF;
		dst = VKR_StagingAlloc( (VkDeviceSize)n, &offset, &cmd );
		memcpy( dst, (const byte *)data + done, (size_t)n );
		copy.srcOffset = offset;
		copy.dstOffset = (VkDeviceSize)done;
		copy.size      = (VkDeviceSize)n;
		vkCmdCopyBuffer( cmd, vkr.staging, vkr.worldVbo, 1, &copy );
	}
	{
		VkBufferMemoryBarrier b;

		memset( &b, 0, sizeof( b ) );
		b.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		b.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask       = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.buffer              = vkr.worldVbo;
		b.size                = VK_WHOLE_SIZE;
		vkCmdPipelineBarrier( VKR_UploadCmd(), VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 0, NULL, 1, &b, 0, NULL );
	}
	return qtrue;
}

void VKR_DestroyWorldVbo( void )
{
	if ( !vkr.worldVbo )
		return;
	/* only at a map change or shutdown */
	VKR_DiscardFrame();
	VKR_FlushUploads();
	vkDeviceWaitIdle( vkr.device );
	VKR_DestroyBuffer( &vkr.worldVbo, &vkr.worldVboMemory );
}

/*
===============================================================================
frames
===============================================================================
*/

static void VKR_DestroySlots( void )
{
	unsigned i;

	for ( i = 0; i < VKR_MAX_SLOTS; i++ )
	{
		vkr_slot_t *s = &vkr.slots[i];

		if ( s->framebuffer )
			vkDestroyFramebuffer( vkr.device, s->framebuffer, NULL );
		if ( s->colorView )
			vkDestroyImageView( vkr.device, s->colorView, NULL );
		if ( s->color )
			vkDestroyImage( vkr.device, s->color, NULL );
		if ( s->colorMemory )
			vkFreeMemory( vkr.device, s->colorMemory, NULL );
		if ( s->ring.memory )
			vkUnmapMemory( vkr.device, s->ring.memory );
		VKR_DestroyBuffer( &s->ring.buffer, &s->ring.memory );
		if ( s->indexRing.memory )
			vkUnmapMemory( vkr.device, s->indexRing.memory );
		VKR_DestroyBuffer( &s->indexRing.buffer, &s->indexRing.memory );
		if ( s->pool )
			vkDestroyCommandPool( vkr.device, s->pool, NULL );
	}
	memset( vkr.slots, 0, sizeof( vkr.slots ) );
	vkr.slot = NULL;
	vkr.numSlots = 0;
	vkr.slotMask = 0;
}

static qboolean VKR_MakeRing( vkr_ring_t *ring, VkDeviceSize size )
{
	ring->size = size;
	ring->used = 0;
	ring->overflowed = qfalse;
	/* cached: the stages compute their colours and texture coordinates in
	 * it and read them back as they go (alpha after colour, tcMods, fog) */
	if ( VKR_CreateBuffer( size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
			VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &ring->buffer, &ring->memory, &ring->mapped ) )
		return qtrue;
	return VKR_CreateBuffer( size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		&ring->buffer, &ring->memory, &ring->mapped );
}

static qboolean VKR_MakeSlots( uint32_t mask )
{
	unsigned i;

	for ( i = 0; i < VKR_MAX_SLOTS; i++ )
	{
		vkr_slot_t *s = &vkr.slots[i];
		VkCommandPoolCreateInfo pool;
		VkCommandBufferAllocateInfo alloc;
		VkImageCreateInfo image;
		VkMemoryRequirements req;
		VkImageViewCreateInfo *view = &s->handoff.create_info;
		VkImageView attachments[2];
		VkFramebufferCreateInfo fb;

		if ( !( mask & ( 1u << i ) ) )
			continue;

		memset( &pool, 0, sizeof( pool ) );
		pool.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		pool.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
		pool.queueFamilyIndex = vkr.vi->queue_index;
		if ( vkCreateCommandPool( vkr.device, &pool, NULL, &s->pool ) != VK_SUCCESS )
			return qfalse;
		memset( &alloc, 0, sizeof( alloc ) );
		alloc.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		alloc.commandPool        = s->pool;
		alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		alloc.commandBufferCount = 1;
		if ( vkAllocateCommandBuffers( vkr.device, &alloc, &s->cmd ) != VK_SUCCESS )
			return qfalse;

		/* the picture the frontend gets; 8-bit, so mutable for its sRGB views */
		memset( &image, 0, sizeof( image ) );
		image.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		image.flags         = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
		image.imageType     = VK_IMAGE_TYPE_2D;
		image.format        = VK_FORMAT_R8G8B8A8_UNORM;
		image.extent.width  = (uint32_t)vkr.width;
		image.extent.height = (uint32_t)vkr.height;
		image.extent.depth  = 1;
		image.mipLevels     = 1;
		image.arrayLayers   = 1;
		image.samples       = VK_SAMPLE_COUNT_1_BIT;
		image.tiling        = VK_IMAGE_TILING_OPTIMAL;
		image.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
			VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		image.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
		image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if ( vkCreateImage( vkr.device, &image, NULL, &s->color ) != VK_SUCCESS )
			return qfalse;
		vkGetImageMemoryRequirements( vkr.device, s->color, &req );
		if ( !VKR_AllocMemory( &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &s->colorMemory ) )
			return qfalse;
		vkBindImageMemory( vkr.device, s->color, s->colorMemory, 0 );

		memset( view, 0, sizeof( *view ) );
		view->sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view->image    = s->color;
		view->viewType = VK_IMAGE_VIEW_TYPE_2D;
		view->format   = VK_FORMAT_R8G8B8A8_UNORM;
		view->components.r = VK_COMPONENT_SWIZZLE_R;
		view->components.g = VK_COMPONENT_SWIZZLE_G;
		view->components.b = VK_COMPONENT_SWIZZLE_B;
		view->components.a = VK_COMPONENT_SWIZZLE_A;
		view->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view->subresourceRange.levelCount = 1;
		view->subresourceRange.layerCount = 1;
		if ( vkCreateImageView( vkr.device, view, NULL, &s->colorView ) != VK_SUCCESS )
			return qfalse;
		s->handoff.image_view   = s->colorView;
		s->handoff.image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		attachments[0] = s->colorView;
		attachments[1] = vkr.depthView;
		memset( &fb, 0, sizeof( fb ) );
		fb.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		fb.renderPass      = vkr.renderPass;
		fb.attachmentCount = 2;
		fb.pAttachments    = attachments;
		fb.width           = (uint32_t)vkr.width;
		fb.height          = (uint32_t)vkr.height;
		fb.layers          = 1;
		if ( vkCreateFramebuffer( vkr.device, &fb, NULL, &s->framebuffer ) != VK_SUCCESS )
			return qfalse;

		if ( !VKR_MakeRing( &s->ring, VKR_RING_SIZE ) ||
			!VKR_MakeRing( &s->indexRing, VKR_INDEX_RING_SIZE ) )
			return qfalse;
		vkr.numSlots++;
	}
	vkr.slotMask = mask;
	return qtrue;
}

/* A ring that ran out last time this slot drew comes back twice the size. */
static void VKR_RenewRing( vkr_ring_t *ring, VkDeviceSize initial )
{
	if ( ring->overflowed )
	{
		VkDeviceSize size = ring->size * 2;

		vkUnmapMemory( vkr.device, ring->memory );
		VKR_DestroyBuffer( &ring->buffer, &ring->memory );
		if ( !VKR_MakeRing( ring, size ) )
			VKR_MakeRing( ring, initial );
	}
	ring->used = 0;
}

static void VKR_BeginFrame( void )
{
	uint32_t index, mask;
	vkr_slot_t *s;
	VkCommandBufferBeginInfo begin;
	VkRenderPassBeginInfo pass;
	VkClearValue clear[2];

	mask = vkr.vi->get_sync_index_mask( vkr.vi->handle );
	if ( mask != vkr.slotMask )
	{
		/* the frontend says its device is idle when this changes */
		VKR_DestroySlots();
		if ( !VKR_MakeSlots( mask ) )
		{
			ri.Printf( PRINT_WARNING, "Vulkan: making the frame resources failed\n" );
			VKR_DestroySlots();
			return;
		}
	}
	index = vkr.vi->get_sync_index( vkr.vi->handle );
	if ( index >= VKR_MAX_SLOTS || !vkr.slots[index].cmd )
		return;
	/* the frame this slot drew last has been drawn: its ring and command
	 * buffer are free again. Usually long since. */
	vkr.vi->wait_sync_index( vkr.vi->handle );
	vkr.frameCount++;
	VKR_RunDeferred();

	s = &vkr.slots[index];
	VKR_RenewRing( &s->ring, VKR_RING_SIZE );
	VKR_RenewRing( &s->indexRing, VKR_INDEX_RING_SIZE );
	vkr.batch++;
	vkr.streamColors = vkr.streamTexCoords = NULL;
	vkr.xyzReserved = NULL;
	vkr.xyzReservedEnd = 0;
	memset( &vkr.tessIndexes, 0, sizeof( vkr.tessIndexes ) );
	memset( &vkr.scratchIndexes, 0, sizeof( vkr.scratchIndexes ) );

	vkResetCommandPool( vkr.device, s->pool, 0 );
	memset( &begin, 0, sizeof( begin ) );
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer( s->cmd, &begin );

	memset( clear, 0, sizeof( clear ) );
	clear[0].color.float32[3]     = 1.0f;
	clear[1].depthStencil.depth   = 1.0f;
	memset( &pass, 0, sizeof( pass ) );
	pass.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass               = vkr.renderPass;
	pass.framebuffer              = s->framebuffer;
	pass.renderArea.extent.width  = (uint32_t)vkr.width;
	pass.renderArea.extent.height = (uint32_t)vkr.height;
	pass.clearValueCount          = 2;
	pass.pClearValues             = clear;
	vkCmdBeginRenderPass( s->cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );
	vkCmdSetDepthBias( s->cmd, 0.0f, 0.0f, 0.0f );
	/* every draw's indexes are in this one buffer */
	vkCmdBindIndexBuffer( s->cmd, s->indexRing.buffer, 0, VK_INDEX_TYPE_UINT32 );

	vkr.slot          = s;
	vkr.frameOpen     = qtrue;
	vkr.drawn         = qfalse;
	vkr.boundPipeline = VK_NULL_HANDLE;
	vkr.boundTex      = VK_NULL_HANDLE;
	vkr.boundSampler  = VK_NULL_HANDLE;
	memset( vkr.boundVertexBuffers, 0, sizeof( vkr.boundVertexBuffers ) );
	vkr.dirty |= VKR_DIRTY_VIEWPORT | VKR_DIRTY_SCISSOR | VKR_DIRTY_MVP | VKR_DIRTY_TCSCALE | VKR_DIRTY_BIAS;
}

qboolean VKR_Present( void )
{
	vkr_slot_t *s;

	if ( !vkr_active || !vkr.device )
		return qfalse;
	if ( !vkr.frameOpen )
		VKR_BeginFrame();
	if ( !vkr.frameOpen )
		return qfalse;
	s = vkr.slot;
	vkCmdEndRenderPass( s->cmd );
	vkEndCommandBuffer( s->cmd );
	vkr.frameOpen = qfalse;
	/* tess must not go on writing into this frame's memory */
	tess.xyz = tess.xyzStorage;
	tess.indexes = tess.indexStorage;
	vkr.xyzReserved = NULL;
	vkr.xyzReservedEnd = 0;
	memset( &vkr.tessIndexes, 0, sizeof( vkr.tessIndexes ) );
	memset( &vkr.scratchIndexes, 0, sizeof( vkr.scratchIndexes ) );

	/* the textures it draws with go first */
	VKR_FlushUploads();
	vkr.vi->set_image( vkr.vi->handle, &s->handoff, 0, NULL, VK_QUEUE_FAMILY_IGNORED );
	vkr.vi->set_command_buffers( vkr.vi->handle, 1, &s->cmd );
	return qtrue;
}

/*
===============================================================================
drawing
===============================================================================
*/

static qboolean VKR_Ready( void );

static byte *VKR_RingTake( vkr_ring_t *ring, VkDeviceSize size, VkDeviceSize align,
	VkDeviceSize *offset, const char *what )
{
	VkDeviceSize at = ( ring->used + align - 1 ) & ~( align - 1 );

	if ( at + size > ring->size )
	{
		/* grows before this slot's next frame; this one loses the draw */
		if ( !ring->overflowed )
			ri.Printf( PRINT_DEVELOPER, "Vulkan: %s ring full (%u KB)\n", what,
				(unsigned)( ring->size >> 10 ) );
		ring->overflowed = qtrue;
		return NULL;
	}
	ring->used = at + size;
	*offset = at;
	return ring->mapped + at;
}

static byte *VKR_RingAlloc( VkDeviceSize size, VkDeviceSize *offset )
{
	return VKR_RingTake( &vkr.slot->ring, size, 16, offset, "vertex" );
}

/* Room for up to "count" indexes in the index ring; a room before it that
 * no draw used, still at the ring's head, goes back first. */
static uint32_t *VKR_IndexRoom( vkr_index_room_t *r, int count )
{
	vkr_ring_t *ring = &vkr.slot->indexRing;
	VkDeviceSize offset = 0;
	byte *dst;

	if ( r->ptr && !r->trimmed && ring->used == r->end )
		ring->used = r->offset;
	dst = VKR_RingTake( ring, (VkDeviceSize)count * 4, 4, &offset, "index" );
	r->ptr     = dst;
	r->offset  = offset;
	r->end     = dst ? offset + (VkDeviceSize)count * 4 : 0;
	r->room    = dst ? count : 0;
	r->trimmed = qfalse;
	return (uint32_t *)dst;
}

/* The first draw from a room gives back what it did not use; later ones
 * fit in what is left. */
static qboolean VKR_IndexRoomDraw( vkr_index_room_t *r, int numIndexes, VkDeviceSize *offset )
{
	vkr_ring_t *ring = &vkr.slot->indexRing;

	if ( numIndexes > r->room )
		return qfalse;
	if ( !r->trimmed )
	{
		if ( ring->used == r->end )
		{
			ring->used = r->offset + (VkDeviceSize)numIndexes * 4;
			r->room    = numIndexes;
		}
		r->trimmed = qtrue;
	}
	*offset = r->offset;
	return qtrue;
}

glIndex_t *VKR_ReserveIndexes( void )
{
	if ( !VKR_Ready() )
		return NULL;
	return (glIndex_t *)VKR_IndexRoom( &vkr.tessIndexes, SHADER_MAX_INDEXES );
}

glIndex_t *VKR_ScratchIndexes( int count )
{
	if ( !VKR_Ready() || count <= 0 )
		return NULL;
	return (glIndex_t *)VKR_IndexRoom( &vkr.scratchIndexes, count );
}

static qboolean VKR_Ready( void )
{
	if ( !vkr_active || !vkr.device )
		return qfalse;
	if ( !vkr.frameOpen )
		VKR_BeginFrame();
	return vkr.frameOpen;
}

void VKR_ArrayXyz( const float *xyz, int stride, int count )
{
	VkDeviceSize offset;
	float *dst;
	int i;

	if ( !VKR_Ready() || count <= 0 )
		return;
	/* the stage iterators start here, after deforms and the sky have
	 * rebuilt tess: its indexes are copied afresh */
	if ( xyz == tess.xyz[0] )
		vkr.batch++;
	if ( xyz == vkr.xyzReserved && stride == 16 )
	{
		/* written in place; what the batch did not use goes back, unless
		 * something was taken from the ring after it */
		vkr_ring_t *ring = &vkr.slot->ring;

		if ( vkr.xyzReservedEnd && ring->used == vkr.xyzReservedEnd )
			ring->used = vkr.xyzReservedOffset + (VkDeviceSize)count * 16;
		vkr.xyzReservedEnd   = 0;
		vkr.layout           = VKR_LAYOUT_STREAM;
		vkr.vertexBuffers[0] = ring->buffer;
		vkr.vertexOffsets[0] = vkr.xyzReservedOffset;
		return;
	}
	dst = (float *)VKR_RingAlloc( (VkDeviceSize)count * 16, &offset );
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
	vkr.layout           = VKR_LAYOUT_STREAM;
	vkr.vertexBuffers[0] = vkr.slot->ring.buffer;
	vkr.vertexOffsets[0] = offset;
}

void *VKR_ReserveXyz( void )
{
	VkDeviceSize offset = 0;
	void *dst;

	if ( !VKR_Ready() )
		return NULL;
	/* a reservation no batch used, at the ring's end, goes back first */
	if ( vkr.xyzReservedEnd && vkr.slot->ring.used == vkr.xyzReservedEnd )
		vkr.slot->ring.used = vkr.xyzReservedOffset;
	dst = VKR_RingAlloc( (VkDeviceSize)SHADER_MAX_VERTEXES * 16, &offset );
	vkr.xyzReserved       = dst;
	vkr.xyzReservedOffset = offset;
	vkr.xyzReservedEnd    = dst ? offset + (VkDeviceSize)SHADER_MAX_VERTEXES * 16 : 0;
	return dst;
}

void *VKR_StreamColors( int count )
{
	VkDeviceSize offset = 0;
	void *dst;

	if ( !VKR_Ready() || count <= 0 )
		return NULL;
	dst = VKR_RingAlloc( (VkDeviceSize)count * 4, &offset );
	vkr.streamColors       = dst;
	vkr.streamColorsOffset = offset;
	return dst;
}

void *VKR_StreamTexCoords( int count )
{
	VkDeviceSize offset = 0;
	void *dst;

	if ( !VKR_Ready() || count <= 0 )
		return NULL;
	dst = VKR_RingAlloc( (VkDeviceSize)count * 8, &offset );
	vkr.streamTexCoords       = dst;
	vkr.streamTexCoordsOffset = offset;
	return dst;
}

void VKR_ArrayColors( const byte *rgba, int count )
{
	VkDeviceSize offset;
	byte *dst;

	if ( !VKR_Ready() || count <= 0 )
		return;
	if ( rgba == vkr.streamColors )
	{
		/* computed in place: nothing to copy */
		vkr.vertexBuffers[1] = vkr.slot->ring.buffer;
		vkr.vertexOffsets[1] = vkr.streamColorsOffset;
		return;
	}
	dst = VKR_RingAlloc( (VkDeviceSize)count * 4, &offset );
	if ( !dst )
		return;
	memcpy( dst, rgba, (size_t)count * 4 );
	vkr.vertexBuffers[1] = vkr.slot->ring.buffer;
	vkr.vertexOffsets[1] = offset;
}

void VKR_ArrayColorConst( const byte *rgba, int count )
{
	VkDeviceSize offset;
	uint32_t *dst, c;
	int i;

	if ( !VKR_Ready() || count <= 0 )
		return;
	dst = (uint32_t *)VKR_RingAlloc( (VkDeviceSize)count * 4, &offset );
	if ( !dst )
		return;
	memcpy( &c, rgba, 4 );
	for ( i = 0; i < count; i++ )
		dst[i] = c;
	vkr.vertexBuffers[1] = vkr.slot->ring.buffer;
	vkr.vertexOffsets[1] = offset;
}

void VKR_ArrayTexCoords( const float *st, int stride, int count )
{
	VkDeviceSize offset;
	float *dst;
	int i;

	if ( !VKR_Ready() || count <= 0 )
		return;
	if ( st == vkr.streamTexCoords && stride == 8 )
	{
		vkr.vertexBuffers[2] = vkr.slot->ring.buffer;
		vkr.vertexOffsets[2] = vkr.streamTexCoordsOffset;
		return;
	}
	dst = (float *)VKR_RingAlloc( (VkDeviceSize)count * 8, &offset );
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
	vkr.vertexBuffers[2] = vkr.slot->ring.buffer;
	vkr.vertexOffsets[2] = offset;
}

void VKR_ArrayTexCoordConst( int count )
{
	VkDeviceSize offset;
	byte *dst;

	if ( !VKR_Ready() || count <= 0 )
		return;
	dst = VKR_RingAlloc( (VkDeviceSize)count * 8, &offset );
	if ( !dst )
		return;
	memset( dst, 0, (size_t)count * 8 );
	vkr.vertexBuffers[2] = vkr.slot->ring.buffer;
	vkr.vertexOffsets[2] = offset;
}

void VKR_ArrayWorld( int tcOffset, const byte *constColor )
{
	if ( !VKR_Ready() || !vkr.worldVbo )
		return;
	vkr.vertexBuffers[0] = vkr.worldVbo;
	vkr.vertexOffsets[0] = offsetof( worldVert_t, xyz );
	vkr.vertexBuffers[2] = vkr.worldVbo;
	vkr.vertexOffsets[2] = (VkDeviceSize)tcOffset;
	if ( constColor )
	{
		VkDeviceSize offset;
		byte *dst = VKR_RingAlloc( 4, &offset );

		if ( !dst )
			return;
		memcpy( dst, constColor, 4 );
		vkr.vertexBuffers[1] = vkr.slot->ring.buffer;
		vkr.vertexOffsets[1] = offset;
		vkr.layout = VKR_LAYOUT_WORLD_CONST;
	}
	else
	{
		vkr.vertexBuffers[1] = vkr.worldVbo;
		vkr.vertexOffsets[1] = offsetof( worldVert_t, color );
		vkr.layout = VKR_LAYOUT_WORLD;
	}
}

static void VKR_ToVulkanRect( const int *gl, VkRect2D *r )
{
	int x = gl[0], y = vkr.height - ( gl[1] + gl[3] ), w = gl[2], h = gl[3];

	/* the GL rectangle, flipped, within the image */
	if ( x < 0 ) { w += x; x = 0; }
	if ( y < 0 ) { h += y; y = 0; }
	if ( x + w > vkr.width )  w = vkr.width - x;
	if ( y + h > vkr.height ) h = vkr.height - y;
	r->offset.x      = x;
	r->offset.y      = y;
	r->extent.width  = (uint32_t)( w > 0 ? w : 0 );
	r->extent.height = (uint32_t)( h > 0 ? h : 0 );
}

static qboolean VKR_PrepareDraw( qboolean lines )
{
	VkCommandBuffer cmd = vkr.slot->cmd;
	VkPipeline pipeline;
	vkr_image_t *img;
	VkDescriptorSet sets[2];
	int sampler;

	pipeline = VKR_Pipeline( VKR_Key( vkr.stateBits, vkr.cull, vkr.polygonOffset, vkr.layout, lines ) );
	if ( !pipeline )
		return qfalse;
	if ( pipeline != vkr.boundPipeline )
	{
		vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline );
		vkr.boundPipeline = pipeline;
	}

	img = &vkr.images[vkr.texnum > 0 && vkr.texnum < VKR_MAX_IMAGES ? vkr.texnum : 0];
	if ( !img->set )
		img = &vkr.images[tr.defaultImage ? tr.defaultImage->texnum : 0];
	if ( !img->set )
		return qfalse;
	if ( img->mipmap )
		sampler = vkr.textureMode;
	else
		sampler = VKR_FILTERS - 1;
	if ( img->clamp )
		sampler += VKR_FILTERS;
	sets[0] = img->set;
	sets[1] = vkr.samplerSets[sampler];
	if ( sets[0] != vkr.boundTex || sets[1] != vkr.boundSampler )
	{
		if ( sets[0] != vkr.boundTex )
			vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vkr.pipelineLayout,
				0, sets[1] != vkr.boundSampler ? 2 : 1, sets, 0, NULL );
		else
			vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vkr.pipelineLayout,
				1, 1, &sets[1], 0, NULL );
		vkr.boundTex     = sets[0];
		vkr.boundSampler = sets[1];
	}

	if ( vkr.dirty )
	{
		if ( vkr.dirty & VKR_DIRTY_VIEWPORT )
		{
			VkViewport v;
			v.x        = (float)vkr.viewport[0];
			v.y        = (float)( vkr.height - ( vkr.viewport[1] + vkr.viewport[3] ) );
			v.width    = (float)vkr.viewport[2];
			v.height   = (float)vkr.viewport[3];
			v.minDepth = vkr.depthRange[0];
			v.maxDepth = vkr.depthRange[1];
			vkCmdSetViewport( cmd, 0, 1, &v );
		}
		if ( vkr.dirty & VKR_DIRTY_SCISSOR )
		{
			VkRect2D r;
			VKR_ToVulkanRect( vkr.scissor, &r );
			vkCmdSetScissor( cmd, 0, 1, &r );
		}
		if ( vkr.dirty & VKR_DIRTY_BIAS )
			vkCmdSetDepthBias( cmd, vkr.offsetUnits, 0.0f, vkr.offsetFactor );
		if ( vkr.dirty & VKR_DIRTY_MVP )
		{
			float mvp[16];
			VKR_ComputeMvp( mvp );
			vkCmdPushConstants( cmd, vkr.pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
				0, sizeof( mvp ), mvp );
		}
		if ( vkr.dirty & VKR_DIRTY_TCSCALE )
		{
			float tc[4];
			tc[0] = vkr.tcScale[0];
			tc[1] = vkr.tcScale[1];
			tc[2] = tc[3] = 1.0f;
			vkCmdPushConstants( cmd, vkr.pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
				offsetof( vkr_push_t, tcScale ), sizeof( tc ), tc );
		}
		vkr.dirty = 0;
	}

	if ( memcmp( vkr.vertexBuffers, vkr.boundVertexBuffers, sizeof( vkr.vertexBuffers ) ) ||
		memcmp( vkr.vertexOffsets, vkr.boundVertexOffsets, sizeof( vkr.vertexOffsets ) ) )
	{
		vkCmdBindVertexBuffers( cmd, 0, 3, vkr.vertexBuffers, vkr.vertexOffsets );
		memcpy( vkr.boundVertexBuffers, vkr.vertexBuffers, sizeof( vkr.vertexBuffers ) );
		memcpy( vkr.boundVertexOffsets, vkr.vertexOffsets, sizeof( vkr.vertexOffsets ) );
	}
	return qtrue;
}

void VKR_NewBatch( void )
{
	vkr.batch++;
}

static void VKR_DrawIndexed( const uint32_t *indexes, int numIndexes, qboolean lines )
{
	VkDeviceSize offset;
	uint32_t *dst;

	if ( !VKR_Ready() || numIndexes <= 0 || !vkr.vertexBuffers[0] )
		return;
	if ( indexes && indexes == vkr.tessIndexes.ptr &&
		VKR_IndexRoomDraw( &vkr.tessIndexes, numIndexes, &offset ) )
		;	/* written in place */
	else if ( indexes && indexes == vkr.scratchIndexes.ptr &&
		VKR_IndexRoomDraw( &vkr.scratchIndexes, numIndexes, &offset ) )
		;
	else if ( indexes == tess.indexes && vkr.indexBatch == vkr.batch && vkr.indexCount == numIndexes )
		offset = vkr.indexOffset;
	else
	{
		dst = (uint32_t *)VKR_RingTake( &vkr.slot->indexRing, (VkDeviceSize)numIndexes * 4, 4,
			&offset, "index" );
		if ( !dst )
			return;
		memcpy( dst, indexes, (size_t)numIndexes * 4 );
		if ( indexes == tess.indexes )
		{
			vkr.indexBatch  = vkr.batch;
			vkr.indexCount  = numIndexes;
			vkr.indexOffset = offset;
		}
	}
	if ( !VKR_PrepareDraw( lines ) )
		return;
	vkCmdDrawIndexed( vkr.slot->cmd, (uint32_t)numIndexes, 1, (uint32_t)( offset >> 2 ), 0, 0 );
	vkr.drawn = qtrue;
}

void VKR_DrawElements( int numIndexes, const glIndex_t *indexes )
{
	VKR_DrawIndexed( indexes, numIndexes, qfalse );
}

/* Strips and fans become lists: every pipeline draws lists, and a handful
 * of draws use them. */
void VKR_DrawStrip( int numIndexes, const glIndex_t *indexes )
{
	uint32_t *list;
	int i, n = 0;

	if ( numIndexes < 3 || !( list = VKR_ScratchIndexes( ( numIndexes - 2 ) * 3 ) ) )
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
	VKR_DrawIndexed( list, n, qfalse );
}

void VKR_DrawFan( int numVertexes )
{
	uint32_t *list;
	int i, n = 0;

	if ( numVertexes < 3 || !( list = VKR_ScratchIndexes( ( numVertexes - 2 ) * 3 ) ) )
		return;
	for ( i = 2; i < numVertexes; i++ )
	{
		list[n++] = 0;
		list[n++] = (uint32_t)( i - 1 );
		list[n++] = (uint32_t)i;
	}
	VKR_DrawIndexed( list, n, qfalse );
}

void VKR_DrawLines( int numIndexes, const glIndex_t *indexes )
{
	uint32_t *list;
	int i;

	if ( indexes )
	{
		VKR_DrawIndexed( indexes, numIndexes, qtrue );
		return;
	}
	if ( !( list = VKR_ScratchIndexes( numIndexes ) ) )
		return;
	for ( i = 0; i < numIndexes; i++ )
		list[i] = (uint32_t)i;
	VKR_DrawIndexed( list, numIndexes, qtrue );
}

void VKR_DrawTriangleEdges( int numIndexes, const glIndex_t *indexes )
{
	uint32_t *list;
	int i, n = 0;

	if ( numIndexes < 3 || !( list = VKR_ScratchIndexes( numIndexes / 3 * 6 ) ) )
		return;
	for ( i = 0; i + 2 < numIndexes; i += 3 )
	{
		list[n++] = indexes[i];     list[n++] = indexes[i + 1];
		list[n++] = indexes[i + 1]; list[n++] = indexes[i + 2];
		list[n++] = indexes[i + 2]; list[n++] = indexes[i];
	}
	VKR_DrawIndexed( list, n, qtrue );
}

void VKR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	VkClearAttachment att[2];
	VkClearRect rect;
	uint32_t n = 0;

	if ( !VKR_Ready() )
		return;
	/* the render pass cleared to black and far depth as it began: with
	 * nothing drawn since, a clear to the same over all of it is done */
	VKR_ToVulkanRect( vkr.scissor, &rect.rect );
	if ( !vkr.drawn && rect.rect.offset.x == 0 && rect.rect.offset.y == 0 &&
		(int)rect.rect.extent.width == vkr.width && (int)rect.rect.extent.height == vkr.height )
	{
		depth = qfalse;
		if ( r == 0.0f && g == 0.0f && b == 0.0f && a == 1.0f )
			color = qfalse;
	}
	memset( att, 0, sizeof( att ) );
	if ( color )
	{
		att[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		att[n].colorAttachment = 0;
		att[n].clearValue.color.float32[0] = r;
		att[n].clearValue.color.float32[1] = g;
		att[n].clearValue.color.float32[2] = b;
		att[n].clearValue.color.float32[3] = a;
		n++;
	}
	if ( depth )
	{
		att[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		att[n].clearValue.depthStencil.depth = 1.0f;
		n++;
	}
	if ( !n )
		return;
	/* glClear clears what the scissor lets through */
	rect.baseArrayLayer = 0;
	rect.layerCount     = 1;
	if ( !rect.rect.extent.width || !rect.rect.extent.height )
		return;
	vkCmdClearAttachments( vkr.slot->cmd, n, att, 1, &rect );
}

/*
===============================================================================
init and shutdown
===============================================================================
*/

void VKR_SetInterface( const struct retro_hw_render_interface_vulkan *iface )
{
	vkr.vi = iface;
}

qboolean VKR_HaveInterface( void )
{
	return vkr.vi != NULL;
}

void VKR_SetCacheDir( const char *dir )
{
	Q_strncpyz( vkr.cacheDir, dir ? dir : "", sizeof( vkr.cacheDir ) );
}

static qboolean VKR_AllocSamplerSets( void )
{
	VkDescriptorSetLayout layouts[VKR_SAMPLERS];
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorImageInfo desc[VKR_SAMPLERS];
	VkWriteDescriptorSet writes[VKR_SAMPLERS];
	int i;

	for ( i = 0; i < VKR_SAMPLERS; i++ )
		layouts[i] = vkr.samplerLayout;
	memset( &alloc, 0, sizeof( alloc ) );
	alloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool     = vkr.descPool;
	alloc.descriptorSetCount = VKR_SAMPLERS;
	alloc.pSetLayouts        = layouts;
	if ( vkAllocateDescriptorSets( vkr.device, &alloc, vkr.samplerSets ) != VK_SUCCESS )
		return qfalse;
	memset( writes, 0, sizeof( writes ) );
	for ( i = 0; i < VKR_SAMPLERS; i++ )
	{
		desc[i].sampler     = vkr.samplers[i];
		desc[i].imageView   = VK_NULL_HANDLE;
		desc[i].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet          = vkr.samplerSets[i];
		writes[i].descriptorCount = 1;
		writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER;
		writes[i].pImageInfo      = &desc[i];
	}
	vkUpdateDescriptorSets( vkr.device, VKR_SAMPLERS, writes, 0, NULL );
	return qtrue;
}

static qboolean VKR_MakeSamplers( void )
{
	/* GL_NEAREST .. GL_LINEAR_MIPMAP_LINEAR as minifying filters, the
	 * magnifying one from GL_TextureMode's table, then plain linear */
	static const struct { VkFilter min, mag; VkSamplerMipmapMode mip; qboolean mips; } modes[VKR_FILTERS] = {
		{ VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, qfalse },
		{ VK_FILTER_LINEAR,  VK_FILTER_LINEAR,  VK_SAMPLER_MIPMAP_MODE_NEAREST, qfalse },
		{ VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, qtrue  },
		{ VK_FILTER_LINEAR,  VK_FILTER_LINEAR,  VK_SAMPLER_MIPMAP_MODE_NEAREST, qtrue  },
		{ VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_LINEAR,  qtrue  },
		{ VK_FILTER_LINEAR,  VK_FILTER_LINEAR,  VK_SAMPLER_MIPMAP_MODE_LINEAR,  qtrue  },
		{ VK_FILTER_LINEAR,  VK_FILTER_LINEAR,  VK_SAMPLER_MIPMAP_MODE_NEAREST, qfalse }
	};
	VkSamplerCreateInfo info;
	int i, clamp;

	for ( clamp = 0; clamp < 2; clamp++ )
		for ( i = 0; i < VKR_FILTERS; i++ )
		{
			VkSamplerAddressMode mode = clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
				: VK_SAMPLER_ADDRESS_MODE_REPEAT;

			memset( &info, 0, sizeof( info ) );
			info.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
			info.magFilter    = modes[i].mag;
			info.minFilter    = modes[i].min;
			info.mipmapMode   = modes[i].mip;
			info.addressModeU = mode;
			info.addressModeV = mode;
			info.addressModeW = mode;
			info.maxLod       = modes[i].mips ? VK_LOD_CLAMP_NONE : 0.25f;
			if ( vkCreateSampler( vkr.device, &info, NULL, &vkr.samplers[clamp * VKR_FILTERS + i] ) != VK_SUCCESS )
				return qfalse;
		}
	return qtrue;
}

static VkFormat VKR_PickDepthFormat( void )
{
	/* 24 bits as GL's framebuffer has, so that polygon offset units mean
	 * what they mean there; float where there is no 24-bit depth */
	static const VkFormat formats[] = {
		VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM
	};
	unsigned i;

	for ( i = 0; i < sizeof( formats ) / sizeof( formats[0] ); i++ )
	{
		VkFormatProperties props;

		vkGetPhysicalDeviceFormatProperties( vkr.gpu, formats[i], &props );
		if ( props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT )
			return formats[i];
	}
	return VK_FORMAT_D16_UNORM;
}

static qboolean VKR_MakeRenderPass( void )
{
	VkAttachmentDescription att[2];
	VkAttachmentReference colorRef, depthRef;
	VkSubpassDescription subpass;
	VkSubpassDependency deps[2];
	VkRenderPassCreateInfo info;

	memset( att, 0, sizeof( att ) );
	att[0].format         = VK_FORMAT_R8G8B8A8_UNORM;
	att[0].samples        = VK_SAMPLE_COUNT_1_BIT;
	att[0].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[0].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
	att[0].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
	att[0].finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	att[1].format         = vkr.depthFormat;
	att[1].samples        = VK_SAMPLE_COUNT_1_BIT;
	att[1].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[1].storeOp        = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
	att[1].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	colorRef.attachment = 0;
	colorRef.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	depthRef.attachment = 1;
	depthRef.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	memset( &subpass, 0, sizeof( subpass ) );
	subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount    = 1;
	subpass.pColorAttachments       = &colorRef;
	subpass.pDepthStencilAttachment = &depthRef;

	/* the previous frame's depth, one depth image for every slot; and the
	 * frontend reading the picture afterwards */
	memset( deps, 0, sizeof( deps ) );
	deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
	deps[0].dstSubpass    = 0;
	deps[0].srcStageMask  = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	deps[0].dstStageMask  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	deps[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	deps[1].srcSubpass    = 0;
	deps[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
	deps[1].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	deps[1].dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

	memset( &info, 0, sizeof( info ) );
	info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = 2;
	info.pAttachments    = att;
	info.subpassCount    = 1;
	info.pSubpasses      = &subpass;
	info.dependencyCount = 2;
	info.pDependencies   = deps;
	return vkCreateRenderPass( vkr.device, &info, NULL, &vkr.renderPass ) == VK_SUCCESS;
}

static qboolean VKR_MakeDepth( void )
{
	VkImageCreateInfo image;
	VkImageViewCreateInfo view;
	VkMemoryRequirements req;

	memset( &image, 0, sizeof( image ) );
	image.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType     = VK_IMAGE_TYPE_2D;
	image.format        = vkr.depthFormat;
	image.extent.width  = (uint32_t)vkr.width;
	image.extent.height = (uint32_t)vkr.height;
	image.extent.depth  = 1;
	image.mipLevels     = 1;
	image.arrayLayers   = 1;
	image.samples       = VK_SAMPLE_COUNT_1_BIT;
	image.tiling        = VK_IMAGE_TILING_OPTIMAL;
	image.usage         = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	image.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if ( vkCreateImage( vkr.device, &image, NULL, &vkr.depth ) != VK_SUCCESS )
		return qfalse;
	vkGetImageMemoryRequirements( vkr.device, vkr.depth, &req );
	if ( !VKR_AllocMemory( &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &vkr.depthMemory ) )
		return qfalse;
	vkBindImageMemory( vkr.device, vkr.depth, vkr.depthMemory, 0 );

	memset( &view, 0, sizeof( view ) );
	view.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image    = vkr.depth;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format   = vkr.depthFormat;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = 1;
	return vkCreateImageView( vkr.device, &view, NULL, &vkr.depthView ) == VK_SUCCESS;
}

static qboolean VKR_MakeLayouts( void )
{
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo setInfo;
	VkDescriptorSetLayout sets[2];
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool;
	VkShaderModuleCreateInfo shader;

	memset( &binding, 0, sizeof( binding ) );
	binding.descriptorCount = 1;
	binding.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset( &setInfo, 0, sizeof( setInfo ) );
	setInfo.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	setInfo.bindingCount = 1;
	setInfo.pBindings    = &binding;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	if ( vkCreateDescriptorSetLayout( vkr.device, &setInfo, NULL, &vkr.texLayout ) != VK_SUCCESS )
		return qfalse;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	if ( vkCreateDescriptorSetLayout( vkr.device, &setInfo, NULL, &vkr.samplerLayout ) != VK_SUCCESS )
		return qfalse;

	sets[0] = vkr.texLayout;
	sets[1] = vkr.samplerLayout;
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	push.offset     = 0;
	push.size       = sizeof( vkr_push_t );
	memset( &layout, 0, sizeof( layout ) );
	layout.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount         = 2;
	layout.pSetLayouts            = sets;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if ( vkCreatePipelineLayout( vkr.device, &layout, NULL, &vkr.pipelineLayout ) != VK_SUCCESS )
		return qfalse;

	/* every image a set, those remade while in use a second one */
	sizes[0].type            = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	sizes[0].descriptorCount = VKR_MAX_IMAGES + VKR_MAX_DEFERRED;
	sizes[1].type            = VK_DESCRIPTOR_TYPE_SAMPLER;
	sizes[1].descriptorCount = VKR_SAMPLERS;
	memset( &pool, 0, sizeof( pool ) );
	pool.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets       = VKR_MAX_IMAGES + VKR_MAX_DEFERRED + VKR_SAMPLERS;
	pool.poolSizeCount = 2;
	pool.pPoolSizes    = sizes;
	if ( vkCreateDescriptorPool( vkr.device, &pool, NULL, &vkr.descPool ) != VK_SUCCESS )
		return qfalse;

	memset( &shader, 0, sizeof( shader ) );
	shader.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	shader.codeSize = sizeof( vkr_spirv_generic_vert );
	shader.pCode    = vkr_spirv_generic_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.vertShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_generic_frag );
	shader.pCode    = vkr_spirv_generic_frag;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.fragShader ) != VK_SUCCESS )
		return qfalse;
	return qtrue;
}

static qboolean VKR_MakeUploads( void )
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo alloc;
	VkFenceCreateInfo fence;
	VkCommandBuffer cmds[2];
	int i;

	if ( !VKR_CreateBuffer( VKR_STAGING_HALF * 2, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			&vkr.staging, &vkr.stagingMemory, &vkr.stagingMapped ) )
		return qfalse;
	memset( &pool, 0, sizeof( pool ) );
	pool.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = vkr.vi->queue_index;
	if ( vkCreateCommandPool( vkr.device, &pool, NULL, &vkr.uploadPool ) != VK_SUCCESS )
		return qfalse;
	memset( &alloc, 0, sizeof( alloc ) );
	alloc.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	alloc.commandPool        = vkr.uploadPool;
	alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	alloc.commandBufferCount = 2;
	if ( vkAllocateCommandBuffers( vkr.device, &alloc, cmds ) != VK_SUCCESS )
		return qfalse;
	memset( &fence, 0, sizeof( fence ) );
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	for ( i = 0; i < 2; i++ )
	{
		memset( &vkr.uploads[i], 0, sizeof( vkr.uploads[i] ) );
		vkr.uploads[i].cmd = cmds[i];
		if ( vkCreateFence( vkr.device, &fence, NULL, &vkr.uploads[i].fence ) != VK_SUCCESS )
			return qfalse;
	}
	vkr.upload = 0;
	return qtrue;
}

static void VKR_Destroy( void )
{
	unsigned i;

	if ( !vkr.device )
		return;
	vkDeviceWaitIdle( vkr.device );
	VKR_DestroySlots();
	VKR_FreeImages();
	VKR_DestroyBuffer( &vkr.worldVbo, &vkr.worldVboMemory );
	for ( i = 0; i < VKR_PIPELINE_TABLE; i++ )
		if ( vkr.pipelines[i].pipeline )
			vkDestroyPipeline( vkr.device, vkr.pipelines[i].pipeline, NULL );
	memset( vkr.pipelines, 0, sizeof( vkr.pipelines ) );
	vkr.numPipelines = 0;
	if ( vkr.pipelineCache )
		vkDestroyPipelineCache( vkr.device, vkr.pipelineCache, NULL );
	for ( i = 0; i < 2; i++ )
		if ( vkr.uploads[i].fence )
			vkDestroyFence( vkr.device, vkr.uploads[i].fence, NULL );
	if ( vkr.uploadPool )
		vkDestroyCommandPool( vkr.device, vkr.uploadPool, NULL );
	if ( vkr.stagingMemory )
		vkUnmapMemory( vkr.device, vkr.stagingMemory );
	VKR_DestroyBuffer( &vkr.staging, &vkr.stagingMemory );
	for ( i = 0; i < VKR_SAMPLERS; i++ )
		if ( vkr.samplers[i] )
			vkDestroySampler( vkr.device, vkr.samplers[i], NULL );
	if ( vkr.descPool )
		vkDestroyDescriptorPool( vkr.device, vkr.descPool, NULL );
	if ( vkr.pipelineLayout )
		vkDestroyPipelineLayout( vkr.device, vkr.pipelineLayout, NULL );
	if ( vkr.texLayout )
		vkDestroyDescriptorSetLayout( vkr.device, vkr.texLayout, NULL );
	if ( vkr.samplerLayout )
		vkDestroyDescriptorSetLayout( vkr.device, vkr.samplerLayout, NULL );
	if ( vkr.vertShader )
		vkDestroyShaderModule( vkr.device, vkr.vertShader, NULL );
	if ( vkr.fragShader )
		vkDestroyShaderModule( vkr.device, vkr.fragShader, NULL );
	if ( vkr.renderPass )
		vkDestroyRenderPass( vkr.device, vkr.renderPass, NULL );
	if ( vkr.depthView )
		vkDestroyImageView( vkr.device, vkr.depthView, NULL );
	if ( vkr.depth )
		vkDestroyImage( vkr.device, vkr.depth, NULL );
	if ( vkr.depthMemory )
		vkFreeMemory( vkr.device, vkr.depthMemory, NULL );

	{
		const struct retro_hw_render_interface_vulkan *vi = vkr.vi;
		char cacheDir[MAX_OSPATH];

		Q_strncpyz( cacheDir, vkr.cacheDir, sizeof( cacheDir ) );
		memset( &vkr, 0, sizeof( vkr ) );
		tess.xyz = tess.xyzStorage;
		vkr.vi = vi;
		Q_strncpyz( vkr.cacheDir, cacheDir, sizeof( vkr.cacheDir ) );
	}
}

qboolean VKR_Init( int width, int height )
{
	VkPhysicalDeviceProperties props;

	if ( vkr_active && vkr.device )
		return qtrue;
	if ( !vkr.vi )
	{
		ri.Printf( PRINT_WARNING, "Vulkan: the frontend gave no Vulkan interface\n" );
		return qfalse;
	}

	vulkan_symbol_wrapper_init( vkr.vi->get_instance_proc_addr );
	if ( !vulkan_symbol_wrapper_load_core_instance_symbols( vkr.vi->instance ) ||
		!vulkan_symbol_wrapper_load_core_device_symbols( vkr.vi->device ) )
	{
		ri.Printf( PRINT_WARNING, "Vulkan: loading the entry points failed\n" );
		return qfalse;
	}

	vkr.device = vkr.vi->device;
	vkr.gpu    = vkr.vi->gpu;
	vkr.width  = width;
	vkr.height = height;
	vkGetPhysicalDeviceMemoryProperties( vkr.gpu, &vkr.memProps );
	vkGetPhysicalDeviceProperties( vkr.gpu, &props );
	vkr.nonCoherentAtom = props.limits.nonCoherentAtomSize;
	vkr.depthFormat     = VKR_PickDepthFormat();

	if ( !VKR_MakeRenderPass() || !VKR_MakeDepth() || !VKR_MakeLayouts() ||
		!VKR_MakeSamplers() || !VKR_AllocSamplerSets() || !VKR_MakeUploads() )
	{
		ri.Printf( PRINT_WARNING, "Vulkan: creating the renderer's objects failed\n" );
		VKR_Destroy();
		return qfalse;
	}
	VKR_LoadPipelineCache();

	Q_strncpyz( glConfig.renderer_string, props.deviceName, sizeof( glConfig.renderer_string ) );
	Com_sprintf( glConfig.version_string, sizeof( glConfig.version_string ), "Vulkan %u.%u.%u",
		VK_VERSION_MAJOR( props.apiVersion ), VK_VERSION_MINOR( props.apiVersion ),
		VK_VERSION_PATCH( props.apiVersion ) );
	Q_strncpyz( glConfig.vendor_string, "Vulkan", sizeof( glConfig.vendor_string ) );
	glConfig.maxTextureSize = props.limits.maxImageDimension2D < 4096
		? (int)props.limits.maxImageDimension2D : 4096;

	vkr.tcScale[0] = vkr.tcScale[1] = 1.0f;
	vkr.depthRange[1] = 1.0f;
	vkr.viewport[2] = vkr.scissor[2] = width;
	vkr.viewport[3] = vkr.scissor[3] = height;
	vkr.textureMode = 3;
	vkr_active = qtrue;

	VKR_PrecreateFixedPipelines();
	ri.Printf( PRINT_ALL, "Vulkan renderer on %s\n", props.deviceName );
	return qtrue;
}

void VKR_Shutdown( void )
{
	if ( !vkr_active )
		return;
	if ( vkr.device )
	{
		VKR_DiscardFrame();
		VKR_FlushUploads();
		VKR_SavePipelineCache();
		VKR_Destroy();
	}
	vkr_active = qfalse;
}

/* The device goes; the renderer stays in Vulkan mode, drawing nothing,
 * until the restart that follows the new context's reset makes it again.
 * Its own teardown must not fall back on GL. */
void VKR_ContextDestroyed( void )
{
	if ( vkr.device )
	{
		VKR_DiscardFrame();
		VKR_SavePipelineCache();
		VKR_Destroy();
	}
	vkr.vi = NULL;
}

#endif /* HAVE_VULKAN */
