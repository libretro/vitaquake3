/*
===========================================================================
The non-GL backends of renderergl1: what they share.

The renderer's front end and its shader stages stay as they are; where the
OpenGL path calls qgl*, the other backends' path calls HWR_* instead,
chosen at run time by hwr_active. This layer keeps the state GL would keep
(matrices, clip plane, viewport, scissor, state bits, the bound image) and
the frame's memory: two rings, one for vertexes and one for indexes, that
tess and the stages write straight into. A backend (Vulkan, Direct3D 9, 11
and 12, deko3d, Metal) turns that into its API's objects and draws.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#ifndef TR_HWR_H
#define TR_HWR_H

#if defined( HAVE_VULKAN ) || defined( HAVE_D3D9 ) || defined( HAVE_D3D11 ) || defined( HAVE_D3D12 ) || defined( HAVE_DEKO3D ) || \
	defined( HAVE_METAL )
#define HAVE_HWR
#endif

#ifdef HAVE_HWR

/* A backend other than OpenGL draws. Set by HWR_Init, cleared by
 * HWR_Shutdown. */
extern qboolean hwr_active;

/* Face culling, from GL_Cull: which faces are thrown away. */
#define HWR_CULL_NONE   0
#define HWR_CULL_FRONT  1
#define HWR_CULL_BACK   2

/* Vertex layouts: what the three attribute streams (position, colour,
 * texture coordinates) come from. */
#define HWR_LAYOUT_STREAM      0    /* xyz 16, colour 4, st 8, from the ring */
#define HWR_LAYOUT_WORLD       1    /* all from worldVert_t */
#define HWR_LAYOUT_WORLD_CONST 2    /* worldVert_t, one colour from the ring */
#define HWR_LAYOUT_WORLD_LIGHT 3    /* worldVert_t's position alone, with the
                                     * light's vertex shader */
/* Or'ed into a world layout: texture coordinates from the lightmap's. The
 * texture coordinate stream stays bound at worldVert_t.st; a backend whose
 * vertex layout is part of its pipelines (HWR_KEY_TC_LIGHTMAP) reads
 * HWR_TC_LIGHTMAP_SHIFT bytes on from there, the others bind that much
 * further on. */
#define HWR_LAYOUT_TC_LIGHTMAP 4
/* Or'ed into HWR_LAYOUT_WORLD_CONST: the fog volume's vertex shader */
#define HWR_LAYOUT_FOG         8
/* Or'ed into HWR_LAYOUT_WORLD or HWR_LAYOUT_WORLD_CONST: hwr.texnum and
 * hwr.lightmapTexnum at once. The texture coordinate stream has four floats,
 * worldVert_t.st and .lightmap, which are next to each other. */
#define HWR_LAYOUT_LIGHTMAPPED 16
/* A model: src and offset are its frame, the frame before, its texture
 * coordinates (md3XyzNormal_t, md3St_t) and nine vectors from the ring, one
 * set for the whole draw (model.vert). With HWR_LAYOUT_FOG, the fog volume's
 * vertex shader over it. */
#define HWR_LAYOUT_MODEL       32
/* With HWR_LAYOUT_MODEL: its vertexes are moved by bones. src and offset 0 are
 * hwr_skin_t, 1 and 2 nothing, and 3 the vectors; the bones are at
 * hwr.bonesOffset of the ring (model.vert with BONES). */
#define HWR_LAYOUT_BONES       64
#define HWR_LAYOUT_BASE( l )   ( (l) & 3 )
#define HWR_TC_LIGHTMAP_SHIFT  ( offsetof( worldVert_t, lightmap ) - offsetof( worldVert_t, st ) )

/* Where an attribute stream is read from */
#define HWR_SRC_RING    0
#define HWR_SRC_WORLD   1
#define HWR_SRC_MODEL   2

