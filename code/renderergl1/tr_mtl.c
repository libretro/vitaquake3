/*
===========================================================================
Metal backend of renderergl1 (macOS, iOS, tvOS). See tr_hwr.h.

Metal has no C interface: this sends its objects their messages through the
Objective-C runtime, each call cast to what the method really takes, and
links to that runtime alone. The shaders are AIR, the bitcode Metal's own
compiler makes, carried in the tree (tr_mtl_air.h, made by
mtl_shaders/compile.sh from the Vulkan backend's shaders): there is no Metal
source in the core and no shader is compiled from source, by the core or by
the system. It is the AIR of Metal 1.1, which macOS 10.11, iOS 9 and tvOS 9
and all later systems take.

The core draws on the frontend's device and command queue. A frame is one
render pass into one of a ring of textures of the core's own, handed to the
frontend with set_texture: nothing is copied or read back. Work on a queue
runs in the order it was committed, so there is no fence; a texture is drawn
into again when the frontend's sync index says its frames with it are
committed (MTLR_PickTarget).

What the CPU writes for a frame - the vertex and index rings, with the
constants of each draw in the vertex ring - belongs to a slot, and a slot is
written again only when the command buffer of its last frame has completed.
That is asked (-status), never waited for: with no slot free the frame is not
drawn, and the frontend shows the last one again. Pixels on their way to
textures are in staging buffers that are held to the same rule.

A pipeline state is what Metal compiles a draw's functions for. Of GL's state
only the functions, the vertex layout and the blend are in one: depth test,
face culling, polygon offset and the primitive are set as they change. Those
of a shader's stages are made when the shader is (HWR_PrecreatePipelines), at
a level's load.

Metal's clip space has y up and depth 0..1, and the first row of a texture is
the top of the picture: GL's viewport and scissor are counted from the other
side.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_METAL

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <libretro.h>
#include <libretro_metal.h>

#include "tr_mtl_air.h"

/* dispatch_data_create, of libdispatch. Its header declares it only for
 * compilers with blocks, and with types of its own, and others of the system's
 * may include it: here it has another name. Without a destructor the data is
 * copied. */
#define MTLR_STRING2( s ) #s
#define MTLR_STRING( s )  MTLR_STRING2( s )
extern id MTLR_DataCreate( const void *buffer, size_t size, void *queue, void *destructor )
	__asm__( MTLR_STRING( __USER_LABEL_PREFIX__ ) "dispatch_data_create" );

typedef unsigned long mtlr_uint;    /* NSUInteger */

/* From Metal's headers */
#define MTLR_FORMAT_RGBA8          70
#define MTLR_FORMAT_DEPTH32        252
#define MTLR_STORAGE_SHARED        0
#define MTLR_STORAGE_PRIVATE       2
#define MTLR_STORAGE_MEMORYLESS    3
#define MTLR_RESOURCE_STORAGE( m ) ( (mtlr_uint)(m) << 4 )
#define MTLR_USAGE_SHADER_READ     1
#define MTLR_USAGE_RENDER_TARGET   4
#define MTLR_VERTEX_UCHAR4         3
#define MTLR_VERTEX_UCHAR4_NORM    9
#define MTLR_VERTEX_SHORT4_NORM    24
#define MTLR_VERTEX_FLOAT2         29
#define MTLR_VERTEX_FLOAT3         30
#define MTLR_VERTEX_FLOAT4         31
#define MTLR_STEP_PER_VERTEX       1
#define MTLR_STEP_PER_INSTANCE     2
#define MTLR_COMPARE_EQUAL         2
#define MTLR_COMPARE_LESS_EQUAL    3
#define MTLR_COMPARE_ALWAYS        7
#define MTLR_FILTER_NEAREST        0
#define MTLR_FILTER_LINEAR         1
#define MTLR_MIP_NONE              0
#define MTLR_MIP_NEAREST           1
#define MTLR_MIP_LINEAR            2
#define MTLR_ADDRESS_CLAMP         0
#define MTLR_ADDRESS_REPEAT        2
#define MTLR_PRIMITIVE_LINE        1
#define MTLR_PRIMITIVE_TRIANGLE    3
#define MTLR_INDEX_UINT32          1
#define MTLR_LOAD_CLEAR            2
#define MTLR_STORE_DONT_CARE       0
#define MTLR_STORE                 1
#define MTLR_CULL_NONE             0
#define MTLR_CULL_FRONT            1
#define MTLR_CULL_BACK             2
#define MTLR_WINDING_CCW           1
#define MTLR_STATUS_COMPLETED      4
#define MTLR_GPU_FAMILY_APPLE1     1001

typedef struct { mtlr_uint width, height, depth; } mtlr_size_t;
typedef struct { mtlr_uint x, y, z; } mtlr_origin_t;
typedef struct { double red, green, blue, alpha; } mtlr_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtlr_viewport_t;
typedef struct { mtlr_uint x, y, width, height; } mtlr_rect_t;

/* Where a vertex function has its buffers (mtl_shaders/gen_air.py): the three
 * attribute streams and a model's vectors as in hwr.src, then the constants
 * of the draw and the bones */
#define MTLR_VB_VECTORS        3
#define MTLR_VB_CONSTANTS      4
#define MTLR_VB_BONES          5
#define MTLR_VB_COUNT          6
/* mvp, and hwr.tcScale, tcPlane and fogEye */
#define MTLR_CONSTANTS_SIZE    112
/* what Metal asks of where constants begin in a buffer, at most (on a Mac) */
#define MTLR_CONSTANTS_ALIGN   256

#define MTLR_MAX_SLOTS         8
#define MTLR_MAX_TARGETS       8
#define MTLR_RING_SIZE         ( 16u << 20 )
#define MTLR_INDEX_RING_SIZE   ( 4u << 20 )
#define MTLR_STAGES            4
#define MTLR_STAGE_SIZE        ( 4u << 20 )
#define MTLR_PIPELINE_TABLE    1024

/* The functions in tr_mtl_air.h, vertex ones first */
enum
{
	MTLR_FN_GENERIC, MTLR_FN_LIGHT, MTLR_FN_FOG, MTLR_FN_LIGHTMAPPED,
	MTLR_FN_MODEL, MTLR_FN_MODEL_FOG, MTLR_FN_BONES, MTLR_FN_BONES_FOG,
	MTLR_FN_FRAGMENT,                             /* and one for each alpha test */
	MTLR_FN_LIGHTMAPPED_FRAGMENT = MTLR_FN_FRAGMENT + 4,
	MTLR_FN_COUNT = MTLR_FN_LIGHTMAPPED_FRAGMENT + 4
};

/* What of a pipeline key a pipeline state is made for */
#define MTLR_KEY_PIPELINE      ( HWR_KEY_BLEND_MASK | ( 3u << HWR_KEY_ATEST_SHIFT ) | ( 3u << HWR_KEY_LAYOUT_SHIFT ) | \
                                 HWR_KEY_FOG | HWR_KEY_LIGHTMAPPED | HWR_KEY_MODEL | HWR_KEY_BONES )
/* A key no draw has: the frame's clears, which write no colour */
#define MTLR_KEY_NO_COLOR      0x80000000u

typedef struct
{
	id              buffer;
	hwr_ring_t      r;
} mtlr_ring_t;

typedef struct
{
	mtlr_ring_t     vring;
	mtlr_ring_t     iring;
	id              flown;          /* the command buffer of its last frame, kept */
} mtlr_slot_t;

/* A picture: given is the turn it was handed over in, taken the one in which
 * another took its place */
typedef struct
{
	id              color;
	unsigned        given, taken, order;
	qboolean        lent;
} mtlr_target_t;

typedef struct
{
	id              texture;
	int             width, height;
	int             levels;
	int             components;
	qboolean        mipmap;
} mtlr_image_t;

/* Memory that pixels are copied to textures from, by the GPU in its turn */
typedef struct
{
	id              buffer;
	byte           *mapped;
	size_t          used;
	id              flown;          /* the commands that read it last, kept */
} mtlr_stage_t;

typedef struct
{
	uint32_t        key;
	id              state;
} mtlr_pipeline_t;

static struct
{
	const struct retro_hw_render_interface_metal *iface;
	id              device, queue;
	qboolean        unified;        /* an Apple GPU: one memory, depth in the tiles' */
	int             width, height;

	id              functions[MTLR_FN_COUNT];
	mtlr_pipeline_t pipelines[MTLR_PIPELINE_TABLE];
	unsigned        numPipelines, madeAtDraw;
	qboolean        drawing;        /* inside MTLR_Draw */
	id              depthStates[8]; /* write, no test, equal: one bit each */
	id              depthClear;
	id              samplers[HWR_SAMPLERS];
	id              white;          /* for the clears */

	mtlr_slot_t     slots[MTLR_MAX_SLOTS];
	mtlr_target_t   targets[MTLR_MAX_TARGETS];
	unsigned        numSlots, numTargets, current;
	int             drawn, shown;   /* targets: this frame's, the one handed over */
	unsigned        indices, index, turn, order;
	id              depth;

	/* the frame being recorded */
	id              commands, encoder;
	mtlr_slot_t    *slot;

