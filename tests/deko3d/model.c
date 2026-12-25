/*
 * A stand-in for deko3d's library, enough of it for the renderer's test
 * off the console (vitaquake2's, with what renderergl1 asks for besides). It draws - with the shaders' GLSL, by Mesa's OpenGL
 * off screen, whose conventions are those of a device whose origin is
 * the upper left - and it holds its caller to the rules of the real one
 * (github.com/devkitPro/deko3d): alignments, the flags of memory, what
 * fits the command memory, and that nothing the GPU has yet to read is
 * written, reused or freed. A command is run when the host lets the GPU
 * run (model_run) or a fence is waited for, and reads vertices, indices,
 * uniforms, descriptors and texels where they lie, then.
 *
 * What the real library does that is easily taken for granted is done
 * here as well: dkCmdBufClear goes back to the start of the last memory
 * added, not of the first; a clear is within the scissor; the factor of
 * the target's alpha is its colour's; the memory of a list of commands
 * in more than 1 KB of pieces is lost; what the CPU wrote to memory it
 * caches is not there for the GPU before dkMemBlockFlushCpuCache.
 */
#define GL_GLEXT_PROTOTYPES
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>
#include "model.h"

unsigned model_faults, model_waits, model_blocks, model_blocks_live;
unsigned long model_copies, model_draws;

#define MAX_IMAGES 16384
#define MAGIC_IMAGE 0x31474d49u
#define MAGIC_SAMPLER 0x504d4153u
#define MAGIC_FENCE 0x434e4546u

static void fault(const char *fmt, ...)
{
   va_list ap;
   if (model_faults++ > 20)
      return;
   va_start(ap, fmt);
   fprintf(stderr, "deko3d: ");
   vfprintf(stderr, fmt, ap);
   fprintf(stderr, "\n");
   va_end(ap);
}
#define CHECK(ok, ...) do { if (!(ok)) fault(__VA_ARGS__); } while (0)

/* What libOSMesa has only by name */
#define GL_BY_NAME(X) \
   X(PFNGLCLIPCONTROLPROC, ClipControl) X(PFNGLCREATETEXTURESPROC, CreateTextures) \
   X(PFNGLTEXTURESTORAGE2DPROC, TextureStorage2D) X(PFNGLTEXTURESUBIMAGE2DPROC, TextureSubImage2D) \
   X(PFNGLGETTEXTUREIMAGEPROC, GetTextureImage) X(PFNGLBINDTEXTUREUNITPROC, BindTextureUnit) \
   X(PFNGLCREATESAMPLERSPROC, CreateSamplers) X(PFNGLNAMEDFRAMEBUFFERTEXTUREPROC, NamedFramebufferTexture) \
   X(PFNGLBLITNAMEDFRAMEBUFFERPROC, BlitNamedFramebuffer) X(PFNGLTEXTUREPARAMETERIVPROC, TextureParameteriv) \
   X(PFNGLCREATEFRAMEBUFFERSPROC, CreateFramebuffers)
#define X(type, name) static type gl_##name;
GL_BY_NAME(X)
#undef X

/* --- objects --- */

struct tag_DkDevice { uint32_t flags; };
static struct tag_DkDevice the_device;
static bool device_live;

struct tag_DkMemBlock
{
   unsigned char *cpu;
   unsigned char *soon;  /* once all that was submitted has run, where it writes */
   unsigned char *seen;  /* by the GPU, of memory the CPU caches: as it was flushed */
   bool owned;
   uint32_t size, flags;
   DkGpuAddr gpu;
   uint64_t last_use;
   struct tag_DkMemBlock *next;
};
static DkMemBlock blocks;
static DkGpuAddr next_gpu = 0x500000000ull;

typedef struct layout_t
{
   uint32_t magic, flags, width, height, levels, size, align;
   DkImageFormat format;
} layout_t;

typedef struct image_t
{
   layout_t l; /* first, as dkImageGetLayout has it */
   DkMemBlock block;
   uint32_t offset, id;
} image_t;

/* What the GPU knows of an image */
static struct
{
   bool live;
   image_t image;
   GLuint texture;
   uint64_t last_use;    /* the submission that uses it last */
   unsigned drawn;       /* the barrier count it was last sampled at, + 1 */
   unsigned copied;      /* the invalidation count it was copied into at, + 1 */
   bool read, held;      /* by the frontend */
} images[MAX_IMAGES];
static unsigned image_top = 1;

typedef struct descriptor_t { uint32_t magic, image; uint8_t swizzle[4]; } descriptor_t;
typedef struct sampler_t { uint32_t magic; uint8_t min, mag, mip, wrap[3]; } sampler_t;
typedef struct fence_t { uint32_t magic, pad; uint64_t serial; } fence_t;
typedef struct shader_t { uint32_t magic; DkStage stage; uint32_t text; } shader_t;

/* The types above in deko3d's opaque ones */
typedef char layout_fits[sizeof(layout_t) <= sizeof(DkImageLayout) ? 1 : -1];
typedef char image_fits[sizeof(image_t) <= sizeof(DkImage) ? 1 : -1];
typedef char descriptor_fits[sizeof(descriptor_t) <= sizeof(DkImageDescriptor) ? 1 : -1];
typedef char sampler_fits[sizeof(sampler_t) <= sizeof(DkSamplerDescriptor) ? 1 : -1];
typedef char fence_fits[sizeof(fence_t) <= sizeof(DkFence) ? 1 : -1];
typedef char shader_fits[sizeof(shader_t) <= sizeof(DkShader) ? 1 : -1];

/* --- commands --- */

typedef enum op_type
{
   OP_TARGETS, OP_VIEWPORT, OP_SCISSOR, OP_CLEAR_COLOR, OP_CLEAR_DEPTH, OP_SHADERS, OP_ATTRIBS, OP_STRIDE,
   OP_VERTICES, OP_INDICES, OP_UNIFORM, OP_UNIFORM2, OP_IMAGES, OP_SAMPLERS, OP_TEXTURE, OP_RASTER, OP_COLOR, OP_WRITES,
   OP_BLEND, OP_DEPTH, OP_STENCIL, OP_PUSH, OP_COPY, OP_BARRIER, OP_DRAW, OP_BLIT, OP_ALPHA_REF, OP_BIAS
} op_type;

#define MAX_BUFFERS 3
#define TEXTURES 2

typedef struct op_t
{
   op_type type;
   union
   {
      struct { image_t color, depth; bool has_depth; } targets;
      DkViewport viewport;
      DkScissor scissor;
      struct { uint32_t mask; float value[4]; } color;
      struct { bool depth; float value; uint8_t mask, stencil; } depth;
      struct { DkVtxAttribState a[8]; unsigned n; } attribs;
      uint32_t strides[MAX_BUFFERS];
      struct { DkGpuAddr addr; uint32_t size, id; DkStage stage; } range;
      DkBufExtents buffers[MAX_BUFFERS];
      uint32_t shaders[2];     /* 1 + the text of each stage's, 0: as it was */
      float alpha_ref, bias[2];
      struct { image_t image; uint32_t from, to; } blit;
      struct { DkResHandle handle; uint32_t id; DkStage stage; } texture;
      DkRasterizerState raster;
      DkColorState color_state;
      uint32_t writes;
      DkBlendState blend;
      DkDepthStencilState ds;
      struct { uint8_t mask, ref, func; } stencil;
      struct { DkGpuAddr addr; uint32_t size; unsigned char data[256]; bool constants; } push;
      struct { DkGpuAddr from; image_t to; uint32_t level, x, y, w, h; uint32_t sum; } copy;
      struct { DkBarrier mode; uint32_t flags; } barrier;
      struct { uint32_t count, first, sum; bool lines; } draw;
   } u;
} op_t;

#define MAX_PIECES 64
typedef struct piece_t { DkMemBlock block; uint32_t from, to; } piece_t;

/* A finished list, kept until its commands have run */
typedef struct list_t
{
   op_t *ops;
   unsigned count, room;
   piece_t pieces[MAX_PIECES];
   unsigned piece_count;
   unsigned entries;
   uint64_t serial;      /* 0: not submitted yet */
   struct list_t *next;
} list_t;

struct tag_DkCmdBuf
{
   DkMemBlock block;
   uint32_t start, at, end;
   list_t *list;
   DkCmdBufAddMemFunc more;
   void *user;
};

struct tag_DkQueue { int unused; };
static struct tag_DkQueue the_queue;
static bool queue_live;
static list_t *queued, **queued_end = &queued;
/* submissions: signalled by a fence, flushed, run */
static uint64_t serial_signalled, serial_flushed, serial_run;