/* Pipeline key: everything a pipeline (or D3D11's state objects) depends on */
#define HWR_KEY_BLEND_MASK     0x000000ffu
#define HWR_KEY_DEPTHMASK      0x00000100u
#define HWR_KEY_NODEPTHTEST    0x00000200u
#define HWR_KEY_DEPTHEQUAL     0x00000400u
#define HWR_KEY_ATEST_SHIFT    11
#define HWR_KEY_CULL_SHIFT     13
#define HWR_KEY_POLYOFFSET     0x00008000u
#define HWR_KEY_LAYOUT_SHIFT   16
#define HWR_KEY_LINES          0x00040000u
#define HWR_KEY_TC_LIGHTMAP    0x00080000u
#define HWR_KEY_FOG            0x00100000u
#define HWR_KEY_LIGHTMAPPED    0x00200000u
#define HWR_KEY_MODEL          0x00400000u
#define HWR_KEY_BONES          0x00800000u

#define HWR_KEY_ATEST( key )   ( (int)( ( (key) >> HWR_KEY_ATEST_SHIFT ) & 3 ) )
#define HWR_KEY_CULL( key )    ( (int)( ( (key) >> HWR_KEY_CULL_SHIFT ) & 3 ) )
#define HWR_KEY_LAYOUT( key )  ( (int)( ( (key) >> HWR_KEY_LAYOUT_SHIFT ) & 3 ) )

/* Blend factors, one set for every API to map from */
#define HWR_BLEND_ZERO                 0
#define HWR_BLEND_ONE                  1
#define HWR_BLEND_SRC_COLOR            2
#define HWR_BLEND_ONE_MINUS_SRC_COLOR  3
#define HWR_BLEND_DST_COLOR            4
#define HWR_BLEND_ONE_MINUS_DST_COLOR  5
#define HWR_BLEND_SRC_ALPHA            6
#define HWR_BLEND_ONE_MINUS_SRC_ALPHA  7
#define HWR_BLEND_DST_ALPHA            8
#define HWR_BLEND_ONE_MINUS_DST_ALPHA  9
#define HWR_BLEND_SRC_ALPHA_SATURATE   10

/* GL_TextureMode's six filters, then linear without mips (images made
 * without them); each also clamped: the backends' sampler table. */
#define HWR_FILTERS            7
#define HWR_SAMPLERS           ( HWR_FILTERS * 2 )

/* What changed since a backend last applied it */
#define HWR_DIRTY_VIEWPORT   1
#define HWR_DIRTY_SCISSOR    2
#define HWR_DIRTY_MVP        4
#define HWR_DIRTY_TCSCALE    8
#define HWR_DIRTY_BIAS       16
#define HWR_DIRTY_ALL        31

#define HWR_MAX_IMAGES       ( MAX_DRAWIMAGES + 1 )

#define HWR_MODEL_VECTORS    9
/* Three rows of four floats for each: what is multiplied by a place in it and 1 */
#define HWR_MAX_BONES        64
#define HWR_BONES_SIZE       ( HWR_MAX_BONES * 48 )

/* A vertex that bones move: where it is in each of up to four of them, times
 * what of it is theirs, and that; its normal in the first; which they are of
 * the surface's */
typedef struct
{
	float           weights[4][4];
	float           normal[3];
	float           st[2];
	byte            bones[4];
} hwr_skin_t;

/* What goes to "at" of the models' vertex buffer */
typedef struct
{
	int             at;
	int             size;
	const void     *data;
} hwr_part_t;

/* CPU-visible memory the frame's vertexes or indexes are written to.
 * "mapped" is where the GPU reads them, or for a backend that cannot keep
 * a buffer mapped while it draws (D3D11) memory of its own that it hands
 * over before each draw, from "flushed" to what HWR_RingDataEnd gives. */
typedef struct
{
	byte           *mapped;
	size_t          size;
	size_t          used;
	size_t          flushed;
	qboolean        overflowed;
} hwr_ring_t;

/* Room in a ring written in place, for up to "room" things; what is not
 * used goes back when the first draw (or VKR_ArrayXyz) says how many. */
typedef struct
{
	const void     *ptr;
	size_t          offset;
	size_t          end;       /* the ring's head after reserving */
	int             room;
	qboolean        trimmed;
} hwr_room_t;