	/* uploads */
	mtlr_image_t    images[HWR_MAX_IMAGES];
	mtlr_stage_t    stages[MTLR_STAGES];
	int             stage;          /* the one being filled, or -1 */
	id              uploadCommands, uploadEncoder;
	id              worldVbo, modelVbo;

	/* what the encoder has set */
	id              boundPipeline, boundDepth, boundTexture[2], boundSampler[2];
	id              boundBuffers[MTLR_VB_COUNT];
	size_t          boundOffsets[MTLR_VB_COUNT];
	int             boundCull;
	qboolean        boundBias;
	unsigned        boundBones;
	qboolean        constantsSet, scissorEmpty;

	/* what every draw sends */
	SEL             selPipeline, selDepth, selViewport, selScissor, selCull, selBias;
	SEL             selVertexBuffer, selVertexOffset, selTexture, selSampler, selDraw;
} mtlr;

/*
===============================================================================
messages, by what they take and return

objc_msgSend() goes on to the method with the arguments as they are: it has
to be called as what the method is, never as what it is declared.
===============================================================================
*/

static void (*mtlr_message)( void ) = (void (*)( void ))objc_msgSend;

#define MTLR_SEL( name ) sel_registerName( name )

static id MTLR_Send( id object, const char *name )
{
	return ( (id (*)( id, SEL ))mtlr_message )( object, MTLR_SEL( name ) );
}

static id MTLR_SendUint( id object, const char *name, mtlr_uint value )
{
	return ( (id (*)( id, SEL, mtlr_uint ))mtlr_message )( object, MTLR_SEL( name ), value );
}

static id MTLR_SendId( id object, const char *name, id value )
{
	return ( (id (*)( id, SEL, id ))mtlr_message )( object, MTLR_SEL( name ), value );
}

static void MTLR_Set( id object, const char *name, mtlr_uint value )
{
	( (void (*)( id, SEL, mtlr_uint ))mtlr_message )( object, MTLR_SEL( name ), value );
}

static void MTLR_SetBool( id object, const char *name, qboolean value )
{
	( (void (*)( id, SEL, BOOL ))mtlr_message )( object, MTLR_SEL( name ), value ? 1 : 0 );
}

static void MTLR_SetId( id object, const char *name, id value )
{
	( (void (*)( id, SEL, id ))mtlr_message )( object, MTLR_SEL( name ), value );
}

static void MTLR_SetIdAt( id object, SEL sel, id value, mtlr_uint index )
{
	( (void (*)( id, SEL, id, mtlr_uint ))mtlr_message )( object, sel, value, index );
}

/* the caller's to release */
static id MTLR_New( const char *name )
{
	return MTLR_Send( (id)objc_getClass( name ), "new" );
}

static id MTLR_Retain( id object )
{
	return object ? MTLR_Send( object, "retain" ) : NULL;
}

static void MTLR_Release( id *object )
{
	if ( *object )
		MTLR_Send( *object, "release" );
	*object = NULL;
}

/* What the calls hand out without a reference goes with this. Every entry
 * that can meet such an object has one, and none is open when it returns. */
static id MTLR_PoolNew( void )
{
	return MTLR_New( "NSAutoreleasePool" );
}

static void MTLR_PoolDrain( id pool )
{
	MTLR_Send( pool, "drain" );
}

static void MTLR_Fail( const char *what, id error )
{
	id text = error ? MTLR_Send( error, "localizedDescription" ) : NULL;

	Com_RefPrintf( PRINT_WARNING, "Metal: %s: %s\n", what,
		text ? (const char *)MTLR_Send( text, "UTF8String" ) : "no reason given" );
}

/* The GPU has run all of a command buffer, and with it read all it was given:
 * asked, never waited for. */
static qboolean MTLR_Done( id *flown )
{
	if ( !*flown )
		return qtrue;
	if ( ( (mtlr_uint (*)( id, SEL ))mtlr_message )( *flown, MTLR_SEL( "status" ) ) < MTLR_STATUS_COMPLETED )
		return qfalse;
	MTLR_Release( flown );
	return qtrue;
}

/*
===============================================================================
buffers and textures
===============================================================================
*/

static id MTLR_MakeBuffer( size_t size, mtlr_uint storage )
{
	return ( (id (*)( id, SEL, mtlr_uint, mtlr_uint ))mtlr_message )( mtlr.device,
		MTLR_SEL( "newBufferWithLength:options:" ), (mtlr_uint)size, MTLR_RESOURCE_STORAGE( storage ) );
}

static id MTLR_MakeTexture( mtlr_uint format, int width, int height, int levels, mtlr_uint storage, mtlr_uint usage )
{
	id texture;
	id desc = MTLR_New( "MTLTextureDescriptor" );

	MTLR_Set( desc, "setPixelFormat:", format );
	MTLR_Set( desc, "setWidth:", (mtlr_uint)width );
	MTLR_Set( desc, "setHeight:", (mtlr_uint)height );
	MTLR_Set( desc, "setMipmapLevelCount:", (mtlr_uint)levels );
	MTLR_Set( desc, "setStorageMode:", storage );
	MTLR_Set( desc, "setUsage:", usage );
	texture = MTLR_SendId( mtlr.device, "newTextureWithDescriptor:", desc );
	MTLR_Release( &desc );
	return texture;
}

static qboolean MTLR_MakeRing( mtlr_ring_t *ring, size_t size )
{
	/* shared: the stages compute their colours and texture coordinates in it,
	 * and the GPU reads them from where they are */
	ring->buffer = MTLR_MakeBuffer( size, MTLR_STORAGE_SHARED );
	if ( !ring->buffer )
	{
		HWR_RingReset( &ring->r, NULL, 0 );
		return qfalse;
	}
	HWR_RingReset( &ring->r, (byte *)MTLR_Send( ring->buffer, "contents" ), size );
	return ring->r.mapped != NULL;
}

/* A ring that was too small for a frame is twice the size for its next: the
 * old one goes when the commands that read it are done. */
static void MTLR_RenewRing( mtlr_ring_t *ring, size_t initial )
{
	if ( ring->r.overflowed )
	{
		size_t size = ring->r.size * 2;

		MTLR_Release( &ring->buffer );
		if ( !MTLR_MakeRing( ring, size ) )
			MTLR_MakeRing( ring, initial );
	}
	HWR_RingReset( &ring->r, ring->r.mapped, ring->r.size );
}

/*
===============================================================================
uploads

Pixels are copied into a staging buffer and from there to their texture by
commands of their own, committed ahead of the frame that draws with them.
===============================================================================
*/

static void MTLR_FlushUploads( void )
{
	if ( !mtlr.uploadCommands )
		return;
	MTLR_Send( mtlr.uploadEncoder, "endEncoding" );
	MTLR_Send( mtlr.uploadCommands, "commit" );
	MTLR_Release( &mtlr.uploadEncoder );
	if ( mtlr.stage >= 0 )
	{
		/* its memory is the GPU's to read until these are done */
		MTLR_Release( &mtlr.stages[mtlr.stage].flown );
		mtlr.stages[mtlr.stage].flown = mtlr.uploadCommands;
		mtlr.uploadCommands = NULL;
		mtlr.stage = -1;
	}
	else
		MTLR_Release( &mtlr.uploadCommands );
}

/* The open commands' blit encoder */
static id MTLR_UploadEncoder( void )
{
	if ( !mtlr.uploadCommands )
	{
		mtlr.uploadCommands = MTLR_Retain( MTLR_Send( mtlr.queue, "commandBuffer" ) );
		mtlr.uploadEncoder  = MTLR_Retain( MTLR_Send( mtlr.uploadCommands, "blitCommandEncoder" ) );
	}
	return mtlr.uploadEncoder;
}

/* So much staging memory. With once set the buffer is the caller's to
 * release when it has given it to a copy, which keeps it: for what is too
 * big for a stage, or comes when the GPU has not caught up with any. */
static byte *MTLR_StagingAlloc( size_t size, id *buffer, size_t *offset, qboolean *once )
{
	mtlr_stage_t *s = mtlr.stage >= 0 ? &mtlr.stages[mtlr.stage] : NULL;
	int i;

	*once = qfalse;
	if ( size <= MTLR_STAGE_SIZE && ( !s || s->used + size > MTLR_STAGE_SIZE ) )
	{
		MTLR_FlushUploads();
		s = NULL;
		for ( i = 0; i < MTLR_STAGES && !s; i++ )
			if ( mtlr.stages[i].buffer && MTLR_Done( &mtlr.stages[i].flown ) )
			{
				s = &mtlr.stages[i];
				s->used = 0;
				mtlr.stage = i;
			}
	}
	if ( size > MTLR_STAGE_SIZE || !s )
	{
		*buffer = MTLR_MakeBuffer( size, MTLR_STORAGE_SHARED );
		*offset = 0;
		*once   = qtrue;
		return *buffer ? (byte *)MTLR_Send( *buffer, "contents" ) : NULL;
	}
	*buffer = s->buffer;
	*offset = s->used;
	s->used += ( size + 15 ) & ~(size_t)15;
	return s->mapped + *offset;
}