/* What a list has bound: walked when it is submitted, and when it runs */
typedef struct bound_t
{
   op_t targets, viewport, scissor, attribs, vertices, indices, images, samplers, textures[TEXTURES];
   op_t raster, color, writes, blend, ds, stencil, uniforms, uniforms2, alpha_ref, bias;
   uint32_t strides[MAX_BUFFERS], shaders[2];
   bool has_targets, has_viewport, has_scissor, has_shaders, has_attribs, has_vertices, has_indices;
   bool has_images, has_samplers, has_texture[TEXTURES], has_raster, has_color, has_writes, has_blend, has_ds, has_stencil;
   bool has_strides, has_uniforms, has_uniforms2, has_alpha_ref, has_bias;
} bound_t;
/* (a queue keeps its state from list to list) */
static bound_t submitted, running;

static GLuint framebuffer, uniform_buffer, uniform_buffer2;
static unsigned barriers, invalidations;

/* The shaders there are: what uam made, and of what */
#define MAX_TEXTS 16
static struct { const void *dksh; size_t size; const char *path; } texts[MAX_TEXTS];
static unsigned text_count;
static GLuint programs[MAX_TEXTS + 1][MAX_TEXTS + 1];

static void fault_gl(const char *when)
{
   GLenum e = glGetError();
   CHECK(e == GL_NO_ERROR, "(the test's own OpenGL: error %x at %s)", e, when);
}

/* --- device and memory --- */

DkDevice dkDeviceCreate(DkDeviceMaker const *maker)
{
   static const int attribs[] =
   {
      OSMESA_FORMAT, OSMESA_RGBA, OSMESA_PROFILE, OSMESA_COMPAT_PROFILE,
      OSMESA_CONTEXT_MAJOR_VERSION, 4, OSMESA_CONTEXT_MINOR_VERSION, 5, 0
   };
   static unsigned char window[16 * 16 * 4];
   /* (one context for every device there is, one after another: what draws
    * for them stays) */
   static OSMesaContext ctx;
   bool first = !ctx;
   if (first)
      ctx = OSMesaCreateContextAttribs(attribs, NULL);
   if (!ctx || !OSMesaMakeCurrent(ctx, window, GL_UNSIGNED_BYTE, 16, 16))
   {
      fprintf(stderr, "deko3d: no OpenGL 4.5 off screen (libOSMesa)\n");
      return NULL;
   }
   CHECK(!(maker->flags & (DkDeviceFlags_OriginLowerLeft | DkDeviceFlags_YAxisPointsDown | DkDeviceFlags_DepthMinusOneToOne)), "a device this stand-in has not");
   if (first)
   {
#define X(type, name) \
   gl_##name = (type)OSMesaGetProcAddress("gl" #name); \
   if (!gl_##name) { fprintf(stderr, "deko3d: no gl" #name "\n"); return NULL; }
   GL_BY_NAME(X)
#undef X
   gl_ClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   glPixelStorei(GL_PACK_ALIGNMENT, 1);
   glGenFramebuffers(1, &framebuffer);
   glGenBuffers(1, &uniform_buffer);
   glGenBuffers(1, &uniform_buffer2);
   }
   the_device.flags = maker->flags;
   device_live = true;
   return &the_device;
}

static DkMemBlock block_at(DkGpuAddr addr, uint64_t size)
{
   DkMemBlock b;
   for (b = blocks; b; b = b->next)
      if (addr >= b->gpu && addr + size <= b->gpu + b->size)
         return b;
   return NULL;
}

/* What the GPU reads at @addr; marks the block as used by @serial */
static void *gpu_read(DkGpuAddr addr, uint64_t size, uint64_t serial, const char *what)
{
   DkMemBlock b = block_at(addr, size);
   if (!b)
   {
      fault("%s: %lu bytes at %lx are no memory of the GPU's", what, (unsigned long)size, (unsigned long)addr);
      return NULL;
   }
   if (serial > b->last_use)
      b->last_use = serial;
   if (serial && b->soon)
      return b->soon + (addr - b->gpu);
   return (b->seen ? b->seen : b->cpu) + (addr - b->gpu);
}

DkResult dkMemBlockFlushCpuCache(DkMemBlock obj, uint32_t offset, uint32_t size)
{
   CHECK(obj->seen, "a flush of memory the CPU does not cache");
   CHECK(offset + size <= obj->size, "a flush past the end of its memory");
   if (obj->seen && offset + size <= obj->size)
      memcpy(obj->seen + offset, obj->cpu + offset, size);
   return DkResult_Success;
}

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *maker)
{
   DkMemBlock b = (DkMemBlock)calloc(1, sizeof(*b));
   uint32_t cpu = maker->flags & DkMemBlockFlags_CpuAccessMask;
   uint32_t gpu = maker->flags & DkMemBlockFlags_GpuAccessMask;
   CHECK(maker->device == &the_device && device_live, "memory of no device");
   CHECK(maker->size && !(maker->size % DK_MEMBLOCK_ALIGNMENT), "memory of %u bytes", maker->size);
   /* (deko3d ends the process where it can't allocate) */
   CHECK(maker->storage, "no storage for %u bytes", maker->size);
   CHECK(!((uintptr_t)maker->storage % DK_MEMBLOCK_ALIGNMENT), "memory at %p", maker->storage);
   CHECK(gpu, "memory the GPU has no access to");
   CHECK(!(maker->flags & DkMemBlockFlags_Code) || cpu, "code memory the CPU has no access to");
   b->size = maker->size;
   b->flags = maker->flags;
   b->cpu = (unsigned char *)maker->storage;
   if (!b->cpu)
   {
      b->owned = true;
      b->cpu = (unsigned char *)aligned_alloc(DK_MEMBLOCK_ALIGNMENT, maker->size);
   }
   if (cpu == DkMemBlockFlags_CpuCached)
      b->seen = (unsigned char *)calloc(1, maker->size);
   b->gpu = next_gpu;
   next_gpu += maker->size + 0x100000;
   b->next = blocks;
   blocks = b;
   model_blocks++;
   model_blocks_live++;
   return b;
}

static void image_forget(unsigned id)
{
   CHECK(images[id].last_use <= serial_run, "the memory of an image goes with the GPU yet to use it");
   CHECK(!images[id].read, "the memory of an image goes with the frontend reading it");
   CHECK(!images[id].held, "the memory of the picture goes with the frontend to show it again");
   if (images[id].texture)
      glDeleteTextures(1, &images[id].texture);
   memset(&images[id], 0, sizeof(images[id]));
}

void dkMemBlockDestroy(DkMemBlock obj)
{
   DkMemBlock *b;
   unsigned i;
   CHECK(obj->last_use <= serial_run, "memory of %u bytes goes with the GPU yet to read it", obj->size);
   for (i = 1; i < image_top; i++)
      if (images[i].live && images[i].image.block == obj)
         image_forget(i);
   for (b = &blocks; *b && *b != obj; b = &(*b)->next) ;
   if (!*b)
   {
      fault("memory freed twice");
      return;
   }
   *b = obj->next;
   if (obj->owned)
      free(obj->cpu);
   free(obj->seen);
   free(obj->soon);
   free(obj);
   model_blocks_live--;
}

void *dkMemBlockGetCpuAddr(DkMemBlock obj)
{
   CHECK(obj->flags & DkMemBlockFlags_CpuAccessMask, "the address for the CPU of memory it has no access to");
   return obj->cpu;
}
DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock obj) { return obj->gpu; }
uint32_t dkMemBlockGetSize(DkMemBlock obj) { return obj->size; }

void dkDeviceDestroy(DkDevice obj)
{
   CHECK(obj == &the_device && device_live, "no such device");
   CHECK(!queue_live, "the device goes before its queue");
   CHECK(!model_blocks_live, "the device goes before %u of its memory blocks", model_blocks_live);
   device_live = false;
}

/* --- images --- */

void dkImageLayoutInitialize(DkImageLayout *obj, DkImageLayoutMaker const *maker)
{
   layout_t l;
   unsigned i, w = maker->dimensions[0], h = maker->dimensions[1];
   memset(&l, 0, sizeof(l));
   CHECK(maker->format == DkImageFormat_RGBA8_Unorm || maker->format == DkImageFormat_Z24S8, "a format this stand-in has not");
   CHECK(maker->type == DkImageType_2D && w && h && maker->mipLevels, "an image of nothing");
   CHECK(!(maker->flags & DkImageFlags_PitchLinear), "a kind of image this stand-in has not");
   CHECK(maker->format != DkImageFormat_Z24S8 || !(maker->flags & DkImageFlags_Usage2DEngine), "a depth image for the 2D engine");
   l.magic = MAGIC_IMAGE;
   l.flags = maker->flags;
   l.format = maker->format;
   l.width = w;
   l.height = h;
   l.levels = maker->mipLevels;
   l.align = (maker->flags & DkImageFlags_HwCompression) ? 0x10000 : 512;
   for (i = 0; i < l.levels; i++)
   {
      l.size += (w * h * 4 + 511) & ~511u;
      w = w > 1 ? w / 2 : 1;
      h = h > 1 ? h / 2 : 1;
   }
   l.size = (l.size + l.align - 1) & ~(l.align - 1);
   memset(obj, 0, sizeof(*obj));
   memcpy(obj, &l, sizeof(l));
}
uint64_t dkImageLayoutGetSize(DkImageLayout const *obj) { return ((const layout_t *)obj)->size; }
uint32_t dkImageLayoutGetAlignment(DkImageLayout const *obj) { return ((const layout_t *)obj)->align; }

