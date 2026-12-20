/* Included before glsym by the core's renderergl1 code. On macOS the glsym
 * headers bring in the core profile's gl3.h; the fixed-function renderer
 * needs the compatibility profile's, so that is taken first and gl3.h's
 * guards are set to keep it out. */
#ifndef GL_LEGACY_APPLE_H
#define GL_LEGACY_APPLE_H

#if defined(__APPLE__) && !defined(IOS) && !defined(RENDERER_GL2) && !defined(HAVE_OPENGLES)
#include <TargetConditionals.h>
#if !TARGET_OS_IPHONE
#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#ifndef __gl3_h_
#define __gl3_h_
#endif
#ifndef __gl3ext_h_
#define __gl3ext_h_
#endif
#endif
#endif

#endif