typedef struct
{
	/* GL-like state */
	float           proj[16];
	float           modelview[16];
	qboolean        clipEnabled;
	float           clipPlane[4];     /* in eye space */
	int             viewport[4];      /* GL's, bottom-up */
	int             scissor[4];
	float           depthRange[2];
	unsigned long   stateBits;
	int             cull;
	qboolean        polygonOffset;
	float           offsetFactor, offsetUnits;
	int             texnum;
	int             lightmapTexnum;   /* with HWR_LAYOUT_LIGHTMAPPED */
	float           tcScale[4];       /* xy the scale, w added to t */
	float           tcPlane[4];       /* s is as much more as this gives for the position */
	/* those two are HWR_SetTexCoordPlane's; or HWR_SetLight's, for
	 * HWR_LAYOUT_WORLD_LIGHT: origin and 1 / radius, and colour */
	qboolean        tcOther;
	/* with HWR_LAYOUT_FOG: the distance's plane, the depth's, and this */
	float           fogEye[4];
	int             textureMode;
	unsigned        dirty;
	qboolean        clamp[HWR_MAX_IMAGES];

	/* the frame */
	int             width, height;
	/* What is drawn of it: the game lays out at width x height, and the
	 * viewports and scissors are scaled to renderWidth x renderHeight,
	 * the size a frontend's temporal upscaler asks for (tr_upscaler.c);
	 * the same size without one. */
	int             renderWidth, renderHeight;
	float           renderScale[2];
	/* added to the level of detail textures are sampled at */
	float           lodBias;
	qboolean        frameOpen;
	qboolean        drawn;            /* drawn since the frame was cleared */
	hwr_ring_t     *vring;            /* this frame's, set by BeginFrame */
	hwr_ring_t     *iring;

	/* this draw's attribute streams */
	int             src[4];
	size_t          offset[4];           /* the fourth with HWR_LAYOUT_MODEL */
	int             layout;
	const float    *modelVectors;        /* the same as at the fourth */
	int             indexSrc;            /* HWR_SRC_*: where a draw's indexes are */
	size_t          bonesOffset;         /* in the ring, HWR_BONES_SIZE of it */
	const float    *bones;               /* the same */
	int             numBones;
	unsigned        bonesSerial;         /* another with each surface's */

	/* in-place memory */
	hwr_room_t      xyz;
	hwr_room_t      tessIndexes;
	hwr_room_t      scratchIndexes;
	const void     *streamColors;
	size_t          streamColorsOffset;
	const void     *streamTexCoords;
	size_t          streamTexCoordsOffset;
	/* the world's last constant colour this frame, so that world draws
	 * with the same one keep their vertex bindings */
	uint32_t        worldColor;
	size_t          worldColorOffset;
	qboolean        worldColorSet;

	/* where indexes kept elsewhere went in this batch's ring, so that the
	 * stages, fog and debug passes over them share one copy */
	unsigned        batch;
	unsigned        indexBatch;
	int             indexCount;
	size_t          indexOffset;
} hwr_state_t;

extern hwr_state_t hwr;

/* The renderer that draws: there are two, Quake III's and Return to Castle
 * Wolfenstein's, with structures of their own (tr_hwr_game.c), and all that is
 * behind this header is in the core once for them. That uses none of tr, tess,
 * backEnd, glConfig and the shaders, but what is here of them. */
typedef struct
{
	/* glConfig's: strings of MAX_STRING_CHARS */
	char           *rendererString, *vendorString, *versionString;
	int            *maxTextureSize;
	/* tess's: where its vertexes and indexes are, and its own storage */
	vec4_t        **xyz;
	vec4_t         *xyzStorage;
	glIndex_t     **indexes;
	glIndex_t      *indexStorage;
	int             maxVertexes, maxIndexes;
	/* tr.defaultImage's or tr.whiteImage's; 0 with none yet */
	int           (*DefaultTexnum)( void );
	int           (*WhiteTexnum)( void );
	int            *contextCount;        /* glimp_context_count */
} hwr_game_t;

