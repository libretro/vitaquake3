/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
/*
** QGL.H
*/

#ifndef __QGL_H__
#define __QGL_H__


#ifdef __PSP2__

#include "vitaGL.h"

#define APIENTRY
#define APIENTRYP APIENTRY *
#define GL_RGB8 GL_RGB
#define GL_RGBA8 GL_RGBA
#define GL_UNSIGNED_INT GL_UNSIGNED_BYTE

#define qglGenTextures glGenTextures
#define qglGetIntegerv glGetIntegerv
#define qglGetError glGetError
#define qglClearDepth glClearDepth
#define qglCullFace glCullFace
#define qglColor4f glColor4f
#define qglActiveTextureARB glActiveTextureARB
#define qglDisable glDisable
#define qglEnable glEnable
#define qglDepthFunc glDepthFunc
#define qglEnableClientState glEnableClientState
#define qglPolygonMode glPolygonMode
#define qglDepthMask glDepthMask

#define qglLockArraysEXT glLockArraysEXT
#define qglActiveTextureARB glActiveTextureARB
#define qglColor3f glColor3f
#define qglVertex3fv glVertex3fv
#define qglDepthRange glDepthRange
#define qglColor4ubv glColor4ubv
#define qglMultiTexCoord2fARB glMultiTexCoord2fARB
#define qglTexCoord2fv glTexCoord2fv
#define qglVertex3fv glVertex3fv
#define qglDisableClientState glDisableClientState

#define qglBindTexture glBindTexture
#define qglTexEnvf glTexEnvf
#define qglTexEnvi glTexEnvi
#define qglBlendFunc glBlendFunc
#define qglAlphaFunc glAlphaFunc
#define qglClearColor glClearColor
#define qglClear glClear
#define qglMatrixMode glMatrixMode
#define qglLoadMatrixf glLoadMatrixf
#define qglViewport glViewport
#define qglScissor glScissor
#define qglFinish glFinish
#define qglLoadIdentity glLoadIdentity
#define qglOrtho glOrtho
#define qglTexImage2D glTexImage2D
#define qglTexParameterf glTexParameterf
#define qglTexParameteri glTexParameteri
#define qglTexSubImage2D glTexSubImage2D
#define qglBegin glBegin
#define qglTexCoord2f glTexCoord2f
#define qglVertex2f glVertex2f
#define qglEnd glEnd
#define qglStencilMask glStencilMask
#define qglClearStencil glClearStencil
#define qglStencilFunc glStencilFunc
#define qglStencilOp glStencilOp

//#define qglDrawBuffer glDrawBuffer
#define qglColorMask glColorMask

#define qglPopMatrix glPopMatrix
#define qglPushMatrix glPushMatrix
#define qglDeleteTextures glDeleteTextures
#define qglDrawElements glDrawElements
#define qglDrawArrays glDrawArrays
#define qglGenBuffers glGenBuffers
#define qglBindBuffer glBindBuffer
#define qglBufferData glBufferData
#define qglBufferSubData glBufferSubData
#define qglDeleteBuffers glDeleteBuffers
#define qglVertexPointer glVertexPointer
#define qglColorPointer glColorPointer
#define qglTexCoordPointer glTexCoordPointer
#define qglPolygonOffset glPolygonOffset
#define qglArrayElement glArrayElement
#define qglTranslatef glTranslatef
#define qglVertex3f glVertex3f

#else

#if defined(__LIBRETRO__) && !defined(RENDERER_HWR_ONLY)
#include "gl_legacy_apple.h"
#endif

