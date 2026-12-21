/*
===========================================================================
Vulkan backend of renderergl1.

The renderer's front end and its shader stages stay as they are; where the
OpenGL path calls qgl*, the Vulkan path calls these instead, chosen at run
time by vkr_active. The frontend owns the device: the core renders into its
own image per frontend sync index and hands it over with set_image, and its
command buffer goes to the frontend with set_command_buffers.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#ifndef TR_VK_H
#define TR_VK_H

#ifdef HAVE_VULKAN

/* The Vulkan backend draws, not OpenGL. Set by VKR_Init, cleared by
 * VKR_Shutdown and when the frontend's context goes away. */
extern qboolean vkr_active;

struct retro_hw_render_interface_vulkan;

/* Face culling, from GL_Cull: which faces are thrown away. */
#define VKR_CULL_NONE   0
#define VKR_CULL_FRONT  1
#define VKR_CULL_BACK   2

/* ---- libretro side ---- */

/* The frontend's interface, from its context_reset; NULL forgets it. */
void     VKR_SetInterface( const struct retro_hw_render_interface_vulkan *iface );
qboolean VKR_HaveInterface( void );
/* The frontend's context is about to go: release everything made on it. */
void     VKR_ContextDestroyed( void );
/* Where the pipeline cache file lives (the save directory). */
void     VKR_SetCacheDir( const char *dir );
/* Ends the frame and hands its image and commands to the frontend. The
 * caller then calls video_cb with RETRO_HW_FRAME_BUFFER_VALID; with no
 * device (between a lost context and the next), nothing is handed over
 * and qfalse returned, and the frontend shows the last frame again. */
qboolean VKR_Present( void );

/* ---- renderer life ---- */

qboolean VKR_Init( int width, int height );
void     VKR_Shutdown( void );
/* Writes the pipeline cache out when pipelines were added since. */
void     VKR_SavePipelineCache( void );
/* The pipelines a shader's stages, and the fog and dynamic light passes
 * over it, can be drawn with: made when the shader is, not mid-game. */
void     VKR_PrecreatePipelines( const shader_t *shader );

/* ---- state, as GL keeps it ---- */

void     VKR_SetProjection( const float *m );
void     VKR_SetModelview( const float *m );
void     VKR_GetModelview( float *m );
void     VKR_GetProjection( float *m );
void     VKR_TranslateModelview( float x, float y, float z );
void     VKR_SetOrtho( float left, float right, float bottom, float top, float zNear, float zFar );
/* GL's glClipPlane: the plane in the coordinates of the current modelview;
 * NULL turns clipping off. */
void     VKR_SetClipPlane( const double *plane );
/* Viewport and scissor, in GL's bottom-up window coordinates. */
void     VKR_SetViewport( int x, int y, int width, int height );
void     VKR_SetScissor( int x, int y, int width, int height );
void     VKR_SetDepthRange( float zNear, float zFar );
void     VKR_SetState( unsigned long stateBits );
void     VKR_SetCull( int cull );
void     VKR_SetPolygonOffset( qboolean enable, float factor, float units );
void     VKR_BindImage( int texnum );
void     VKR_SetTexCoordScale( float s, float t );
/* Clears the scissor rectangle, as glClear does. */
void     VKR_Clear( qboolean color, qboolean depth, float r, float g, float b, float a );

/* ---- vertex arrays, copied for the GPU as they are given ---- */

void     VKR_ArrayXyz( const float *xyz, int stride, int count );
/* Room in this frame's memory for a batch's vertexes, SHADER_MAX_VERTEXES
 * of them at 16 bytes; given to VKR_ArrayXyz (stride 16), nothing is
 * copied and the room the batch did not use goes back. */
void    *VKR_ReserveXyz( void );
glIndex_t *VKR_ReserveIndexes( void );
glIndex_t *VKR_ScratchIndexes( int count );
/* Room in this frame's memory for count colours or texture coordinates to
 * be computed into; given to VKR_ArrayColors or VKR_ArrayTexCoords (stride
 * 8) after, nothing is copied. NULL when there is no room. */
void    *VKR_StreamColors( int count );
void    *VKR_StreamTexCoords( int count );
void     VKR_ArrayColors( const byte *rgba, int count );
void     VKR_ArrayColorConst( const byte *rgba, int count );
void     VKR_ArrayTexCoords( const float *st, int stride, int count );
void     VKR_ArrayTexCoordConst( int count );
/* Attributes from the world VBO: texture coordinates at tcOffset into a
 * worldVert_t, colours from it or, with constColor, that one colour. */
void     VKR_ArrayWorld( int tcOffset, const byte *constColor );

/* tess has new contents: what was copied of its indexes is stale */
void     VKR_NewBatch( void );
void     VKR_DrawElements( int numIndexes, const glIndex_t *indexes );
void     VKR_DrawStrip( int numIndexes, const glIndex_t *indexes );
void     VKR_DrawFan( int numVertexes );
/* Lines: pairs of indexes, or with indexes NULL, of vertexes in order. */
void     VKR_DrawLines( int numIndexes, const glIndex_t *indexes );
/* The edges of triangles, as GL's polygon mode GL_LINE draws them. */
void     VKR_DrawTriangleEdges( int numIndexes, const glIndex_t *indexes );

/* ---- images ---- */

/* (Re)defines texnum's image from 32-bit RGBA, components 1 (grey), 3
 * (opaque) or 4, with a full mip chain when mipmap is set. */
void     VKR_UploadImage( int texnum, const byte *rgba, int width, int height,
                          qboolean mipmap, int components );
/* Replaces the pixels of an image of the same size. */
void     VKR_UpdateImage( int texnum, const byte *rgba, int width, int height );
void     VKR_SetImageClamp( int texnum, qboolean clamp );
void     VKR_DestroyImages( void );
/* GL_TextureMode's filter, 0..5 as GL_NEAREST..GL_LINEAR_MIPMAP_LINEAR. */
void     VKR_TextureMode( int mode );

/* ---- world VBO ---- */

qboolean VKR_CreateWorldVbo( const void *data, int size );
void     VKR_DestroyWorldVbo( void );

#endif /* HAVE_VULKAN */

#endif /* TR_VK_H */
