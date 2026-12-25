/*
===========================================================================
Vulkan backend of renderergl1. See tr_hwr.h.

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

#include "tr_vk_spirv.h"

#define VKR_MAX_SLOTS          16
#define VKR_RING_SIZE          ( 16u << 20 )
#define VKR_INDEX_RING_SIZE    ( 4u << 20 )
#define VKR_STAGING_HALF       ( 8u << 20 )
#define VKR_BLOCK_SIZE         ( 64u << 20 )
#define VKR_MAX_BLOCKS         64
#define VKR_PIPELINE_TABLE     4096
#define VKR_MAX_DEFERRED       64
#define VKR_CACHE_NAME         "vitaquake3_vulkan_pipelines.bin"

typedef struct
{
	VkBuffer        buffer;
	VkDeviceMemory  memory;
	hwr_ring_t      r;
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
	VkDescriptorSet bonesSet;        /* somewhere in the ring */
	struct retro_vulkan_image handoff;

	/* for a frontend's temporal upscaler, made once it asks: this frame's
	 * motion vectors and a copy of its depth, which the upscaler reads
	 * after the depth image has gone on to the next frame */
	VkImage         motion;
	VkDeviceMemory  motionMemory;
	VkImageView     motionView;
	VkImage         depthCopy;
	VkDeviceMemory  depthCopyMemory;
	VkImageView     depthCopyView;
	VkFramebuffer   motionFramebuffer;
	VkDescriptorSet depthSet;
} vkr_slot_t;

/* Where an image is in one of the blocks */
typedef struct
{
	VkDeviceMemory   memory;
	unsigned         at, size;
} vkr_room_t;

typedef struct
{
	VkImage          image;
	VkImageView      view;
	VkDescriptorSet  set;
	vkr_room_t       room;
	int              width, height;
	int              levels;
	int              components;
	qboolean         mipmap;
	qboolean         defined;
} vkr_image_t;

typedef struct
{
	VkDeviceMemory   memory;
	unsigned         size;
	uint32_t         type;
	hwr_heap_t       heap;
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
	vkr_room_t       room;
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
	float            tcPlane[4];
	float            fogEye[4];
} vkr_push_t;

#define VKR_MOTION_FORMAT    VK_FORMAT_R16G16_SFLOAT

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
	/* the same, keeping the depth for the motion vector pass */
	VkRenderPass              renderPassKeep;
	VkRenderPass              framePass;   /* this frame's */

	vkr_slot_t                slots[VKR_MAX_SLOTS];
	uint32_t                  slotMask;
	unsigned                  numSlots;
	vkr_slot_t               *slot;        /* this frame's */
	qboolean                  recording;
	unsigned                  frameCount;

	VkDescriptorSetLayout     texLayout;
	VkDescriptorSetLayout     samplerLayout;
	VkPipelineLayout          pipelineLayout;
	/* for models that bones move, with those where a lightmap is otherwise */
	VkDescriptorSetLayout     bonesLayout;
	VkPipelineLayout          bonesPipelineLayout;
	VkDescriptorPool          descPool;
	VkSampler                 samplers[HWR_SAMPLERS];
	VkDescriptorSet           samplerSets[HWR_SAMPLERS];
	/* a frontend's temporal upscaler: the same with its level of detail
	 * bias, made when it changes; the ones before go once no frame in
	 * flight draws with them */
	float                     maxLodBias;
	qboolean                  haveBias, haveOldBias;
	float                     bias;
	VkSampler                 biasSamplers[HWR_SAMPLERS];
	VkDescriptorSet           biasSets[HWR_SAMPLERS];
	VkSampler                 oldBiasSamplers[HWR_SAMPLERS];
	VkDescriptorSet           oldBiasSets[HWR_SAMPLERS];
	unsigned                  oldBiasFrame;
	const VkDescriptorSet    *activeSamplerSets;   /* this frame's */
	VkShaderModule            vertShader;
	VkShaderModule            lightShader;
	VkShaderModule            fogShader;
	VkShaderModule            lightmappedVertShader;
	VkShaderModule            lightmappedFragShader;
	VkShaderModule            fragShader;
	VkPipelineCache           pipelineCache;
	qboolean                  pipelineCacheDirty;
	char                      cacheDir[MAX_OSPATH];

	vkr_pipeline_slot_t       pipelines[VKR_PIPELINE_TABLE];
	unsigned                  numPipelines;

	vkr_image_t               images[HWR_MAX_IMAGES];
	vkr_block_t               blocks[VKR_MAX_BLOCKS];
	unsigned                  numBlocks;
	vkr_deferred_t            deferred[VKR_MAX_DEFERRED];
	unsigned                  numDeferred;

	/* uploads */
	VkCommandPool             uploadPool;
	VkBuffer                  staging;
	VkDeviceMemory            stagingMemory;
	byte                     *stagingMapped;
	vkr_upload_t              uploads[2];
	int                       upload;

	/* world VBO */
	VkShaderModule            modelShader;
	VkShaderModule            modelFogShader;
	VkShaderModule            bonesShader;
	VkShaderModule            bonesFogShader;
	VkBuffer                  modelVbo;
	VkDeviceMemory            modelVboMemory;
	VkBuffer                  worldVbo;
	VkDeviceMemory            worldVboMemory;

	/* what the command buffer has bound */
	VkPipeline                boundPipeline;
	VkDescriptorSet           boundTex;
	VkDescriptorSet           boundSampler;
	unsigned                  boundBones;       /* hwr.bonesSerial, or 0 */
	VkDescriptorSet           boundLightmap;
	VkDescriptorSet           boundLightmapSampler;
	int                       boundIndexSrc;    /* HWR_SRC_* */
	VkBuffer                  boundVertexBuffers[4];
	VkDeviceSize              boundVertexOffsets[4];

	/* the motion vector pass, made when a frontend's upscaler first asks */
	qboolean                  motionReady;
	qboolean                  motionFailed;
	VkRenderPass              motionPass;
	VkDescriptorSetLayout     motionSetLayout;
	VkPipelineLayout          motionLayout;
	VkDescriptorPool          motionPool;
	VkSampler                 motionSampler;
	VkPipelineLayout          motionBonesLayout;   /* two of vkr.bonesLayout */
	VkShaderModule            motionShaders[6];
	VkPipeline                cameraPipeline;
	VkPipeline                entityPipelines[HWR_MOTION_KINDS][3];   /* by HWR_MOTION_*, by cull */
} vkr;


/*
===============================================================================
helpers
===============================================================================
*/