extern const hwr_game_t *hwr_game;       /* set by HWR_Init */

/* What a backend does. Every call is made with hwr_active set and the
 * backend's device present. */
typedef struct
{
	const char *name;
	/* Opens a frame: sets hwr.vring and hwr.iring, emptied, and
	 * hwr.frameOpen; marks everything dirty. Leaves frameOpen clear when it
	 * cannot. */
	void     (*BeginFrame)( void );
	/* Ends the frame and hands it to the frontend; qfalse with nothing to
	 * hand over. */
	qboolean (*Present)( void );
	/* Drops a frame recorded and not handed over. */
	void     (*DiscardFrame)( void );
	/* Draws numIndexes indexes from hwr.iring, or with hwr.indexSrc
	 * HWR_SRC_MODEL from the models' buffer, at byte offset indexOffset,
	 * with the state and streams in hwr. */
	void     (*Draw)( size_t indexOffset, int numIndexes, qboolean lines );
	/* Clears the scissor rectangle, as glClear does. */
	void     (*Clear)( qboolean color, qboolean depth, float r, float g, float b, float a );
	void     (*UploadImage)( int texnum, const byte *rgba, int width, int height,
	                         qboolean mipmap, int components );
	void     (*UpdateImage)( int texnum, const byte *rgba, int width, int height );
	void     (*DestroyImages)( const byte *keep );
	qboolean (*CreateWorldVbo)( const void *data, int size );
	void     (*DestroyWorldVbo)( void );
	qboolean (*HaveWorldVbo)( void );
	/* The models' vertex buffer; NULL for a backend that does not draw them
	 * so. WriteModelVbo can come at any time, to where no draw reads yet. */
	qboolean (*CreateModelVbo)( int size );
	void     (*WriteModelVbo)( const hwr_part_t *parts, int numParts );
	void     (*DestroyModelVbo)( void );
	/* Makes the pipeline for a key now rather than when first drawn. */
	void     (*Precreate)( uint32_t key );
	void     (*SavePipelineCache)( void );
	/* Flushes and releases everything; the backend is gone after. */
	void     (*Shutdown)( void );
	/* retro_run is returning: the frontend may use what it shares with the
	 * core (D3D11's immediate context). NULL when nothing is shared. */
	void     (*EndRun)( void );
	/* Whether it can draw frames for a frontend's temporal upscaler; what
	 * that takes is made the first time. NULL when it cannot. */
	qboolean (*UpscalerReady)( void );
	/* For a backend that can hand its frames to a frontend's temporal
	 * upscaler: GL's clip space to its own (what HWR_ComputeMvp is given),
	 * and the sign of its clip space's y against the image's rows (+1 when
	 * y goes down them). NULL and 0 for the others. */
	const float *clipCorrection;
	float        motionYSign;
	/* Whether it draws by indexes that are in the models' vertex buffer. */
	qboolean     modelIndexes;
} hwr_backend_t;

extern const hwr_backend_t *hwr_backend;

/* ---- shared helpers for the backends ---- */

/* The view's matrix in the API's clip space: correction * projection (with
 * GL's user clip plane folded in as an oblique near plane) * modelview. */
void     HWR_ComputeMvp( const float *correction, float *mvp );
/* GL's bottom-up rectangle as a top-down one inside the frame, clipped,
 * in render pixels. */
void     HWR_TopDownRect( const int *gl, int *x, int *y, int *w, int *h );
/* The viewport, top-down in render pixels: x, y, w, h */
void     HWR_TopDownViewport( float *v );
/* The size of the frame handed over: the render size */
void     HWR_FrameSize( int *width, int *height );
uint32_t HWR_Key( unsigned long stateBits, int cull, qboolean polygonOffset, int layout, qboolean lines );
int      HWR_BlendFactor( uint32_t key, qboolean src );
/* Which of the HWR_SAMPLERS the image texnum is drawn with */
int      HWR_Sampler( int texnum, qboolean mipmapped );
/* Sets a ring's memory; used and the rest emptied. */
void     HWR_RingReset( hwr_ring_t *ring, byte *mapped, size_t size );
/* Where the ring's written data ends: rooms at its head that nothing has
 * used yet are left out, as they may be given back. */