#ifdef RENDERER_HWR_ONLY
/* no OpenGL is called: its types and the values the renderer names things by */
#include "../renderercommon_gl2/qgl_defs.h"
#define GL_ADD               0x0104
#define GL_ALPHA_TEST        0x0BC0
#define GL_CLIP_PLANE0       0x3000
#define GL_DECAL             0x2101
#define GL_DONT_CARE         0x1100
#define GL_EXP               0x0800
#define GL_GEQUAL            0x0206
#define GL_LESS              0x0201
#define GL_MODELVIEW         0x1700
#define GL_MODULATE          0x2100
#define GL_PROJECTION        0x1701
#define GL_REPLACE           0x1E01
#define GL_TEXTURE           0x1702
#define GL_TEXTURE_ENV       0x2300
#define GL_TEXTURE_ENV_MODE  0x2200
#define GL_TRIANGLE_FAN      0x0006
#elif defined(SWITCH)
#include <glsym/switch/nx_gl.h>
#elif defined(RGLGEN_DECL_H__)
/* glsym already included - skip GL headers to avoid macro conflicts */
#elif defined(__LIBRETRO__)
#include <glsym/rglgen_private_headers.h>
#else
#include <GL/gl.h>
#endif

#ifndef APIENTRY
#define APIENTRY
#endif

#if defined(__LIBRETRO__) && defined(__MINGW32__) && defined(__i386__)
#  undef APIENTRY
#  define APIENTRY
#endif