static void VKR_Fail( const char *what, VkResult res )
{
	Com_RefPrintf( PRINT_WARNING, "Vulkan: %s failed (%d)\n", what, (int)res );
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

/* Device memory for images, from big blocks */
static qboolean VKR_BlockAlloc( const VkMemoryRequirements *req, vkr_room_t *room )
{
	int type = VKR_MemoryType( req->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
	unsigned i;
	vkr_block_t *b;
	VkMemoryRequirements blockReq;

	if ( type < 0 )
		type = VKR_MemoryType( req->memoryTypeBits, 0 );
	if ( type < 0 )
		return qfalse;

	for ( i = 0; i < vkr.numBlocks; i++ )
	{
		b = &vkr.blocks[i];
		if ( b->type == (uint32_t)type && req->size <= b->size &&
			HWR_HeapTake( &b->heap, (unsigned)req->size, (unsigned)req->alignment, &room->at ) )
		{
			room->memory = b->memory;
			room->size   = (unsigned)req->size;
			return qtrue;
		}
	}
	if ( vkr.numBlocks == VKR_MAX_BLOCKS || req->size > 0x80000000u )
		return qfalse;

	b = &vkr.blocks[vkr.numBlocks];
	blockReq = *req;
	blockReq.size = req->size > VKR_BLOCK_SIZE ? req->size : VKR_BLOCK_SIZE;
	blockReq.memoryTypeBits = 1u << type;
	if ( !VKR_AllocMemory( &blockReq, 0, &b->memory ) )
		return qfalse;
	b->size = (unsigned)blockReq.size;
	b->type = (uint32_t)type;
	vkr.numBlocks++;
	HWR_HeapInit( &b->heap, b->size );
	room->memory = b->memory;
	room->size   = (unsigned)req->size;
	return HWR_HeapTake( &b->heap, room->size, (unsigned)req->alignment, &room->at );
}

static void VKR_BlockFree( const vkr_room_t *room )
{
	unsigned i;

	for ( i = 0; i < vkr.numBlocks; i++ )
		if ( vkr.blocks[i].memory == room->memory )
		{
			HWR_HeapGive( &vkr.blocks[i].heap, room->at, room->size );
			return;
		}
}

static void VKR_FreeImage( VkImage image, VkImageView view, VkDescriptorSet set, const vkr_room_t *room )
{
	if ( set )
		vkFreeDescriptorSets( vkr.device, vkr.descPool, 1, &set );
	if ( view )
		vkDestroyImageView( vkr.device, view, NULL );
	if ( image )
		vkDestroyImage( vkr.device, image, NULL );
	if ( room->memory )
		VKR_BlockFree( room );
}

/*
===============================================================================
matrices
===============================================================================
*/

/* GL's clip space to Vulkan's: y down, depth 0..1 */
static const float vkr_clipCorrection[16] = {
	1.0f,  0.0f, 0.0f, 0.0f,
	0.0f, -1.0f, 0.0f, 0.0f,
	0.0f,  0.0f, 0.5f, 0.0f,
	0.0f,  0.0f, 0.5f, 1.0f
};

/*
===============================================================================
state
===============================================================================
*/

/*
===============================================================================
pipelines
===============================================================================
*/

static const VkBlendFactor vkr_blendFactors[] = {
	VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE,
	VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
	VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
	VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
	VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
	VK_BLEND_FACTOR_SRC_ALPHA_SATURATE
};

static VkBlendFactor VKR_BlendFactor( uint32_t key, qboolean src )
{
	return vkr_blendFactors[HWR_BlendFactor( key, src )];
}

/* model.vert's: the frame, the one before, the texture coordinates, and the
 * nine vectors, of which the whole draw has one set */
static void VKR_ModelInput( VkPipelineVertexInputStateCreateInfo *input,
	VkVertexInputBindingDescription *bindings, VkVertexInputAttributeDescription *attribs )
{
	int i;

	for ( i = 0; i < 4; i++ )
	{
		bindings[i].binding   = (uint32_t)i;
		bindings[i].stride    = i == 3 ? HWR_MODEL_VECTORS * 16 : 8;
		bindings[i].inputRate = i == 3 ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
	}
	for ( i = 0; i < 2; i++ )
	{
		VkVertexInputAttributeDescription *a = &attribs[i * 3];

		a[0].location = i * 3;     a[0].binding = i; a[0].format = VK_FORMAT_R16G16B16A16_SNORM; a[0].offset = 0;
		a[1].location = i * 3 + 1; a[1].binding = i; a[1].format = VK_FORMAT_R8G8B8A8_UNORM;     a[1].offset = 4;
	}
	attribs[2].location = 2; attribs[2].binding = 2; attribs[2].format = VK_FORMAT_R32G32_SFLOAT; attribs[2].offset = 0;
	for ( i = 0; i < HWR_MODEL_VECTORS; i++ )
	{
		attribs[5 + i].location = (uint32_t)( 5 + i );
		attribs[5 + i].binding  = 3;
		attribs[5 + i].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
		attribs[5 + i].offset   = (uint32_t)( i * 16 );
	}
	input->vertexBindingDescriptionCount   = 4;
	input->vertexAttributeDescriptionCount = 5 + HWR_MODEL_VECTORS;
}

/* The same with BONES: hwr_skin_t and the vectors */
static void VKR_BonesInput( VkPipelineVertexInputStateCreateInfo *input,
	VkVertexInputBindingDescription *bindings, VkVertexInputAttributeDescription *attribs )
{
	int i;

	bindings[0].binding   = 0;
	bindings[0].stride    = sizeof( hwr_skin_t );
	bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	bindings[1].binding   = 3;
	bindings[1].stride    = HWR_MODEL_VECTORS * 16;
	bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
	for ( i = 0; i < 7 + HWR_MODEL_VECTORS; i++ )
	{
		attribs[i].location = (uint32_t)i;
		attribs[i].binding  = i < 7 ? 0 : 3;
		attribs[i].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
		attribs[i].offset   = (uint32_t)( i < 7 ? i * 16 : ( i - 7 ) * 16 );
	}
	attribs[4].format = VK_FORMAT_R32G32B32_SFLOAT; attribs[4].offset = offsetof( hwr_skin_t, normal );
	attribs[5].format = VK_FORMAT_R32G32_SFLOAT;    attribs[5].offset = offsetof( hwr_skin_t, st );
	attribs[6].format = VK_FORMAT_R8G8B8A8_UINT;    attribs[6].offset = offsetof( hwr_skin_t, bones );
	input->vertexBindingDescriptionCount   = 2;
	input->vertexAttributeDescriptionCount = 7 + HWR_MODEL_VECTORS;
}

static VkPipeline VKR_CreatePipeline( uint32_t key )
{
	VkPipelineShaderStageCreateInfo        stages[2];
	VkSpecializationMapEntry               specEntry;
	VkSpecializationInfo                   spec;
	int                                    alphaTest = HWR_KEY_ATEST( key );
	int                                    layout    = HWR_KEY_LAYOUT( key );
	VkVertexInputBindingDescription        bindings[4];
	VkVertexInputAttributeDescription      attribs[7 + HWR_MODEL_VECTORS];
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
	stages[0].module = ( key & HWR_KEY_BONES ) ? ( ( key & HWR_KEY_FOG ) ? vkr.bonesFogShader : vkr.bonesShader )
		: ( key & HWR_KEY_MODEL ) ? ( ( key & HWR_KEY_FOG ) ? vkr.modelFogShader : vkr.modelShader )
		: ( key & HWR_KEY_LIGHTMAPPED ) ? vkr.lightmappedVertShader : ( key & HWR_KEY_FOG ) ? vkr.fogShader
		: layout == HWR_LAYOUT_WORLD_LIGHT ? vkr.lightShader : vkr.vertShader;
	stages[0].pName  = "main";
	stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = ( key & HWR_KEY_LIGHTMAPPED ) ? vkr.lightmappedFragShader : vkr.fragShader;
	stages[1].pName  = "main";
	stages[1].pSpecializationInfo = &spec;

	bindings[0].binding = 0;
	bindings[1].binding = 1;
	bindings[2].binding = 2;
	bindings[0].inputRate = bindings[1].inputRate = bindings[2].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	if ( layout == HWR_LAYOUT_STREAM )
	{
		bindings[0].stride = 16;
		bindings[1].stride = 4;
		bindings[2].stride = 8;
	}
	else
	{
		bindings[0].stride = sizeof( worldVert_t );
		bindings[1].stride = layout == HWR_LAYOUT_WORLD ? sizeof( worldVert_t ) : 0;
		bindings[2].stride = sizeof( worldVert_t );
	}
	attribs[0].location = 0; attribs[0].binding = 0; attribs[0].format = VK_FORMAT_R32G32B32_SFLOAT; attribs[0].offset = 0;
	attribs[1].location = 1; attribs[1].binding = 1; attribs[1].format = VK_FORMAT_R8G8B8A8_UNORM;   attribs[1].offset = 0;
	attribs[2].location = 2; attribs[2].binding = 2; attribs[2].format = VK_FORMAT_R32G32_SFLOAT;
	if ( key & HWR_KEY_LIGHTMAPPED )
		attribs[2].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	attribs[2].offset = ( key & HWR_KEY_TC_LIGHTMAP ) ? (uint32_t)HWR_TC_LIGHTMAP_SHIFT : 0;
	memset( &vertexInput, 0, sizeof( vertexInput ) );
	vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertexInput.vertexBindingDescriptionCount   = 3;
	vertexInput.pVertexBindingDescriptions      = bindings;
	vertexInput.vertexAttributeDescriptionCount = 3;
	vertexInput.pVertexAttributeDescriptions    = attribs;

	if ( key & HWR_KEY_BONES )
		VKR_BonesInput( &vertexInput, bindings, attribs );
	else if ( key & HWR_KEY_MODEL )
		VKR_ModelInput( &vertexInput, bindings, attribs );

	memset( &inputAssembly, 0, sizeof( inputAssembly ) );
	inputAssembly.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	inputAssembly.topology = ( key & HWR_KEY_LINES ) ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
		: VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset( &viewportState, 0, sizeof( viewportState ) );
	viewportState.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewportState.viewportCount = 1;
	viewportState.scissorCount  = 1;

	memset( &raster, 0, sizeof( raster ) );
	raster.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	switch ( HWR_KEY_CULL( key ) )
	{
	case HWR_CULL_FRONT: raster.cullMode = VK_CULL_MODE_FRONT_BIT; break;
	case HWR_CULL_BACK:  raster.cullMode = VK_CULL_MODE_BACK_BIT;  break;
	default:             raster.cullMode = VK_CULL_MODE_NONE;      break;
	}
	/* GL's counter-clockwise front faces: the y flip keeps the picture, and
	 * with it how a triangle winds on screen */
	raster.frontFace       = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.depthBiasEnable = ( key & HWR_KEY_POLYOFFSET ) ? VK_TRUE : VK_FALSE;
	raster.lineWidth       = 1.0f;

	memset( &multisample, 0, sizeof( multisample ) );
	multisample.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	memset( &depthStencil, 0, sizeof( depthStencil ) );
	depthStencil.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depthStencil.depthTestEnable  = ( key & HWR_KEY_NODEPTHTEST ) ? VK_FALSE : VK_TRUE;
	depthStencil.depthWriteEnable = ( key & HWR_KEY_DEPTHMASK ) ? VK_TRUE : VK_FALSE;
	depthStencil.depthCompareOp   = ( key & HWR_KEY_DEPTHEQUAL ) ? VK_COMPARE_OP_EQUAL
		: VK_COMPARE_OP_LESS_OR_EQUAL;
	depthStencil.maxDepthBounds   = 1.0f;

	memset( &blendAttachment, 0, sizeof( blendAttachment ) );
	blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
		VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	if ( key & HWR_KEY_BLEND_MASK )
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
	info.layout              = ( key & HWR_KEY_BONES ) ? vkr.bonesPipelineLayout : vkr.pipelineLayout;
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

static void VKR_SavePipelineCache( void )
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

/* The queue is in use for the wait, and a threaded frontend presents to it. */
static void VKR_WaitDevice( void )
{
	vkr.vi->lock_queue( vkr.vi->handle );
	vkDeviceWaitIdle( vkr.device );
	vkr.vi->unlock_queue( vkr.vi->handle );
}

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

static void VKR_Defer( const vkr_image_t *img )
{
	vkr_deferred_t *d;

	if ( vkr.numDeferred == VKR_MAX_DEFERRED )
	{
		/* never at the rates images are remade; better a stall than a leak */
		VKR_WaitDevice();
		while ( vkr.numDeferred )
		{
			d = &vkr.deferred[--vkr.numDeferred];
			VKR_FreeImage( d->image, d->view, d->set, &d->room );
		}
	}
	d = &vkr.deferred[vkr.numDeferred++];
	d->frame = vkr.frameCount + vkr.numSlots + 1;
	d->image = img->image;
	d->view  = img->view;
	d->set   = img->set;
	d->room  = img->room;
}

static void VKR_RunDeferred( qboolean all )
{
	unsigned i = 0;

	while ( i < vkr.numDeferred )
	{
		vkr_deferred_t *d = &vkr.deferred[i];

		if ( !all && (int)( vkr.frameCount - d->frame ) < 0 )
		{
			i++;
			continue;
		}
		VKR_FreeImage( d->image, d->view, d->set, &d->room );
		*d = vkr.deferred[--vkr.numDeferred];
	}
}

static qboolean VKR_MakeImage( vkr_image_t *img )
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements req;
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorImageInfo desc;
	VkWriteDescriptorSet write;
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
	if ( !VKR_BlockAlloc( &req, &img->room ) )
	{
		Com_RefPrintf( PRINT_WARNING, "Vulkan: out of image memory\n" );
		return qfalse;
	}
	vkBindImageMemory( vkr.device, img->image, img->room.memory, img->room.at );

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

static void VKR_UploadImage( int texnum, const byte *rgba, int width, int height,
		qboolean mipmap, int components )
{
	vkr_image_t *img;
	int levels = 1;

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

	if ( img->image && img->width == width && img->height == height && img->levels == levels &&
		img->components == components )
	{
		VKR_FillImage( img, rgba );
		return;
	}
	if ( img->image )
		VKR_Defer( img );

	memset( img, 0, sizeof( *img ) );
	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	if ( !VKR_MakeImage( img ) )
	{
		VKR_FreeImage( img->image, img->view, img->set, &img->room );
		memset( img, 0, sizeof( *img ) );
		return;
	}
	VKR_FillImage( img, rgba );
}

static void VKR_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	vkr_image_t *img;

	img = &vkr.images[texnum];
	if ( !img->image || img->width != width || img->height != height )
	{
		VKR_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	VKR_FillImage( img, rgba );
}

/* With the device idle */
static void VKR_FreeImages( const byte *keep )
{
	int i;
	unsigned b = 0;

	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
	{
		vkr_image_t *img = &vkr.images[i];

		if ( !img->image || ( keep && keep[i] ) )
			continue;
		VKR_FreeImage( img->image, img->view, img->set, &img->room );
		memset( img, 0, sizeof( *img ) );
	}
	VKR_RunDeferred( qtrue );
	while ( b < vkr.numBlocks )
	{
		if ( vkr.blocks[b].heap.numUsed )
		{
			b++;
			continue;
		}
		vkFreeMemory( vkr.device, vkr.blocks[b].memory, NULL );
		vkr.blocks[b] = vkr.blocks[--vkr.numBlocks];
	}
}

static qboolean VKR_MakeSamplersFor( float bias, VkSampler *samplers );
static qboolean VKR_AllocSamplerSetsFor( const VkSampler *samplers, VkDescriptorSet *sets );

/* A frame recorded and not yet handed over is dropped: what it drew with
 * is about to go. The next frame starts another. */
static void VKR_DiscardFrame( void )
{
	if ( !vkr.recording )
		return;
	vkCmdEndRenderPass( vkr.slot->cmd );
	vkEndCommandBuffer( vkr.slot->cmd );
	vkr.recording = qfalse;
}

static void VKR_DestroyImages( const byte *keep )
{
	VKR_DiscardFrame();
	VKR_FlushUploads();
	VKR_WaitDevice();
	VKR_FreeImages( keep );
	vkr.boundTex = vkr.boundSampler = VK_NULL_HANDLE;
	vkr.boundLightmap = vkr.boundLightmapSampler = VK_NULL_HANDLE;
	vkr.boundBones = 0;
}

/*
===============================================================================
world VBO
===============================================================================
*/

/* What goes into a buffer of the GPU's own, a piece at a time */
static void VKR_FillBuffer( VkBuffer buffer, int at, const void *data, int size )
{
	int done, n;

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
		copy.dstOffset = (VkDeviceSize)( at + done );
		copy.size      = (VkDeviceSize)n;
		vkCmdCopyBuffer( cmd, vkr.staging, buffer, 1, &copy );
	}
}

static qboolean VKR_MakeVbo( int size, VkBuffer *buffer, VkDeviceMemory *memory )
{
	return VKR_CreateBuffer( (VkDeviceSize)size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
		VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer, memory, NULL );
}

/* It is filled: draws read it from now on */
static void VKR_VboReady( VkBuffer buffer )
{
	VkBufferMemoryBarrier b;

	memset( &b, 0, sizeof( b ) );
	b.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	b.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
	b.dstAccessMask       = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.buffer              = buffer;
	b.size                = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier( VKR_UploadCmd(), VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 0, NULL, 1, &b, 0, NULL );
}

/* Only at a map change or shutdown, the frame dropped first */
static void VKR_DestroyVbo( VkBuffer *buffer, VkDeviceMemory *memory )
{
	if ( !*buffer )
		return;
	VKR_FlushUploads();
	VKR_WaitDevice();
	VKR_DestroyBuffer( buffer, memory );
}

static void VKR_DestroyWorldVbo( void )
{
	VKR_DestroyVbo( &vkr.worldVbo, &vkr.worldVboMemory );
}

static qboolean VKR_CreateWorldVbo( const void *data, int size )
{
	VKR_DestroyWorldVbo();
	if ( !VKR_MakeVbo( size, &vkr.worldVbo, &vkr.worldVboMemory ) )
		return qfalse;
	VKR_FillBuffer( vkr.worldVbo, 0, data, size );
	VKR_VboReady( vkr.worldVbo );
	return qtrue;
}

static void VKR_DestroyModelVbo( void )
{
	VKR_DestroyVbo( &vkr.modelVbo, &vkr.modelVboMemory );
	vkr.boundIndexSrc = -1;
}

static qboolean VKR_CreateModelVbo( int size )
{
	VKR_DestroyModelVbo();
	return VKR_MakeVbo( size, &vkr.modelVbo, &vkr.modelVboMemory );
}

static void VKR_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	int i;

	for ( i = 0; i < numParts; i++ )
		VKR_FillBuffer( vkr.modelVbo, parts[i].at, parts[i].data, parts[i].size );
	VKR_VboReady( vkr.modelVbo );
}

static qboolean VKR_HaveWorldVbo( void )
{
	return vkr.worldVbo != VK_NULL_HANDLE;
}

/*
===============================================================================
frames
===============================================================================
*/

static void VKR_DestroyMotionSlot( vkr_slot_t *s );
static qboolean VKR_MakeMotionSlot( vkr_slot_t *s );
static void VKR_MotionPass( vkr_slot_t *s );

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
		if ( s->bonesSet )
			vkFreeDescriptorSets( vkr.device, vkr.descPool, 1, &s->bonesSet );
		if ( s->pool )
			vkDestroyCommandPool( vkr.device, s->pool, NULL );
		VKR_DestroyMotionSlot( s );
	}
	if ( vkr.motionPool )
		vkResetDescriptorPool( vkr.device, vkr.motionPool, 0 );
	memset( vkr.slots, 0, sizeof( vkr.slots ) );
	vkr.slot = NULL;
	vkr.numSlots = 0;
	vkr.slotMask = 0;
}