/* The pixels as the texture has them: an image of three components reads
 * alpha as 1, as GL_RGB does, and one of one is grey, as GL_LUMINANCE. */
static void MTLR_CopyPixels( byte *dst, const byte *rgba, size_t count, int components )
{
	size_t i;

	if ( components == 4 )
	{
		memcpy( dst, rgba, count * 4 );
		return;
	}
	for ( i = 0; i < count; i++, dst += 4, rgba += 4 )
	{
		dst[0] = rgba[0];
		dst[1] = components == 1 ? rgba[0] : rgba[1];
		dst[2] = components == 1 ? rgba[0] : rgba[2];
		dst[3] = 255;
	}
}

/* The first level, and the ones below it made from that by the GPU */
static void MTLR_FillTexture( id texture, int width, int height, int levels, int components, const byte *rgba )
{
	const size_t size = (size_t)width * height * 4;
	mtlr_origin_t origin;
	mtlr_size_t extent;
	qboolean once;
	size_t offset;
	id buffer, encoder;
	byte *dst = MTLR_StagingAlloc( size, &buffer, &offset, &once );

	if ( !dst )
		return;
	MTLR_CopyPixels( dst, rgba, (size_t)width * height, components );
	memset( &origin, 0, sizeof( origin ) );
	extent.width  = (mtlr_uint)width;
	extent.height = (mtlr_uint)height;
	extent.depth  = 1;
	encoder = MTLR_UploadEncoder();
	( (void (*)( id, SEL, id, mtlr_uint, mtlr_uint, mtlr_uint, mtlr_size_t, id, mtlr_uint, mtlr_uint,
		mtlr_origin_t ))mtlr_message )( encoder,
		MTLR_SEL( "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
			"toTexture:destinationSlice:destinationLevel:destinationOrigin:" ),
		buffer, (mtlr_uint)offset, (mtlr_uint)width * 4, (mtlr_uint)size, extent, texture, 0, 0, origin );
	if ( levels > 1 )
		MTLR_SetId( encoder, "generateMipmapsForTexture:", texture );
	if ( once )
	{
		MTLR_Release( &buffer );
		/* (no more of it stands in line than one stage holds) */
		if ( size > MTLR_STAGE_SIZE )
			MTLR_FlushUploads();
	}
}

static void MTLR_UploadImage( int texnum, const byte *rgba, int width, int height, qboolean mipmap, int components )
{
	mtlr_image_t *img = &mtlr.images[texnum];
	int levels = 1;
	id pool;

	if ( mipmap )
	{
		int m = width > height ? width : height;

		while ( m > 1 )
		{
			m >>= 1;
			levels++;
		}
	}
	pool = MTLR_PoolNew();
	if ( !img->texture || img->width != width || img->height != height || img->levels != levels )
	{
		/* a frame on its way that draws with the old one keeps it */
		MTLR_Release( &img->texture );
		img->texture = MTLR_MakeTexture( MTLR_FORMAT_RGBA8, width, height, levels, MTLR_STORAGE_PRIVATE,
			MTLR_USAGE_SHADER_READ );
		if ( !img->texture )
		{
			Com_RefPrintf( PRINT_WARNING, "Metal: no texture of %dx%d\n", width, height );
			memset( img, 0, sizeof( *img ) );
			MTLR_PoolDrain( pool );
			return;
		}
	}
	img->width      = width;
	img->height     = height;
	img->levels     = levels;
	img->components = components;
	img->mipmap     = mipmap;
	MTLR_FillTexture( img->texture, width, height, levels, components, rgba );
	MTLR_PoolDrain( pool );
}

static void MTLR_UpdateImage( int texnum, const byte *rgba, int width, int height )
{
	mtlr_image_t *img = &mtlr.images[texnum];
	id pool;

	if ( !img->texture || img->width != width || img->height != height )
	{
		MTLR_UploadImage( texnum, rgba, width, height, qfalse, img->components ? img->components : 4 );
		return;
	}
	pool = MTLR_PoolNew();
	MTLR_FillTexture( img->texture, width, height, img->levels, img->components, rgba );
	MTLR_PoolDrain( pool );
}

/* Nothing is waited for: commands on their way keep what they use. */
static void MTLR_DestroyImages( const byte *keep )
{
	id pool = MTLR_PoolNew();
	int i;

	MTLR_FlushUploads();
	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
	{
		if ( !mtlr.images[i].texture || ( keep && keep[i] ) )
			continue;
		MTLR_Release( &mtlr.images[i].texture );
		memset( &mtlr.images[i], 0, sizeof( mtlr.images[i] ) );
	}
	MTLR_PoolDrain( pool );
}

/*
===============================================================================
the world's and the models' vertexes
===============================================================================
*/

static void MTLR_DestroyWorldVbo( void )
{
	MTLR_Release( &mtlr.worldVbo );
}

static qboolean MTLR_CreateWorldVbo( const void *data, int size )
{
	/* (the GPU copies in words) */
	const size_t whole = ( (size_t)size + 3 ) & ~(size_t)3;
	id pool = MTLR_PoolNew();
	id staging;
	byte *dst;

	MTLR_DestroyWorldVbo();
	staging = MTLR_MakeBuffer( whole, MTLR_STORAGE_SHARED );
	dst = staging ? (byte *)MTLR_Send( staging, "contents" ) : NULL;
	if ( dst )
		memcpy( dst, data, (size_t)size );
	if ( dst && mtlr.unified )
	{
		/* one memory: the GPU reads it where the CPU wrote it */
		mtlr.worldVbo = staging;
		staging = NULL;
	}
	else if ( dst && ( mtlr.worldVbo = MTLR_MakeBuffer( whole, MTLR_STORAGE_PRIVATE ) ) != NULL )
		/* written once, read from then on by the GPU only: in its own memory */
		( (void (*)( id, SEL, id, mtlr_uint, id, mtlr_uint, mtlr_uint ))mtlr_message )( MTLR_UploadEncoder(),
			MTLR_SEL( "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:" ),
			staging, 0, mtlr.worldVbo, 0, (mtlr_uint)whole );
	MTLR_Release( &staging );
	MTLR_PoolDrain( pool );
	return mtlr.worldVbo != NULL;
}

static qboolean MTLR_HaveWorldVbo( void )
{
	return mtlr.worldVbo != NULL;
}

static void MTLR_DestroyModelVbo( void )
{
	MTLR_Release( &mtlr.modelVbo );
}

static qboolean MTLR_CreateModelVbo( int size )
{
	MTLR_DestroyModelVbo();
	/* written as models come, where nothing reads yet */
	mtlr.modelVbo = MTLR_MakeBuffer( (size_t)size, MTLR_STORAGE_SHARED );
	return mtlr.modelVbo != NULL;
}

static void MTLR_WriteModelVbo( const hwr_part_t *parts, int numParts )
{
	byte *dst = (byte *)MTLR_Send( mtlr.modelVbo, "contents" );
	int i;

	for ( i = 0; dst && i < numParts; i++ )
		memcpy( dst + parts[i].at, parts[i].data, (size_t)parts[i].size );
}

/*
===============================================================================
pipeline states
===============================================================================
*/

static void MTLR_Attribute( id desc, unsigned location, mtlr_uint format, mtlr_uint offset, mtlr_uint buffer )
{
	id a = MTLR_SendUint( MTLR_Send( desc, "attributes" ), "objectAtIndexedSubscript:", location );

	MTLR_Set( a, "setFormat:", format );
	MTLR_Set( a, "setOffset:", offset );
	MTLR_Set( a, "setBufferIndex:", buffer );
}

/* How far apart a buffer's vertexes are; with every set, one for the draw */
static void MTLR_Layout( id desc, unsigned buffer, mtlr_uint stride, qboolean every )
{
	id l = MTLR_SendUint( MTLR_Send( desc, "layouts" ), "objectAtIndexedSubscript:", buffer );

	MTLR_Set( l, "setStride:", stride );
	MTLR_Set( l, "setStepFunction:", every ? MTLR_STEP_PER_VERTEX : MTLR_STEP_PER_INSTANCE );
	MTLR_Set( l, "setStepRate:", 1 );
}

/* What a key's vertex function reads, and where from: hwr.src and hwr.offset
 * are the buffers. Every attribute the function names has to be there. */