extern  void ( APIENTRY * qglBlendFunc )(GLenum sfactor, GLenum dfactor);
extern  void ( APIENTRY * qglTexImage2D )(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
extern  void ( APIENTRY * qglTexParameteri )(GLenum target, GLenum pname, GLint param);
extern  void ( APIENTRY * qglBindFramebuffer )(GLenum target, GLuint framebuffer);
extern  void ( APIENTRY * qglGenerateMipmap )(GLenum target);
extern  void ( APIENTRY * qglTexSubImage2D )(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
extern  void ( APIENTRY * qglDepthMask )(GLboolean flag);
extern  void ( APIENTRY * qglPushMatrix )(void);
extern  void ( APIENTRY * qglRotatef )(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
extern  void ( APIENTRY * qglTranslatef )(GLfloat x, GLfloat y, GLfloat z);
extern  void ( APIENTRY * qglDepthRange )(GLclampd zNear, GLclampd zFar);
extern  void ( APIENTRY * qglClear )(GLbitfield mask);
extern  void ( APIENTRY * qglEnable )(GLenum cap);
extern  void ( APIENTRY * qglDisable )(GLenum cap);
extern  void ( APIENTRY * qglPopMatrix )(void);
extern  void ( APIENTRY * qglGetFloatv )(GLenum pname, GLfloat *params);
extern  void ( APIENTRY * qglOrtho )(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
extern  void ( APIENTRY * qglFrustum )(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
extern  void ( APIENTRY * qglLoadMatrixf )(const GLfloat *m);
extern  void ( APIENTRY * qglLoadIdentity )(void);
extern  void ( APIENTRY * qglMatrixMode )(GLenum mode);
extern  void ( APIENTRY * qglBindTexture )(GLenum target, GLuint texture);
extern  void ( APIENTRY * qglReadPixels )(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid *pixels);
extern  void ( APIENTRY * qglPolygonMode )(GLenum face, GLenum mode);
extern  void ( APIENTRY * qglVertexPointer )(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
extern  void ( APIENTRY * qglColorPointer )(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
extern  void ( APIENTRY * qglTexCoordPointer )(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
extern  void ( APIENTRY * qglDrawElements )(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
extern  void ( APIENTRY * qglDrawArrays )(GLenum mode, GLint first, GLsizei count);
extern  void ( APIENTRY * qglGenBuffers )(GLsizei n, GLuint *buffers);
extern  void ( APIENTRY * qglBindBuffer )(GLenum target, GLuint buffer);
extern  void ( APIENTRY * qglBufferData )(GLenum target, ptrdiff_t size, const GLvoid *data, GLenum usage);
extern  void ( APIENTRY * qglBufferSubData )(GLenum target, ptrdiff_t offset, ptrdiff_t size, const GLvoid *data);
extern  void ( APIENTRY * qglDeleteBuffers )(GLsizei n, const GLuint *buffers);
/* OpenGL 1.3's texture units, NULL without them */
extern  void ( APIENTRY * qglActiveTexture )(GLenum texture);
extern  void ( APIENTRY * qglClientActiveTexture )(GLenum texture);
/* ARB_vertex_program, NULL without it */
extern  void ( APIENTRY * qglGenProgramsARB )(GLsizei n, GLuint *programs);
extern  void ( APIENTRY * qglDeleteProgramsARB )(GLsizei n, const GLuint *programs);
extern  void ( APIENTRY * qglBindProgramARB )(GLenum target, GLuint program);
extern  void ( APIENTRY * qglProgramStringARB )(GLenum target, GLenum format, GLsizei len, const GLvoid *string);
extern  void ( APIENTRY * qglProgramEnvParameter4fvARB )(GLenum target, GLuint index, const GLfloat *params);

#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_MAX_TEXTURE_UNITS
#define GL_MAX_TEXTURE_UNITS 0x84E2
#endif
#ifndef GL_VERTEX_PROGRAM_ARB
#define GL_VERTEX_PROGRAM_ARB 0x8620
#endif
#ifndef GL_PROGRAM_FORMAT_ASCII_ARB
#define GL_PROGRAM_FORMAT_ASCII_ARB 0x8875
#endif
#ifndef GL_PROGRAM_ERROR_POSITION_ARB
#define GL_PROGRAM_ERROR_POSITION_ARB 0x864B
#endif

#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW 0x88E4
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif
#ifndef GL_STREAM_DRAW
#define GL_STREAM_DRAW 0x88E0
#endif
extern  void ( APIENTRY * qglClearColor )(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
extern  void ( APIENTRY * qglCullFace )(GLenum mode);
extern  void ( APIENTRY * qglViewport )(GLint x, GLint y, GLsizei width, GLsizei height);
extern  void ( APIENTRY * qglDeleteTextures )(GLsizei n, const GLuint *textures);
extern  void ( APIENTRY * qglClearStencil )(GLint s);
extern  void ( APIENTRY * qglColor4f )(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
extern  void ( APIENTRY * qglScissor )(GLint x, GLint y, GLsizei width, GLsizei height);
extern  void ( APIENTRY * qglEnableClientState )(GLenum array);
extern  void ( APIENTRY * qglDisableClientState )(GLenum array);
extern  void ( APIENTRY * qglStencilFunc )(GLenum func, GLint ref, GLuint mask);
extern  void ( APIENTRY * qglStencilOp )(GLenum fail, GLenum zfail, GLenum zpass);
extern  void ( APIENTRY * qglScalef )(GLfloat x, GLfloat y, GLfloat z);
extern  void ( APIENTRY * qglDepthFunc )(GLenum func);
extern  void ( APIENTRY * qglTexEnvi )(GLenum target, GLenum pname, GLint param);
extern  void ( APIENTRY * qglAlphaFunc )(GLenum func,  GLclampf ref);
extern  void ( APIENTRY * qglClearDepth )(GLdouble depth);
extern  void ( APIENTRY * qglFinish )(void);
extern  void ( APIENTRY * qglGenTextures )(GLsizei n,GLuint * textures);
extern  void ( APIENTRY * qglPolygonOffset )(GLfloat factor, GLfloat units);
extern  void ( APIENTRY * qglClipPlane )(GLenum plane, const GLdouble * equation);
extern  void ( APIENTRY * qglColorMask )(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
extern  void ( APIENTRY * qglLineWidth )(GLfloat width);
extern  void ( APIENTRY * qglStencilMask )(GLuint mask);

#endif // PSP2

/* GL constants that may be missing when using glsym without raw GL headers */
#ifndef GL_VERTEX_ARRAY
#define GL_VERTEX_ARRAY 0x8074
#endif
#ifndef GL_TEXTURE_COORD_ARRAY
#define GL_TEXTURE_COORD_ARRAY 0x8078
#endif
#ifndef GL_COLOR_ARRAY
#define GL_COLOR_ARRAY 0x8076
#endif


#endif