static image_t image_of(const DkImage *obj)
{
   image_t im;
   memcpy(&im, obj, sizeof(im));
   return im;
}

/* The image @im is in the GPU's table, or 0: its memory went, or became
 * another's */
static unsigned image_id(const image_t *im, const char *what)
{
   if (im->l.magic == MAGIC_IMAGE && im->id && im->id < image_top && images[im->id].live
         && !memcmp(&images[im->id].image, im, sizeof(*im)))
      return im->id;
   fault("%s: an image whose memory is no longer its own", what);
   return 0;
}

void dkImageInitialize(DkImage *obj, DkImageLayout const *layout, DkMemBlock mem, uint32_t offset)
{
   image_t im;
   unsigned i, id = 0;
   memset(&im, 0, sizeof(im));
   memcpy(&im.l, layout, sizeof(im.l));
   CHECK(im.l.magic == MAGIC_IMAGE, "an image of no layout");
   CHECK(!(offset % im.l.align), "an image at %u, not at a multiple of %u", offset, im.l.align);
   CHECK(mem->flags & DkMemBlockFlags_Image, "an image in memory not made for them");
   CHECK(offset + im.l.size <= mem->size, "an image past the end of its memory");
   for (i = 1; i < image_top; i++)
   {
      if (images[i].live && images[i].image.block == mem && offset < images[i].image.offset + images[i].image.l.size
            && images[i].image.offset < offset + im.l.size)
         image_forget(i);
      if (!images[i].live && !id)
         id = i;
   }
   if (!id)
      id = image_top++;
   if (id >= MAX_IMAGES)
   {
      fprintf(stderr, "deko3d: more images than the test has room for\n");
      exit(2);
   }
   im.block = mem;
   im.offset = offset;
   im.id = id;
   images[id].live = true;
   images[id].image = im;
   gl_CreateTextures(GL_TEXTURE_2D, 1, &images[id].texture);
   gl_TextureStorage2D(images[id].texture, (GLsizei)im.l.levels, im.l.format == DkImageFormat_Z24S8
         ? GL_DEPTH24_STENCIL8 : GL_RGBA8, (GLsizei)im.l.width, (GLsizei)im.l.height);
   fault_gl("an image");
   memset(obj, 0, sizeof(*obj));
   memcpy(obj, &im, sizeof(im));
}

DkGpuAddr dkImageGetGpuAddr(DkImage const *obj)
{
   image_t im = image_of(obj);
   return im.block->gpu + im.offset;
}

static void descriptor_write(void *obj, const void *data, size_t size, size_t whole)
{
   DkMemBlock b;
   for (b = blocks; b; b = b->next)
      if ((unsigned char *)obj >= b->cpu && (unsigned char *)obj + whole <= b->cpu + b->size)
         break;
   /* (or elsewhere, to be pushed to where the GPU has it) */
   CHECK(!b || !((uintptr_t)obj % DK_IMAGE_DESCRIPTOR_ALIGNMENT), "a descriptor at %p", obj);
   memset(obj, 0, whole);
   memcpy(obj, data, size);
}

/* The submission that uses each descriptor last, by where it lies */
static struct { DkGpuAddr addr; uint64_t serial; } descriptor_use[16384];
#define DESCRIPTOR_USE(a) descriptor_use[((a) / sizeof(DkImageDescriptor)) % 16384]

void dkImageDescriptorInitialize(DkImageDescriptor *obj, DkImageView const *view, bool load_store, bool decay)
{
   descriptor_t d;
   DkMemBlock b;
   image_t im = image_of(view->pImage);
   (void)load_store; (void)decay;
   for (b = blocks; b; b = b->next)
      if ((unsigned char *)obj >= b->cpu && (unsigned char *)obj < b->cpu + b->size)
      {
         DkGpuAddr at = b->gpu + (DkGpuAddr)((unsigned char *)obj - b->cpu);
         CHECK(DESCRIPTOR_USE(at).addr != at || DESCRIPTOR_USE(at).serial <= serial_run,
               "a descriptor written with the GPU yet to read it");
      }
   {
      unsigned i;
      for (i = 0; i < 4; i++)
         d.swizzle[i] = (uint8_t)view->swizzle[i];
   }
   d.magic = MAGIC_IMAGE;
   d.image = image_id(&im, "a descriptor");
   descriptor_write(obj, &d, sizeof(d), sizeof(*obj));
}

void dkSamplerDescriptorInitialize(DkSamplerDescriptor *obj, DkSampler const *s)
{
   sampler_t d;
   memset(&d, 0, sizeof(d));
   d.magic = MAGIC_SAMPLER;
   d.min = (uint8_t)s->minFilter;
   d.mag = (uint8_t)s->magFilter;
   d.mip = (uint8_t)s->mipFilter;
   d.wrap[0] = (uint8_t)s->wrapMode[0];
   d.wrap[1] = (uint8_t)s->wrapMode[1];
   CHECK(s->lodClampMin == 0.0f && s->lodClampMax >= 15.0f && s->lodBias == 0.0f && s->maxAnisotropy == 1.0f
         && !s->compareEnable, "a sampler this stand-in has not");
   descriptor_write(obj, &d, sizeof(d), sizeof(*obj));
}

/* --- shaders --- */

void model_shader(const void *dksh, size_t size, const char *path)
{
   texts[text_count].dksh = dksh;
   texts[text_count].size = size;
   texts[text_count++].path = path;
}

void dkShaderInitialize(DkShader *obj, DkShaderMaker const *maker)
{
   shader_t s;
   /* (all of the DKSH is in the code memory when there is no control section
    * by itself: its code is at an offset of its own then) */
   const uint32_t *h = (const uint32_t *)(maker->control ? maker->control : maker->codeMem->cpu + maker->codeOffset);
   uint32_t code = maker->codeOffset + (maker->control ? 0 : h[2]), i;
   memset(obj, 0, sizeof(*obj));
   CHECK(maker->codeMem->flags & DkMemBlockFlags_Code, "a shader in memory not made for code");
   CHECK(!(maker->codeOffset % DK_SHADER_CODE_ALIGNMENT), "a shader at %u", maker->codeOffset);
   if (!h || h[0] != 0x48534b44 || h[5] != 1 || h[2] % DK_SHADER_CODE_ALIGNMENT || h[3] % DK_SHADER_CODE_ALIGNMENT)
   {
      fault("no DKSH shader");
      return;
   }
   CHECK(code + h[3] + DK_SHADER_CODE_UNUSABLE_SIZE <= maker->codeMem->size,
         "a shader in the end of its memory, which none may use");
   s.magic = h[0];
   s.stage = h[h[4] / 4] == 0 ? DkStage_Vertex : DkStage_Fragment;
   for (i = 0; i < text_count; i++)
      if (h[2] + h[3] <= texts[i].size && !memcmp(h, texts[i].dksh, h[2] + h[3]))
         break;
   CHECK(i < text_count, "a shader the test does not know");
   s.text = i;
   memcpy(obj, &s, sizeof(s));
}
bool dkShaderIsValid(DkShader const *obj) { return ((const shader_t *)obj)->magic == 0x48534b44; }

static GLuint program_of(uint32_t vertex, uint32_t fragment)
{
   GLuint p = programs[vertex][fragment];
   GLint ok = 0;
   char log[2048] = "";
   int i;
   if (p)
      return p;
   p = programs[vertex][fragment] = glCreateProgram();
   for (i = 0; i < 2; i++)
   {
      static char text[16384];
      const GLchar *source = text;
      GLuint shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
      const char *path = texts[(i ? fragment : vertex) - 1].path;
      FILE *f = fopen(path, "rb");
      size_t n = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
      char *version;
      if (f)
         fclose(f);
      text[n] = 0;
      CHECK(n, "no %s", path);
      /* (Mesa's compatibility profile, for its alpha test, is 4.5) */
      if ((version = strstr(text, "#version 460")))
         version[10] = '5';
      glShaderSource(shader, 1, &source, NULL);
      glCompileShader(shader);
      glGetShaderInfoLog(shader, sizeof(log), NULL, log);
      if (log[0])
         fprintf(stderr, "deko3d: %s: %s\n", path, log);
      glAttachShader(p, shader);
      glDeleteShader(shader);
   }
   glLinkProgram(p);
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   CHECK(ok, "the shaders' GLSL does not link");
   return p;
}

/* --- command buffers --- */

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *maker)
{
   DkCmdBuf c = (DkCmdBuf)calloc(1, sizeof(*c));
   c->more = maker->cbAddMem;
   c->user = maker->userData;
   return c;
}