static id MTLR_VertexDescriptor( uint32_t key )
{
	id desc = MTLR_Send( (id)objc_getClass( "MTLVertexDescriptor" ), "vertexDescriptor" );
	const int layout = HWR_KEY_LAYOUT( key );
	int i;

	if ( key & HWR_KEY_MODEL )
	{
		const unsigned vectors = ( key & HWR_KEY_BONES ) ? 7 : 5;

		if ( key & HWR_KEY_BONES )
		{
			/* hwr_skin_t */
			for ( i = 0; i < 4; i++ )
				MTLR_Attribute( desc, (unsigned)i, MTLR_VERTEX_FLOAT4, (mtlr_uint)i * 16, 0 );
			MTLR_Attribute( desc, 4, MTLR_VERTEX_FLOAT3, offsetof( hwr_skin_t, normal ), 0 );
			MTLR_Attribute( desc, 5, MTLR_VERTEX_FLOAT2, offsetof( hwr_skin_t, st ), 0 );
			MTLR_Attribute( desc, 6, MTLR_VERTEX_UCHAR4, offsetof( hwr_skin_t, bones ), 0 );
			MTLR_Layout( desc, 0, sizeof( hwr_skin_t ), qtrue );
		}
		else
		{
			/* md3XyzNormal_t of the frame and of the one before, and md3St_t */
			for ( i = 0; i < 2; i++ )
			{
				MTLR_Attribute( desc, (unsigned)i * 3, MTLR_VERTEX_SHORT4_NORM, 0, (mtlr_uint)i );
				MTLR_Attribute( desc, (unsigned)i * 3 + 1, MTLR_VERTEX_UCHAR4_NORM, 4, (mtlr_uint)i );
				MTLR_Layout( desc, (unsigned)i, 8, qtrue );
			}
			MTLR_Attribute( desc, 2, MTLR_VERTEX_FLOAT2, 0, 2 );
			MTLR_Layout( desc, 2, 8, qtrue );
		}
		for ( i = 0; i < HWR_MODEL_VECTORS; i++ )
			MTLR_Attribute( desc, vectors + (unsigned)i, MTLR_VERTEX_FLOAT4, (mtlr_uint)i * 16, MTLR_VB_VECTORS );
		MTLR_Layout( desc, MTLR_VB_VECTORS, HWR_MODEL_VECTORS * 16, qfalse );
		return desc;
	}
	MTLR_Attribute( desc, 0, MTLR_VERTEX_FLOAT3, 0, 0 );
	MTLR_Layout( desc, 0, layout == HWR_LAYOUT_STREAM ? 16 : sizeof( worldVert_t ), qtrue );
	if ( layout == HWR_LAYOUT_WORLD_LIGHT )
		return desc;
	MTLR_Attribute( desc, 1, MTLR_VERTEX_UCHAR4_NORM, 0, 1 );
	if ( layout == HWR_LAYOUT_WORLD_CONST )
		MTLR_Layout( desc, 1, 4, qfalse );
	else
		MTLR_Layout( desc, 1, layout == HWR_LAYOUT_STREAM ? 4 : sizeof( worldVert_t ), qtrue );
	if ( ( key & HWR_KEY_FOG ) )
		return desc;
	/* (the lightmap's coordinates alone are these, bound further on) */
	MTLR_Attribute( desc, 2, ( key & HWR_KEY_LIGHTMAPPED ) ? MTLR_VERTEX_FLOAT4 : MTLR_VERTEX_FLOAT2, 0, 2 );
	MTLR_Layout( desc, 2, layout == HWR_LAYOUT_STREAM ? 8 : sizeof( worldVert_t ), qtrue );
	return desc;
}

static int MTLR_VertexFunction( uint32_t key )
{
	if ( key & HWR_KEY_BONES )
		return ( key & HWR_KEY_FOG ) ? MTLR_FN_BONES_FOG : MTLR_FN_BONES;
	if ( key & HWR_KEY_MODEL )
		return ( key & HWR_KEY_FOG ) ? MTLR_FN_MODEL_FOG : MTLR_FN_MODEL;
	return ( key & HWR_KEY_LIGHTMAPPED ) ? MTLR_FN_LIGHTMAPPED : ( key & HWR_KEY_FOG ) ? MTLR_FN_FOG
		: HWR_KEY_LAYOUT( key ) == HWR_LAYOUT_WORLD_LIGHT ? MTLR_FN_LIGHT : MTLR_FN_GENERIC;
}

static id MTLR_CreatePipeline( uint32_t key )
{
	/* HWR_BLEND_* as Metal numbers them */
	static const mtlr_uint factors[] = { 0, 1, 2, 3, 6, 7, 4, 5, 8, 9, 10 };
	id error = NULL, color, state;
	id pool = MTLR_PoolNew();
	id desc = MTLR_New( "MTLRenderPipelineDescriptor" );

	MTLR_SetId( desc, "setVertexFunction:", mtlr.functions[MTLR_VertexFunction( key )] );
	MTLR_SetId( desc, "setFragmentFunction:", mtlr.functions[( ( key & HWR_KEY_LIGHTMAPPED )
		? MTLR_FN_LIGHTMAPPED_FRAGMENT : MTLR_FN_FRAGMENT ) + HWR_KEY_ATEST( key )] );
	MTLR_SetId( desc, "setVertexDescriptor:", MTLR_VertexDescriptor( key ) );
	MTLR_Set( desc, "setDepthAttachmentPixelFormat:", MTLR_FORMAT_DEPTH32 );
	color = MTLR_SendUint( MTLR_Send( desc, "colorAttachments" ), "objectAtIndexedSubscript:", 0 );
	MTLR_Set( color, "setPixelFormat:", MTLR_FORMAT_RGBA8 );
	if ( key & MTLR_KEY_NO_COLOR )
		MTLR_Set( color, "setWriteMask:", 0 );
	if ( key & HWR_KEY_BLEND_MASK )
	{
		const mtlr_uint src = factors[HWR_BlendFactor( key, qtrue )];
		const mtlr_uint dst = factors[HWR_BlendFactor( key, qfalse )];

		MTLR_SetBool( color, "setBlendingEnabled:", qtrue );
		MTLR_Set( color, "setSourceRGBBlendFactor:", src );
		MTLR_Set( color, "setDestinationRGBBlendFactor:", dst );
		/* alpha saturate is (1, 1, 1, 1) for alpha */
		MTLR_Set( color, "setSourceAlphaBlendFactor:", src == 10 ? 1 : src );
		MTLR_Set( color, "setDestinationAlphaBlendFactor:", dst );
	}
	state = ( (id (*)( id, SEL, id, id * ))mtlr_message )( mtlr.device,
		MTLR_SEL( "newRenderPipelineStateWithDescriptor:error:" ), desc, &error );
	if ( !state )
	{
		MTLR_Fail( "a pipeline state", error );
		Com_RefPrintf( PRINT_WARNING, "Metal would not take the pipeline state of key %08x\n", key );
	}
	MTLR_Release( &desc );
	MTLR_PoolDrain( pool );
	return state;
}

static id MTLR_Pipeline( uint32_t key )
{
	uint32_t h;
	unsigned n;

	key &= MTLR_KEY_PIPELINE | MTLR_KEY_NO_COLOR;
	h = ( key * 2654435761u ) >> 22;    /* 10 bits */
	for ( n = 0; n < MTLR_PIPELINE_TABLE; n++, h = ( h + 1 ) & ( MTLR_PIPELINE_TABLE - 1 ) )
	{
		mtlr_pipeline_t *p = &mtlr.pipelines[h];

		if ( p->state && p->key == key )
			return p->state;
		if ( !p->state )
		{
			if ( mtlr.numPipelines >= MTLR_PIPELINE_TABLE * 3 / 4 )
				return NULL;
			p->state = MTLR_CreatePipeline( key );
			if ( !p->state )
				return NULL;
			p->key = key;
			mtlr.numPipelines++;
			/* one no shader said it would draw with: a hitch, and to be found */
			if ( mtlr.drawing )
			{
				mtlr.madeAtDraw++;
				Com_RefPrintf( PRINT_WARNING, "Metal: the pipeline state of key %08x was made at a draw\n", key );
			}
			return p->state;
		}
	}
	return NULL;
}

static void MTLR_Precreate( uint32_t key )
{
	MTLR_Pipeline( key );
}

static void MTLR_SavePipelineCache( void )
{
	/* the system keeps what it compiled of the functions, by itself */
}

/*
===============================================================================
the pictures
===============================================================================
*/

/* How far the frontend's sync index has gone round since it was last looked
 * at: no less than this. It stands still while the frontend skips frames. */
static void MTLR_Turn( void )
{
	unsigned now = mtlr.iface->get_sync_index( mtlr.iface->handle );

	if ( now >= mtlr.indices )
		return;
	mtlr.turn += ( now + mtlr.indices - mtlr.index ) % mtlr.indices;
	mtlr.index = now;
}

/* A target that no frame of the frontend's still to be committed reads. When
 * its index comes to a value, the frontend has committed what it drew from the
 * picture handed over under it, and it draws from a picture until the next
 * takes its place: so one is free once the index has gone all the way round
 * since that. One replaced in the very turn it was given in was never drawn
 * from at all. The one handed over last is the frontend's. -1 with none. */
static int MTLR_PickTarget( void )
{
	unsigned i;
	int sure = -1, skipped = -1;

#define MTLR_OLDER( t, than ) ( (than) < 0 || (int)( (t)->order - mtlr.targets[than].order ) < 0 )
	for ( i = 0; i < mtlr.numTargets; i++ )
	{
		mtlr_target_t *t = &mtlr.targets[i];

		if ( (int)i == mtlr.shown )
			continue;
		if ( !t->lent || mtlr.turn - t->taken >= mtlr.indices )
		{
			t->lent = qfalse;
			if ( MTLR_OLDER( t, sure ) )
				sure = (int)i;
		}
		else if ( t->given == t->taken && MTLR_OLDER( t, skipped ) )
			skipped = (int)i;
	}
#undef MTLR_OLDER
	return sure >= 0 ? sure : skipped;
}