static qboolean VKR_MakeRing( vkr_ring_t *ring, VkDeviceSize size )
{
	byte *mapped = NULL;

	/* cached: the stages compute their colours and texture coordinates in
	 * it and read them back as they go (alpha after colour, tcMods, fog) */
	if ( !VKR_CreateBuffer( size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
			VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
			VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &ring->buffer, &ring->memory, &mapped ) &&
		!VKR_CreateBuffer( size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
			VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			&ring->buffer, &ring->memory, &mapped ) )
	{
		HWR_RingReset( &ring->r, NULL, 0 );
		return qfalse;
	}
	HWR_RingReset( &ring->r, mapped, (size_t)size );
	return qtrue;
}

/* The slot's ring, for the bones that are in it: what of it is a draw's own */
static qboolean VKR_WriteBonesSet( vkr_slot_t *s )
{
	VkDescriptorBufferInfo buffer;
	VkWriteDescriptorSet write;

	if ( !s->ring.buffer )
		return qfalse;
	if ( !s->bonesSet )
	{
		VkDescriptorSetAllocateInfo alloc;

		memset( &alloc, 0, sizeof( alloc ) );
		alloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		alloc.descriptorPool     = vkr.descPool;
		alloc.descriptorSetCount = 1;
		alloc.pSetLayouts        = &vkr.bonesLayout;
		if ( vkAllocateDescriptorSets( vkr.device, &alloc, &s->bonesSet ) != VK_SUCCESS )
			return qfalse;
	}
	buffer.buffer = s->ring.buffer;
	buffer.offset = 0;
	buffer.range  = HWR_BONES_SIZE;
	memset( &write, 0, sizeof( write ) );
	write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet          = s->bonesSet;
	write.descriptorCount = 1;
	write.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	write.pBufferInfo     = &buffer;
	vkUpdateDescriptorSets( vkr.device, 1, &write, 0, NULL );
	return qtrue;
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
			!VKR_MakeRing( &s->indexRing, VKR_INDEX_RING_SIZE ) || !VKR_WriteBonesSet( s ) )
			return qfalse;
		if ( vkr.motionReady && !VKR_MakeMotionSlot( s ) )
			return qfalse;
		vkr.numSlots++;
	}
	vkr.slotMask = mask;
	return qtrue;
}

/* A ring that ran out last time this slot drew comes back twice the size. */
static qboolean VKR_RenewRing( vkr_ring_t *ring, VkDeviceSize initial )
{
	qboolean another = qfalse;

	if ( ring->r.overflowed )
	{
		VkDeviceSize size = (VkDeviceSize)ring->r.size * 2;

		vkUnmapMemory( vkr.device, ring->memory );
		VKR_DestroyBuffer( &ring->buffer, &ring->memory );
		if ( !VKR_MakeRing( ring, size ) )
			VKR_MakeRing( ring, initial );
		another = qtrue;
	}
	HWR_RingReset( &ring->r, ring->r.mapped, ring->r.size );
	return another;
}

static void VKR_FreeSamplerTable( VkSampler *samplers, VkDescriptorSet *sets )
{
	int i;

	vkFreeDescriptorSets( vkr.device, vkr.descPool, HWR_SAMPLERS, sets );
	for ( i = 0; i < HWR_SAMPLERS; i++ )
		if ( samplers[i] )
			vkDestroySampler( vkr.device, samplers[i], NULL );
	memset( samplers, 0, sizeof( VkSampler ) * HWR_SAMPLERS );
	memset( sets, 0, sizeof( VkDescriptorSet ) * HWR_SAMPLERS );
}

/* The samplers this frame draws with: the plain ones, or ones with a
 * frontend's temporal upscaler's level of detail bias, made when it asks
 * for another. A set replaced goes once no frame in flight can use it. */