size_t   HWR_RingDataEnd( const hwr_ring_t *ring );
/* So much of the frame's vertex ring; NULL when it is full */
byte    *HWR_RingVertexes( size_t size, size_t align, size_t *offset );
/* The state a new device starts with */
void     HWR_ResetState( int width, int height );

/* ---- the frontend's temporal upscaler (tr_upscaler.c) ---- */

struct retro_hw_render_upscaler_interface;
struct retro_hw_upscaler_image;

#define HWR_MOTION_STREAM    0       /* positions of 16 bytes */
#define HWR_MOTION_WORLD     1       /* worldVert_t */
#define HWR_MOTION_MODEL     2       /* md3XyzNormal_t */
#define HWR_MOTION_BONES     3       /* hwr_skin_t */
#define HWR_MOTION_KINDS     4

/* An entity's opaque draw in the main view, for its motion vectors */
typedef struct
{
	size_t   indexOffset;
	int      numIndexes;
	int      indexSrc;         /* HWR_SRC_*: where its indexes are */
	int      posSrc;           /* and its positions */
	size_t   posOffset;
	int      kind;             /* HWR_MOTION_*: what is at posOffset */
	/* HWR_MOTION_MODEL: the frame before, both as last frame had them, and in
	 * the ring how much of each of the four (mv_model.vert) */
	size_t   olderOffset;
	size_t   thenOffset, thenOlderOffset;
	size_t   lerpsOffset;
	/* HWR_MOTION_BONES: this frame's and the last's, in the ring */
	size_t   bonesOffset, thenBonesOffset;
	int      cull;
	qboolean polygonOffset;
	float    offsetFactor, offsetUnits;
	float    depthRange[2];
	float    mvp[16];          /* as the colour pass drew it, in the API's clip space */
	float    prevMvp[16];      /* where it was last frame, jittered alike */
} hwr_motion_draw_t;

/* What a frame's motion vector pass draws. The image is cleared to 0;
 * with a view, the pass reprojects the depth inside viewport, and draws
 * the draws over it, each with its vector: in both, (prev - now) / 2 of
 * the API's normalized device coordinates, x and y. */
typedef struct
{
	qboolean view;             /* a main 3D view was drawn */
	float    viewport[4];      /* x, y, w, h, top-down render pixels, as drawn */
	float    reproject[16];    /* this frame's clip space to last frame's */
	int      numDraws;
	const hwr_motion_draw_t *draws;
} hwr_motion_t;

/* The frontend's upscaler, or NULL when there is none or the context went */
void     UPS_SetInterface( const struct retro_hw_render_upscaler_interface *iface );
/* The next frame does not follow this one (a state loaded, a restart) */
void     UPS_Reset( void );
/* Before a frame: the frontend's request; sets the render size */
void     UPS_BeginFrame( void );
/* This frame is drawn for the upscaler: the backend draws its vectors
 * and hands its inputs over (UPS_Motion, UPS_Submit) */
qboolean UPS_Active( void );
/* Moves a perspective projection (GL's) by this frame's jitter, for the
 * current viewport */
void     UPS_ApplyJitter( float *proj );
/* A view that is about to be drawn, and an entity of it */
typedef struct
{
	const float       *modelview;        /* the world's */
	const float       *projection;       /* unjittered */
	const float       *origin;
	int                viewport[4];
	int                time;
	const void        *world;
	/* the entities, and which of them is being drawn */
	const void        *entities;
	size_t             entitySize;
	const void *const *current;
} hwr_view_t;

typedef struct
{
	uint32_t  signature;                 /* what looks alike has the same */
	vec3_t    origin;
	vec3_t    axis[3];
	int       frame, oldframe;
	float     backlerp;
} hwr_entity_t;

/* Around the draw list of the main 3D view: where numEntities of them go, NULL
 * when the frame is not for the upscaler; and once they are there */
