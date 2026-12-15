/* GL types, APIENTRY and the enums renderergl2 uses, for desktop OpenGL and
 * OpenGL ES alike. Function pointer types come from qgl.h. Enum values are
 * from the Khronos registry. */

#ifndef __QGL_DEFS_H__
#define __QGL_DEFS_H__

#include <stddef.h>

#if defined(_WIN32) && !defined(APIENTRY) && !defined(__CYGWIN__)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#include <windows.h>
#endif

#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef APIENTRYP
#define APIENTRYP APIENTRY *
#endif

typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef void           GLvoid;
typedef int            GLint;
typedef unsigned char  GLubyte;
typedef unsigned int   GLuint;
typedef int            GLsizei;
typedef float          GLfloat;
typedef float          GLclampf;
typedef double         GLdouble;
typedef double         GLclampd;
typedef char           GLchar;
typedef ptrdiff_t      GLsizeiptr;
typedef ptrdiff_t      GLintptr;

#define GL_ACTIVE_UNIFORMS                           0x8B86
#define GL_ALWAYS                                    0x0207
#define GL_ANY_SAMPLES_PASSED                        0x8C2F
#define GL_ARRAY_BUFFER                              0x8892
#define GL_ARRAY_BUFFER_BINDING                      0x8894
#define GL_BACK                                      0x0405
#define GL_BACK_LEFT                                 0x0402
#define GL_BACK_RIGHT                                0x0403
#define GL_BLEND                                     0x0BE2
#define GL_CLAMP_TO_EDGE                             0x812F
#define GL_COLOR_ATTACHMENT0                         0x8CE0
#define GL_COLOR_ATTACHMENT0_EXT                     0x8CE0
#define GL_COLOR_BUFFER_BIT                          0x00004000
#define GL_COLOR_WRITEMASK                           0x0C23
#define GL_COMPARE_R_TO_TEXTURE                      0x884E
#define GL_COMPILE_STATUS                            0x8B81
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT             0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT             0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT             0x83F3
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT              0x83F0
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT       0x8C4D
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT       0x8C4E
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT       0x8C4F
#define GL_COMPRESSED_SRGB_S3TC_DXT1_EXT             0x8C4C
#define GL_CULL_FACE                                 0x0B44
#define GL_CURRENT_PROGRAM                           0x8B8D
#define GL_DECR                                      0x1E03
#define GL_DEPTH24_STENCIL8                          0x88F0
#define GL_DEPTH_ATTACHMENT                          0x8D00
#define GL_DEPTH_BUFFER_BIT                          0x00000100
#define GL_DEPTH_COMPONENT                           0x1902
#define GL_DEPTH_COMPONENT16                         0x81A5
#define GL_DEPTH_COMPONENT16_ARB                     0x81A5
#define GL_DEPTH_COMPONENT24                         0x81A6
#define GL_DEPTH_COMPONENT24_ARB                     0x81A6
#define GL_DEPTH_COMPONENT32                         0x81A7
#define GL_DEPTH_COMPONENT32_ARB                     0x81A7
#define GL_DEPTH_STENCIL                             0x84F9
#define GL_DEPTH_TEST                                0x0B71
#define GL_DEPTH_TEXTURE_MODE                        0x884B
#define GL_DEPTH_WRITEMASK                           0x0B72
#define GL_DRAW_FRAMEBUFFER                          0x8CA9
#define GL_DST_ALPHA                                 0x0304
#define GL_DST_COLOR                                 0x0306
#define GL_DYNAMIC_DRAW                              0x88E8
#define GL_ELEMENT_ARRAY_BUFFER                      0x8893
#define GL_EQUAL                                     0x0202
#define GL_EXTENSIONS                                0x1F03
#define GL_FALSE                                     0
#define GL_FILL                                      0x1B02
#define GL_FLOAT                                     0x1406
#define GL_FRAGMENT_SHADER                           0x8B30
#define GL_FRAMEBUFFER                               0x8D40
#define GL_FRAMEBUFFER_COMPLETE                      0x8CD5
#define GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT         0x8CD6
#define GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER        0x8CDB
#define GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT 0x8CD7
#define GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE        0x8D56
#define GL_FRAMEBUFFER_INCOMPLETE_READ_BUFFER        0x8CDC
#define GL_FRAMEBUFFER_UNSUPPORTED                   0x8CDD
#define GL_FRONT                                     0x0404
#define GL_FRONT_AND_BACK                            0x0408
#define GL_GREATER                                   0x0204
#define GL_INCR                                      0x1E02
#define GL_INFO_LOG_LENGTH                           0x8B84
#define GL_INVALID_ENUM                              0x0500
#define GL_INVALID_OPERATION                         0x0502
#define GL_INVALID_VALUE                             0x0501
#define GL_KEEP                                      0x1E00
#define GL_LEQUAL                                    0x0203
#define GL_LINE                                      0x1B01
#define GL_LINEAR                                    0x2601
#define GL_LINEAR_MIPMAP_LINEAR                      0x2703
#define GL_LINEAR_MIPMAP_NEAREST                     0x2701
#define GL_LINES                                     0x0001
#define GL_LINK_STATUS                               0x8B82
#define GL_LUMINANCE                                 0x1909
#define GL_LUMINANCE8                                0x8040
#define GL_LUMINANCE8_ALPHA8                         0x8045
#define GL_LUMINANCE_ALPHA                           0x190A
#define GL_MAX_COLOR_ATTACHMENTS                     0x8CDF
#define GL_MAX_RENDERBUFFER_SIZE                     0x84E8
#define GL_MAX_SAMPLES                               0x8D57
#define GL_MAX_TEXTURE_IMAGE_UNITS                   0x8872
#define GL_MAX_TEXTURE_SIZE                          0x0D33
#define GL_MAX_VERTEX_ATTRIBS                        0x8869
#define GL_MAX_VERTEX_UNIFORM_COMPONENTS             0x8B4A
#define GL_MAX_VERTEX_UNIFORM_VECTORS                0x8DFB
#define GL_NEAREST                                   0x2600
#define GL_NEAREST_MIPMAP_LINEAR                     0x2702
#define GL_NEAREST_MIPMAP_NEAREST                    0x2700
#define GL_NOTEQUAL                                  0x0205
#define GL_NO_ERROR                                  0
#define GL_NUM_EXTENSIONS                            0x821D
#define GL_ONE                                       1
#define GL_ONE_MINUS_DST_ALPHA                       0x0305
#define GL_ONE_MINUS_DST_COLOR                       0x0307
#define GL_ONE_MINUS_SRC_ALPHA                       0x0303
#define GL_ONE_MINUS_SRC_COLOR                       0x0301
#define GL_OUT_OF_MEMORY                             0x0505
#define GL_PACK_ALIGNMENT                            0x0D05
#define GL_POLYGON                                   0x0009
#define GL_POLYGON_OFFSET_FILL                       0x8037
#define GL_QUADS                                     0x0007
#define GL_QUERY_RESULT                              0x8866
#define GL_QUERY_RESULT_AVAILABLE                    0x8867
#define GL_R32F                                      0x822E
#define GL_READ_FRAMEBUFFER                          0x8CA8
#define GL_RENDERBUFFER                              0x8D41
#define GL_RENDERER                                  0x1F01
#define GL_REPEAT                                    0x2901
#define GL_RGB                                       0x1907
#define GL_RGB4_S3TC                                 0x83A1
#define GL_RGB5                                      0x8050
#define GL_RGB8                                      0x8051
#define GL_RGBA                                      0x1908
#define GL_RGBA16                                    0x805B
#define GL_RGBA16F                                   0x881A
#define GL_RGBA4                                     0x8056
#define GL_RGBA8                                     0x8058
#define GL_SAMPLES_PASSED                            0x8914
#define GL_SCISSOR_TEST                              0x0C11
#define GL_SHADER_SOURCE_LENGTH                      0x8B88
#define GL_SHADING_LANGUAGE_VERSION                  0x8B8C
#define GL_SHORT                                     0x1402
#define GL_SLUMINANCE8_ALPHA8_EXT                    0x8C45
#define GL_SLUMINANCE8_EXT                           0x8C47
#define GL_SLUMINANCE_ALPHA_EXT                      0x8C44
#define GL_SLUMINANCE_EXT                            0x8C46
#define GL_SMOOTH                                    0x1D01
#define GL_SRC_ALPHA                                 0x0302
#define GL_SRC_ALPHA_SATURATE                        0x0308
#define GL_SRC_COLOR                                 0x0300
#define GL_SRGB8_ALPHA8_EXT                          0x8C43
#define GL_SRGB8_EXT                                 0x8C41
#define GL_SRGB_ALPHA_EXT                            0x8C42
#define GL_SRGB_EXT                                  0x8C40
#define GL_STACK_OVERFLOW                            0x0503
#define GL_STACK_UNDERFLOW                           0x0504
#define GL_STATIC_DRAW                               0x88E4
#define GL_STENCIL_ATTACHMENT                        0x8D20
#define GL_STENCIL_BUFFER_BIT                        0x00000400
#define GL_STENCIL_INDEX                             0x1901
#define GL_STENCIL_INDEX1                            0x8D46
#define GL_STENCIL_INDEX16                           0x8D49
#define GL_STENCIL_INDEX4                            0x8D47
#define GL_STENCIL_INDEX8                            0x8D48
#define GL_STENCIL_TEST                              0x0B90
#define GL_STREAM_DRAW                               0x88E0
#define GL_TEXTURE0                                  0x84C0
#define GL_TEXTURE_2D                                0x0DE1
#define GL_TEXTURE_COMPARE_FUNC                      0x884D
#define GL_TEXTURE_COMPARE_MODE                      0x884C
#define GL_TEXTURE_CUBE_MAP                          0x8513
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Z               0x851A
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X               0x8515
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB           0x8515
#define GL_TEXTURE_MAG_FILTER                        0x2800
#define GL_TEXTURE_MAX_ANISOTROPY_EXT                0x84FE
#define GL_TEXTURE_MIN_FILTER                        0x2801
#define GL_TEXTURE_WRAP_R                            0x8072
#define GL_TEXTURE_WRAP_S                            0x2802
#define GL_TEXTURE_WRAP_T                            0x2803
#define GL_TRIANGLES                                 0x0004
#define GL_TRIANGLE_STRIP                            0x0005
#define GL_TRUE                                      1
#define GL_UNPACK_ALIGNMENT                          0x0CF5
#define GL_UNSIGNED_BYTE                             0x1401
#define GL_UNSIGNED_INT                              0x1405
#define GL_UNSIGNED_SHORT                            0x1403
#define GL_UNSIGNED_SHORT_4_4_4_4                    0x8033
#define GL_UNSIGNED_SHORT_5_6_5                      0x8363
#define GL_VENDOR                                    0x1F00
#define GL_VERSION                                   0x1F02
#define GL_VERTEX_ARRAY_BINDING                      0x85B5
#define GL_VERTEX_SHADER                             0x8B31
#define GL_ZERO                                      0

#endif