static void VKR_PickSamplers( float bias )
{
	if ( bias > vkr.maxLodBias )
		bias = vkr.maxLodBias;
	if ( bias < -vkr.maxLodBias )
		bias = -vkr.maxLodBias;
	if ( vkr.haveOldBias && vkr.frameCount - vkr.oldBiasFrame > vkr.numSlots )
	{
		VKR_FreeSamplerTable( vkr.oldBiasSamplers, vkr.oldBiasSets );
		vkr.haveOldBias = qfalse;
	}
	vkr.activeSamplerSets = vkr.samplerSets;
	if ( bias == 0.0f )
		return;
	if ( !vkr.haveBias || vkr.bias != bias )
	{
		/* (the one before still in flight: these frames go unbiased) */
		if ( vkr.haveOldBias )
			return;
		if ( vkr.haveBias )
		{
			memcpy( vkr.oldBiasSamplers, vkr.biasSamplers, sizeof( vkr.biasSamplers ) );
			memcpy( vkr.oldBiasSets, vkr.biasSets, sizeof( vkr.biasSets ) );
			memset( vkr.biasSamplers, 0, sizeof( vkr.biasSamplers ) );
			vkr.oldBiasFrame = vkr.frameCount;
			vkr.haveOldBias  = qtrue;
			vkr.haveBias     = qfalse;
		}
		if ( !VKR_MakeSamplersFor( bias, vkr.biasSamplers ) ||
			!VKR_AllocSamplerSetsFor( vkr.biasSamplers, vkr.biasSets ) )
		{
			int i;
			for ( i = 0; i < HWR_SAMPLERS; i++ )
				if ( vkr.biasSamplers[i] )
					vkDestroySampler( vkr.device, vkr.biasSamplers[i], NULL );
			memset( vkr.biasSamplers, 0, sizeof( vkr.biasSamplers ) );
			return;
		}
		vkr.bias     = bias;
		vkr.haveBias = qtrue;
	}
	vkr.activeSamplerSets = vkr.biasSets;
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
			Com_RefPrintf( PRINT_WARNING, "Vulkan: making the frame resources failed\n" );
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
	VKR_RunDeferred( qfalse );

	s = &vkr.slots[index];
	if ( VKR_RenewRing( &s->ring, VKR_RING_SIZE ) )
		VKR_WriteBonesSet( s );
	VKR_RenewRing( &s->indexRing, VKR_INDEX_RING_SIZE );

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
	/* the motion vector pass after it reads the depth */
	vkr.framePass                 = UPS_Active() && vkr.motionReady ? vkr.renderPassKeep : vkr.renderPass;
	pass.renderPass               = vkr.framePass;
	pass.framebuffer              = s->framebuffer;
	pass.renderArea.extent.width  = (uint32_t)vkr.width;
	pass.renderArea.extent.height = (uint32_t)vkr.height;
	pass.clearValueCount          = 2;
	pass.pClearValues             = clear;
	vkCmdBeginRenderPass( s->cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );
	vkCmdSetDepthBias( s->cmd, 0.0f, 0.0f, 0.0f );
	/* every draw's indexes are in this one buffer */
	vkCmdBindIndexBuffer( s->cmd, s->indexRing.buffer, 0, VK_INDEX_TYPE_UINT32 );
	/* the textures' level of detail bias, the frame's */
	VKR_PickSamplers( hwr.lodBias );

	vkr.slot          = s;
	vkr.recording     = qtrue;
	vkr.boundPipeline = VK_NULL_HANDLE;
	vkr.boundTex      = VK_NULL_HANDLE;
	vkr.boundSampler  = VK_NULL_HANDLE;
	vkr.boundLightmap = vkr.boundLightmapSampler = VK_NULL_HANDLE;
	vkr.boundBones = 0;
	vkr.boundIndexSrc = HWR_SRC_RING;
	memset( vkr.boundVertexBuffers, 0, sizeof( vkr.boundVertexBuffers ) );
	hwr.vring     = &s->ring.r;
	hwr.iring     = &s->indexRing.r;
	hwr.frameOpen = qtrue;
}

static qboolean VKR_Present( void )
{
	vkr_slot_t *s = vkr.slot;

	if ( !vkr.recording )
		return qfalse;
	vkCmdEndRenderPass( s->cmd );
	/* a frontend's temporal upscaler: the frame's motion vectors and depth */
	if ( vkr.framePass == vkr.renderPassKeep && UPS_Active() )
		VKR_MotionPass( s );
	vkEndCommandBuffer( s->cmd );
	vkr.recording = qfalse;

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

static void VKR_ToVulkanRect( const int *gl, VkRect2D *r )
{
	int x, y, w, h;

	HWR_TopDownRect( gl, &x, &y, &w, &h );
	r->offset.x      = x;
	r->offset.y      = y;
	r->extent.width  = (uint32_t)w;
	r->extent.height = (uint32_t)h;
}

static qboolean VKR_PrepareDraw( qboolean lines )
{
	VkCommandBuffer cmd = vkr.slot->cmd;
	VkPipeline pipeline;
	vkr_image_t *img;
	VkDescriptorSet sets[2];
	int sampler;

	VkBuffer buffers[4];
	VkDeviceSize offsets[4];
	int n;
	int i;

	pipeline = VKR_Pipeline( HWR_Key( hwr.stateBits, hwr.cull, hwr.polygonOffset, hwr.layout, lines ) );
	if ( !pipeline )
		return qfalse;
	if ( pipeline != vkr.boundPipeline )
	{
		vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline );
		vkr.boundPipeline = pipeline;
	}

	i = hwr.texnum > 0 && hwr.texnum < HWR_MAX_IMAGES ? hwr.texnum : 0;
	if ( !vkr.images[i].set )
		i = ( tr.defaultImage ? tr.defaultImage->texnum : 0 );
	img = &vkr.images[i];
	if ( !img->set )
		return qfalse;
	sampler = HWR_Sampler( i, img->mipmap );
	sets[0] = img->set;
	sets[1] = vkr.activeSamplerSets[sampler];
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
	if ( hwr.layout & HWR_LAYOUT_LIGHTMAPPED )
	{
		i = hwr.lightmapTexnum > 0 && hwr.lightmapTexnum < HWR_MAX_IMAGES ? hwr.lightmapTexnum : 0;
		if ( !vkr.images[i].set )
			i = ( tr.whiteImage ? tr.whiteImage->texnum : 0 );
		sets[0] = vkr.images[i].set;
		sets[1] = vkr.activeSamplerSets[HWR_Sampler( i, vkr.images[i].mipmap )];
		if ( sets[0] != vkr.boundLightmap || sets[1] != vkr.boundLightmapSampler )
		{
			vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vkr.pipelineLayout,
				2, sets[1] != vkr.boundLightmapSampler ? 2 : 1, sets, 0, NULL );
			vkr.boundLightmap        = sets[0];
			vkr.boundLightmapSampler = sets[1];
			vkr.boundBones           = 0;
		}
	}
	else if ( ( hwr.layout & HWR_LAYOUT_BONES ) && hwr.bonesSerial != vkr.boundBones )
	{
		/* where the lightmap's are: those go (the sets before them, and the
		 * constants, are the same in both layouts) */
		const uint32_t at = (uint32_t)hwr.bonesOffset;

		vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vkr.bonesPipelineLayout,
			2, 1, &vkr.slot->bonesSet, 1, &at );
		vkr.boundBones    = hwr.bonesSerial;
		vkr.boundLightmap = vkr.boundLightmapSampler = VK_NULL_HANDLE;
	}

	if ( hwr.dirty )
	{
		if ( hwr.dirty & HWR_DIRTY_VIEWPORT )
		{
			VkViewport v;
			float r[4];
			HWR_TopDownViewport( r );
			v.x        = r[0];
			v.y        = r[1];
			v.width    = r[2];
			v.height   = r[3];
			v.minDepth = hwr.depthRange[0];
			v.maxDepth = hwr.depthRange[1];
			vkCmdSetViewport( cmd, 0, 1, &v );
		}
		if ( hwr.dirty & HWR_DIRTY_SCISSOR )
		{
			VkRect2D r;
			VKR_ToVulkanRect( hwr.scissor, &r );
			vkCmdSetScissor( cmd, 0, 1, &r );
		}
		if ( hwr.dirty & HWR_DIRTY_BIAS )
			vkCmdSetDepthBias( cmd, hwr.offsetUnits, 0.0f, hwr.offsetFactor );
		if ( hwr.dirty & HWR_DIRTY_MVP )
		{
			float mvp[16];
			HWR_ComputeMvp( vkr_clipCorrection, mvp );
			vkCmdPushConstants( cmd, vkr.pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
				0, sizeof( mvp ), mvp );
		}
		if ( hwr.dirty & HWR_DIRTY_TCSCALE )
		{
			float tc[12];
			memcpy( tc, hwr.tcScale, sizeof( hwr.tcScale ) );
			memcpy( tc + 4, hwr.tcPlane, sizeof( hwr.tcPlane ) );
			memcpy( tc + 8, hwr.fogEye, sizeof( hwr.fogEye ) );
			vkCmdPushConstants( cmd, vkr.pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
				offsetof( vkr_push_t, tcScale ), sizeof( tc ), tc );
		}
		hwr.dirty = 0;
	}

	n = ( hwr.layout & HWR_LAYOUT_MODEL ) ? 4 : 3;
	for ( i = 0; i < n; i++ )
	{
		buffers[i] = hwr.src[i] == HWR_SRC_WORLD ? vkr.worldVbo : hwr.src[i] == HWR_SRC_MODEL ? vkr.modelVbo
			: vkr.slot->ring.buffer;
		offsets[i] = (VkDeviceSize)hwr.offset[i];
	}
	if ( memcmp( buffers, vkr.boundVertexBuffers, n * sizeof( buffers[0] ) ) ||
		memcmp( offsets, vkr.boundVertexOffsets, n * sizeof( offsets[0] ) ) )
	{
		vkCmdBindVertexBuffers( cmd, 0, (uint32_t)n, buffers, offsets );
		memcpy( vkr.boundVertexBuffers, buffers, n * sizeof( buffers[0] ) );
		memcpy( vkr.boundVertexOffsets, offsets, n * sizeof( offsets[0] ) );
	}
	return qtrue;
}

/* From HWR_SRC_*: the frame's ring, or the models' buffer */
static void VKR_BindIndexes( VkCommandBuffer cmd, vkr_slot_t *s, int src )
{
	vkCmdBindIndexBuffer( cmd, src == HWR_SRC_MODEL ? vkr.modelVbo : s->indexRing.buffer, 0, VK_INDEX_TYPE_UINT32 );
}