static void list_free(list_t *l)
{
   if (l)
      free(l->ops);
   free(l);
}

void dkCmdBufDestroy(DkCmdBuf obj)
{
   list_free(obj->list);
   free(obj);
}

void dkCmdBufAddMemory(DkCmdBuf obj, DkMemBlock mem, uint32_t offset, uint32_t size)
{
   CHECK((mem->flags & DkMemBlockFlags_CpuAccessMask) == DkMemBlockFlags_CpuUncached, "command memory the CPU caches");
   CHECK(!(offset % DK_CMDMEM_ALIGNMENT) && size && !(size % DK_CMDMEM_ALIGNMENT) && offset + size <= mem->size,
         "command memory of %u bytes at %u", size, offset);
   obj->block = mem;
   obj->start = obj->at = offset;
   obj->end = offset + size;
   if (obj->list && obj->list->piece_count < MAX_PIECES)
   {
      piece_t *p = &obj->list->pieces[obj->list->piece_count++];
      p->block = mem;
      p->from = p->to = offset;
      obj->list->entries++;
   }
}

void dkCmdBufClear(DkCmdBuf obj)
{
   list_free(obj->list);
   obj->list = NULL;
   obj->at = obj->start;
}

/* A command of at most @words words of command memory */
static op_t *record(DkCmdBuf c, op_type type, unsigned words)
{
   list_t *l = c->list, *q;
   op_t *op;
   unsigned i;
   if (!l)
   {
      l = c->list = (list_t *)calloc(1, sizeof(*l));
      l->pieces[0].block = c->block;
      l->pieces[0].from = l->pieces[0].to = c->at;
      l->piece_count = l->entries = 1;
   }
   if (c->at + words * 4 >= c->end)
   {
      fault("a command finds no room in the command memory: the real one ends the process");
      exit(3);
   }
   for (q = queued; q; q = q->next)
      for (i = 0; i < q->piece_count; i++)
         if (q->pieces[i].block == c->block && c->at < q->pieces[i].to && c->at + words * 4 > q->pieces[i].from)
            fault("commands recorded over some the GPU has yet to run");
   c->at += words * 4;
   l->pieces[l->piece_count - 1].to = c->at;
   if (l->count == l->room)
   {
      l->room = l->room ? l->room * 2 : 256;
      l->ops = (op_t *)realloc(l->ops, l->room * sizeof(op_t));
   }
   op = &l->ops[l->count++];
   memset(op, 0, sizeof(*op));
   op->type = type;
   return op;
}

DkCmdList dkCmdBufFinishList(DkCmdBuf obj)
{
   list_t *l = obj->list;
   obj->list = NULL;
   /* (entries of 16 bytes, in pieces of 1 KB less their own 16 and the
    * 24 of a jump) */
   CHECK(!l || l->entries * 16 + 16 <= 1024 - 40, "a list in %u pieces: the real one loses the memory of what is past 1 KB", l->entries);
   return (DkCmdList)l;
}

void dkCmdBufBindRenderTargets(DkCmdBuf obj, DkImageView const *const colors[], uint32_t count, DkImageView const *depth)
{
   op_t *op = record(obj, OP_TARGETS, 2 + 9 + 7 + 26 + 4);
   CHECK(count == 1 && depth, "targets this stand-in has not");
   op->u.targets.color = image_of(colors[0]->pImage);
   op->u.targets.depth = image_of(depth->pImage);
   op->u.targets.has_depth = true;
   CHECK((op->u.targets.color.l.flags & DkImageFlags_UsageRender) && (op->u.targets.depth.l.flags & DkImageFlags_UsageRender),
         "a target not made to be one");
   CHECK(op->u.targets.color.l.format == DkImageFormat_RGBA8_Unorm && op->u.targets.depth.l.format == DkImageFormat_Z24S8,
         "a target of the other kind");
}

void dkCmdBufSetViewports(DkCmdBuf obj, uint32_t first, DkViewport const v[], uint32_t count)
{
   CHECK(first == 0 && count == 1, "viewports this stand-in has not");
   record(obj, OP_VIEWPORT, 12)->u.viewport = v[0];
}
void dkCmdBufSetScissors(DkCmdBuf obj, uint32_t first, DkScissor const s[], uint32_t count)
{
   CHECK(first == 0 && count == 1, "scissors this stand-in has not");
   CHECK(s[0].x + s[0].width <= 0xffff && s[0].y + s[0].height <= 0xffff && s[0].x <= 0xffff && s[0].y <= 0xffff,
         "a scissor of %ux%u at %u, %u", s[0].width, s[0].height, s[0].x, s[0].y);
   record(obj, OP_SCISSOR, 3)->u.scissor = s[0];
}
void dkCmdBufClearColor(DkCmdBuf obj, uint32_t target, uint32_t mask, const void *data)
{
   op_t *op = record(obj, OP_CLEAR_COLOR, 12);
   CHECK(target == 0, "a target this stand-in has not");
   op->u.color.mask = mask;
   memcpy(op->u.color.value, data, sizeof(op->u.color.value));
}
void dkCmdBufClearDepthStencil(DkCmdBuf obj, bool clear, float value, uint8_t mask, uint8_t stencil)
{
   op_t *op = record(obj, OP_CLEAR_DEPTH, 13);
   op->u.depth.depth = clear;
   op->u.depth.value = value;
   op->u.depth.mask = mask;
   op->u.depth.stencil = stencil;
}
void dkCmdBufBindShaders(DkCmdBuf obj, uint32_t mask, DkShader const *const shaders[], uint32_t count)
{
   op_t *op = record(obj, OP_SHADERS, 12 + 21 + 4);
   uint32_t i;
   /* (what the mask has and the list has not is off) */
   if (mask == DkStageFlag_GraphicsMask)
      op->u.shaders[0] = op->u.shaders[1] = ~0u;
   for (i = 0; i < count; i++)
   {
      const shader_t *sh = (const shader_t *)shaders[i];
      unsigned stage = sh->stage == DkStage_Vertex ? 0 : 1;
      CHECK(dkShaderIsValid(shaders[i]) && (mask & (1u << sh->stage)), "a shader that is none, or of a stage not in the mask");
      op->u.shaders[stage] = sh->text + 1;
   }
}
void dkCmdBufBindVtxAttribState(DkCmdBuf obj, DkVtxAttribState const a[], uint32_t count)
{
   op_t *op = record(obj, OP_ATTRIBS, 33);
   CHECK(count <= 8, "more attributes than the test has room for");
   memcpy(op->u.attribs.a, a, count * sizeof(*a));
   op->u.attribs.n = count;
}
void dkCmdBufBindVtxBufferState(DkCmdBuf obj, DkVtxBufferState const b[], uint32_t count)
{
   op_t *op = record(obj, OP_STRIDE, 3 + 16);
   uint32_t i;
   CHECK(count <= MAX_BUFFERS, "vertex buffers this stand-in has not");
   for (i = 0; i < count; i++)
   {
      CHECK(!b[i].divisor && b[i].stride < 4096, "a vertex buffer this stand-in has not");
      op->u.strides[i] = b[i].stride;
   }
}
static op_t *record_range(DkCmdBuf obj, op_type type, unsigned words, DkGpuAddr addr, uint32_t size)
{
   op_t *op = record(obj, type, words);
   op->u.range.addr = addr;
   op->u.range.size = size;
   return op;
}
void dkCmdBufBindVtxBuffers(DkCmdBuf obj, uint32_t first, DkBufExtents const b[], uint32_t count)
{
   op_t *op = record(obj, OP_VERTICES, 5 * count);
   CHECK(first == 0 && count == MAX_BUFFERS, "vertex buffers this stand-in has not");
   memcpy(op->u.buffers, b, sizeof(op->u.buffers));
}
void dkCmdBufBindIdxBuffer(DkCmdBuf obj, DkIdxFormat format, DkGpuAddr addr)
{
   CHECK(format == DkIdxFormat_Uint32 && !(addr % 4), "indices this stand-in has not");
   record_range(obj, OP_INDICES, 4, addr, 0);
}
void dkCmdBufBindUniformBuffers(DkCmdBuf obj, DkStage stage, uint32_t first, DkBufExtents const b[], uint32_t count)
{
   op_t *op;
   CHECK(count == 1 && first < 2, "uniforms this stand-in has not");
   CHECK(stage == DkStage_Vertex, "uniforms this stand-in has not");
   CHECK(!(b[0].addr % DK_UNIFORM_BUF_ALIGNMENT) && b[0].size && b[0].size <= DK_UNIFORM_BUF_MAX_SIZE, "uniforms at %lx",
         (unsigned long)b[0].addr);
   op = record_range(obj, first ? OP_UNIFORM2 : OP_UNIFORM, 5, b[0].addr, b[0].size);
   op->u.range.id = first & 1;
   op->u.range.stage = stage;
}
void dkCmdBufBindImageDescriptorSet(DkCmdBuf obj, DkGpuAddr addr, uint32_t count)
{
   CHECK(!(addr % DK_IMAGE_DESCRIPTOR_ALIGNMENT) && count, "image descriptors at %lx", (unsigned long)addr);
   record_range(obj, OP_IMAGES, 8, addr, count);
}
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf obj, DkGpuAddr addr, uint32_t count)
{
   CHECK(!(addr % DK_SAMPLER_DESCRIPTOR_ALIGNMENT) && count, "sampler descriptors at %lx", (unsigned long)addr);
   record_range(obj, OP_SAMPLERS, 8, addr, count);
}
void dkCmdBufBindTextures(DkCmdBuf obj, DkStage stage, uint32_t first, DkResHandle const h[], uint32_t count)
{
   op_t *op = record(obj, OP_TEXTURE, 4);
   CHECK(stage == DkStage_Fragment && first < TEXTURES && count == 1, "textures this stand-in has not");
   op->u.texture.handle = h[0];
   op->u.texture.id = first % TEXTURES;
}
void dkCmdBufBindRasterizerState(DkCmdBuf obj, DkRasterizerState const *s) { record(obj, OP_RASTER, 15)->u.raster = *s; }
void dkCmdBufBindColorState(DkCmdBuf obj, DkColorState const *s) { record(obj, OP_COLOR, 5)->u.color_state = *s; }
void dkCmdBufBindColorWriteState(DkCmdBuf obj, DkColorWriteState const *s) { record(obj, OP_WRITES, 2)->u.writes = s->masks; }
void dkCmdBufBindBlendStates(DkCmdBuf obj, uint32_t first, DkBlendState const s[], uint32_t count)
{
   CHECK(first == 0 && count == 1, "blending this stand-in has not");
   record(obj, OP_BLEND, 7)->u.blend = s[0];
}
void dkCmdBufBindDepthStencilState(DkCmdBuf obj, DkDepthStencilState const *s) { record(obj, OP_DEPTH, 3)->u.ds = *s; }
void dkCmdBufSetStencil(DkCmdBuf obj, DkFace face, uint8_t mask, uint8_t ref, uint8_t func)
{
   op_t *op = record(obj, OP_STENCIL, 6);
   CHECK(face == DkFace_FrontAndBack, "a stencil this stand-in has not");
   op->u.stencil.mask = mask;
   op->u.stencil.ref = ref;
   op->u.stencil.func = func;
}
void dkCmdBufPushConstants(DkCmdBuf obj, DkGpuAddr addr, uint32_t whole, uint32_t offset, uint32_t size, const void *data)
{
   op_t *op = record(obj, OP_PUSH, 7 + size / 4);
   CHECK(!(addr % DK_UNIFORM_BUF_ALIGNMENT) && !(whole % DK_UNIFORM_BUF_ALIGNMENT) && whole <= DK_UNIFORM_BUF_MAX_SIZE,
         "constants for %u bytes at %lx", whole, (unsigned long)addr);
   CHECK(!(offset % 4) && !(size % 4) && offset + size <= whole && size <= sizeof(op->u.push.data), "%u bytes of constants at %u", size, offset);
   op->u.push.constants = true;
   op->u.push.addr = addr + offset;
   op->u.push.size = size;
   memcpy(op->u.push.data, data, size);
}
void dkCmdBufPushData(DkCmdBuf obj, DkGpuAddr addr, const void *data, uint32_t size)
{
   op_t *op = record(obj, OP_PUSH, 7 + size / 4);
   CHECK(!(size % 4) && size <= sizeof(op->u.push.data), "%u bytes of data pushed", size);
   op->u.push.constants = false;
   op->u.push.addr = addr;
   op->u.push.size = size;
   memcpy(op->u.push.data, data, size);
}
void dkCmdBufBindMultisampleState(DkCmdBuf obj, DkMultisampleState const *state)
{
   (void)state;
   record(obj, OP_BARRIER, 10)->u.barrier.mode = DkBarrier_None;
}
void dkCmdBufSetAlphaRef(DkCmdBuf obj, float ref) { record(obj, OP_ALPHA_REF, 2)->u.alpha_ref = ref; }
void dkCmdBufSetDepthBias(DkCmdBuf obj, float factor, float clamp, float slope)
{
   op_t *op = record(obj, OP_BIAS, 6);
   CHECK(!clamp, "a depth bias this stand-in has not");
   op->u.bias[0] = factor;
   op->u.bias[1] = slope;
}
/* (a level of a chain from the one before it: what is made of it here is of
 * whole levels only) */
