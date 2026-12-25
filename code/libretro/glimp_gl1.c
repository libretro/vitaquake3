/* glimp_gl1.c -- what renderergl1 has from the platform, once for all the games:
 * its OpenGL functions, the size of the screen, and where a frame goes. It is
 * in a core with that renderer alone, and in one that has it beside
 * renderergl2 for the contexts that are not OpenGL's (RENDERER_HWR_ONLY,
 * HWR_BESIDE_GL2): that calls no OpenGL. */

#if !defined(RENDERER_GL2) || defined(RENDERER_HWR_ONLY)

#include "../renderergl1/tr_local.h"

void ( APIENTRY * qglBlendFunc )(GLenum sfactor, GLenum dfactor);
void ( APIENTRY * qglTexImage2D )(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
void ( APIENTRY * qglTexParameteri )(GLenum target, GLenum pname, GLint param);
void ( APIENTRY * qglBindFramebuffer )(GLenum target, GLuint framebuffer);
void ( APIENTRY * qglGenerateMipmap )(GLenum target);
void ( APIENTRY * qglTexSubImage2D )(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
void ( APIENTRY * qglDepthMask )(GLboolean flag);
void ( APIENTRY * qglPushMatrix )(void);
void ( APIENTRY * qglRotatef )(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
void ( APIENTRY * qglTranslatef )(GLfloat x, GLfloat y, GLfloat z);
void ( APIENTRY * qglDepthRange )(GLclampd zNear, GLclampd zFar);
void ( APIENTRY * qglClear )(GLbitfield mask);
void ( APIENTRY * qglEnable )(GLenum cap);
void ( APIENTRY * qglDisable )(GLenum cap);
void ( APIENTRY * qglPopMatrix )(void);
void ( APIENTRY * qglGetFloatv )(GLenum pname, GLfloat *params);
void ( APIENTRY * qglOrtho )(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
void ( APIENTRY * qglFrustum )(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
void ( APIENTRY * qglLoadMatrixf )(const GLfloat *m);
void ( APIENTRY * qglLoadIdentity )(void);
void ( APIENTRY * qglMatrixMode )(GLenum mode);
void ( APIENTRY * qglBindTexture )(GLenum target, GLuint texture);
void ( APIENTRY * qglReadPixels )(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid *pixels);
void ( APIENTRY * qglPolygonMode )(GLenum face, GLenum mode);
void ( APIENTRY * qglVertexPointer )(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void ( APIENTRY * qglColorPointer )(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void ( APIENTRY * qglTexCoordPointer )(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void ( APIENTRY * qglDrawElements )(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
void ( APIENTRY * qglDrawArrays )(GLenum mode, GLint first, GLsizei count);
void ( APIENTRY * qglGenBuffers )(GLsizei n, GLuint *buffers);
void ( APIENTRY * qglBindBuffer )(GLenum target, GLuint buffer);
void ( APIENTRY * qglBufferData )(GLenum target, ptrdiff_t size, const GLvoid *data, GLenum usage);
void ( APIENTRY * qglBufferSubData )(GLenum target, ptrdiff_t offset, ptrdiff_t size, const GLvoid *data);
void ( APIENTRY * qglDeleteBuffers )(GLsizei n, const GLuint *buffers);
void ( APIENTRY * qglActiveTexture )(GLenum texture);
void ( APIENTRY * qglClientActiveTexture )(GLenum texture);
void ( APIENTRY * qglGenProgramsARB )(GLsizei n, GLuint *programs);
void ( APIENTRY * qglDeleteProgramsARB )(GLsizei n, const GLuint *programs);
void ( APIENTRY * qglBindProgramARB )(GLenum target, GLuint program);
void ( APIENTRY * qglProgramStringARB )(GLenum target, GLenum format, GLsizei len, const GLvoid *string);
void ( APIENTRY * qglProgramEnvParameter4fvARB )(GLenum target, GLuint index, const GLfloat *params);
void ( APIENTRY * qglClearColor )(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
void ( APIENTRY * qglCullFace )(GLenum mode);
void ( APIENTRY * qglViewport )(GLint x, GLint y, GLsizei width, GLsizei height);
void ( APIENTRY * qglDeleteTextures )(GLsizei n, const GLuint *textures);
void ( APIENTRY * qglClearStencil )(GLint s);
void ( APIENTRY * qglColor4f )(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
void ( APIENTRY * qglVertex2f )(GLfloat x, GLfloat y);
void ( APIENTRY * qglScissor )(GLint x, GLint y, GLsizei width, GLsizei height);
void ( APIENTRY * qglEnableClientState )(GLenum array);
void ( APIENTRY * qglDisableClientState )(GLenum array);
void ( APIENTRY * qglStencilFunc )(GLenum func, GLint ref, GLuint mask);
void ( APIENTRY * qglStencilOp )(GLenum fail, GLenum zfail, GLenum zpass);
void ( APIENTRY * qglScalef )(GLfloat x, GLfloat y, GLfloat z);
void ( APIENTRY * qglDepthFunc )(GLenum func);
void ( APIENTRY * qglTexEnvi )(GLenum target, GLenum pname, GLint param);
void ( APIENTRY * qglAlphaFunc )(GLenum func,  GLclampf ref);
void ( APIENTRY * qglClearDepth )(GLdouble depth);
void ( APIENTRY * qglBegin )(GLenum mode);
void ( APIENTRY * qglEnd )(void);
void ( APIENTRY * qglFinish )(void);
void ( APIENTRY * qglGenTextures )(GLsizei n,GLuint * textures);
void ( APIENTRY * qglPolygonOffset )(GLfloat factor, GLfloat units);
void ( APIENTRY * qglClipPlane )(GLenum plane, const GLdouble * equation);
void ( APIENTRY * qglColorMask )(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
void ( APIENTRY * qglLineWidth )(GLfloat width);
void ( APIENTRY * qglStencilMask )(GLuint mask);

#ifndef RENDERER_HWR_ONLY
#include <libretro.h>

/* missing is called for what there has to be and is not */
void GLimp_LoadFunctions( retro_hw_get_proc_address_t get, void (*missing)( const char *name ) )
{
#define LOAD_FUNCTION( pointer, name ) \
	*(retro_proc_address_t *)&pointer = get( name ); \
	if ( !pointer ) \
		missing( name )
#define LOAD_OPTIONAL( pointer, name ) \
	*(retro_proc_address_t *)&pointer = get( name )

	LOAD_FUNCTION( qglTexImage2D, "glTexImage2D" );
	LOAD_FUNCTION( qglDrawArrays, "glDrawArrays" );
	LOAD_FUNCTION( qglTexParameteri, "glTexParameteri" );
	LOAD_FUNCTION( qglBindFramebuffer, "glBindFramebuffer" );
	LOAD_FUNCTION( qglGenerateMipmap, "glGenerateMipmap" );
	LOAD_FUNCTION( qglBlendFunc, "glBlendFunc" );
	LOAD_FUNCTION( qglTexSubImage2D, "glTexSubImage2D" );
	LOAD_FUNCTION( qglDepthMask, "glDepthMask" );
	LOAD_FUNCTION( qglPushMatrix, "glPushMatrix" );
	LOAD_FUNCTION( qglRotatef, "glRotatef" );
	LOAD_FUNCTION( qglTranslatef, "glTranslatef" );
	LOAD_FUNCTION( qglDepthRange, "glDepthRange" );
	LOAD_FUNCTION( qglClear, "glClear" );
	LOAD_FUNCTION( qglCullFace, "glCullFace" );
	LOAD_FUNCTION( qglClearColor, "glClearColor" );
	LOAD_FUNCTION( qglEnable, "glEnable" );
	LOAD_FUNCTION( qglDisable, "glDisable" );
	LOAD_FUNCTION( qglEnableClientState, "glEnableClientState" );
	LOAD_FUNCTION( qglDisableClientState, "glDisableClientState" );
	LOAD_FUNCTION( qglPopMatrix, "glPopMatrix" );
	LOAD_FUNCTION( qglGetFloatv, "glGetFloatv" );
	LOAD_FUNCTION( qglOrtho, "glOrtho" );
	LOAD_FUNCTION( qglFrustum, "glFrustum" );
	LOAD_FUNCTION( qglLoadMatrixf, "glLoadMatrixf" );
	LOAD_FUNCTION( qglLoadIdentity, "glLoadIdentity" );
	LOAD_FUNCTION( qglMatrixMode, "glMatrixMode" );
	LOAD_FUNCTION( qglBindTexture, "glBindTexture" );
	LOAD_FUNCTION( qglReadPixels, "glReadPixels" );
	LOAD_FUNCTION( qglPolygonMode, "glPolygonMode" );
	LOAD_FUNCTION( qglVertexPointer, "glVertexPointer" );
	LOAD_FUNCTION( qglTexCoordPointer, "glTexCoordPointer" );
	LOAD_FUNCTION( qglColorPointer, "glColorPointer" );
	LOAD_FUNCTION( qglDrawElements, "glDrawElements" );
	LOAD_FUNCTION( qglViewport, "glViewport" );
	LOAD_FUNCTION( qglDeleteTextures, "glDeleteTextures" );
	LOAD_FUNCTION( qglClearStencil, "glClearStencil" );
	LOAD_FUNCTION( qglColor4f, "glColor4f" );
	LOAD_FUNCTION( qglScissor, "glScissor" );
	LOAD_FUNCTION( qglStencilFunc, "glStencilFunc" );
	LOAD_FUNCTION( qglStencilOp, "glStencilOp" );
	LOAD_FUNCTION( qglScalef, "glScalef" );
	LOAD_FUNCTION( qglDepthFunc, "glDepthFunc" );
	LOAD_FUNCTION( qglTexEnvi, "glTexEnvi" );
	LOAD_FUNCTION( qglAlphaFunc, "glAlphaFunc" );
	LOAD_FUNCTION( qglClearDepth, "glClearDepth" );
	LOAD_FUNCTION( qglFinish, "glFinish" );
	LOAD_FUNCTION( qglGenTextures, "glGenTextures" );
	LOAD_FUNCTION( qglPolygonOffset, "glPolygonOffset" );
	LOAD_FUNCTION( qglClipPlane, "glClipPlane" );
	LOAD_FUNCTION( qglColorMask, "glColorMask" );
	LOAD_FUNCTION( qglLineWidth, "glLineWidth" );
	LOAD_FUNCTION( qglStencilMask, "glStencilMask" );
	LOAD_FUNCTION( qglGenBuffers, "glGenBuffers" );
	LOAD_FUNCTION( qglBindBuffer, "glBindBuffer" );
	LOAD_FUNCTION( qglBufferData, "glBufferData" );
	LOAD_FUNCTION( qglDeleteBuffers, "glDeleteBuffers" );
	LOAD_FUNCTION( qglBufferSubData, "glBufferSubData" );

	/* a second texture unit (R_BuildWorldVbo), and ARB_vertex_program
	 * (R_MakeVertexProgram), which can be missing */
	LOAD_OPTIONAL( qglActiveTexture, "glActiveTexture" );
	LOAD_OPTIONAL( qglClientActiveTexture, "glClientActiveTexture" );
	LOAD_OPTIONAL( qglGenProgramsARB, "glGenProgramsARB" );
	LOAD_OPTIONAL( qglDeleteProgramsARB, "glDeleteProgramsARB" );
	LOAD_OPTIONAL( qglBindProgramARB, "glBindProgramARB" );
	LOAD_OPTIONAL( qglProgramStringARB, "glProgramStringARB" );
	LOAD_OPTIONAL( qglProgramEnvParameter4fvARB, "glProgramEnvParameter4fvARB" );
}
#endif

void GLimp_Init( qboolean coreContext )
{
	(void)coreContext;
	if ( r_mode->integer < 0 )
		r_mode->integer = 3;

	glConfig.vidWidth         = *engine->screenWidth;
	glConfig.vidHeight        = *engine->screenHeight;
	glConfig.colorBits        = 32;
	glConfig.depthBits        = 32;
	glConfig.stencilBits      = 8;
	glConfig.displayFrequency = *engine->frameRate;
	glConfig.stereoEnabled    = qfalse;

	glConfig.driverType             = GLDRV_ICD;
	glConfig.hardwareType           = GLHW_GENERIC;
	glConfig.deviceSupportsGamma    = qfalse;
	glConfig.textureCompression     = TC_NONE;
	glConfig.textureEnvAddAvailable = qfalse;
	glConfig.windowAspect           = (float)glConfig.vidWidth / (float)glConfig.vidHeight;
	glConfig.isFullscreen           = qtrue;

#ifdef HAVE_HWR
	/* the renderer's backend fills in the rest */
	if ( HWR_HaveInterface() )
		return;
#endif
#ifndef RENDERER_HWR_ONLY
	Q_strncpyz( glConfig.vendor_string, "unknown", sizeof( glConfig.vendor_string ) );
	Q_strncpyz( glConfig.renderer_string, "unknown", sizeof( glConfig.renderer_string ) );
	Q_strncpyz( glConfig.version_string, "unknown", sizeof( glConfig.version_string ) );
	Q_strncpyz( glConfig.extensions_string, "unknown", sizeof( glConfig.extensions_string ) );

	qglEnableClientState( GL_VERTEX_ARRAY );
	qglClearColor( 0, 0, 0, 1 );
	qglClear( GL_COLOR_BUFFER_BIT );
#endif
}

/* A core has neither a window nor a log of its own */
void GLimp_Minimize( void )
{
}

void GLimp_LogComment( char *comment )
{
	(void)comment;
}

void GLimp_Shutdown( void )
{
	ri.IN_Shutdown();
}

void GLimp_EndFrame( void )
{
	engine->Retro_ShowFrame();
}

#endif
