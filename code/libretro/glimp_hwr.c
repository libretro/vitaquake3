/* glimp_hwr.c -- what renderergl1 has from the platform where it is in the
 * core for the contexts that are not OpenGL's alone (RENDERER_HWR_ONLY),
 * beside renderergl2, which is OpenGL's (HWR_BESIDE_GL2). libretro.c does
 * this for a core that has renderergl1 only. */

#ifdef RENDERER_HWR_ONLY

#include "../renderercommon/tr_common.h"

extern int scr_width, scr_height;
extern int framerate;

/* libretro.c */
void HWR_ShowFrame( void );

/* The renderer's OpenGL functions: none is called without OpenGL's context,
 * which a renderer that is alone checks for as well (hwr.active) */
void ( APIENTRY * qglActiveTexture )(GLenum texture);
void ( APIENTRY * qglClientActiveTexture )(GLenum texture);
void ( APIENTRY * qglBlendFunc )(GLenum sfactor, GLenum dfactor);
void ( APIENTRY * qglTexImage2D )(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
void ( APIENTRY * qglTexParameteri )(GLenum target, GLenum pname, GLint param);
void ( APIENTRY * qglGenerateMipmap )(GLenum target);
void ( APIENTRY * qglTexSubImage2D )(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
void ( APIENTRY * qglDepthMask )(GLboolean flag);
void ( APIENTRY * qglPushMatrix )(void);
void ( APIENTRY * qglTranslatef )(GLfloat x, GLfloat y, GLfloat z);
void ( APIENTRY * qglDepthRange )(GLclampd zNear, GLclampd zFar);
void ( APIENTRY * qglClear )(GLbitfield mask);
void ( APIENTRY * qglEnable )(GLenum cap);
void ( APIENTRY * qglDisable )(GLenum cap);
void ( APIENTRY * qglPopMatrix )(void);
void ( APIENTRY * qglGetFloatv )(GLenum pname, GLfloat *params);
void ( APIENTRY * qglOrtho )(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
void ( APIENTRY * qglLoadMatrixf )(const GLfloat *m);
void ( APIENTRY * qglLoadIdentity )(void);
void ( APIENTRY * qglMatrixMode )(GLenum mode);
void ( APIENTRY * qglBindTexture )(GLenum target, GLuint texture);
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
void ( APIENTRY * qglScissor )(GLint x, GLint y, GLsizei width, GLsizei height);
void ( APIENTRY * qglEnableClientState )(GLenum array);
void ( APIENTRY * qglDisableClientState )(GLenum array);
void ( APIENTRY * qglStencilFunc )(GLenum func, GLint ref, GLuint mask);
void ( APIENTRY * qglStencilOp )(GLenum fail, GLenum zfail, GLenum zpass);
void ( APIENTRY * qglDepthFunc )(GLenum func);
void ( APIENTRY * qglTexEnvi )(GLenum target, GLenum pname, GLint param);
void ( APIENTRY * qglAlphaFunc )(GLenum func,  GLclampf ref);
void ( APIENTRY * qglClearDepth )(GLdouble depth);
void ( APIENTRY * qglFinish )(void);
void ( APIENTRY * qglGenTextures )(GLsizei n,GLuint * textures);
void ( APIENTRY * qglPolygonOffset )(GLfloat factor, GLfloat units);
void ( APIENTRY * qglClipPlane )(GLenum plane, const GLdouble * equation);
void ( APIENTRY * qglColorMask )(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
void ( APIENTRY * qglLineWidth )(GLfloat width);
void ( APIENTRY * qglStencilMask )(GLuint mask);

void GLimp_Init( qboolean coreContext )
{
	(void)coreContext;
	if ( r_mode->integer < 0 )
		r_mode->integer = 3;

	glConfig.vidWidth         = scr_width;
	glConfig.vidHeight        = scr_height;
	glConfig.colorBits        = 32;
	glConfig.depthBits        = 32;
	glConfig.stencilBits      = 8;
	glConfig.displayFrequency = framerate;
	glConfig.stereoEnabled    = qfalse;

	glConfig.driverType             = GLDRV_ICD;
	glConfig.hardwareType           = GLHW_GENERIC;
	glConfig.deviceSupportsGamma    = qfalse;
	glConfig.textureCompression     = TC_NONE;
	glConfig.textureEnvAddAvailable = qfalse;
	glConfig.windowAspect           = (float)scr_width / (float)scr_height;
	glConfig.isFullscreen           = qtrue;
	/* the renderer's backend fills in the rest */
}

void GLimp_Shutdown( void )
{
	ri.IN_Shutdown();
}

void GLimp_EndFrame( void )
{
	HWR_ShowFrame();
}

#endif /* RENDERER_HWR_ONLY */