hwr_entity_t *UPS_BeginView( const hwr_view_t *view, int numEntities );
void     UPS_ViewEntities( void );
/* The two of them for a view (RB_RenderDrawSurfList), if it is that one */
void     RB_BeginUpscalerView( void );
void     UPS_EndView( void );
/* Before a model of the current entity's is drawn from the GPU's memory: its
 * frames begin at framesAt, frameSize apart, and scale is what its positions
 * are multiplied by */
void     UPS_ModelPose( int framesAt, int frameSize, float scale );
/* Before one that bones move: after HWR_ModelBones, with the same */
void     UPS_ModelBones( const void *surface, const float *bones, int numBones );
/* After a draw: kept when it is an entity's, opaque, in the main view */
void     UPS_RecordDraw( size_t indexOffset, int numIndexes );
/* At the end of the frame: what its motion vector pass draws, or NULL
 * when it is not drawn for the upscaler */
const hwr_motion_t *UPS_Motion( void );
/* Then, before the frame is handed over: its vectors and depth, at the
 * render size, as the frontend wants them */
void     UPS_Submit( const struct retro_hw_upscaler_image *motionVectors,
                     const struct retro_hw_upscaler_image *depth );

/* ---- libretro side ---- */

/* Ends the frame and hands it to the frontend. The caller then calls
 * video_cb with RETRO_HW_FRAME_BUFFER_VALID; with no device (between a
 * lost context and the next), nothing is handed over and qfalse returned,
 * and the frontend shows the last frame again. */
qboolean HWR_Present( void );
/* Whether the frontend gave a context one of the backends draws with */
qboolean HWR_HaveInterface( void );
/* retro_run is returning */
void     HWR_EndRun( void );

/* ---- renderer life ---- */

qboolean HWR_Init( const hwr_game_t *game, int width, int height );
void     HWR_Shutdown( void );
/* HWR_Init with the hwr_game_t of the renderer that asks (tr_hwr_game.c) */
qboolean RB_InitHwr( void );
/* The backend's device went with the frontend's context: forget it. The
 * renderer stays in this mode, drawing nothing, until the restart. */
void     HWR_Lost( void );
void     HWR_SavePipelineCache( void );
/* The pipelines for a state, and a cull as in shader_t.cullType, made now */
void     HWR_PrecreateBits( unsigned long bits, int cullType, qboolean polygonOffset, int layout );
/* The pipelines a shader's stages, and the fog and dynamic light passes
 * over it, can be drawn with: made when the shader is, not mid-game. */
void     HWR_PrecreatePipelines( const shader_t *shader );
/* A model that bones move is there: those of every shader for such models, and
 * of each that comes after. Of a game without any there are none. */
void     HWR_PrecreateBones( void );

/* ---- state, as GL keeps it ---- */

void     HWR_SetProjection( const float *m );
void     HWR_SetModelview( const float *m );
void     HWR_GetModelview( float *m );
void     HWR_GetProjection( float *m );
void     HWR_TranslateModelview( float x, float y, float z );
void     HWR_SetOrtho( float left, float right, float bottom, float top, float zNear, float zFar );
/* GL's glClipPlane: the plane in the coordinates of the current modelview;
 * NULL turns clipping off. */
void     HWR_SetClipPlane( const double *plane );
/* Viewport and scissor, in GL's bottom-up window coordinates. */
void     HWR_SetViewport( int x, int y, int width, int height );
void     HWR_SetScissor( int x, int y, int width, int height );
void     HWR_SetDepthRange( float zNear, float zFar );
void     HWR_SetState( unsigned long stateBits );
void     HWR_SetCull( int cull );
void     HWR_SetPolygonOffset( qboolean enable, float factor, float units );
void     HWR_BindImage( int texnum );
void     HWR_SetTexCoordScale( float s, float t );
/* The same, and moved */
void     HWR_SetTexCoordScaleOffset( const float *scale, const float *offset );
/* Texture coordinates from the position alone, until the next
 * HWR_SetTexCoordScale: s from the plane, and one t */
void     HWR_SetTexCoordPlane( const float *plane, float t );
/* The world VBO's surfaces lit by a dynamic light, until the next
 * HWR_SetTexCoordScale and HWR_ArrayWorld */