static void VKR_Draw( size_t indexOffset, int numIndexes, qboolean lines )
{
	if ( !VKR_PrepareDraw( lines ) )
		return;
	if ( hwr.indexSrc != vkr.boundIndexSrc )
	{
		VKR_BindIndexes( vkr.slot->cmd, vkr.slot, hwr.indexSrc );
		vkr.boundIndexSrc = hwr.indexSrc;
	}
	vkCmdDrawIndexed( vkr.slot->cmd, (uint32_t)numIndexes, 1, (uint32_t)( indexOffset >> 2 ), 0, 0 );
}

static void VKR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	VkClearAttachment att[2];
	VkClearRect rect;
	uint32_t n = 0;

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
	/* glClear clears what the scissor lets through */
	VKR_ToVulkanRect( hwr.scissor, &rect.rect );
	rect.baseArrayLayer = 0;
	rect.layerCount     = 1;
	vkCmdClearAttachments( vkr.slot->cmd, n, att, 1, &rect );
}

/*
===============================================================================
a frontend's temporal upscaler: the motion vector pass (tr_upscaler.c)

After the frame's render pass, which then keeps its depth, the depth is
copied into the slot's own image for the upscaler, and a pass of its own
draws the slot's motion vectors over the depth (loaded, tested, not
written): the camera's over the view, sampling the copy, then each
entity's opaque draws. The upscaler gets the vectors and the copy, both in
SHADER_READ_ONLY_OPTIMAL.
===============================================================================
*/

static uint64_t VKR_Handle64( const void *handle, size_t size )
{
	uint64_t v = 0;

	memcpy( &v, handle, size );
	return v;
}

static void VKR_AspectBarrier( VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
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
	b.subresourceRange.aspectMask = aspect;
	b.subresourceRange.levelCount = 1;
	b.subresourceRange.layerCount = 1;
	vkCmdPipelineBarrier( cmd, srcStage, dstStage, 0, 0, NULL, 0, NULL, 1, &b );
}

static qboolean VKR_MakeImage2D( VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
	VkImage *image, VkDeviceMemory *memory, VkImageView *view )
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo v;
	VkMemoryRequirements req;

	memset( &info, 0, sizeof( info ) );
	info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType     = VK_IMAGE_TYPE_2D;
	info.format        = format;
	info.extent.width  = (uint32_t)vkr.width;
	info.extent.height = (uint32_t)vkr.height;
	info.extent.depth  = 1;
	info.mipLevels     = 1;
	info.arrayLayers   = 1;
	info.samples       = VK_SAMPLE_COUNT_1_BIT;
	info.tiling        = VK_IMAGE_TILING_OPTIMAL;
	info.usage         = usage;
	info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if ( vkCreateImage( vkr.device, &info, NULL, image ) != VK_SUCCESS )
		return qfalse;
	vkGetImageMemoryRequirements( vkr.device, *image, &req );
	if ( !VKR_AllocMemory( &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memory ) )
		return qfalse;
	vkBindImageMemory( vkr.device, *image, *memory, 0 );

	memset( &v, 0, sizeof( v ) );
	v.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	v.image    = *image;
	v.viewType = VK_IMAGE_VIEW_TYPE_2D;
	v.format   = format;
	v.subresourceRange.aspectMask = aspect;
	v.subresourceRange.levelCount = 1;
	v.subresourceRange.layerCount = 1;
	return vkCreateImageView( vkr.device, &v, NULL, view ) == VK_SUCCESS;
}

static void VKR_DestroyImage2D( VkImage *image, VkDeviceMemory *memory, VkImageView *view )
{
	if ( *view )
		vkDestroyImageView( vkr.device, *view, NULL );
	if ( *image )
		vkDestroyImage( vkr.device, *image, NULL );
	if ( *memory )
		vkFreeMemory( vkr.device, *memory, NULL );
	*view   = VK_NULL_HANDLE;
	*image  = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;
}

static void VKR_DestroyMotionSlot( vkr_slot_t *s )
{
	if ( s->motionFramebuffer )
		vkDestroyFramebuffer( vkr.device, s->motionFramebuffer, NULL );
	s->motionFramebuffer = VK_NULL_HANDLE;
	VKR_DestroyImage2D( &s->motion, &s->motionMemory, &s->motionView );
	VKR_DestroyImage2D( &s->depthCopy, &s->depthCopyMemory, &s->depthCopyView );
	s->depthSet = VK_NULL_HANDLE;    /* the pool is reset with the slots */
}

static qboolean VKR_MakeMotionSlot( vkr_slot_t *s )
{
	VkImageView attachments[2];
	VkFramebufferCreateInfo fb;
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorImageInfo image;
	VkWriteDescriptorSet write;

	/* sampled by the upscaler, or copied (as the colour image can be) */
	if ( !VKR_MakeImage2D( VKR_MOTION_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
			VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, &s->motion, &s->motionMemory, &s->motionView ) ||
		!VKR_MakeImage2D( vkr.depthFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
			VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
			VK_IMAGE_ASPECT_DEPTH_BIT, &s->depthCopy, &s->depthCopyMemory, &s->depthCopyView ) )
		return qfalse;

	attachments[0] = s->motionView;
	attachments[1] = vkr.depthView;
	memset( &fb, 0, sizeof( fb ) );
	fb.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	fb.renderPass      = vkr.motionPass;
	fb.attachmentCount = 2;
	fb.pAttachments    = attachments;
	fb.width           = (uint32_t)vkr.width;
	fb.height          = (uint32_t)vkr.height;
	fb.layers          = 1;
	if ( vkCreateFramebuffer( vkr.device, &fb, NULL, &s->motionFramebuffer ) != VK_SUCCESS )
		return qfalse;

	memset( &alloc, 0, sizeof( alloc ) );
	alloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool     = vkr.motionPool;
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts        = &vkr.motionSetLayout;
	if ( vkAllocateDescriptorSets( vkr.device, &alloc, &s->depthSet ) != VK_SUCCESS )
		return qfalse;
	image.sampler     = vkr.motionSampler;
	image.imageView   = s->depthCopyView;
	image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset( &write, 0, sizeof( write ) );
	write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet          = s->depthSet;
	write.descriptorCount = 1;
	write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo      = &image;
	vkUpdateDescriptorSets( vkr.device, 1, &write, 0, NULL );
	return qtrue;
}