void dkCmdBufBlitImage(DkCmdBuf obj, DkImageView const *from, DkImageRect const *fr, DkImageView const *to, DkImageRect const *tr,
      uint32_t flags, uint32_t factor)
{
   op_t *op = record(obj, OP_BLIT, 40);
   image_t im = image_of(from->pImage), it = image_of(to->pImage);
   uint32_t w = im.l.width >> from->mipLevelOffset, h = im.l.height >> from->mipLevelOffset;
   uint32_t x = im.l.width >> to->mipLevelOffset, y = im.l.height >> to->mipLevelOffset;
   (void)factor;
   CHECK(im.id == it.id && to->mipLevelOffset == from->mipLevelOffset + 1 && to->mipLevelOffset < im.l.levels
         && flags == DkBlitFlag_FilterLinear, "a blit this stand-in has not");
   CHECK(im.l.flags & DkImageFlags_Usage2DEngine, "a blit of an image not made for the 2D engine");
   CHECK(!fr->x && !fr->y && !tr->x && !tr->y && fr->width == (w ? w : 1) && fr->height == (h ? h : 1)
         && tr->width == (x ? x : 1) && tr->height == (y ? y : 1), "a blit of a part of a level");
   op->u.blit.image = im;
   op->u.blit.from = from->mipLevelOffset;
   op->u.blit.to = to->mipLevelOffset;
}
void dkCmdBufCopyBufferToImage(DkCmdBuf obj, DkCopyBuf const *src, DkImageView const *view, DkImageRect const *r, uint32_t flags)
{
   op_t *op = record(obj, OP_COPY, 28);
   image_t im = image_of(view->pImage);
   uint32_t w = im.l.width >> view->mipLevelOffset, h = im.l.height >> view->mipLevelOffset;
   w = w ? w : 1;
   h = h ? h : 1;
   CHECK(!flags && !src->rowLength && !src->imageHeight, "a copy this stand-in has not");
   CHECK(view->mipLevelOffset < im.l.levels, "a copy into a level there is not");
   CHECK(r->width && r->height && r->depth == 1 && !r->z && r->x + r->width <= w && r->y + r->height <= h,
         "a copy of %ux%u at %u, %u of an image of %ux%u", r->width, r->height, r->x, r->y, w, h);
   op->u.copy.from = src->addr;
   op->u.copy.to = im;
   op->u.copy.level = view->mipLevelOffset;
   op->u.copy.x = r->x;
   op->u.copy.y = r->y;
   op->u.copy.w = r->width;
   op->u.copy.h = r->height;
   model_copies++;
}
void dkCmdBufBarrier(DkCmdBuf obj, DkBarrier mode, uint32_t flags)
{
   op_t *op = record(obj, OP_BARRIER, 12);
   op->u.barrier.mode = mode;
   op->u.barrier.flags = flags;
   if (mode == DkBarrier_Full)
      obj->list->entries += 2;
}
void dkCmdBufDrawIndexed(DkCmdBuf obj, DkPrimitive prim, uint32_t count, uint32_t instances, uint32_t first, int32_t base, uint32_t instance)
{
   op_t *op = record(obj, OP_DRAW, 8);
   CHECK((prim == DkPrimitive_Triangles || prim == DkPrimitive_Lines) && instances == 1 && !base && !instance, "a draw this stand-in has not");
   op->u.draw.lines = prim == DkPrimitive_Lines;
   op->u.draw.count = count;
   op->u.draw.first = first;
}

/* --- the queue --- */

static uint32_t sum(uint32_t s, const void *data, size_t size)
{
   const uint32_t *w = (const uint32_t *)data;
   size_t i;
   for (i = 0; i < size / 4; i++)
      s = (s ^ w[i]) * 16777619u;
   return s;
}

static uint32_t attribute_size(const DkVtxAttribState *a)
{
   return a->size == DkVtxAttribSize_4x32 ? 16 : a->size == DkVtxAttribSize_3x32 ? 12 : a->size == DkVtxAttribSize_2x32 || a->size == DkVtxAttribSize_4x16 ? 8 : 4;
}

/* The vertices @op draws, lowest to highest, and a sum of them and of its
 * indices: what they are when they are submitted they are to be when they
 * are drawn */