/* HWR_ArrayWorld for a texture with its lightmap: the image bound last is the
 * lightmap, and the next one bound the texture */
void     HWR_ArrayWorldLightmapped( const byte *constColor );
/* The same of a fog volume: how far a vertex is away is a plane's distance, and
 * so is its depth in the fog; eyeDepth is the eye's (RB_CalcFogTexCoords) */
void     HWR_ArrayWorldFog( const float *distance, const float *depth, float eyeDepth, const byte *color );
/* A model's surface, from the models' vertex buffer */
void     HWR_ArrayModel( const float *vectors, int numVectors, int newer, int older, int st, qboolean fog );
/* One that bones move: HWR_ModelBones first, once for all that is drawn with
 * them, and they stay where they are until then; qfalse if it cannot be drawn */
qboolean HWR_ModelBones( const float *bones, int numBones );
void     HWR_ArrayAnim( const float *vectors, int numVectors, int at, qboolean fog );
void     HWR_ArrayWorldLight( const float *origin, float radius, const float *color );
void     HWR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a );

/* ---- vertex arrays ---- */

void     HWR_ArrayXyz( const float *xyz, int stride, int count );
/* Room in this frame's memory for a batch's vertexes, SHADER_MAX_VERTEXES
 * of them at 16 bytes; given to HWR_ArrayXyz (stride 16), nothing is
 * copied and the room the batch did not use goes back. */
void    *HWR_ReserveXyz( void );
/* The same for a batch's indexes, SHADER_MAX_INDEXES of them, and for a
 * list drawn once (count of them); given to a draw, nothing is copied. */
glIndex_t *HWR_ReserveIndexes( void );
glIndex_t *HWR_ScratchIndexes( int count );
/* Room in this frame's memory for count colours or texture coordinates to
 * be computed into; given to HWR_ArrayColors or HWR_ArrayTexCoords (stride
 * 8) after, nothing is copied. NULL when there is no room. */
void    *HWR_StreamColors( int count );
void    *HWR_StreamTexCoords( int count );
void     HWR_ArrayColors( const byte *rgba, int count );
void     HWR_ArrayColorConst( const byte *rgba, int count );
void     HWR_ArrayTexCoords( const float *st, int stride, int count );
void     HWR_ArrayTexCoordConst( int count );
/* Attributes from the world VBO: texture coordinates at tcOffset into a
 * worldVert_t, colours from it or, with constColor, that one colour. */
void     HWR_ArrayWorld( qboolean lightmapTc, const byte *constColor );

/* The rooms that tess has and has not used go back; it has its own storage
 * then. For draws of something else in the middle of a batch. */
void     HWR_DropRooms( void );

/* tess has new contents: what was copied of its indexes is stale */
void     HWR_NewBatch( void );
void     HWR_DrawElements( int numIndexes, const glIndex_t *indexes );
/* The same by indexes at "at" of the models' vertex buffer, where the backend
 * can (HWR_ModelIndexes) */
qboolean HWR_ModelIndexes( void );
void     HWR_DrawModelElements( int numIndexes, int at );
void     HWR_DrawStrip( int numIndexes, const glIndex_t *indexes );
void     HWR_DrawFan( int numVertexes );
/* Lines: pairs of indexes, or with indexes NULL, of vertexes in order. */
void     HWR_DrawLines( int numIndexes, const glIndex_t *indexes );
/* The edges of triangles, as GL's polygon mode GL_LINE draws them. */
void     HWR_DrawTriangleEdges( int numIndexes, const glIndex_t *indexes );

/* ---- images ---- */

/* (Re)defines texnum's image from 32-bit RGBA, components 1 (grey), 3
 * (opaque) or 4, with a full mip chain when mipmap is set. */
void     HWR_UploadImage( int texnum, const byte *rgba, int width, int height,
                          qboolean mipmap, int components );