static qboolean VKR_MakeMotionPass( void )
{
	VkAttachmentDescription att[2];
	VkAttachmentReference colorRef, depthRef;
	VkSubpassDescription subpass;
	VkSubpassDependency deps[2];
	VkRenderPassCreateInfo info;

	memset( att, 0, sizeof( att ) );
	att[0].format         = VKR_MOTION_FORMAT;
	att[0].samples        = VK_SAMPLE_COUNT_1_BIT;
	att[0].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[0].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
	att[0].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
	att[0].finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	att[1].format         = vkr.depthFormat;
	att[1].samples        = VK_SAMPLE_COUNT_1_BIT;
	att[1].loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
	att[1].storeOp        = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].initialLayout  = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	att[1].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

	colorRef.attachment = 0;
	colorRef.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	depthRef.attachment = 1;
	depthRef.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	memset( &subpass, 0, sizeof( subpass ) );
	subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount    = 1;
	subpass.pColorAttachments       = &colorRef;
	subpass.pDepthStencilAttachment = &depthRef;

	/* the depth and its copy, made just before; the upscaler reading the
	 * vectors after (and having read the slot's last ones before) */
	memset( deps, 0, sizeof( deps ) );
	deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
	deps[0].dstSubpass    = 0;
	deps[0].srcStageMask  = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	deps[0].dstStageMask  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	deps[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	deps[1].srcSubpass    = 0;
	deps[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
	deps[1].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	deps[1].dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
		VK_PIPELINE_STAGE_TRANSFER_BIT;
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
	return vkCreateRenderPass( vkr.device, &info, NULL, &vkr.motionPass ) == VK_SUCCESS;
}

/* The camera's pipeline (layout -1: no vertexes), or an entity's */
static VkPipeline VKR_MakeMotionPipeline( int kind, int cull )
{
	VkPipelineShaderStageCreateInfo        stages[2];
	VkVertexInputBindingDescription        bindings[5];
	VkVertexInputAttributeDescription      attribs[5];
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
	qboolean                               camera = kind < 0;
	int                                    i;

	memset( stages, 0, sizeof( stages ) );
	stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vkr.motionShaders[camera ? 0 : kind == HWR_MOTION_MODEL ? 4 : kind == HWR_MOTION_BONES ? 5 : 2];
	stages[0].pName  = "main";
	stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = vkr.motionShaders[camera ? 1 : 3];
	stages[1].pName  = "main";

	/* positions only, from the ring or from the world VBO; a model's two
	 * frames now and two then, and one set of how much of each; a vertex in
	 * its bones */
	for ( i = 0; i < 5; i++ )
	{
		bindings[i].binding   = (uint32_t)i;
		bindings[i].stride    = kind == HWR_MOTION_STREAM ? 16 : kind == HWR_MOTION_WORLD ? sizeof( worldVert_t )
			: kind == HWR_MOTION_BONES ? sizeof( hwr_skin_t ) : i == 4 ? 16 : 8;
		bindings[i].inputRate = i == 4 ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
		attribs[i].location   = (uint32_t)i;
		attribs[i].binding    = kind == HWR_MOTION_MODEL ? (uint32_t)i : 0;
		attribs[i].format     = kind == HWR_MOTION_MODEL && i < 4 ? VK_FORMAT_R16G16B16A16_SNORM
			: kind == HWR_MOTION_MODEL || kind == HWR_MOTION_BONES ? VK_FORMAT_R32G32B32A32_SFLOAT
			: VK_FORMAT_R32G32B32_SFLOAT;
		attribs[i].offset     = kind == HWR_MOTION_BONES ? (uint32_t)( i * 16 ) : 0;
	}
	if ( kind == HWR_MOTION_BONES )
	{
		attribs[4].format = VK_FORMAT_R8G8B8A8_UINT;
		attribs[4].offset = offsetof( hwr_skin_t, bones );
	}
	memset( &vertexInput, 0, sizeof( vertexInput ) );
	vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	if ( !camera )
	{
		vertexInput.vertexBindingDescriptionCount   = kind == HWR_MOTION_MODEL ? 5 : 1;
		vertexInput.pVertexBindingDescriptions      = bindings;
		vertexInput.vertexAttributeDescriptionCount = kind >= HWR_MOTION_MODEL ? 5 : 1;
		vertexInput.pVertexAttributeDescriptions    = attribs;
	}

	memset( &inputAssembly, 0, sizeof( inputAssembly ) );
	inputAssembly.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset( &viewportState, 0, sizeof( viewportState ) );
	viewportState.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewportState.viewportCount = 1;
	viewportState.scissorCount  = 1;

	/* the colour pass's rasterization, so its fragments are the same */
	memset( &raster, 0, sizeof( raster ) );
	raster.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode    = cull == HWR_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT
		: cull == HWR_CULL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
	raster.frontFace       = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.depthBiasEnable = camera ? VK_FALSE : VK_TRUE;
	raster.lineWidth       = 1.0f;

	memset( &multisample, 0, sizeof( multisample ) );
	multisample.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	/* what is in front: the depth the frame left, which the entity's own
	 * surfaces are at */
	memset( &depthStencil, 0, sizeof( depthStencil ) );
	depthStencil.sType           = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depthStencil.depthTestEnable = camera ? VK_FALSE : VK_TRUE;
	depthStencil.depthCompareOp  = VK_COMPARE_OP_LESS_OR_EQUAL;
	depthStencil.maxDepthBounds  = 1.0f;

	memset( &blendAttachment, 0, sizeof( blendAttachment ) );
	blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
	memset( &blend, 0, sizeof( blend ) );
	blend.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1;
	blend.pAttachments    = &blendAttachment;

	dynamicStates[0] = VK_DYNAMIC_STATE_VIEWPORT;
	dynamicStates[1] = VK_DYNAMIC_STATE_SCISSOR;
	dynamicStates[2] = VK_DYNAMIC_STATE_DEPTH_BIAS;
	memset( &dynamic, 0, sizeof( dynamic ) );
	dynamic.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = camera ? 2 : 3;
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
	info.layout              = kind == HWR_MOTION_BONES ? vkr.motionBonesLayout : vkr.motionLayout;
	info.renderPass          = vkr.motionPass;
	info.subpass             = 0;
	if ( vkCreateGraphicsPipelines( vkr.device, vkr.pipelineCache, 1, &info, NULL, &pipeline ) != VK_SUCCESS )
		return VK_NULL_HANDLE;
	vkr.pipelineCacheDirty = qtrue;
	return pipeline;
}

static void VKR_DestroyMotion( void )
{
	unsigned i;
	int l, c;

	for ( i = 0; i < VKR_MAX_SLOTS; i++ )
		VKR_DestroyMotionSlot( &vkr.slots[i] );
	if ( vkr.cameraPipeline )
		vkDestroyPipeline( vkr.device, vkr.cameraPipeline, NULL );
	for ( l = 0; l < HWR_MOTION_KINDS; l++ )
		for ( c = 0; c < 3; c++ )
			if ( vkr.entityPipelines[l][c] )
				vkDestroyPipeline( vkr.device, vkr.entityPipelines[l][c], NULL );
	for ( i = 0; i < 6; i++ )
		if ( vkr.motionShaders[i] )
			vkDestroyShaderModule( vkr.device, vkr.motionShaders[i], NULL );
	if ( vkr.motionSampler )
		vkDestroySampler( vkr.device, vkr.motionSampler, NULL );
	if ( vkr.motionPool )
		vkDestroyDescriptorPool( vkr.device, vkr.motionPool, NULL );
	if ( vkr.motionLayout )
		vkDestroyPipelineLayout( vkr.device, vkr.motionLayout, NULL );
	if ( vkr.motionBonesLayout )
		vkDestroyPipelineLayout( vkr.device, vkr.motionBonesLayout, NULL );
	if ( vkr.motionSetLayout )
		vkDestroyDescriptorSetLayout( vkr.device, vkr.motionSetLayout, NULL );
	if ( vkr.motionPass )
		vkDestroyRenderPass( vkr.device, vkr.motionPass, NULL );
	vkr.cameraPipeline = VK_NULL_HANDLE;
	memset( vkr.entityPipelines, 0, sizeof( vkr.entityPipelines ) );
	memset( vkr.motionShaders, 0, sizeof( vkr.motionShaders ) );
	vkr.motionSampler   = VK_NULL_HANDLE;
	vkr.motionPool      = VK_NULL_HANDLE;
	vkr.motionLayout    = VK_NULL_HANDLE;
	vkr.motionBonesLayout = VK_NULL_HANDLE;
	vkr.motionSetLayout = VK_NULL_HANDLE;
	vkr.motionPass      = VK_NULL_HANDLE;
	vkr.motionReady     = qfalse;
}

static qboolean VKR_MakeMotion( void )
{
	static const uint32_t *code[6] = {
		vkr_spirv_mv_camera_vert, vkr_spirv_mv_camera_frag, vkr_spirv_mv_entity_vert, vkr_spirv_mv_entity_frag,
		vkr_spirv_mv_model_vert, vkr_spirv_mv_bones_vert
	};
	static const size_t codeSize[6] = {
		sizeof( vkr_spirv_mv_camera_vert ), sizeof( vkr_spirv_mv_camera_frag ),
		sizeof( vkr_spirv_mv_entity_vert ), sizeof( vkr_spirv_mv_entity_frag ),
		sizeof( vkr_spirv_mv_model_vert ), sizeof( vkr_spirv_mv_bones_vert )
	};
	VkFormatProperties depthProps, motionProps;
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo setInfo;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkDescriptorSetLayout bones[2];
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkSamplerCreateInfo sampler;
	VkShaderModuleCreateInfo shader;
	unsigned i;
	int l, c;

	/* the depth copied and sampled, the vectors drawn */
	vkGetPhysicalDeviceFormatProperties( vkr.gpu, vkr.depthFormat, &depthProps );
	vkGetPhysicalDeviceFormatProperties( vkr.gpu, VKR_MOTION_FORMAT, &motionProps );
	if ( !( depthProps.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT ) ||
		!( motionProps.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT ) )
	{
		Com_RefPrintf( PRINT_WARNING, "Vulkan: the device cannot sample this depth format; "
			"no temporal upscaling\n" );
		return qfalse;
	}

	if ( !VKR_MakeMotionPass() )
		return qfalse;
	memset( &binding, 0, sizeof( binding ) );
	binding.descriptorCount = 1;
	binding.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset( &setInfo, 0, sizeof( setInfo ) );
	setInfo.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	setInfo.bindingCount = 1;
	setInfo.pBindings    = &binding;
	if ( vkCreateDescriptorSetLayout( vkr.device, &setInfo, NULL, &vkr.motionSetLayout ) != VK_SUCCESS )
		return qfalse;
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.offset     = 0;
	push.size       = 128;
	memset( &layout, 0, sizeof( layout ) );
	layout.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &vkr.motionSetLayout;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if ( vkCreatePipelineLayout( vkr.device, &layout, NULL, &vkr.motionLayout ) != VK_SUCCESS )
		return qfalse;
	bones[0] = bones[1] = vkr.bonesLayout;
	layout.setLayoutCount = 2;
	layout.pSetLayouts    = bones;
	if ( vkCreatePipelineLayout( vkr.device, &layout, NULL, &vkr.motionBonesLayout ) != VK_SUCCESS )
		return qfalse;
	size.type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = VKR_MAX_SLOTS;
	memset( &pool, 0, sizeof( pool ) );
	pool.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets       = VKR_MAX_SLOTS;
	pool.poolSizeCount = 1;
	pool.pPoolSizes    = &size;
	if ( vkCreateDescriptorPool( vkr.device, &pool, NULL, &vkr.motionPool ) != VK_SUCCESS )
		return qfalse;
	memset( &sampler, 0, sizeof( sampler ) );
	sampler.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter    = VK_FILTER_NEAREST;
	sampler.minFilter    = VK_FILTER_NEAREST;
	sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if ( vkCreateSampler( vkr.device, &sampler, NULL, &vkr.motionSampler ) != VK_SUCCESS )
		return qfalse;
	for ( i = 0; i < 6; i++ )
	{
		memset( &shader, 0, sizeof( shader ) );
		shader.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		shader.codeSize = codeSize[i];
		shader.pCode    = code[i];
		if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.motionShaders[i] ) != VK_SUCCESS )
			return qfalse;
	}
	/* every pipeline now, none mid-game */
	if ( !( vkr.cameraPipeline = VKR_MakeMotionPipeline( -1, HWR_CULL_NONE ) ) )
		return qfalse;
	for ( l = 0; l < HWR_MOTION_KINDS; l++ )
		for ( c = 0; c < 3; c++ )
			if ( !( vkr.entityPipelines[l][c] = VKR_MakeMotionPipeline( l, c ) ) )
				return qfalse;
	for ( i = 0; i < VKR_MAX_SLOTS; i++ )
		if ( vkr.slots[i].cmd && !VKR_MakeMotionSlot( &vkr.slots[i] ) )
			return qfalse;
	return qtrue;
}

/* Whether frames can be drawn for a frontend's upscaler: what that needs
 * is made the first time it asks */
static qboolean VKR_UpscalerReady( void )
{
	if ( vkr.motionReady )
		return qtrue;
	if ( vkr.motionFailed )
		return qfalse;
	if ( !VKR_MakeMotion() )
	{
		VKR_DestroyMotion();
		vkr.motionFailed = qtrue;
		return qfalse;
	}
	vkr.motionReady = qtrue;
	return qtrue;
}