/*
===============================================================================
frames
===============================================================================
*/

static void MTLR_SetViewport( double x, double y, double width, double height, double zNear, double zFar )
{
	mtlr_viewport_t v;

	v.x      = x;
	v.y      = y;
	v.width  = width;
	v.height = height;
	v.znear  = zNear;
	v.zfar   = zFar;
	( (void (*)( id, SEL, mtlr_viewport_t ))mtlr_message )( mtlr.encoder, mtlr.selViewport, v );
}

/* Nothing the encoder has set is known to be what a draw wants */
static void MTLR_ForgetBound( void )
{
	mtlr.boundPipeline = mtlr.boundDepth = NULL;
	mtlr.boundTexture[0] = mtlr.boundTexture[1] = NULL;
	mtlr.boundSampler[0] = mtlr.boundSampler[1] = NULL;
	memset( mtlr.boundBuffers, 0, sizeof( mtlr.boundBuffers ) );
	mtlr.boundCull    = -1;
	mtlr.boundBias    = qfalse;
	mtlr.boundBones   = 0;
	mtlr.constantsSet = qfalse;
}

static void MTLR_BeginFrame( void )
{
	mtlr_slot_t *s = NULL;
	mtlr_color_t black;
	id pool, desc, a;
	unsigned i;
	int target;

	if ( !mtlr.iface || !mtlr.numSlots )
		return;
	/* The frame is written into a slot the GPU is done with and drawn into a
	 * picture the frontend is done with: with none of either there is no
	 * frame, and nothing is waited for. */
	MTLR_Turn();
	for ( i = 1; i <= mtlr.numSlots && !s; i++ )
		if ( MTLR_Done( &mtlr.slots[( mtlr.current + i ) % mtlr.numSlots].flown ) )
			s = &mtlr.slots[( mtlr.current + i ) % mtlr.numSlots];
	if ( !s || ( target = MTLR_PickTarget() ) < 0 )
		return;
	MTLR_RenewRing( &s->vring, MTLR_RING_SIZE );
	MTLR_RenewRing( &s->iring, MTLR_INDEX_RING_SIZE );
	if ( !s->vring.r.mapped || !s->iring.r.mapped )
		return;

	pool = MTLR_PoolNew();
	mtlr.commands = MTLR_Retain( MTLR_Send( mtlr.queue, "commandBuffer" ) );
	if ( !mtlr.commands )
	{
		MTLR_PoolDrain( pool );
		return;
	}
	/* One pass, which starts black and far and keeps no depth: on an Apple GPU
	 * the depth never leaves the tiles' memory. */
	desc = MTLR_Send( (id)objc_getClass( "MTLRenderPassDescriptor" ), "renderPassDescriptor" );
	black.red = black.green = black.blue = 0.0;
	black.alpha = 1.0;
	a = MTLR_SendUint( MTLR_Send( desc, "colorAttachments" ), "objectAtIndexedSubscript:", 0 );
	MTLR_SetId( a, "setTexture:", mtlr.targets[target].color );
	MTLR_Set( a, "setLoadAction:", MTLR_LOAD_CLEAR );
	MTLR_Set( a, "setStoreAction:", MTLR_STORE );
	( (void (*)( id, SEL, mtlr_color_t ))mtlr_message )( a, MTLR_SEL( "setClearColor:" ), black );
	a = MTLR_Send( desc, "depthAttachment" );
	MTLR_SetId( a, "setTexture:", mtlr.depth );
	MTLR_Set( a, "setLoadAction:", MTLR_LOAD_CLEAR );
	MTLR_Set( a, "setStoreAction:", MTLR_STORE_DONT_CARE );
	( (void (*)( id, SEL, double ))mtlr_message )( a, MTLR_SEL( "setClearDepth:" ), 1.0 );
	mtlr.encoder = MTLR_Retain( MTLR_SendId( mtlr.commands, "renderCommandEncoderWithDescriptor:", desc ) );
	MTLR_PoolDrain( pool );
	if ( !mtlr.encoder )
	{
		MTLR_Release( &mtlr.commands );
		return;
	}
	/* as GL's: a face goes round as it does in the picture */
	MTLR_Set( mtlr.encoder, "setFrontFacingWinding:", MTLR_WINDING_CCW );

	mtlr.current = (unsigned)( s - mtlr.slots );
	mtlr.slot    = s;
	mtlr.drawn   = target;
	mtlr.scissorEmpty = qfalse;
	MTLR_ForgetBound();
	hwr.vring     = &s->vring.r;
	hwr.iring     = &s->iring.r;
	hwr.frameOpen = qtrue;
}

static qboolean MTLR_Present( void )
{
	mtlr_target_t *t;
	id pool;

	if ( !mtlr.encoder )
		return qfalse;
	pool = MTLR_PoolNew();
	MTLR_Send( mtlr.encoder, "endEncoding" );
	MTLR_Release( &mtlr.encoder );
	/* the textures it draws with go first */
	MTLR_FlushUploads();
	/* before video_refresh: the frontend's work on the queue comes after */
	MTLR_Send( mtlr.commands, "commit" );
	MTLR_Release( &mtlr.slot->flown );
	mtlr.slot->flown = mtlr.commands;
	mtlr.commands    = NULL;

	/* the picture is the frontend's to show, and the last one is not */
	t = &mtlr.targets[mtlr.drawn];
	mtlr.iface->set_texture( mtlr.iface->handle, t->color );
	if ( mtlr.shown >= 0 )
	{
		mtlr.targets[mtlr.shown].taken = mtlr.turn;
		mtlr.targets[mtlr.shown].order = ++mtlr.order;
	}
	t->lent  = qtrue;
	t->given = t->taken = mtlr.turn;
	mtlr.shown = mtlr.drawn;
	MTLR_PoolDrain( pool );
	return qtrue;
}

/* A frame recorded and not handed over: its commands are never committed. */
static void MTLR_DiscardFrame( void )
{
	id pool;

	if ( !mtlr.encoder )
		return;
	pool = MTLR_PoolNew();
	MTLR_Send( mtlr.encoder, "endEncoding" );
	MTLR_Release( &mtlr.encoder );
	MTLR_Release( &mtlr.commands );
	MTLR_PoolDrain( pool );
}

/*
===============================================================================
drawing
===============================================================================
*/

/* GL's clip space to Metal's: depth 0..1; y is up, as GL's */
static const float mtlr_clipCorrection[16] = {
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f, 1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f
};

static void MTLR_SetScissor( void )
{
	mtlr_rect_t r;
	int x, y, w, h;

	HWR_TopDownRect( hwr.scissor, &x, &y, &w, &h );
	/* Metal takes no empty one: nothing is drawn then */
	mtlr.scissorEmpty = w <= 0 || h <= 0;
	if ( mtlr.scissorEmpty )
		return;
	r.x      = (mtlr_uint)x;
	r.y      = (mtlr_uint)y;
	r.width  = (mtlr_uint)w;
	r.height = (mtlr_uint)h;
	( (void (*)( id, SEL, mtlr_rect_t ))mtlr_message )( mtlr.encoder, mtlr.selScissor, r );
}

static void MTLR_BindBuffer( unsigned index, id buffer, size_t offset )
{
	if ( mtlr.boundBuffers[index] != buffer )
		( (void (*)( id, SEL, id, mtlr_uint, mtlr_uint ))mtlr_message )( mtlr.encoder, mtlr.selVertexBuffer,
			buffer, (mtlr_uint)offset, index );
	else if ( mtlr.boundOffsets[index] != offset )
		( (void (*)( id, SEL, mtlr_uint, mtlr_uint ))mtlr_message )( mtlr.encoder, mtlr.selVertexOffset,
			(mtlr_uint)offset, index );
	mtlr.boundBuffers[index] = buffer;
	mtlr.boundOffsets[index] = offset;
}

static void MTLR_BindTexture( unsigned unit, const mtlr_image_t *img, int texnum )
{
	id sampler = mtlr.samplers[HWR_Sampler( texnum, img->mipmap )];

	if ( img->texture != mtlr.boundTexture[unit] )
	{
		MTLR_SetIdAt( mtlr.encoder, mtlr.selTexture, img->texture, unit );
		mtlr.boundTexture[unit] = img->texture;
	}
	if ( sampler != mtlr.boundSampler[unit] )
	{
		MTLR_SetIdAt( mtlr.encoder, mtlr.selSampler, sampler, unit );
		mtlr.boundSampler[unit] = sampler;
	}
}

/* The draw's constants, in the frame's own memory: qfalse when that is full */
static qboolean MTLR_Constants( const float *mvp )
{
	size_t offset;
	float *c = (float *)HWR_RingVertexes( MTLR_CONSTANTS_SIZE, MTLR_CONSTANTS_ALIGN, &offset );

	if ( !c )
		return qfalse;
	memcpy( c, mvp, 64 );
	memcpy( c + 16, hwr.tcScale, sizeof( hwr.tcScale ) );
	memcpy( c + 20, hwr.tcPlane, sizeof( hwr.tcPlane ) );
	memcpy( c + 24, hwr.fogEye, sizeof( hwr.fogEye ) );
	MTLR_BindBuffer( MTLR_VB_CONSTANTS, mtlr.slot->vring.buffer, offset );
	mtlr.constantsSet = qtrue;
	return qtrue;
}