static uint32_t draw_sum(const bound_t *b, const op_t *op, uint64_t serial, const uint32_t **indices)
{
   const uint32_t *idx = (const uint32_t *)gpu_read(b->indices.u.range.addr + (DkGpuAddr)op->u.draw.first * 4,
         (uint64_t)op->u.draw.count * 4, serial, "indices");
   uint32_t low = ~0u, high = 0, i, total;
   if (indices)
      *indices = idx;
   if (!idx || !op->u.draw.count)
      return 0;
   for (i = 0; i < op->u.draw.count; i++)
   {
      if (idx[i] < low) low = idx[i];
      if (idx[i] > high) high = idx[i];
   }
   total = sum(2166136261u, idx, op->u.draw.count * 4);
   for (i = 0; i < b->attribs.u.attribs.n; i++)
   {
      const DkVtxAttribState *a = &b->attribs.u.attribs.a[i];
      const DkBufExtents *e = &b->vertices.u.buffers[a->bufferId % MAX_BUFFERS];
      uint32_t stride = b->strides[a->bufferId % MAX_BUFFERS], size = attribute_size(a);
      const unsigned char *v;
      uint32_t at;
      CHECK((uint64_t)high * stride + a->offset + size <= e->size, "a vertex past the end of the buffer");
      v = (const unsigned char *)gpu_read(e->addr + (DkGpuAddr)low * stride + a->offset, (uint64_t)(high - low) * stride + size, serial, "vertices");
      for (at = 0; v && at <= high - low; at++)
      {
         total = sum(total, v + (size_t)at * stride, size);
         if (!stride)
            break;
      }
   }
   return total;
}

/* What @op leaves bound; false when it is something to do instead */
static bool bind(bound_t *b, const op_t *op)
{
   switch (op->type)
   {
#define BIND(type, field, flag) case type: b->field = *op; b->flag = true; return true;
      BIND(OP_TARGETS, targets, has_targets)
      BIND(OP_VIEWPORT, viewport, has_viewport)
      BIND(OP_SCISSOR, scissor, has_scissor)
      BIND(OP_ATTRIBS, attribs, has_attribs)
      BIND(OP_VERTICES, vertices, has_vertices)
      BIND(OP_INDICES, indices, has_indices)
      BIND(OP_IMAGES, images, has_images)
      BIND(OP_SAMPLERS, samplers, has_samplers)
      BIND(OP_ALPHA_REF, alpha_ref, has_alpha_ref)
      BIND(OP_BIAS, bias, has_bias)
      BIND(OP_UNIFORM, uniforms, has_uniforms)
      BIND(OP_UNIFORM2, uniforms2, has_uniforms2)
      BIND(OP_RASTER, raster, has_raster)
      BIND(OP_COLOR, color, has_color)
      BIND(OP_WRITES, writes, has_writes)
      BIND(OP_BLEND, blend, has_blend)
      BIND(OP_DEPTH, ds, has_ds)
      BIND(OP_STENCIL, stencil, has_stencil)
#undef BIND
      case OP_SHADERS:
      {
         int i;
         for (i = 0; i < 2; i++)
            if (op->u.shaders[i])
               b->shaders[i] = op->u.shaders[i];
         return true;
      }
      case OP_TEXTURE: b->textures[op->u.texture.id] = *op; b->has_texture[op->u.texture.id] = true; return true;
      case OP_STRIDE: memcpy(b->strides, op->u.strides, sizeof(b->strides)); b->has_strides = true; return true;
      default: break;
   }
   return false;
}

/* The fragment shader that draws a texture with its lightmap */
static bool two_textures(const bound_t *b)
{
   return strstr(texts[b->shaders[1] - 1].path, "lightmapped") != NULL;
}

static bool bound_all(const bound_t *b)
{
   return b->has_targets && b->has_viewport && b->has_scissor && b->shaders[0] && b->shaders[1] && b->shaders[0] != ~0u
      && b->shaders[1] != ~0u && b->has_attribs && b->has_strides && b->has_vertices && b->has_indices && b->has_images
      && b->has_samplers && b->has_texture[0] && (b->has_texture[1] || !two_textures(b)) && b->has_raster && b->has_color && b->has_writes
      && (b->has_blend || !(b->color.u.color_state.blendEnableMask & 1)) && b->has_ds && !b->ds.u.ds.stencilTestEnable
      && b->has_uniforms && (b->has_alpha_ref || b->color.u.color_state.alphaCompareOp == DkCompareOp_Always)
      && (b->has_bias || !b->raster.u.raster.depthBiasEnableMask);
}

/* The image and sampler a draw samples with */
static bool texture_of(const bound_t *b, unsigned unit, uint64_t serial, descriptor_t *d, sampler_t *s)
{
   uint32_t image = b->textures[unit].u.texture.handle & 0xfffff, sampler = b->textures[unit].u.texture.handle >> 20;
   DkGpuAddr at = b->images.u.range.addr + image * sizeof(DkImageDescriptor);
   const void *p, *q;
   if (image >= b->images.u.range.size || sampler >= b->samplers.u.range.size)
   {
      fault("descriptor %u with sampler %u: past the end of a set", image, sampler);
      return false;
   }
   p = gpu_read(at, sizeof(DkImageDescriptor), serial, "a descriptor");
   q = gpu_read(b->samplers.u.range.addr + sampler * sizeof(DkSamplerDescriptor), sizeof(DkSamplerDescriptor), serial, "a sampler");
   if (!p || !q)
      return false;
   memcpy(d, p, sizeof(*d));
   memcpy(s, q, sizeof(*s));
   if (serial)
   {
      DESCRIPTOR_USE(at).addr = at;
      DESCRIPTOR_USE(at).serial = serial;
   }
   if (d->magic != MAGIC_IMAGE || !d->image || !images[d->image].live || s->magic != MAGIC_SAMPLER)
   {
      fault("a draw with a descriptor of nothing");
      return false;
   }
   return true;
}

DkQueue dkQueueCreate(DkQueueMaker const *maker)
{
   CHECK(maker->device == &the_device && device_live && !queue_live, "a queue this stand-in has not");
   CHECK(maker->flags & DkQueueFlags_Graphics, "a queue that does not draw");
   queue_live = true;
   memset(&submitted, 0, sizeof(submitted));
   memset(&running, 0, sizeof(running));
   return &the_queue;
}
bool dkQueueIsInErrorState(DkQueue obj) { (void)obj; return false; }

void dkQueueSubmitCommands(DkQueue obj, DkCmdList cmds)
{
   list_t *l = (list_t *)cmds;
   uint64_t serial = serial_signalled + 1;
   unsigned i;
   CHECK(obj == &the_queue && queue_live, "no such queue");
   if (!l)
      return;
   l->serial = serial;
   for (i = 0; i < l->piece_count; i++)
      if (serial > l->pieces[i].block->last_use)
         l->pieces[i].block->last_use = serial;
   for (i = 0; i < l->count; i++)
   {
      op_t *op = &l->ops[i];
      descriptor_t d;
      sampler_t s;
      unsigned id;
      if (op->type == OP_TARGETS)
      {
         if ((id = image_id(&op->u.targets.color, "a target")) != 0)
         {
            CHECK(!images[id].read, "a picture drawn into with the frontend reading it");
            images[id].last_use = serial;
         }
         if ((id = image_id(&op->u.targets.depth, "a target")) != 0)
            images[id].last_use = serial;
      }
      if (bind(&submitted, op))
         continue;
      if (op->type == OP_COPY)
      {
         const void *from = gpu_read(op->u.copy.from, (uint64_t)op->u.copy.w * op->u.copy.h * 4, serial, "a copy");
         if (from)
            op->u.copy.sum = sum(0, from, (size_t)op->u.copy.w * op->u.copy.h * 4);
         if ((id = image_id(&op->u.copy.to, "a copy")) != 0)
            images[id].last_use = serial;
      }
      else if (op->type == OP_BLIT)
      {
         if ((id = image_id(&op->u.blit.image, "a blit")) != 0)
            images[id].last_use = serial;
      }
      else if (op->type == OP_PUSH)
      {
         DkMemBlock block = block_at(op->u.push.addr, op->u.push.size);
         if (block && !block->soon && !op->u.push.constants)
         {
            block->soon = (unsigned char *)malloc(block->size);
            memcpy(block->soon, block->cpu, block->size);
         }
         if (block && block->soon)
            memcpy(gpu_read(op->u.push.addr, op->u.push.size, serial, "what is pushed"), op->u.push.data, op->u.push.size);
         else
            gpu_read(op->u.push.addr, op->u.push.size, serial, "what is pushed");
      }
      else if (op->type == OP_DRAW)
      {
         if (!bound_all(&submitted))
         {
            fault("a draw with something not bound");
            continue;
         }
         gpu_read(submitted.uniforms.u.range.addr, submitted.uniforms.u.range.size, serial, "uniforms");
         op->u.draw.sum = draw_sum(&submitted, op, serial, NULL);
         for (id = 0; id < (two_textures(&submitted) ? 2u : 1u); id++)
            if (texture_of(&submitted, id, serial, &d, &s))
               images[d.image].last_use = serial;
      }
   }
   l->next = NULL;
   *queued_end = l;
   queued_end = &l->next;
}