/* After the frame's render pass, which kept its depth */
static void VKR_MotionPass( vkr_slot_t *s )
{
	const hwr_motion_t *m = UPS_Motion();
	VkCommandBuffer cmd = s->cmd;
	VkImageCopy copy;
	VkRenderPassBeginInfo pass;
	VkClearValue clear[2];
	struct retro_hw_upscaler_image mvImage, depthImage;
	int i;

	if ( !m )
		return;

	/* the depth, copied for the upscaler */
	VKR_AspectBarrier( cmd, vkr.depth, VK_IMAGE_ASPECT_DEPTH_BIT,
		VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
		VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
	VKR_AspectBarrier( cmd, s->depthCopy, VK_IMAGE_ASPECT_DEPTH_BIT,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		0, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
	memset( &copy, 0, sizeof( copy ) );
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	copy.srcSubresource.layerCount = 1;
	copy.dstSubresource            = copy.srcSubresource;
	copy.extent.width              = (uint32_t)hwr.renderWidth;
	copy.extent.height             = (uint32_t)hwr.renderHeight;
	copy.extent.depth              = 1;
	vkCmdCopyImage( cmd, vkr.depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		s->depthCopy, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
	VKR_AspectBarrier( cmd, s->depthCopy, VK_IMAGE_ASPECT_DEPTH_BIT,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT );
	VKR_AspectBarrier( cmd, vkr.depth, VK_IMAGE_ASPECT_DEPTH_BIT,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
		0, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT );

	memset( clear, 0, sizeof( clear ) );
	memset( &pass, 0, sizeof( pass ) );
	pass.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass               = vkr.motionPass;
	pass.framebuffer              = s->motionFramebuffer;
	pass.renderArea.extent.width  = (uint32_t)hwr.renderWidth;
	pass.renderArea.extent.height = (uint32_t)hwr.renderHeight;
	pass.clearValueCount          = 2;
	pass.pClearValues             = clear;
	vkCmdBeginRenderPass( cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );

	if ( m->view )
	{
		VkViewport v;
		VkRect2D r;
		float camera[20];
		int indexSrc = vkr.boundIndexSrc;

		/* the camera's, over the view */
		v.x        = m->viewport[0];
		v.y        = m->viewport[1];
		v.width    = m->viewport[2];
		v.height   = m->viewport[3];
		v.minDepth = 0.0f;
		v.maxDepth = 1.0f;
		r.offset.x      = (int32_t)( m->viewport[0] + 0.5f );
		r.offset.y      = (int32_t)( m->viewport[1] + 0.5f );
		r.extent.width  = (uint32_t)( m->viewport[0] + m->viewport[2] + 0.5f ) - (uint32_t)r.offset.x;
		r.extent.height = (uint32_t)( m->viewport[1] + m->viewport[3] + 0.5f ) - (uint32_t)r.offset.y;
		vkCmdSetViewport( cmd, 0, 1, &v );
		vkCmdSetScissor( cmd, 0, 1, &r );
		vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vkr.cameraPipeline );
		vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vkr.motionLayout,
			0, 1, &s->depthSet, 0, NULL );
		memcpy( camera, m->reproject, sizeof( m->reproject ) );
		memcpy( camera + 16, m->viewport, 4 * sizeof( float ) );
		vkCmdPushConstants( cmd, vkr.motionLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
			0, sizeof( camera ), camera );
		vkCmdDraw( cmd, 3, 1, 0, 0 );

		/* then each entity's, where it is in front */
		for ( i = 0; i < m->numDraws; i++ )
		{
			const hwr_motion_draw_t *d = &m->draws[i];
			const VkPipelineLayout layout = d->kind == HWR_MOTION_BONES ? vkr.motionBonesLayout : vkr.motionLayout;
			VkBuffer buffers[5];
			VkDeviceSize offsets[5];
			float matrices[32];

			buffers[0] = d->posSrc == HWR_SRC_WORLD ? vkr.worldVbo : d->posSrc == HWR_SRC_MODEL ? vkr.modelVbo
				: s->ring.buffer;
			offsets[0] = (VkDeviceSize)d->posOffset;
			if ( !buffers[0] )
				continue;
			if ( d->kind == HWR_MOTION_MODEL )
			{
				buffers[1] = buffers[2] = buffers[3] = buffers[0];
				buffers[4] = s->ring.buffer;
				offsets[1] = (VkDeviceSize)d->olderOffset;
				offsets[2] = (VkDeviceSize)d->thenOffset;
				offsets[3] = (VkDeviceSize)d->thenOlderOffset;
				offsets[4] = (VkDeviceSize)d->lerpsOffset;
			}
			else if ( d->kind == HWR_MOTION_BONES )
			{
				VkDescriptorSet sets[2];
				uint32_t at[2];

				sets[0] = sets[1] = s->bonesSet;
				at[0]   = (uint32_t)d->bonesOffset;
				at[1]   = (uint32_t)d->thenBonesOffset;
				vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 2, at );
			}
			v.minDepth = d->depthRange[0];
			v.maxDepth = d->depthRange[1];
			vkCmdSetViewport( cmd, 0, 1, &v );
			vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
				vkr.entityPipelines[d->kind][d->cull >= 0 && d->cull < 3 ? d->cull : 0] );
			if ( d->polygonOffset )
				vkCmdSetDepthBias( cmd, d->offsetUnits, 0.0f, d->offsetFactor );
			else
				vkCmdSetDepthBias( cmd, 0.0f, 0.0f, 0.0f );
			memcpy( matrices, d->mvp, sizeof( d->mvp ) );
			memcpy( matrices + 16, d->prevMvp, sizeof( d->prevMvp ) );
			vkCmdPushConstants( cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				0, sizeof( matrices ), matrices );
			vkCmdBindVertexBuffers( cmd, 0, d->kind == HWR_MOTION_MODEL ? 5 : 1, buffers, offsets );
			if ( d->indexSrc != indexSrc )
			{
				indexSrc = d->indexSrc;
				VKR_BindIndexes( cmd, s, indexSrc );
			}
			vkCmdDrawIndexed( cmd, (uint32_t)d->numIndexes, 1, (uint32_t)( d->indexOffset >> 2 ), 0, 0 );
		}
	}
	vkCmdEndRenderPass( cmd );

	memset( &mvImage, 0, sizeof( mvImage ) );
	mvImage.image  = VKR_Handle64( &s->motion, sizeof( s->motion ) );
	mvImage.view   = VKR_Handle64( &s->motionView, sizeof( s->motionView ) );
	mvImage.format = VKR_MOTION_FORMAT;
	mvImage.state  = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	mvImage.width  = (unsigned)hwr.renderWidth;
	mvImage.height = (unsigned)hwr.renderHeight;
	depthImage = mvImage;
	depthImage.image  = VKR_Handle64( &s->depthCopy, sizeof( s->depthCopy ) );
	depthImage.view   = VKR_Handle64( &s->depthCopyView, sizeof( s->depthCopyView ) );
	depthImage.format = (unsigned)vkr.depthFormat;
	UPS_Submit( &mvImage, &depthImage );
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
	vkr.activeSamplerSets = vkr.samplerSets;
	return VKR_AllocSamplerSetsFor( vkr.samplers, vkr.samplerSets );
}

static qboolean VKR_AllocSamplerSetsFor( const VkSampler *samplers, VkDescriptorSet *sets )
{
	VkDescriptorSetLayout layouts[HWR_SAMPLERS];
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorImageInfo desc[HWR_SAMPLERS];
	VkWriteDescriptorSet writes[HWR_SAMPLERS];
	int i;

	for ( i = 0; i < HWR_SAMPLERS; i++ )
		layouts[i] = vkr.samplerLayout;
	memset( &alloc, 0, sizeof( alloc ) );
	alloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool     = vkr.descPool;
	alloc.descriptorSetCount = HWR_SAMPLERS;
	alloc.pSetLayouts        = layouts;
	if ( vkAllocateDescriptorSets( vkr.device, &alloc, sets ) != VK_SUCCESS )
		return qfalse;
	memset( writes, 0, sizeof( writes ) );
	for ( i = 0; i < HWR_SAMPLERS; i++ )
	{
		desc[i].sampler     = samplers[i];
		desc[i].imageView   = VK_NULL_HANDLE;
		desc[i].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet          = sets[i];
		writes[i].descriptorCount = 1;
		writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER;
		writes[i].pImageInfo      = &desc[i];
	}
	vkUpdateDescriptorSets( vkr.device, HWR_SAMPLERS, writes, 0, NULL );
	return qtrue;
}

static qboolean VKR_MakeSamplers( void )
{
	return VKR_MakeSamplersFor( 0.0f, vkr.samplers );
}