static void MTLR_BindKey( uint32_t key )
{
	const int cull = HWR_KEY_CULL( key );
	const qboolean bias = ( key & HWR_KEY_POLYOFFSET ) != 0;
	id depth = mtlr.depthStates[( ( key & HWR_KEY_DEPTHMASK ) ? 1 : 0 ) | ( ( key & HWR_KEY_NODEPTHTEST ) ? 2 : 0 ) |
		( ( key & HWR_KEY_DEPTHEQUAL ) ? 4 : 0 )];

	if ( depth != mtlr.boundDepth )
	{
		( (void (*)( id, SEL, id ))mtlr_message )( mtlr.encoder, mtlr.selDepth, depth );
		mtlr.boundDepth = depth;
	}
	if ( cull != mtlr.boundCull )
	{
		( (void (*)( id, SEL, mtlr_uint ))mtlr_message )( mtlr.encoder, mtlr.selCull,
			cull == HWR_CULL_FRONT ? MTLR_CULL_FRONT : cull == HWR_CULL_BACK ? MTLR_CULL_BACK : MTLR_CULL_NONE );
		mtlr.boundCull = cull;
	}
	if ( bias != mtlr.boundBias || ( bias && ( hwr.dirty & HWR_DIRTY_BIAS ) ) )
	{
		( (void (*)( id, SEL, float, float, float ))mtlr_message )( mtlr.encoder, mtlr.selBias,
			bias ? hwr.offsetUnits : 0.0f, bias ? hwr.offsetFactor : 0.0f, 0.0f );
		mtlr.boundBias = bias;
	}
}

static void MTLR_Draw( size_t indexOffset, int numIndexes, qboolean lines )
{
	mtlr_image_t *img;
	uint32_t key;
	id pipeline, buffer;
	int i, n, texnum;

	if ( !mtlr.encoder )
		return;
	texnum = hwr.texnum > 0 && hwr.texnum < HWR_MAX_IMAGES ? hwr.texnum : 0;
	if ( !mtlr.images[texnum].texture )
		texnum = ( tr.defaultImage ? tr.defaultImage->texnum : 0 );
	img = &mtlr.images[texnum];
	if ( !img->texture )
		return;

	key = HWR_Key( hwr.stateBits, hwr.cull, hwr.polygonOffset, hwr.layout, lines );
	mtlr.drawing = qtrue;
	pipeline = MTLR_Pipeline( key );
	mtlr.drawing = qfalse;
	if ( !pipeline )
		return;
	if ( pipeline != mtlr.boundPipeline )
	{
		( (void (*)( id, SEL, id ))mtlr_message )( mtlr.encoder, mtlr.selPipeline, pipeline );
		mtlr.boundPipeline = pipeline;
	}
	MTLR_BindKey( key );
	MTLR_BindTexture( 0, img, texnum );
	if ( hwr.layout & HWR_LAYOUT_LIGHTMAPPED )
	{
		texnum = hwr.lightmapTexnum > 0 && hwr.lightmapTexnum < HWR_MAX_IMAGES ? hwr.lightmapTexnum : 0;
		if ( !mtlr.images[texnum].texture )
			texnum = ( tr.whiteImage ? tr.whiteImage->texnum : 0 );
		if ( !mtlr.images[texnum].texture )
			return;
		MTLR_BindTexture( 1, &mtlr.images[texnum], texnum );
	}

	if ( hwr.dirty & HWR_DIRTY_VIEWPORT )
	{
		float r[4];

		HWR_TopDownViewport( r );
		MTLR_SetViewport( r[0], r[1], r[2], r[3], hwr.depthRange[0], hwr.depthRange[1] );
	}
	if ( hwr.dirty & HWR_DIRTY_SCISSOR )
		MTLR_SetScissor();
	if ( ( hwr.dirty & ( HWR_DIRTY_MVP | HWR_DIRTY_TCSCALE ) ) || !mtlr.constantsSet )
	{
		float mvp[16];

		HWR_ComputeMvp( mtlr_clipCorrection, mvp );
		if ( !MTLR_Constants( mvp ) )
		{
			/* the next draw is told all of it again */
			hwr.dirty |= HWR_DIRTY_MVP;
			hwr.dirty &= ~( HWR_DIRTY_VIEWPORT | HWR_DIRTY_SCISSOR );
			return;
		}
	}
	hwr.dirty = 0;
	if ( mtlr.scissorEmpty )
		return;

	if ( ( hwr.layout & HWR_LAYOUT_BONES ) && hwr.bonesSerial != mtlr.boundBones )
	{
		MTLR_BindBuffer( MTLR_VB_BONES, mtlr.slot->vring.buffer, hwr.bonesOffset );
		mtlr.boundBones = hwr.bonesSerial;
	}
	/* the streams the key's function reads: those of its vertex descriptor */
	n = ( hwr.layout & HWR_LAYOUT_MODEL ) ? 4 : HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_WORLD_LIGHT ? 1
		: ( hwr.layout & HWR_LAYOUT_FOG ) ? 2 : 3;
	for ( i = 0; i < n; i++ )
	{
		size_t offset = hwr.offset[i];

		if ( ( hwr.layout & HWR_LAYOUT_BONES ) && ( i == 1 || i == 2 ) )
			continue;
		buffer = hwr.src[i] == HWR_SRC_WORLD ? mtlr.worldVbo : hwr.src[i] == HWR_SRC_MODEL ? mtlr.modelVbo
			: mtlr.slot->vring.buffer;
		if ( !buffer )
			return;
		if ( i == 2 && ( hwr.layout & HWR_LAYOUT_TC_LIGHTMAP ) )
			offset += HWR_TC_LIGHTMAP_SHIFT;
		MTLR_BindBuffer( (unsigned)i, buffer, offset );
	}

	/* a model's triangles are where its vertexes are */
	buffer = hwr.indexSrc == HWR_SRC_MODEL ? mtlr.modelVbo : mtlr.slot->iring.buffer;
	if ( !buffer )
		return;
	( (void (*)( id, SEL, mtlr_uint, mtlr_uint, mtlr_uint, id, mtlr_uint ))mtlr_message )( mtlr.encoder, mtlr.selDraw,
		lines ? MTLR_PRIMITIVE_LINE : MTLR_PRIMITIVE_TRIANGLE, (mtlr_uint)numIndexes, MTLR_INDEX_UINT32,
		buffer, (mtlr_uint)indexOffset );
}

/* Clears what the scissor lets through, as glClear does. A pass of Metal's
 * clears only as it begins: this draws the far plane over the rectangle, in
 * the colour or with none, writing depth or not. */