void dkQueueSignalFence(DkQueue obj, DkFence *fence, bool flush)
{
   fence_t f;
   (void)obj; (void)flush;
   memset(&f, 0, sizeof(f));
   f.magic = MAGIC_FENCE;
   f.serial = ++serial_signalled;
   memset(fence, 0, sizeof(*fence));
   memcpy(fence, &f, sizeof(f));
}
void dkQueueFlush(DkQueue obj) { (void)obj; serial_flushed = serial_signalled; }

bool model_fence_flushed(const DkFence *fence)
{
   const fence_t *f = (const fence_t *)fence;
   return f->magic == MAGIC_FENCE && f->serial <= serial_flushed;
}

DkResult dkFenceWait(DkFence *obj, int64_t timeout)
{
   const fence_t *f = (const fence_t *)obj;
   if (f->magic != MAGIC_FENCE || f->serial <= serial_run)
      return DkResult_Success;
   if (!timeout)
      return DkResult_Timeout;
   model_waits++;
   if (f->serial > serial_flushed)
   {
      fault("a wait for commands the queue was not flushed of: it never ends");
      return DkResult_Fail;
   }
   model_run((unsigned)(serial_flushed - f->serial));
   return DkResult_Success;
}

void dkQueueWaitIdle(DkQueue obj)
{
   DkFence f;
   dkQueueSignalFence(obj, &f, true);
   dkQueueFlush(obj);
   model_run(0);
}

void dkQueueDestroy(DkQueue obj)
{
   dkQueueWaitIdle(obj);
   queue_live = false;
}

/* --- the GPU --- */

static GLenum gl_blend(DkBlendFactor f)
{
   switch (f)
   {
      case DkBlendFactor_Zero:        return GL_ZERO;
      case DkBlendFactor_One:         return GL_ONE;
      case DkBlendFactor_SrcColor:    return GL_SRC_COLOR;
      case DkBlendFactor_SrcAlpha:    return GL_SRC_ALPHA;
      case DkBlendFactor_InvSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
      case DkBlendFactor_InvSrcColor: return GL_ONE_MINUS_SRC_COLOR;
      case DkBlendFactor_DstColor:    return GL_DST_COLOR;
      case DkBlendFactor_InvDstColor: return GL_ONE_MINUS_DST_COLOR;
      case DkBlendFactor_DstAlpha:    return GL_DST_ALPHA;
      case DkBlendFactor_InvDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
      case DkBlendFactor_SrcAlphaSaturate: return GL_SRC_ALPHA_SATURATE;
      default: break;
   }
   fault("a blend factor this stand-in has not");
   return GL_ONE;
}
/* (deko3d's comparisons are Direct3D's, 1 to 8, in OpenGL's order) */
static GLenum gl_compare(DkCompareOp op) { return GL_NEVER + (GLenum)op - DkCompareOp_Never; }
static void target_bind(const bound_t *b)
{
   const image_t *c = &b->targets.u.targets.color, *d = &b->targets.u.targets.depth;
   glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
   gl_NamedFramebufferTexture(framebuffer, GL_COLOR_ATTACHMENT0, images[c->id].texture, 0);
   gl_NamedFramebufferTexture(framebuffer, GL_DEPTH_STENCIL_ATTACHMENT, images[d->id].texture, 0);
   glEnable(GL_SCISSOR_TEST);
   glScissor((GLint)b->scissor.u.scissor.x, (GLint)b->scissor.u.scissor.y, (GLsizei)b->scissor.u.scissor.width,
         (GLsizei)b->scissor.u.scissor.height);
}

static void run_draw(const bound_t *b, const op_t *op)
{
   const DkDepthStencilState *ds = &b->ds.u.ds;
   const DkBlendState *blend = &b->blend.u.blend;
   const DkViewport *vp = &b->viewport.u.viewport;
   static GLuint samplers[TEXTURES];
   const uint32_t *indices;
   descriptor_t d;
   sampler_t s;
   unsigned i;
   const void *u;
   if (!bound_all(b))
      return;
   CHECK(draw_sum(b, op, 0, &indices) == op->u.draw.sum, "vertices or indices written over with the GPU yet to draw them");
   target_bind(b);
   glUseProgram(program_of(b->shaders[0], b->shaders[1]));
   glViewport((GLint)vp->x, (GLint)vp->y, (GLsizei)vp->width, (GLsizei)vp->height);
   glViewportIndexedf(0, vp->x, vp->y, vp->width, vp->height);
   glDepthRange(vp->near, vp->far);
   u = gpu_read(b->uniforms.u.range.addr, b->uniforms.u.range.size, 0, "uniforms");
   glBindBufferBase(GL_UNIFORM_BUFFER, 0, uniform_buffer);
   glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)b->uniforms.u.range.size, u, GL_STREAM_DRAW);
   /* (only what bones move reads the second) */
   if (b->has_uniforms2 && strstr(texts[b->shaders[0] - 1].path, "bones"))
   {
      u = gpu_read(b->uniforms2.u.range.addr, b->uniforms2.u.range.size, 0, "uniforms");
      glBindBufferBase(GL_UNIFORM_BUFFER, 1, uniform_buffer2);
      glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)b->uniforms2.u.range.size, u, GL_STREAM_DRAW);
   }
   for (i = 0; i < (two_textures(b) ? 2u : 1u); i++)
   {
      static const GLint swizzles[6] = { GL_ZERO, GL_ONE, GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA };
      GLint swizzle[4];
      GLenum linear, wrap;
      unsigned k;
      if (!texture_of(b, i, 0, &d, &s))
         return;
      CHECK(images[d.image].copied != invalidations + 1, "a texture sampled with no barrier after the copy into it");
      images[d.image].drawn = barriers + 1;
      for (k = 0; k < 4; k++)
         swizzle[k] = swizzles[d.swizzle[k] % 6];
      gl_TextureParameteriv(images[d.image].texture, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
      gl_BindTextureUnit(i, images[d.image].texture);
      if (!samplers[i])
         gl_CreateSamplers(1, &samplers[i]);
      linear = s.min == DkFilter_Linear;
      CHECK(s.wrap[0] == s.wrap[1] && (s.wrap[0] == DkWrapMode_Repeat || s.wrap[0] == DkWrapMode_ClampToEdge), "a sampler this stand-in has not");
      wrap = s.wrap[0] == DkWrapMode_Repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
      glSamplerParameteri(samplers[i], GL_TEXTURE_WRAP_S, (GLint)wrap);
      glSamplerParameteri(samplers[i], GL_TEXTURE_WRAP_T, (GLint)wrap);
      glSamplerParameteri(samplers[i], GL_TEXTURE_MIN_FILTER, s.mip == DkMipFilter_None ? (linear ? GL_LINEAR : GL_NEAREST)
            : s.mip == DkMipFilter_Nearest ? (linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST)
            : (linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR));
      glSamplerParameteri(samplers[i], GL_TEXTURE_MAG_FILTER, s.mag == DkFilter_Linear ? GL_LINEAR : GL_NEAREST);
      glBindSampler(i, samplers[i]);
   }
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
   for (i = 0; i < b->attribs.u.attribs.n; i++)
   {
      const DkVtxAttribState *a = &b->attribs.u.attribs.a[i];
      const DkBufExtents *e = &b->vertices.u.buffers[a->bufferId % MAX_BUFFERS];
      const unsigned char *base = (const unsigned char *)gpu_read(e->addr, e->size, 0, "vertices");
      const uint32_t stride = b->strides[a->bufferId % MAX_BUFFERS];
      GLint n = a->size == DkVtxAttribSize_3x32 ? 3 : a->size == DkVtxAttribSize_2x32 ? 2 : 4;
      CHECK(!a->isFixed && !a->isBgra && a->bufferId < MAX_BUFFERS && (a->size == DkVtxAttribSize_4x8) == (a->type == DkVtxAttribType_Unorm || a->type == DkVtxAttribType_Uint)
            && (a->size == DkVtxAttribSize_4x16) == (a->type == DkVtxAttribType_Snorm)
            && (a->type == DkVtxAttribType_Unorm || a->type == DkVtxAttribType_Uint || a->type == DkVtxAttribType_Snorm
               || a->type == DkVtxAttribType_Float),
            "an attribute this stand-in has not");
      if (!stride)
      {
         /* (the one value for every vertex, which OpenGL has no stride for) */
         glDisableVertexAttribArray(i);
         CHECK(a->type == DkVtxAttribType_Unorm, "an attribute this stand-in has not");
         glVertexAttrib4Nubv(i, base + a->offset);
         continue;
      }
      glEnableVertexAttribArray(i);
      if (a->type == DkVtxAttribType_Uint)
      {
         glVertexAttribIPointer(i, n, GL_UNSIGNED_BYTE, (GLsizei)stride, base + a->offset);
         continue;
      }
      glVertexAttribPointer(i, n, a->type == DkVtxAttribType_Float ? GL_FLOAT : a->type == DkVtxAttribType_Snorm ? GL_SHORT
            : GL_UNSIGNED_BYTE, a->type != DkVtxAttribType_Float, (GLsizei)stride, base + a->offset);
   }
   for (; i < 8; i++)
      glDisableVertexAttribArray(i);
   if (b->raster.u.raster.cullMode == DkFace_None)
      glDisable(GL_CULL_FACE);
   else
   {
      glEnable(GL_CULL_FACE);
      glCullFace(b->raster.u.raster.cullMode == DkFace_Front ? GL_FRONT : b->raster.u.raster.cullMode == DkFace_Back
            ? GL_BACK : GL_FRONT_AND_BACK);
   }
   glFrontFace(b->raster.u.raster.frontFace == DkFrontFace_CCW ? GL_CCW : GL_CW);
   if (b->color.u.color_state.blendEnableMask & 1)
      glEnable(GL_BLEND);
   else
      glDisable(GL_BLEND);
   CHECK((!b->has_blend || (blend->colorBlendOp == DkBlendOp_Add && blend->alphaBlendOp == DkBlendOp_Add))
         && b->color.u.color_state.logicOp == DkLogicOp_Copy,
         "blending this stand-in has not");
   if (b->has_blend)
      glBlendFuncSeparate(gl_blend(blend->srcColorBlendFactor), gl_blend(blend->dstColorBlendFactor),
            gl_blend(blend->srcAlphaBlendFactor), gl_blend(blend->dstAlphaBlendFactor));
   if (b->color.u.color_state.alphaCompareOp == DkCompareOp_Always)
      glDisable(GL_ALPHA_TEST);
   else
   {
      glEnable(GL_ALPHA_TEST);
      glAlphaFunc(gl_compare((DkCompareOp)b->color.u.color_state.alphaCompareOp), b->alpha_ref.u.alpha_ref);
   }
   if (b->raster.u.raster.depthBiasEnableMask & DkPolygonFlag_Fill)
   {
      glEnable(GL_POLYGON_OFFSET_FILL);
      glPolygonOffset(b->bias.u.bias[1], b->bias.u.bias[0]);
   }
   else
      glDisable(GL_POLYGON_OFFSET_FILL);
   glColorMask(b->writes.u.writes & 1, (b->writes.u.writes >> 1) & 1, (b->writes.u.writes >> 2) & 1, (b->writes.u.writes >> 3) & 1);
   if (ds->depthTestEnable)
      glEnable(GL_DEPTH_TEST);
   else
      glDisable(GL_DEPTH_TEST);
   glDepthMask(ds->depthWriteEnable);
   glDepthFunc(gl_compare(ds->depthCompareOp));
   glDisable(GL_STENCIL_TEST);
   glDrawElements(op->u.draw.lines ? GL_LINES : GL_TRIANGLES, (GLsizei)op->u.draw.count, GL_UNSIGNED_INT, indices);
   fault_gl("a draw");
   model_draws++;
}