static qboolean VKR_MakeSamplersFor( float bias, VkSampler *samplers )
{
	/* GL_NEAREST .. GL_LINEAR_MIPMAP_LINEAR as minifying filters, the
	 * magnifying one from GL_TextureMode's table, then plain linear */
	static const struct { VkFilter min, mag; VkSamplerMipmapMode mip; qboolean mips; } modes[HWR_FILTERS] = {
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
		for ( i = 0; i < HWR_FILTERS; i++ )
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
			info.mipLodBias   = modes[i].mips ? bias : 0.0f;
			if ( vkCreateSampler( vkr.device, &info, NULL, &samplers[clamp * HWR_FILTERS + i] ) != VK_SUCCESS )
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

/* The frame's render pass; keepDepth stores the depth for the motion
 * vector pass after it. The two are compatible: one set of framebuffers and
 * pipelines serves both. */
static qboolean VKR_MakeRenderPass( qboolean keepDepth, VkRenderPass *out )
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
	att[1].storeOp        = keepDepth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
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

	/* the previous frame's depth, one depth image for every slot (its
	 * motion vector pass's tests and copy too); and the frontend reading
	 * the picture afterwards */
	memset( deps, 0, sizeof( deps ) );
	deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
	deps[0].dstSubpass    = 0;
	deps[0].srcStageMask  = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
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
	return vkCreateRenderPass( vkr.device, &info, NULL, out ) == VK_SUCCESS;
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
	/* copied out for a frontend's temporal upscaler */
	image.usage         = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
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
	VkDescriptorSetLayout sets[4], bones[3];
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkDescriptorPoolSize sizes[3];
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
	/* the lightmap's, where one is drawn with the texture */
	sets[2] = vkr.texLayout;
	sets[3] = vkr.samplerLayout;
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	push.offset     = 0;
	push.size       = sizeof( vkr_push_t );
	memset( &layout, 0, sizeof( layout ) );
	layout.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount         = 4;
	layout.pSetLayouts            = sets;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if ( vkCreatePipelineLayout( vkr.device, &layout, NULL, &vkr.pipelineLayout ) != VK_SUCCESS )
		return qfalse;
	/* (four sets are all that there have to be) */
	binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	binding.stageFlags     = VK_SHADER_STAGE_VERTEX_BIT;
	if ( vkCreateDescriptorSetLayout( vkr.device, &setInfo, NULL, &vkr.bonesLayout ) != VK_SUCCESS )
		return qfalse;
	bones[0] = vkr.texLayout;
	bones[1] = vkr.samplerLayout;
	bones[2] = vkr.bonesLayout;
	layout.setLayoutCount = 3;
	layout.pSetLayouts    = bones;
	if ( vkCreatePipelineLayout( vkr.device, &layout, NULL, &vkr.bonesPipelineLayout ) != VK_SUCCESS )
		return qfalse;

	/* every image a set, those remade while in use a second one */
	sizes[0].type            = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	sizes[0].descriptorCount = HWR_MAX_IMAGES + VKR_MAX_DEFERRED;
	sizes[1].type            = VK_DESCRIPTOR_TYPE_SAMPLER;
	/* the plain samplers, a biased set and the one it replaced */
	sizes[1].descriptorCount = HWR_SAMPLERS * 3;
	/* each slot's ring */
	sizes[2].type            = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	sizes[2].descriptorCount = VKR_MAX_SLOTS;
	memset( &pool, 0, sizeof( pool ) );
	pool.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets       = HWR_MAX_IMAGES + VKR_MAX_DEFERRED + HWR_SAMPLERS * 3 + VKR_MAX_SLOTS;
	pool.poolSizeCount = 3;
	pool.pPoolSizes    = sizes;
	if ( vkCreateDescriptorPool( vkr.device, &pool, NULL, &vkr.descPool ) != VK_SUCCESS )
		return qfalse;

	memset( &shader, 0, sizeof( shader ) );
	shader.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	shader.codeSize = sizeof( vkr_spirv_generic_vert );
	shader.pCode    = vkr_spirv_generic_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.vertShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_light_vert );
	shader.pCode    = vkr_spirv_light_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.lightShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_model_vert );
	shader.pCode    = vkr_spirv_model_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.modelShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_model_fog_vert );
	shader.pCode    = vkr_spirv_model_fog_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.modelFogShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_model_bones_vert );
	shader.pCode    = vkr_spirv_model_bones_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.bonesShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_model_bones_fog_vert );
	shader.pCode    = vkr_spirv_model_bones_fog_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.bonesFogShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_fog_vert );
	shader.pCode    = vkr_spirv_fog_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.fogShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_lightmapped_vert );
	shader.pCode    = vkr_spirv_lightmapped_vert;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.lightmappedVertShader ) != VK_SUCCESS )
		return qfalse;
	shader.codeSize = sizeof( vkr_spirv_lightmapped_frag );
	shader.pCode    = vkr_spirv_lightmapped_frag;
	if ( vkCreateShaderModule( vkr.device, &shader, NULL, &vkr.lightmappedFragShader ) != VK_SUCCESS )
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
	VKR_WaitDevice();
	VKR_DestroySlots();
	VKR_DestroyMotion();
	VKR_FreeImages( NULL );
	VKR_DestroyBuffer( &vkr.modelVbo, &vkr.modelVboMemory );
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
	for ( i = 0; i < HWR_SAMPLERS; i++ )
	{
		if ( vkr.samplers[i] )
			vkDestroySampler( vkr.device, vkr.samplers[i], NULL );
		if ( vkr.biasSamplers[i] )
			vkDestroySampler( vkr.device, vkr.biasSamplers[i], NULL );
		if ( vkr.oldBiasSamplers[i] )
			vkDestroySampler( vkr.device, vkr.oldBiasSamplers[i], NULL );
	}
	if ( vkr.descPool )
		vkDestroyDescriptorPool( vkr.device, vkr.descPool, NULL );
	if ( vkr.pipelineLayout )
		vkDestroyPipelineLayout( vkr.device, vkr.pipelineLayout, NULL );
	if ( vkr.bonesPipelineLayout )
		vkDestroyPipelineLayout( vkr.device, vkr.bonesPipelineLayout, NULL );
	if ( vkr.bonesLayout )
		vkDestroyDescriptorSetLayout( vkr.device, vkr.bonesLayout, NULL );
	if ( vkr.texLayout )
		vkDestroyDescriptorSetLayout( vkr.device, vkr.texLayout, NULL );
	if ( vkr.samplerLayout )
		vkDestroyDescriptorSetLayout( vkr.device, vkr.samplerLayout, NULL );
	if ( vkr.lightmappedVertShader )
		vkDestroyShaderModule( vkr.device, vkr.lightmappedVertShader, NULL );
	if ( vkr.lightmappedFragShader )
		vkDestroyShaderModule( vkr.device, vkr.lightmappedFragShader, NULL );
	if ( vkr.fogShader )
		vkDestroyShaderModule( vkr.device, vkr.fogShader, NULL );
	if ( vkr.modelShader )
		vkDestroyShaderModule( vkr.device, vkr.modelShader, NULL );
	if ( vkr.modelFogShader )
		vkDestroyShaderModule( vkr.device, vkr.modelFogShader, NULL );
	if ( vkr.bonesShader )
		vkDestroyShaderModule( vkr.device, vkr.bonesShader, NULL );
	if ( vkr.bonesFogShader )
		vkDestroyShaderModule( vkr.device, vkr.bonesFogShader, NULL );
	if ( vkr.lightShader )
		vkDestroyShaderModule( vkr.device, vkr.lightShader, NULL );
	if ( vkr.vertShader )
		vkDestroyShaderModule( vkr.device, vkr.vertShader, NULL );
	if ( vkr.fragShader )
		vkDestroyShaderModule( vkr.device, vkr.fragShader, NULL );
	if ( vkr.renderPass )
		vkDestroyRenderPass( vkr.device, vkr.renderPass, NULL );
	if ( vkr.renderPassKeep )
		vkDestroyRenderPass( vkr.device, vkr.renderPassKeep, NULL );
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
		vkr.vi = vi;
		Q_strncpyz( vkr.cacheDir, cacheDir, sizeof( vkr.cacheDir ) );
	}
}

static void VKR_Shutdown( void )
{
	if ( !vkr.device )
		return;
	VKR_DiscardFrame();
	VKR_FlushUploads();
	VKR_Destroy();
}

static void VKR_Precreate( uint32_t key )
{
	VKR_Pipeline( key );
}

static const hwr_backend_t vkr_backend = {
	"Vulkan",
	VKR_BeginFrame,
	VKR_Present,
	VKR_DiscardFrame,
	VKR_Draw,
	VKR_Clear,
	VKR_UploadImage,
	VKR_UpdateImage,
	VKR_DestroyImages,
	VKR_CreateWorldVbo,
	VKR_DestroyWorldVbo,
	VKR_HaveWorldVbo,
	VKR_CreateModelVbo,
	VKR_WriteModelVbo,
	VKR_DestroyModelVbo,
	VKR_Precreate,
	VKR_SavePipelineCache,
	VKR_Shutdown,
	NULL,
	VKR_UpscalerReady,
	vkr_clipCorrection,
	1.0f,
	qtrue
};

const hwr_backend_t *VKR_Init( int width, int height )
{
	VkPhysicalDeviceProperties props;

	if ( vkr.device )
		return &vkr_backend;
	if ( !vkr.vi )
	{
		Com_RefPrintf( PRINT_WARNING, "Vulkan: the frontend gave no Vulkan interface\n" );
		return NULL;
	}

	vulkan_symbol_wrapper_init( vkr.vi->get_instance_proc_addr );
	if ( !vulkan_symbol_wrapper_load_core_instance_symbols( vkr.vi->instance ) ||
		!vulkan_symbol_wrapper_load_core_device_symbols( vkr.vi->device ) )
	{
		Com_RefPrintf( PRINT_WARNING, "Vulkan: loading the entry points failed\n" );
		return NULL;
	}

	vkr.device = vkr.vi->device;
	vkr.gpu    = vkr.vi->gpu;
	vkr.width  = width;
	vkr.height = height;
	vkGetPhysicalDeviceMemoryProperties( vkr.gpu, &vkr.memProps );
	vkGetPhysicalDeviceProperties( vkr.gpu, &props );
	vkr.nonCoherentAtom = props.limits.nonCoherentAtomSize;
	vkr.maxLodBias      = props.limits.maxSamplerLodBias;
	vkr.depthFormat     = VKR_PickDepthFormat();

	if ( !VKR_MakeRenderPass( qfalse, &vkr.renderPass ) ||
		!VKR_MakeRenderPass( qtrue, &vkr.renderPassKeep ) ||
		!VKR_MakeDepth() || !VKR_MakeLayouts() ||
		!VKR_MakeSamplers() || !VKR_AllocSamplerSets() || !VKR_MakeUploads() )
	{
		Com_RefPrintf( PRINT_WARNING, "Vulkan: creating the renderer's objects failed\n" );
		VKR_Destroy();
		return NULL;
	}
	VKR_LoadPipelineCache();

	Q_strncpyz( glConfig.renderer_string, props.deviceName, MAX_STRING_CHARS );
	Com_sprintf( glConfig.version_string, MAX_STRING_CHARS, "Vulkan %u.%u.%u",
		VK_VERSION_MAJOR( props.apiVersion ), VK_VERSION_MINOR( props.apiVersion ),
		VK_VERSION_PATCH( props.apiVersion ) );
	Q_strncpyz( glConfig.vendor_string, "Vulkan", MAX_STRING_CHARS );
	glConfig.maxTextureSize = props.limits.maxImageDimension2D < 4096
		? (int)props.limits.maxImageDimension2D : 4096;

	Com_RefPrintf( PRINT_ALL, "Vulkan renderer on %s\n", props.deviceName );
	return &vkr_backend;
}

/* The device goes; the renderer stays in this mode, drawing nothing, until
 * the restart that follows the new context's reset makes it again. Its own
 * teardown must not fall back on GL. */
void VKR_ContextDestroyed( void )
{
	if ( vkr.device )
	{
		HWR_Lost();
		VKR_Destroy();
	}
	vkr.vi = NULL;
}

#endif /* HAVE_VULKAN */