static void MTLR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a )
{
	static const float corners[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
	static const float identity[16] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
	static const glIndex_t quad[6] = { 0, 1, 2, 0, 2, 3 };
	float savedScale[4], savedPlane[4];
	size_t at[3], indexOffset;
	float *xyz, *st;
	byte *colors, *indexes = NULL;
	id pipeline, depthState;
	int i;

	if ( !mtlr.encoder || !mtlr.white )
		return;
	pipeline = MTLR_Pipeline( color ? 0 : MTLR_KEY_NO_COLOR );
	xyz      = (float *)HWR_RingVertexes( 4 * 16, 16, &at[0] );
	colors   = HWR_RingVertexes( 4 * 4, 16, &at[1] );
	st       = (float *)HWR_RingVertexes( 4 * 8, 16, &at[2] );
	/* behind what a batch has reserved of the index ring, which stays its own */
	indexOffset = ( hwr.iring->used + 3 ) & ~(size_t)3;
	if ( indexOffset + sizeof( quad ) <= hwr.iring->size )
	{
		indexes = hwr.iring->mapped + indexOffset;
		hwr.iring->used = indexOffset + sizeof( quad );
	}
	if ( !pipeline || !xyz || !colors || !st || !indexes )
		return;
	for ( i = 0; i < 4; i++ )
	{
		xyz[i * 4]     = corners[i][0];
		xyz[i * 4 + 1] = corners[i][1];
		xyz[i * 4 + 2] = 1.0f;
		xyz[i * 4 + 3] = 1.0f;
		colors[i * 4]     = (byte)( r * 255.0f + 0.5f );
		colors[i * 4 + 1] = (byte)( g * 255.0f + 0.5f );
		colors[i * 4 + 2] = (byte)( b * 255.0f + 0.5f );
		colors[i * 4 + 3] = (byte)( a * 255.0f + 0.5f );
		st[i * 2] = st[i * 2 + 1] = 0.0f;
	}
	memcpy( indexes, quad, sizeof( quad ) );

	/* the texture coordinates as they are */
	memcpy( savedScale, hwr.tcScale, sizeof( savedScale ) );
	memcpy( savedPlane, hwr.tcPlane, sizeof( savedPlane ) );
	hwr.tcScale[0] = hwr.tcScale[1] = 1.0f;
	hwr.tcScale[2] = hwr.tcScale[3] = 0.0f;
	memset( hwr.tcPlane, 0, sizeof( hwr.tcPlane ) );
	i = MTLR_Constants( identity );
	memcpy( hwr.tcScale, savedScale, sizeof( savedScale ) );
	memcpy( hwr.tcPlane, savedPlane, sizeof( savedPlane ) );
	if ( !i )
		return;
	if ( hwr.dirty & HWR_DIRTY_SCISSOR )
	{
		MTLR_SetScissor();
		hwr.dirty &= ~HWR_DIRTY_SCISSOR;
	}
	if ( !mtlr.scissorEmpty )
	{
		depthState = depth ? mtlr.depthClear : mtlr.depthStates[2];
		MTLR_SetViewport( 0.0, 0.0, mtlr.width, mtlr.height, 0.0, 1.0 );
		( (void (*)( id, SEL, id ))mtlr_message )( mtlr.encoder, mtlr.selPipeline, pipeline );
		( (void (*)( id, SEL, id ))mtlr_message )( mtlr.encoder, mtlr.selDepth, depthState );
		( (void (*)( id, SEL, mtlr_uint ))mtlr_message )( mtlr.encoder, mtlr.selCull, MTLR_CULL_NONE );
		( (void (*)( id, SEL, float, float, float ))mtlr_message )( mtlr.encoder, mtlr.selBias, 0.0f, 0.0f, 0.0f );
		MTLR_SetIdAt( mtlr.encoder, mtlr.selTexture, mtlr.white, 0 );
		MTLR_SetIdAt( mtlr.encoder, mtlr.selSampler, mtlr.samplers[0], 0 );
		for ( i = 0; i < 3; i++ )
			MTLR_BindBuffer( (unsigned)i, mtlr.slot->vring.buffer, at[i] );
		( (void (*)( id, SEL, mtlr_uint, mtlr_uint, mtlr_uint, id, mtlr_uint ))mtlr_message )( mtlr.encoder,
			mtlr.selDraw, MTLR_PRIMITIVE_TRIANGLE, 6, MTLR_INDEX_UINT32, mtlr.slot->iring.buffer,
			(mtlr_uint)indexOffset );
	}
	/* the next draw sets its own again */
	{
		id buffers[MTLR_VB_COUNT];
		size_t offsets[MTLR_VB_COUNT];

		memcpy( buffers, mtlr.boundBuffers, sizeof( buffers ) );
		memcpy( offsets, mtlr.boundOffsets, sizeof( offsets ) );
		MTLR_ForgetBound();
		/* (but for the buffers, which are where this left them) */
		memcpy( mtlr.boundBuffers, buffers, sizeof( buffers ) );
		memcpy( mtlr.boundOffsets, offsets, sizeof( offsets ) );
	}
	hwr.dirty |= HWR_DIRTY_VIEWPORT;
}

/*
===============================================================================
init and shutdown
===============================================================================
*/

void MTLR_SetInterface( const struct retro_hw_render_interface_metal *iface )
{
	mtlr.iface = iface;
}

qboolean MTLR_HaveInterface( void )
{
	return mtlr.iface != NULL;
}

static id MTLR_MakeFunction( const unsigned char *air, size_t size, const char *name )
{
	id error = NULL, function = NULL;
	id data = MTLR_DataCreate( air, size, NULL, NULL );
	id library = ( (id (*)( id, SEL, id, id * ))mtlr_message )( mtlr.device,
		MTLR_SEL( "newLibraryWithData:error:" ), data, &error );

	MTLR_Release( &data );
	if ( !library )
	{
		MTLR_Fail( name, error );
		return NULL;
	}
	function = MTLR_SendId( library, "newFunctionWithName:",
		( (id (*)( id, SEL, const char * ))mtlr_message )( (id)objc_getClass( "NSString" ),
			MTLR_SEL( "stringWithUTF8String:" ), name ) );
	MTLR_Release( &library );
	if ( !function )
		Com_RefPrintf( PRINT_WARNING, "Metal: no function %s in its library\n", name );
	return function;
}

static qboolean MTLR_MakeFunctions( void )
{
#define MTLR_AIR( name ) { mtlr_air_##name, sizeof( mtlr_air_##name ), #name }
	static const struct { const unsigned char *air; size_t size; const char *name; } air[MTLR_FN_COUNT] = {
		MTLR_AIR( generic_vert ), MTLR_AIR( light_vert ), MTLR_AIR( fog_vert ), MTLR_AIR( lightmapped_vert ),
		MTLR_AIR( model_vert ), MTLR_AIR( model_fog_vert ), MTLR_AIR( bones_vert ), MTLR_AIR( bones_fog_vert ),
		MTLR_AIR( generic_frag_0 ), MTLR_AIR( generic_frag_1 ), MTLR_AIR( generic_frag_2 ), MTLR_AIR( generic_frag_3 ),
		MTLR_AIR( lightmapped_frag_0 ), MTLR_AIR( lightmapped_frag_1 ), MTLR_AIR( lightmapped_frag_2 ),
		MTLR_AIR( lightmapped_frag_3 )
	};
#undef MTLR_AIR
	int i;

	for ( i = 0; i < MTLR_FN_COUNT; i++ )
		if ( !( mtlr.functions[i] = MTLR_MakeFunction( air[i].air, air[i].size, air[i].name ) ) )
			return qfalse;
	return qtrue;
}

static qboolean MTLR_MakeStates( void )
{
	/* GL_NEAREST .. GL_LINEAR_MIPMAP_LINEAR as minifying filters, the
	 * magnifying one from GL_TextureMode's table, then plain linear */
	static const struct { mtlr_uint filter, mip; } modes[HWR_FILTERS] = {
		{ MTLR_FILTER_NEAREST, MTLR_MIP_NONE    },
		{ MTLR_FILTER_LINEAR,  MTLR_MIP_NONE    },
		{ MTLR_FILTER_NEAREST, MTLR_MIP_NEAREST },
		{ MTLR_FILTER_LINEAR,  MTLR_MIP_NEAREST },
		{ MTLR_FILTER_NEAREST, MTLR_MIP_LINEAR  },
		{ MTLR_FILTER_LINEAR,  MTLR_MIP_LINEAR  },
		{ MTLR_FILTER_LINEAR,  MTLR_MIP_NONE    }
	};
	int i, clamp;

	/* GL writes no depth with its test off; the clears do */
	for ( i = 0; i <= 8; i++ )
	{
		id desc = MTLR_New( "MTLDepthStencilDescriptor" );
		id state;

		MTLR_Set( desc, "setDepthCompareFunction:", ( i == 8 || ( i & 2 ) ) ? MTLR_COMPARE_ALWAYS
			: ( i & 4 ) ? MTLR_COMPARE_EQUAL : MTLR_COMPARE_LESS_EQUAL );
		MTLR_SetBool( desc, "setDepthWriteEnabled:", i == 8 || ( ( i & 1 ) && !( i & 2 ) ) );
		state = MTLR_SendId( mtlr.device, "newDepthStencilStateWithDescriptor:", desc );
		MTLR_Release( &desc );
		if ( !state )
			return qfalse;
		if ( i == 8 )
			mtlr.depthClear = state;
		else
			mtlr.depthStates[i] = state;
	}
	for ( clamp = 0; clamp < 2; clamp++ )
		for ( i = 0; i < HWR_FILTERS; i++ )
		{
			const mtlr_uint mode = clamp ? MTLR_ADDRESS_CLAMP : MTLR_ADDRESS_REPEAT;
			id desc = MTLR_New( "MTLSamplerDescriptor" );

			MTLR_Set( desc, "setMinFilter:", modes[i].filter );
			MTLR_Set( desc, "setMagFilter:", modes[i].filter );
			MTLR_Set( desc, "setMipFilter:", modes[i].mip );
			MTLR_Set( desc, "setSAddressMode:", mode );
			MTLR_Set( desc, "setTAddressMode:", mode );
			mtlr.samplers[clamp * HWR_FILTERS + i] = MTLR_SendId( mtlr.device, "newSamplerStateWithDescriptor:", desc );
			MTLR_Release( &desc );
			if ( !mtlr.samplers[clamp * HWR_FILTERS + i] )
				return qfalse;
		}
	mtlr.selPipeline     = MTLR_SEL( "setRenderPipelineState:" );
	mtlr.selDepth        = MTLR_SEL( "setDepthStencilState:" );
	mtlr.selViewport     = MTLR_SEL( "setViewport:" );
	mtlr.selScissor      = MTLR_SEL( "setScissorRect:" );
	mtlr.selCull         = MTLR_SEL( "setCullMode:" );
	mtlr.selBias         = MTLR_SEL( "setDepthBias:slopeScale:clamp:" );
	mtlr.selVertexBuffer = MTLR_SEL( "setVertexBuffer:offset:atIndex:" );
	mtlr.selVertexOffset = MTLR_SEL( "setVertexBufferOffset:atIndex:" );
	mtlr.selTexture      = MTLR_SEL( "setFragmentTexture:atIndex:" );
	mtlr.selSampler      = MTLR_SEL( "setFragmentSamplerState:atIndex:" );
	mtlr.selDraw         = MTLR_SEL( "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:" );
	return qtrue;
}

/* The slots, the pictures, the depth and the staging memory */
static qboolean MTLR_MakeFrames( void )
{
	static const byte white[4] = { 255, 255, 255, 255 };
	unsigned i, mask = mtlr.iface->get_sync_index_mask( mtlr.iface->handle );

	for ( i = 0; i < 32; i++ )
		if ( mask & ( 1u << i ) )
			mtlr.indices = i + 1;
	if ( !mtlr.indices )
		mtlr.indices = 1;
	/* one more slot than the frontend has frames on their way, and two more
	 * pictures: the one it holds, and one for the turn round */
	if ( mtlr.indices > MTLR_MAX_TARGETS - 2 )
		mtlr.indices = MTLR_MAX_TARGETS - 2;
	mtlr.numSlots   = mtlr.indices + 1;
	mtlr.numTargets = mtlr.indices + 2;
	mtlr.index = mtlr.iface->get_sync_index( mtlr.iface->handle );
	if ( mtlr.index >= mtlr.indices )
		mtlr.index = 0;
	for ( i = 0; i < mtlr.numSlots; i++ )
		if ( !MTLR_MakeRing( &mtlr.slots[i].vring, MTLR_RING_SIZE ) ||
			!MTLR_MakeRing( &mtlr.slots[i].iring, MTLR_INDEX_RING_SIZE ) )
			return qfalse;
	for ( i = 0; i < mtlr.numTargets; i++ )
		if ( !( mtlr.targets[i].color = MTLR_MakeTexture( MTLR_FORMAT_RGBA8, mtlr.width, mtlr.height, 1,
			MTLR_STORAGE_PRIVATE, MTLR_USAGE_RENDER_TARGET | MTLR_USAGE_SHADER_READ ) ) )
			return qfalse;
	mtlr.depth = MTLR_MakeTexture( MTLR_FORMAT_DEPTH32, mtlr.width, mtlr.height, 1,
		mtlr.unified ? MTLR_STORAGE_MEMORYLESS : MTLR_STORAGE_PRIVATE, MTLR_USAGE_RENDER_TARGET );
	if ( !mtlr.depth )
		return qfalse;
	for ( i = 0; i < MTLR_STAGES; i++ )
	{
		mtlr.stages[i].buffer = MTLR_MakeBuffer( MTLR_STAGE_SIZE, MTLR_STORAGE_SHARED );
		if ( !mtlr.stages[i].buffer ||
			!( mtlr.stages[i].mapped = (byte *)MTLR_Send( mtlr.stages[i].buffer, "contents" ) ) )
			return qfalse;
	}
	mtlr.white = MTLR_MakeTexture( MTLR_FORMAT_RGBA8, 1, 1, 1, MTLR_STORAGE_PRIVATE, MTLR_USAGE_SHADER_READ );
	if ( !mtlr.white )
		return qfalse;
	MTLR_FillTexture( mtlr.white, 1, 1, 1, 4, white );
	return qtrue;
}

/* What the device can do */
static void MTLR_Device( void )
{
#if TARGET_OS_IPHONE
	/* of iOS 10, like textures in the tiles' memory alone */
	mtlr.unified = objc_getClass( "MTLHeapDescriptor" ) != NULL;
#else
	SEL family = MTLR_SEL( "supportsFamily:" );

	mtlr.unified = ( (BOOL (*)( id, SEL, SEL ))mtlr_message )( mtlr.device, MTLR_SEL( "respondsToSelector:" ), family ) &&
		( (BOOL (*)( id, SEL, long ))mtlr_message )( mtlr.device, family, MTLR_GPU_FAMILY_APPLE1 );
#endif
}

/* Nothing is waited for: the command buffers on their way keep what they
 * use until they are done, and the frontend what it was handed. */
static void MTLR_Destroy( void )
{
	const struct retro_hw_render_interface_metal *iface = mtlr.iface;
	unsigned i;
	id pool;

	if ( !mtlr.device )
		return;
	pool = MTLR_PoolNew();
	MTLR_DiscardFrame();
	MTLR_FlushUploads();
	if ( iface )
		iface->set_texture( iface->handle, NULL );
	Com_RefPrintf( PRINT_ALL, "Metal: %u pipeline states, %u of them made at a draw\n", mtlr.numPipelines, mtlr.madeAtDraw );
	for ( i = 0; i < HWR_MAX_IMAGES; i++ )
		MTLR_Release( &mtlr.images[i].texture );
	MTLR_Release( &mtlr.worldVbo );
	MTLR_Release( &mtlr.modelVbo );
	MTLR_Release( &mtlr.white );
	MTLR_Release( &mtlr.depth );
	for ( i = 0; i < MTLR_MAX_SLOTS; i++ )
	{
		MTLR_Release( &mtlr.slots[i].vring.buffer );
		MTLR_Release( &mtlr.slots[i].iring.buffer );
		MTLR_Release( &mtlr.slots[i].flown );
	}
	for ( i = 0; i < MTLR_MAX_TARGETS; i++ )
		MTLR_Release( &mtlr.targets[i].color );
	for ( i = 0; i < MTLR_STAGES; i++ )
	{
		MTLR_Release( &mtlr.stages[i].buffer );
		MTLR_Release( &mtlr.stages[i].flown );
	}
	for ( i = 0; i < MTLR_PIPELINE_TABLE; i++ )
		MTLR_Release( &mtlr.pipelines[i].state );
	for ( i = 0; i < MTLR_FN_COUNT; i++ )
		MTLR_Release( &mtlr.functions[i] );
	for ( i = 0; i < 8; i++ )
		MTLR_Release( &mtlr.depthStates[i] );
	MTLR_Release( &mtlr.depthClear );
	for ( i = 0; i < HWR_SAMPLERS; i++ )
		MTLR_Release( &mtlr.samplers[i] );
	MTLR_PoolDrain( pool );
	memset( &mtlr, 0, sizeof( mtlr ) );
	mtlr.iface = iface;
}

static void MTLR_Shutdown( void )
{
	MTLR_Destroy();
}

static const hwr_backend_t mtlr_backend = {
	"Metal",
	MTLR_BeginFrame,
	MTLR_Present,
	MTLR_DiscardFrame,
	MTLR_Draw,
	MTLR_Clear,
	MTLR_UploadImage,
	MTLR_UpdateImage,
	MTLR_DestroyImages,
	MTLR_CreateWorldVbo,
	MTLR_DestroyWorldVbo,
	MTLR_HaveWorldVbo,
	MTLR_CreateModelVbo,
	MTLR_WriteModelVbo,
	MTLR_DestroyModelVbo,
	MTLR_Precreate,
	MTLR_SavePipelineCache,
	MTLR_Shutdown,
	NULL,
	NULL,
	NULL,
	0.0f,
	qtrue
};

const hwr_backend_t *MTLR_Init( int width, int height )
{
	const struct retro_hw_render_interface_metal *iface = mtlr.iface;
	id pool, name;
	qboolean ok;

	if ( mtlr.device )
		return &mtlr_backend;
	if ( !iface || !iface->device || !iface->command_queue )
	{
		Com_RefPrintf( PRINT_WARNING, "Metal: the frontend gave no Metal interface\n" );
		return NULL;
	}
	memset( &mtlr, 0, sizeof( mtlr ) );
	mtlr.iface  = iface;
	mtlr.device = (id)iface->device;
	mtlr.queue  = (id)iface->command_queue;
	mtlr.width  = width;
	mtlr.height = height;
	mtlr.stage  = -1;
	mtlr.shown  = -1;

	pool = MTLR_PoolNew();
	MTLR_Device();
	ok = MTLR_MakeFunctions() && MTLR_MakeStates() && MTLR_MakeFrames();
	/* the frame's clears: far depth alone, and with a colour */
	ok = ok && MTLR_Pipeline( MTLR_KEY_NO_COLOR ) && MTLR_Pipeline( 0 );
	name = ok ? MTLR_Send( mtlr.device, "name" ) : NULL;
	Q_strncpyz( glConfig.renderer_string, name ? (const char *)MTLR_Send( name, "UTF8String" ) : "Metal",
		MAX_STRING_CHARS );
	MTLR_PoolDrain( pool );
	if ( !ok )
	{
		Com_RefPrintf( PRINT_WARNING, "Metal: creating the renderer's objects failed\n" );
		MTLR_Destroy();
		return NULL;
	}
	Q_strncpyz( glConfig.version_string, "Metal", MAX_STRING_CHARS );
	Q_strncpyz( glConfig.vendor_string, "Apple", MAX_STRING_CHARS );
	glConfig.maxTextureSize = 4096;
	Com_RefPrintf( PRINT_ALL, "Metal renderer on %s: %u frame slots, %u pictures%s\n", glConfig.renderer_string,
		mtlr.numSlots, mtlr.numTargets, mtlr.unified ? ", depth in the tiles' memory" : "" );
	return &mtlr_backend;
}

/* The device goes; the renderer stays in this mode, drawing nothing, until
 * the restart that follows the new context's reset makes it again. */
void MTLR_ContextDestroyed( void )
{
	if ( mtlr.device )
	{
		HWR_Lost();
		MTLR_Destroy();
	}
	mtlr.iface = NULL;
}

#endif /* HAVE_METAL */