static void run_op(bound_t *b, const op_t *op)
{
   unsigned id;
   if (bind(b, op))
      return;
   switch (op->type)
   {
      case OP_CLEAR_COLOR:
         if (!b->has_targets || !b->has_scissor)
            break;
         target_bind(b);
         glColorMask(op->u.color.mask & 1, (op->u.color.mask >> 1) & 1, (op->u.color.mask >> 2) & 1, (op->u.color.mask >> 3) & 1);
         glClearColor(op->u.color.value[0], op->u.color.value[1], op->u.color.value[2], op->u.color.value[3]);
         glClear(GL_COLOR_BUFFER_BIT);
         break;
      case OP_CLEAR_DEPTH:
         if (!b->has_targets || !b->has_scissor)
            break;
         target_bind(b);
         glDepthMask(GL_TRUE);
         glStencilMask(op->u.depth.mask);
         glClearDepth(op->u.depth.value);
         glClearStencil(op->u.depth.stencil);
         glClear((op->u.depth.depth ? GL_DEPTH_BUFFER_BIT : 0) | (op->u.depth.mask ? GL_STENCIL_BUFFER_BIT : 0));
         break;
      case OP_PUSH:
      {
         void *to = gpu_read(op->u.push.addr, op->u.push.size, 0, "constants");
         if (to)
            memcpy(to, op->u.push.data, op->u.push.size);
         break;
      }
      case OP_BARRIER:
         if (op->u.barrier.mode >= DkBarrier_Primitives)
         {
            barriers++;
            if (op->u.barrier.flags & DkInvalidateFlags_Image)
               invalidations++;
         }
         break;
      case OP_COPY:
      {
         const void *from = gpu_read(op->u.copy.from, (uint64_t)op->u.copy.w * op->u.copy.h * 4, 0, "a copy");
         id = image_id(&op->u.copy.to, "a copy");
         if (!from || !id)
            break;
         CHECK(sum(0, from, (size_t)op->u.copy.w * op->u.copy.h * 4) == op->u.copy.sum, "texels written over with the GPU yet to copy them");
         CHECK(images[id].drawn != barriers + 1, "a texture copied into with no barrier after the draws with it");
         images[id].copied = invalidations + 1;
         glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
         gl_TextureSubImage2D(images[id].texture, (GLint)op->u.copy.level, (GLint)op->u.copy.x, (GLint)op->u.copy.y,
               (GLsizei)op->u.copy.w, (GLsizei)op->u.copy.h, GL_RGBA, GL_UNSIGNED_BYTE, from);
         fault_gl("a copy");
         break;
      }
      case OP_BLIT:
      {
         static GLuint fb[2];
         const image_t *im = &op->u.blit.image;
         GLint w = (GLint)(im->l.width >> op->u.blit.from), h = (GLint)(im->l.height >> op->u.blit.from);
         GLint x = (GLint)(im->l.width >> op->u.blit.to), y = (GLint)(im->l.height >> op->u.blit.to);
         if (!(id = image_id(im, "a blit")))
            break;
         CHECK(images[id].copied != invalidations + 1, "a level read with no barrier after it was written");
         CHECK(images[id].drawn != barriers + 1, "a texture written with no barrier after the draws with it");
         images[id].copied = invalidations + 1;
         if (!fb[0])
            gl_CreateFramebuffers(2, fb);
         gl_NamedFramebufferTexture(fb[0], GL_COLOR_ATTACHMENT0, images[id].texture, (GLint)op->u.blit.from);
         gl_NamedFramebufferTexture(fb[1], GL_COLOR_ATTACHMENT0, images[id].texture, (GLint)op->u.blit.to);
         glDisable(GL_SCISSOR_TEST);
         glColorMask(1, 1, 1, 1);
         gl_BlitNamedFramebuffer(fb[0], fb[1], 0, 0, w ? w : 1, h ? h : 1, 0, 0, x ? x : 1, y ? y : 1, GL_COLOR_BUFFER_BIT, GL_LINEAR);
         fault_gl("a blit");
         break;
      }
      case OP_DRAW:
         run_draw(b, op);
         break;
      default:
         break;
   }
}

void model_run(unsigned behind)
{
   uint64_t to = serial_flushed > behind ? serial_flushed - behind : 0;
   while (queued && queued->serial <= to)
   {
      list_t *l = queued;
      unsigned i;
      for (i = 0; i < l->count; i++)
         run_op(&running, &l->ops[i]);
      queued = l->next;
      if (!queued)
         queued_end = &queued;
      list_free(l);
   }
   if (to > serial_run)
      serial_run = to;
}

void model_run_to(const DkFence *fence)
{
   const fence_t *f = (const fence_t *)fence;
   if (f->magic == MAGIC_FENCE && f->serial > serial_run && f->serial <= serial_flushed)
      model_run((unsigned)(serial_flushed - f->serial));
}

/* --- the frontend's part --- */

void model_reads(const DkImage *image, bool on)
{
   image_t im = image_of(image);
   if (im.id && im.id < image_top && images[im.id].live)
      images[im.id].read = on;
}

void model_holds(const DkImage *image)
{
   unsigned i, id = 0;
   for (i = 1; i < image_top; i++)
      images[i].held = false;
   if (image)
   {
      image_t im = image_of(image);
      id = image_id(&im, "the picture");
      CHECK(im.l.flags & DkImageFlags_Usage2DEngine, "a picture not made for the 2D engine, which the frontend copies it with");
      images[id].held = id != 0;
   }
}

void model_read_back(const DkImage *image, void *rgba)
{
   image_t im = image_of(image);
   unsigned id = image_id(&im, "the picture");
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   if (id)
      gl_GetTextureImage(images[id].texture, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)(im.l.width * im.l.height * 4), rgba);
   fault_gl("the picture");
}