/* Replaces the pixels of an image of the same size. */
void     HWR_UpdateImage( int texnum, const byte *rgba, int width, int height );
void     HWR_SetImageClamp( int texnum, qboolean clamp );
/* All of them but those with keep[texnum] set. The GPU is waited for: for
 * when levels change. */
void     HWR_DestroyImages( const byte *keep );

/*
 * Room in one block of memory: ranges are taken and given back one at a time,
 * in any order.
 */
#define HWR_HEAP_RANGES      1024

typedef struct
{
	unsigned        at, size;
} hwr_range_t;

typedef struct
{
	unsigned        numUsed;                     /* ranges taken */
	unsigned        numRanges;
	hwr_range_t     ranges[HWR_HEAP_RANGES];     /* free ones, in order, none next to another */
} hwr_heap_t;

void     HWR_HeapInit( hwr_heap_t *heap, unsigned size );
/* align is a power of two; qfalse with no room */
qboolean HWR_HeapTake( hwr_heap_t *heap, unsigned size, unsigned align, unsigned *at );
void     HWR_HeapGive( hwr_heap_t *heap, unsigned at, unsigned size );
/* GL_TextureMode's filter, 0..5 as GL_NEAREST..GL_LINEAR_MIPMAP_LINEAR. */
void     HWR_TextureMode( int mode );

/* ---- world VBO ---- */

qboolean HWR_CreateWorldVbo( const void *data, int size );
void     HWR_DestroyWorldVbo( void );

/* ---- the models' vertex buffer ---- */

qboolean HWR_CreateModelVbo( int size );
void     HWR_WriteModelVbo( const hwr_part_t *parts, int numParts );
void     HWR_DestroyModelVbo( void );

/* ---- the backends ---- */

#ifdef HAVE_VULKAN
struct retro_hw_render_interface_vulkan;
void     VKR_SetInterface( const struct retro_hw_render_interface_vulkan *iface );
qboolean VKR_HaveInterface( void );
/* Where the pipeline cache file lives (the save directory). */
void     VKR_SetCacheDir( const char *dir );
/* The frontend's context is about to go: release everything made on it. */
void     VKR_ContextDestroyed( void );
const hwr_backend_t *VKR_Init( int width, int height );
#endif

#ifdef HAVE_D3D9
struct retro_hw_render_interface_d3d9;
void     D3D9R_SetInterface( struct retro_hw_render_interface_d3d9 *iface );
qboolean D3D9R_HaveInterface( void );
void     D3D9R_ContextDestroyed( void );
const hwr_backend_t *D3D9R_Init( int width, int height );
#endif

#ifdef HAVE_D3D11
struct retro_hw_render_interface_d3d11;
void     D3D11R_SetInterface( struct retro_hw_render_interface_d3d11 *iface );
qboolean D3D11R_HaveInterface( void );
void     D3D11R_ContextDestroyed( void );
const hwr_backend_t *D3D11R_Init( int width, int height );
#endif

#ifdef HAVE_D3D12
struct retro_hw_render_interface_d3d12;
void     D3D12R_SetInterface( struct retro_hw_render_interface_d3d12 *iface );
qboolean D3D12R_HaveInterface( void );
/* Where the pipeline library file lives (the save directory). */
void     D3D12R_SetCacheDir( const char *dir );
void     D3D12R_ContextDestroyed( void );
const hwr_backend_t *D3D12R_Init( int width, int height );
#endif

#ifdef HAVE_DEKO3D
struct retro_hw_render_interface_deko3d;
void     DKR_SetInterface( const struct retro_hw_render_interface_deko3d *iface );
qboolean DKR_HaveInterface( void );
void     DKR_ContextDestroyed( void );
const hwr_backend_t *DKR_Init( int width, int height );
#endif

#ifdef HAVE_METAL
struct retro_hw_render_interface_metal;
void     MTLR_SetInterface( const struct retro_hw_render_interface_metal *iface );
qboolean MTLR_HaveInterface( void );
void     MTLR_ContextDestroyed( void );
const hwr_backend_t *MTLR_Init( int width, int height );
#endif

#endif /* HAVE_HWR */

#endif /* TR_HWR_H */
