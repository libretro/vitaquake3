/* Minimal headless libretro frontend for hardware-rendered cores.
 *
 * Creates the GL or GLES context the core asks for on EGL's surfaceless
 * platform (Mesa llvmpipe needs no display or GPU), renders into an FBO it
 * lends the core, and saves chosen frames as binary PPM.
 *
 *   retro_headless <core.so> <content> <frames> <out-prefix> [frame...]
 *
 * Saves <out-prefix><frame>.ppm for every listed frame (or only the last),
 * and fails if any of them is a single flat colour.
 *
 * HEADLESS_FRONTEND_CONTEXT refuses a shared context, as a frontend with one
 * GL context does: the core must hand over each frame with nothing enabled
 * or bound, and the harness then leaves state behind as a frontend's own
 * drawing would, which must not change the core's pictures.
 *
 * HEADLESS_VULKAN offers a Vulkan context instead, as RetroArch's Vulkan
 * driver does: the frontend's device (lavapipe will do), the libretro Vulkan
 * interface with HEADLESS_VULKAN sync indexes (2 if not a number), and the
 * Khronos validation layer, whose every error fails the run.
 * HEADLESS_PREFERRED=switch-off answers GET_PREFERRED_HW_RENDER and returns
 * false, as RetroArch does with driver switching off; =none does not
 * answer at all. Either way the core must still come up on Vulkan.
 * HEADLESS_CONTEXT_RESET=N then loses the device before frame N and gives
 * the core a new one, as a frontend reinitialising its video driver does; so
 * it does with OpenGL's context.
 *
 * HEADLESS_DEKO3D offers a deko3d context, as RetroArch does on the Switch
 * and Switch 2, over a stand-in for deko3d that draws the shaders' GLSL and
 * fails the run for what breaks a rule of deko3d's (tests/deko3d).
 * HEADLESS_CONTEXT_RESET works as with Vulkan.
 *
 * HEADLESS_METAL=N offers a Metal context with N sync indexes, as RetroArch
 * does on macOS, iOS and tvOS: over a stand-in for Metal and the Objective-C
 * runtime that runs the core's AIR and fails the run for what breaks a rule
 * of Metal's (tests/metal, built in with HAVE_MTLSIM), or on a Mac over Metal
 * itself (HAVE_METAL_FRONTEND alone). HEADLESS_CONTEXT_RESET works as with
 * Vulkan; tests/metal/frontend.c has more.
 *
 * HEADLESS_RESTART=N,M,... calls retro_reset before frames N, M, ...
 *
 * HEADLESS_VFS gives the core a VFS (v3: files, paths, directories) and
 * its content and directories as "vfs:" paths, which only that VFS can
 * open - as Android's saf:// URIs only RetroArch's can: a file, path or
 * directory the core reaches any other way fails the run.
 *
 * HEADLESS_EXPECT_SHUTDOWN: the core must ask the frontend to close the
 * content (RETRO_ENVIRONMENT_SHUTDOWN) - after a fatal error or the quit
 * command - and leave the process running; nothing else is required.
 *
 * HEADLESS_PAD plugs a gamepad into port 0 and plays a script on it (see
 * pad_parse); HEADLESS_PAD_BITMASKS lets the core read it as a bitmask.
 * HEADLESS_OPTIONS="key=value ..." sets core options.
 * HEADLESS_THEN="content:content ..." loads others after it, and
 * HEADLESS_THEN_APIS="api:api ..." has each on another API.
 * HEADLESS_SAVES=DIR is the save directory; it is the content's otherwise.
 * HEADLESS_UNSEEN=1 says that no frame is shown: for a run whose pictures
 * nobody looks at.
 * HEADLESS_MOUSE="F:dx,dy ..." plugs a keyboard and mouse into port 0 and
 * moves the mouse by dx,dy on frame F (each step for that frame alone).
 *
 * HEADLESS_AUDIO=FILE writes the sound that is heard to FILE, as interleaved
 * stereo 32-bit float, and fails the run if a sample is no number or past full
 * scale. The core may hand it over as float, unless HEADLESS_AUDIO_S16.
 *
 * Built for Windows (and run under Wine), it offers Direct3D instead:
 * HEADLESS_D3D9=N the libretro Direct3D 9 interface with N sync indexes;
 * HEADLESS_D3D11=N the libretro D3D11 interface, version 2 with N sync
 * indexes if the core asks for it (HEADLESS_D3D11_V1 offers only version
 * 1); HEADLESS_D3D12=N likewise D3D12's (HEADLESS_D3D12_V1), reading each
 * frame on its own queue after the core's fence. The harness checks that the core holds the context lock when it
 * hands a frame over and never across video_refresh, and after each frame
 * leaves state of its own on the context, as a frontend drawing on it
 * would. */

#define _GNU_SOURCE
#ifdef _WIN32
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <direct.h>
#define dlopen(path, flags) ((void *)LoadLibraryA(path))
#define dlsym(lib, sym)     ((void *)GetProcAddress((HMODULE)(lib), (sym)))
static const char *dlerror(void) { return "LoadLibrary failed"; }
#define mkdir(path, mode)   _mkdir(path)
#define S_ISDIR(m)          (((m) & _S_IFMT) == _S_IFDIR)
#else
#include <dlfcn.h>
#endif
#include <dirent.h>
#include <sys/stat.h>
#include <stdarg.h>
#include <stdio.h>
#ifdef __linux__
#include <unistd.h>
#endif
#include <stdlib.h>
#include <string.h>
/* no OpenGL context of the harness's own on Windows, nor on a Mac, where it
 * offers Metal (HEADLESS_METAL) */
#if defined(_WIN32) || defined(__APPLE__)
#define HEADLESS_NO_GL
#endif
#ifndef HEADLESS_NO_GL
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#include "libretro.h"
#define VK_NO_PROTOTYPES
#include <libretro_vulkan.h>
#ifdef HAVE_DEKO3D_MODEL
#include "deko3d/frontend.h"
#endif
#ifdef HAVE_METAL_FRONTEND
#include "metal/frontend.h"
#endif
#ifdef _WIN32
#include <initguid.h>
#include <libretro_d3d9.h>
#include <libretro_d3d11.h>
#include <libretro_d3d12.h>
#endif

#if !defined(HEADLESS_NO_GL) && !defined(EGL_PLATFORM_SURFACELESS_MESA)
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif

typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLenum;

#define GL_FRAMEBUFFER         0x8D40
#define GL_READ_FRAMEBUFFER    0x8CA8
#define GL_RENDERBUFFER        0x8D41
#define GL_COLOR_ATTACHMENT0   0x8CE0
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_RGBA8               0x8058
#define GL_DEPTH24_STENCIL8    0x88F0
#define GL_RGBA                0x1908
#define GL_UNSIGNED_BYTE       0x1401
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RENDERER            0x1F01
#define GL_VERSION             0x1F02
#define GL_SCISSOR_TEST        0x0C11
#define GL_DEPTH_TEST          0x0B71
#define GL_BLEND               0x0BE2
#define GL_CULL_FACE           0x0B44
#define GL_STENCIL_TEST        0x0B90
#define GL_CURRENT_PROGRAM     0x8B8D
#define GL_ARRAY_BUFFER        0x8892
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_NEVER               0x0200
#define GL_ZERO                0
#define GL_ONE                 1
#define GL_FRONT_AND_BACK      0x0408
#define GL_UNPACK_ALIGNMENT    0x0CF5
#define GL_UNPACK_ROW_LENGTH   0x0CF2
#define GL_TEXTURE_2D          0x0DE1
#define GL_TEXTURE3            0x84C3

static void (*p_glGenFramebuffers)(GLsizei, GLuint *);
static void (*p_glBindFramebuffer)(GLenum, GLuint);
static void (*p_glGenRenderbuffers)(GLsizei, GLuint *);
static void (*p_glBindRenderbuffer)(GLenum, GLuint);
static void (*p_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void (*p_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static GLenum (*p_glCheckFramebufferStatus)(GLenum);
static void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void *(*p_glFenceSync)(GLenum, unsigned);
static GLenum (*p_glClientWaitSync)(void *, unsigned, uint64_t);
static void (*p_glDeleteSync)(void *);
static void *gl_shown[2];	/* the last frames' fences */
static const unsigned char *(*p_glGetString)(GLenum);
static unsigned char (*p_glIsEnabled)(GLenum);
static void (*p_glGetIntegerv)(GLenum, GLint *);
static void (*p_glEnable)(GLenum);
static void (*p_glScissor)(GLint, GLint, GLsizei, GLsizei);
static void (*p_glDepthFunc)(GLenum);
static void (*p_glBlendFunc)(GLenum, GLenum);
static void (*p_glCullFace)(GLenum);
static void (*p_glColorMask)(unsigned char, unsigned char, unsigned char, unsigned char);
static void (*p_glPixelStorei)(GLenum, GLint);
static void (*p_glActiveTexture)(GLenum);
static void (*p_glGenTextures)(GLsizei, GLuint *);
static void (*p_glBindTexture)(GLenum, GLuint);
static void (*p_glGenBuffers)(GLsizei, GLuint *);
static void (*p_glBindBuffer)(GLenum, GLuint);
static void (*p_glGenVertexArrays)(GLsizei, GLuint *);
static void (*p_glBindVertexArray)(GLuint);

static struct retro_hw_render_callback hw;
static int have_hw;
static char sys_dir[1024];
static char vfs_sys_dir[1100];
static GLuint fbo;
static unsigned fb_w, fb_h;
static unsigned frame_no;
static int want[64], nwant;
static const char *out_prefix;
static int frames_seen, captures, blank;
static int frontend_ctx, state_bad;
static GLuint junk_tex, junk_buf, junk_vao;

/* HEADLESS_SAVESTATE=N:M saves before frame N, plays to M, loads, replays
 * N..M-1 and requires the same pictures. With HEADLESS_SAVESTATE_STALE the
 * load at M must be refused instead (the map changed in between). */
static unsigned ss_from, ss_to, ss_pass, ss_stale;
/* HEADLESS_RUNAHEAD=N:M runs each frame N..M-1 the way single-instance
 * run-ahead does: save, run a frame nobody sees, load, run it again. */
static unsigned ra_from, ra_to, ra_hidden, ra_state;
/* HEADLESS_STATES="save:N:file load:M:file ...": a slot, as a file, saved
 * before frame N and loaded before M, of this run or of another. "refuse" is a
 * load that must fail. */
static int ss_rewinding;	/* the frontend says that it goes back */
static size_t audio_batch_float_cb(const float *d, size_t n);
static uint32_t *ss_hash[2];

/* ---- Vulkan frontend ---- */
static int vk_mode;
static int dk_mode;
#ifndef HAVE_DEKO3D_MODEL
#define dk_context_make(sync) 1
#define dk_context_idle()
#define dk_context_gone()
#define dk_interface() NULL
#define dk_frame(w, h)
#define dk_read(w, h, px)
#define dk_errors() 0
#endif
static int mtl_mode;
#ifndef HAVE_METAL_FRONTEND
#define mtl_context_make(sync) 1
#define mtl_context_idle()
#define mtl_context_gone()
#define mtl_interface() NULL
#define mtl_frame(w, h, read) ((void)(read))
#define mtl_read(w, h, px)
#define mtl_errors() 0
#endif
static unsigned vk_slots = 2, vk_index;
static int vk_errors;
static PFN_vkGetInstanceProcAddr vk_gipa;
static VkInstance vk_inst;
static VkPhysicalDevice vk_gpu;
static VkDevice vk_dev;
static VkQueue vk_queue;
static uint32_t vk_family;
static VkCommandPool vk_pool;
static VkCommandBuffer vk_readcmd;
static VkFence vk_fence[8];
static int vk_fence_used[8];
static VkBuffer vk_readbuf;
static VkDeviceMemory vk_readmem;
static void *vk_readptr;
static const struct retro_vulkan_image *vk_image;
static VkCommandBuffer vk_core_cmds[8];
static uint32_t vk_num_core_cmds;
static struct retro_hw_render_interface_vulkan vk_iface;
static PFN_vkGetDeviceProcAddr vkp_GetDeviceProcAddr;
static PFN_vkWaitForFences vkp_WaitForFences;
static PFN_vkResetFences vkp_ResetFences;
static PFN_vkQueueSubmit vkp_QueueSubmit;
static PFN_vkBeginCommandBuffer vkp_BeginCommandBuffer;
static PFN_vkEndCommandBuffer vkp_EndCommandBuffer;
static PFN_vkResetCommandBuffer vkp_ResetCommandBuffer;
static PFN_vkCmdPipelineBarrier vkp_CmdPipelineBarrier;
static PFN_vkCmdCopyImageToBuffer vkp_CmdCopyImageToBuffer;
static PFN_vkQueueWaitIdle vkp_QueueWaitIdle;
static VkDebugUtilsMessengerEXT vk_messenger;

/* ---- VFS: "vfs:" paths, opened here and nowhere else ---- */
#define VFS_PREFIX "vfs:"
static int vfs_mode, vfs_misses;
static int shutdown_requested;

struct retro_vfs_file_handle { FILE *fp; char path[1024]; };
struct retro_vfs_dir_handle { DIR *dir; struct dirent *ent; char path[1024]; };

/* the real path, or NULL - and a miss - for a path not given as vfs: */
static const char *vfs_real(const char *path)
{
	/* an empty path is nothing, from anywhere: it just fails */
	if (path && !*path)
		return NULL;
	if (!path || strncmp(path, VFS_PREFIX, sizeof(VFS_PREFIX) - 1)) {
		if (vfs_misses++ < 8)
			fprintf(stderr, "VFS: a path not from the VFS: %s\n", path ? path : "(null)");
		return NULL;
	}
	return path + sizeof(VFS_PREFIX) - 1;
}

static const char *vfs_get_path(struct retro_vfs_file_handle *h) { return h->path; }
static struct retro_vfs_file_handle *vfs_open(const char *path, unsigned mode, unsigned hints)
{
	const char *real = vfs_real(path), *m;
	struct retro_vfs_file_handle *h;
	FILE *fp;
	(void)hints;
	if (!real)
		return NULL;
	if (mode == RETRO_VFS_FILE_ACCESS_READ)
		m = "rb";
	else if (mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
		m = (mode & RETRO_VFS_FILE_ACCESS_READ) ? "r+b" : "r+b";
	else if (mode == RETRO_VFS_FILE_ACCESS_WRITE)
		m = "wb";
	else
		m = "w+b";
	if (!(fp = fopen(real, m)))
		return NULL;
	h = calloc(1, sizeof(*h));
	h->fp = fp;
	snprintf(h->path, sizeof(h->path), "%s", path);
	return h;
}
static int vfs_close(struct retro_vfs_file_handle *h) { fclose(h->fp); free(h); return 0; }
static int64_t vfs_size(struct retro_vfs_file_handle *h)
{
	long at = ftell(h->fp), end;
	fseek(h->fp, 0, SEEK_END);
	end = ftell(h->fp);
	fseek(h->fp, at, SEEK_SET);
	return end;
}
static int64_t vfs_truncate(struct retro_vfs_file_handle *h, int64_t len) { (void)h; (void)len; return -1; }
static int64_t vfs_tell(struct retro_vfs_file_handle *h) { return ftell(h->fp); }
static int64_t vfs_seek(struct retro_vfs_file_handle *h, int64_t off, int whence)
{
	int w = whence == RETRO_VFS_SEEK_POSITION_CURRENT ? SEEK_CUR
		: whence == RETRO_VFS_SEEK_POSITION_END ? SEEK_END : SEEK_SET;
	return fseek(h->fp, (long)off, w) ? -1 : ftell(h->fp);
}
static int64_t vfs_read(struct retro_vfs_file_handle *h, void *s, uint64_t len) { return (int64_t)fread(s, 1, len, h->fp); }
static int64_t vfs_write(struct retro_vfs_file_handle *h, const void *s, uint64_t len) { return (int64_t)fwrite(s, 1, len, h->fp); }
static int vfs_flush(struct retro_vfs_file_handle *h) { return fflush(h->fp); }
static int vfs_remove(const char *path) { const char *r = vfs_real(path); return r ? remove(r) : -1; }
static int vfs_rename(const char *a, const char *b)
{
	const char *ra = vfs_real(a), *rb = vfs_real(b);
	return ra && rb ? rename(ra, rb) : -1;
}
static int vfs_stat(const char *path, int32_t *size)
{
	const char *r = vfs_real(path);
	struct stat st;
	if (!r || stat(r, &st))
		return 0;
	if (size)
		*size = (int32_t)st.st_size;
	return RETRO_VFS_STAT_IS_VALID | (S_ISDIR(st.st_mode) ? RETRO_VFS_STAT_IS_DIRECTORY : 0);
}
static int vfs_mkdir(const char *dir)
{
	const char *r = vfs_real(dir);
	struct stat st;
	if (!r)
		return -1;
	if (!stat(r, &st))
		return S_ISDIR(st.st_mode) ? -2 : -1;
	return mkdir(r, 0755) ? -1 : 0;
}
static struct retro_vfs_dir_handle *vfs_opendir(const char *dir, bool hidden)
{
	const char *r = vfs_real(dir);
	struct retro_vfs_dir_handle *h;
	DIR *d;
	(void)hidden;
	if (!r || !(d = opendir(r)))
		return NULL;
	h = calloc(1, sizeof(*h));
	h->dir = d;
	snprintf(h->path, sizeof(h->path), "%s", r);
	return h;
}
static bool vfs_readdir(struct retro_vfs_dir_handle *h) { return (h->ent = readdir(h->dir)) != NULL; }
static const char *vfs_dirent_get_name(struct retro_vfs_dir_handle *h) { return h->ent->d_name; }
static bool vfs_dirent_is_dir(struct retro_vfs_dir_handle *h)
{
	char p[2048];
	struct stat st;
	snprintf(p, sizeof(p), "%s/%s", h->path, h->ent->d_name);
	return !stat(p, &st) && S_ISDIR(st.st_mode);
}
static int vfs_closedir(struct retro_vfs_dir_handle *h) { closedir(h->dir); free(h); return 0; }

static struct retro_vfs_interface vfs_iface = {
	vfs_get_path, vfs_open, vfs_close, vfs_size, vfs_tell, vfs_seek, vfs_read, vfs_write,
	vfs_flush, vfs_remove, vfs_rename, vfs_truncate, vfs_stat, vfs_mkdir, vfs_opendir,
	vfs_readdir, vfs_dirent_get_name, vfs_dirent_is_dir, vfs_closedir
};

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN && !getenv("HEADLESS_VERBOSE"))
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

/* HEADLESS_UPSCALER=WxH: a temporal upscaler, as a frontend's, asking for
 * frames of WxH (the core's size as the output). It checks what each
 * frame hands over and, with a frame saved, saves its motion vectors and
 * depth beside it (NNN.mv: RG16F, NNN.depth: the depth format's texels,
 * 4 bytes each, rows top-down, at the render size). */
static unsigned ups_w, ups_h;
static int ups_asked, ups_errors;
static unsigned ups_inputs_seen;
static int ups_have_inputs;
static struct retro_hw_upscaler_inputs ups_inputs;
/* log2, without libm (the harness is built without it) */
static double ups_log2(double x)
{
	double e = 0, t, t2, sum = 0, term;
	int k;

	while (x >= 2.0) { x /= 2.0; e += 1.0; }
	while (x < 1.0) { x *= 2.0; e -= 1.0; }
	t = (x - 1.0) / (x + 1.0);
	t2 = t * t;
	term = t;
	for (k = 1; k < 40; k += 2) {
		sum += term / k;
		term *= t2;
	}
	return e + 2.0 * sum / 0.69314718055994530942;
}
static bool upsi_get_request(void *h, struct retro_hw_upscaler_request *r)
{
	(void)h;
	memset(r, 0, sizeof(*r));
	r->output_width      = fb_w;
	r->output_height     = fb_h;
	r->render_width      = ups_w;
	r->render_height     = ups_h;
	r->min_render_width  = 1;
	r->min_render_height = 1;
	r->max_render_width  = fb_w;
	r->max_render_height = fb_h;
	r->mip_bias          = (float)ups_log2((double)ups_w / fb_w) - 1.0f;
	return true;
}
static void upsi_set_inputs(void *h, const struct retro_hw_upscaler_inputs *in)
{
	(void)h;
	ups_have_inputs = 0;
	if (!in)
		return;
	if ((!in->motion_vectors.image || !in->depth.image ||
			in->motion_vectors.width != ups_w || in->motion_vectors.height != ups_h ||
			in->depth.width != ups_w || in->depth.height != ups_h ||
			in->jitter_x < -0.5f || in->jitter_x > 0.5f || in->jitter_y < -0.5f || in->jitter_y > 0.5f)
			&& ups_errors++ < 8)
		fprintf(stderr, "upscaler: frame %u hands over %ux%u vectors, %ux%u depth, jitter %g %g\n",
			frame_no, in->motion_vectors.width, in->motion_vectors.height,
			in->depth.width, in->depth.height, in->jitter_x, in->jitter_y);
	ups_inputs = *in;
	ups_have_inputs = 1;
	ups_inputs_seen++;
}
static struct retro_hw_render_upscaler_interface ups_iface = {
	RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION, NULL, upsi_get_request, upsi_set_inputs
};

static void vki_set_image(void *h, const struct retro_vulkan_image *image, uint32_t n,
		const VkSemaphore *sem, uint32_t family)
{
	(void)h; (void)n; (void)sem; (void)family;
	vk_image = image;
}
static uint32_t vki_get_sync_index(void *h) { (void)h; return vk_index; }
static uint32_t vki_get_sync_index_mask(void *h) { (void)h; return (1u << vk_slots) - 1; }
static void vki_set_command_buffers(void *h, uint32_t n, const VkCommandBuffer *cmds)
{
	(void)h;
	if (n > 8)
		n = 8;
	memcpy(vk_core_cmds, cmds, n * sizeof(*cmds));
	vk_num_core_cmds = n;
}
static void vki_wait_sync_index(void *h)
{
	(void)h;
	if (vk_fence_used[vk_index])
		vkp_WaitForFences(vk_dev, 1, &vk_fence[vk_index], VK_TRUE, UINT64_MAX);
}
static void vki_lock_queue(void *h) { (void)h; }
static void vki_unlock_queue(void *h) { (void)h; }
static void vki_set_signal_semaphore(void *h, VkSemaphore s) { (void)h; (void)s; }

static uintptr_t get_fb(void) { return fbo; }
#ifdef HEADLESS_NO_GL
static retro_proc_address_t get_proc(const char *sym) { (void)sym; return NULL; }
#else
static retro_proc_address_t get_proc(const char *sym) { return (retro_proc_address_t)eglGetProcAddress(sym); }
#endif

#ifdef _WIN32
/* ---- Direct3D 9: the libretro interface ---- */
static int d3d9_mode, d3d9_errors;
static unsigned d3d9_slots = 2, d3d9_index;
static int d3d9_locked, d3d9_used;
static HWND d3d9_window;
static IDirect3D9 *d3d9_obj;
static IDirect3DDevice9 *d3d9_dev;
static IDirect3DTexture9 *d3d9_frame;
static IDirect3DSurface9 *d3d9_readback;
static struct retro_hw_render_interface_d3d9 d3d9_iface;

static bool d3d9i_lock(void *h)
{
	int used = d3d9_used;
	(void)h;
	if (d3d9_locked++ == 0)
		d3d9_used = 0;
	return used != 0;
}
static void d3d9i_unlock(void *h)
{
	(void)h;
	if (d3d9_locked <= 0) {
		if (d3d9_errors++ < 8)
			fprintf(stderr, "D3D9: unlock_context without the lock\n");
		return;
	}
	d3d9_locked--;
}
static void d3d9i_set_texture(void *h, IDirect3DTexture9 *t)
{
	(void)h;
	if (t && !d3d9_locked && d3d9_errors++ < 8)
		fprintf(stderr, "D3D9: set_texture without the lock\n");
	d3d9_frame = t;
}
static unsigned d3d9i_get_sync_index(void *h) { (void)h; return d3d9_index; }
static unsigned d3d9i_get_sync_index_mask(void *h) { (void)h; return (1u << d3d9_slots) - 1; }
static void d3d9i_wait_sync_index(void *h)
{
	(void)h;
	if (d3d9_locked && d3d9_errors++ < 8)
		fprintf(stderr, "D3D9: wait_sync_index with the lock held\n");
}

static int make_d3d9_context(void)
{
	D3DPRESENT_PARAMETERS pp;
	HRESULT hr;

	if (!d3d9_window)
		d3d9_window = CreateWindowA("STATIC", "retro_headless", WS_POPUP, 0, 0, 64, 64,
			NULL, NULL, GetModuleHandleA(NULL), NULL);
	if (!d3d9_obj)
		d3d9_obj = Direct3DCreate9(D3D_SDK_VERSION);
	if (!d3d9_obj) {
		fprintf(stderr, "Direct3DCreate9 failed\n");
		return 1;
	}
	memset(&pp, 0, sizeof(pp));
	pp.Windowed = TRUE;
	pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
	pp.BackBufferFormat = D3DFMT_X8R8G8B8;
	pp.BackBufferWidth = 64;
	pp.BackBufferHeight = 64;
	pp.hDeviceWindow = d3d9_window;
	hr = IDirect3D9_CreateDevice(d3d9_obj, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, d3d9_window,
		D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED, &pp, &d3d9_dev);
	if (FAILED(hr))
		hr = IDirect3D9_CreateDevice(d3d9_obj, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, d3d9_window,
			D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED, &pp, &d3d9_dev);
	if (FAILED(hr)) {
		fprintf(stderr, "CreateDevice failed (0x%08lx)\n", (unsigned long)hr);
		return 1;
	}
	IDirect3DDevice9_CreateOffscreenPlainSurface(d3d9_dev, fb_w, fb_h, D3DFMT_A8R8G8B8,
		D3DPOOL_SYSTEMMEM, &d3d9_readback, NULL);

	memset(&d3d9_iface, 0, sizeof(d3d9_iface));
	d3d9_iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D9;
	d3d9_iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D9_VERSION;
	d3d9_iface.handle = &d3d9_iface;
	d3d9_iface.device = d3d9_dev;
	d3d9_iface.lock_context = d3d9i_lock;
	d3d9_iface.unlock_context = d3d9i_unlock;
	d3d9_iface.set_texture = d3d9i_set_texture;
	d3d9_iface.get_sync_index = d3d9i_get_sync_index;
	d3d9_iface.get_sync_index_mask = d3d9i_get_sync_index_mask;
	d3d9_iface.wait_sync_index = d3d9i_wait_sync_index;
	d3d9_used = 0;
	printf("context: Direct3D 9, %u sync indexes\n", d3d9_slots);
	return 0;
}

static void destroy_d3d9_context(void)
{
	if (!d3d9_dev)
		return;
	if (d3d9_readback)
		IDirect3DSurface9_Release(d3d9_readback);
	d3d9_readback = NULL;
	if (IDirect3DDevice9_Release(d3d9_dev) && d3d9_errors++ < 8)
		fprintf(stderr, "D3D9: the core kept something of the device's\n");
	d3d9_dev = NULL;
	d3d9_frame = NULL;
	d3d9_index = 0;
}

/* The frame the core handed over, from its texture's level 0 */
static void d3d9_read(unsigned w, unsigned h, unsigned char *px)
{
	IDirect3DSurface9 *level = NULL;
	D3DLOCKED_RECT lr;
	unsigned x, y;

	memset(px, 0, (size_t)w * h * 4);
	if (!d3d9_frame || !d3d9_readback)
		return;
	if (FAILED(IDirect3DTexture9_GetSurfaceLevel(d3d9_frame, 0, &level)))
		return;
	if (SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(d3d9_dev, level, d3d9_readback)) &&
		SUCCEEDED(IDirect3DSurface9_LockRect(d3d9_readback, &lr, NULL, D3DLOCK_READONLY))) {
		for (y = 0; y < h; y++) {
			const unsigned char *src = (const unsigned char *)lr.pBits + (size_t)y * lr.Pitch;
			unsigned char *dst = px + (size_t)y * w * 4;
			for (x = 0; x < w; x++) {	/* BGRA to RGBA */
				dst[x * 4 + 0] = src[x * 4 + 2];
				dst[x * 4 + 1] = src[x * 4 + 1];
				dst[x * 4 + 2] = src[x * 4 + 0];
				dst[x * 4 + 3] = 255;
			}
		}
		IDirect3DSurface9_UnlockRect(d3d9_readback);
	}
	IDirect3DSurface9_Release(level);
}

/* What a frontend's own drawing leaves on the device */
static void d3d9_leave_state(void)
{
	IDirect3DSurface9 *back = NULL;
	D3DVIEWPORT9 vp = { 0, 0, 3, 3, 0.0f, 0.5f };
	RECT r = { 0, 0, 1, 1 };

	if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(d3d9_dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
		IDirect3DDevice9_SetRenderTarget(d3d9_dev, 0, back);
		IDirect3DSurface9_Release(back);
	}
	IDirect3DDevice9_SetDepthStencilSurface(d3d9_dev, NULL);
	IDirect3DDevice9_Clear(d3d9_dev, 0, NULL, D3DCLEAR_TARGET, 0xffff0000, 1.0f, 0);
	IDirect3DDevice9_SetViewport(d3d9_dev, &vp);
	IDirect3DDevice9_SetScissorRect(d3d9_dev, &r);
	IDirect3DDevice9_SetRenderState(d3d9_dev, D3DRS_SCISSORTESTENABLE, TRUE);
	IDirect3DDevice9_SetRenderState(d3d9_dev, D3DRS_CULLMODE, D3DCULL_CW);
	IDirect3DDevice9_SetRenderState(d3d9_dev, D3DRS_ALPHABLENDENABLE, TRUE);
	IDirect3DDevice9_SetRenderState(d3d9_dev, D3DRS_ZENABLE, D3DZB_FALSE);
	IDirect3DDevice9_SetRenderState(d3d9_dev, D3DRS_COLORWRITEENABLE, 0);
	IDirect3DDevice9_SetVertexShader(d3d9_dev, NULL);
	IDirect3DDevice9_SetPixelShader(d3d9_dev, NULL);
	IDirect3DDevice9_SetTexture(d3d9_dev, 0, NULL);
	IDirect3DDevice9_SetSamplerState(d3d9_dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
	d3d9_used = 1;
}

/* ---- Direct3D 11: the libretro interface, versions 1 and 2 ---- */
static int d3d11_mode, d3d11_v1_only;
static unsigned d3d11_slots = 2, d3d11_index, d3d11_max_version = 1;
static int d3d11_locked, d3d11_used, d3d11_errors;
static ID3D11Device *d3d11_dev;
static ID3D11DeviceContext *d3d11_ctx;
static ID3D11Texture2D *d3d11_frame, *d3d11_staging;
static ID3D11Texture2D *d3d11_junk_tex;
static ID3D11RenderTargetView *d3d11_junk_rtv;
static ID3D11GeometryShader *d3d11_junk_gs;
static struct retro_hw_render_interface_d3d11 d3d11_iface;

static bool d3d11i_lock(void *h)
{
	int used = d3d11_used;
	(void)h;
	if (d3d11_locked++ == 0)
		d3d11_used = 0;
	return used != 0;
}
static void d3d11i_unlock(void *h)
{
	(void)h;
	if (d3d11_locked <= 0) {
		if (d3d11_errors++ < 8)
			fprintf(stderr, "D3D11: unlock_context without the lock\n");
		return;
	}
	d3d11_locked--;
}
static void d3d11i_set_texture(void *h, ID3D11Texture2D *t)
{
	(void)h;
	if (!d3d11_locked && d3d11_errors++ < 8)
		fprintf(stderr, "D3D11: set_texture without the lock\n");
	d3d11_frame = t;
}
static unsigned d3d11i_get_sync_index(void *h) { (void)h; return d3d11_index; }
static unsigned d3d11i_get_sync_index_mask(void *h) { (void)h; return (1u << d3d11_slots) - 1; }
static void d3d11i_wait_sync_index(void *h)
{
	(void)h;
	if (d3d11_locked && d3d11_errors++ < 8)
		fprintf(stderr, "D3D11: wait_sync_index with the lock held\n");
}

static int make_d3d11_context(void)
{
	static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
	D3D_FEATURE_LEVEL got;
	D3D11_TEXTURE2D_DESC desc;
	HRESULT hr;

	hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 1, D3D11_SDK_VERSION,
		&d3d11_dev, &got, &d3d11_ctx);
	if (FAILED(hr)) {
		fprintf(stderr, "D3D11CreateDevice failed (0x%08lx)\n", (unsigned long)hr);
		return 1;
	}
	memset(&desc, 0, sizeof(desc));
	desc.Width = fb_w;
	desc.Height = fb_h;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Device_CreateTexture2D(d3d11_dev, &desc, NULL, &d3d11_staging);
	/* what the frontend's own drawing leaves bound */
	desc.Width = desc.Height = 16;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.CPUAccessFlags = 0;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET;
	ID3D11Device_CreateTexture2D(d3d11_dev, &desc, NULL, &d3d11_junk_tex);
	ID3D11Device_CreateRenderTargetView(d3d11_dev, (ID3D11Resource *)d3d11_junk_tex, NULL, &d3d11_junk_rtv);

	memset(&d3d11_iface, 0, sizeof(d3d11_iface));
	d3d11_iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D11;
	d3d11_iface.interface_version = d3d11_v1_only || d3d11_max_version < 2 ? 1 : 2;
	d3d11_iface.handle = &d3d11_iface;
	d3d11_iface.device = d3d11_dev;
	d3d11_iface.context = d3d11_ctx;
	d3d11_iface.featureLevel = got;
	d3d11_iface.lock_context = d3d11i_lock;
	d3d11_iface.unlock_context = d3d11i_unlock;
	d3d11_iface.set_texture = d3d11i_set_texture;
	d3d11_iface.get_sync_index = d3d11i_get_sync_index;
	d3d11_iface.get_sync_index_mask = d3d11i_get_sync_index_mask;
	d3d11_iface.wait_sync_index = d3d11i_wait_sync_index;
	if (d3d11_iface.interface_version < 2)
		d3d11_slots = 1;
	printf("context: Direct3D 11, feature level %x, interface version %u, %u sync indexes\n",
		(unsigned)got, d3d11_iface.interface_version, d3d11_slots);
	return 0;
}

static void destroy_d3d11_context(void)
{
	if (!d3d11_dev)
		return;
	ID3D11DeviceContext_ClearState(d3d11_ctx);
	if (d3d11_junk_gs)
		ID3D11GeometryShader_Release(d3d11_junk_gs);
	d3d11_junk_gs = NULL;
	ID3D11RenderTargetView_Release(d3d11_junk_rtv);
	ID3D11Texture2D_Release(d3d11_junk_tex);
	ID3D11Texture2D_Release(d3d11_staging);
	ID3D11DeviceContext_Release(d3d11_ctx);
	if (ID3D11Device_Release(d3d11_dev) && d3d11_errors++ < 8)
		fprintf(stderr, "D3D11: the core kept something of the device's\n");
	d3d11_dev = NULL;
	d3d11_frame = NULL;
	d3d11_index = 0;
}

/* The frame: version 2's set_texture, or version 1's pixel shader slot 0 */
static ID3D11Resource *d3d11_frame_resource(void)
{
	ID3D11ShaderResourceView *srv = NULL;
	ID3D11Resource *res = NULL;

	if (d3d11_iface.interface_version >= 2)
		return (ID3D11Resource *)d3d11_frame;
	ID3D11DeviceContext_PSGetShaderResources(d3d11_ctx, 0, 1, &srv);
	if (!srv)
		return NULL;
	ID3D11ShaderResourceView_GetResource(srv, &res);
	ID3D11ShaderResourceView_Release(srv);
	ID3D11Resource_Release(res);	/* the core keeps it alive */
	return res;
}

static void d3d11_read(unsigned w, unsigned h, unsigned char *px)
{
	D3D11_MAPPED_SUBRESOURCE map;
	ID3D11Resource *frame = d3d11_frame_resource();
	unsigned y;

	memset(px, 0, (size_t)w * h * 4);
	if (!frame)
		return;
	ID3D11DeviceContext_CopyResource(d3d11_ctx, (ID3D11Resource *)d3d11_staging, frame);
	if (FAILED(ID3D11DeviceContext_Map(d3d11_ctx, (ID3D11Resource *)d3d11_staging, 0, D3D11_MAP_READ, 0, &map)))
		return;
	for (y = 0; y < h; y++)
		memcpy(px + (size_t)y * w * 4, (const unsigned char *)map.pData + (size_t)y * map.RowPitch, (size_t)w * 4);
	ID3D11DeviceContext_Unmap(d3d11_ctx, (ID3D11Resource *)d3d11_staging, 0);
}

/* A geometry shader that puts every triangle off screen, as a frontend
 * that draws its text with one leaves bound (RetroArch does): a core that
 * does not unbind it draws nothing. gs_4_0, built with D3DCompiler from
 *   struct v { float4 p : SV_Position; float4 c : COLOR; float2 t : TEXCOORD; };
 *   [maxvertexcount(3)] void main(triangle v i[3], inout TriangleStream<v> o)
 *   { v e = i[0]; e.p = float4(-2.0, -2.0, 0.0, 1.0); o.Append(e); } */
static const unsigned char d3d11_junk_gs_code[] = {
	0x44,0x58,0x42,0x43,0xc7,0x99,0xda,0x05,0xc8,0xa9,0x54,0x07,0x8c,0x51,0x7f,0xb7,
	0x10,0xcc,0xb2,0x0a,0x01,0x00,0x00,0x00,0xc4,0x02,0x00,0x00,0x05,0x00,0x00,0x00,
	0x34,0x00,0x00,0x00,0x8c,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x74,0x01,0x00,0x00,
	0x48,0x02,0x00,0x00,0x52,0x44,0x45,0x46,0x50,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x1c,0x00,0x00,0x00,0x00,0x04,0x53,0x47,
	0x00,0x81,0x00,0x00,0x1c,0x00,0x00,0x00,0x4d,0x69,0x63,0x72,0x6f,0x73,0x6f,0x66,
	0x74,0x20,0x28,0x52,0x29,0x20,0x48,0x4c,0x53,0x4c,0x20,0x53,0x68,0x61,0x64,0x65,
	0x72,0x20,0x43,0x6f,0x6d,0x70,0x69,0x6c,0x65,0x72,0x20,0x39,0x2e,0x32,0x39,0x2e,
	0x39,0x35,0x32,0x2e,0x33,0x31,0x31,0x31,0x00,0xab,0xab,0xab,0x49,0x53,0x47,0x4e,
	0x6c,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x50,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x0f,0x00,0x00,0x00,0x5c,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x03,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x0f,0x0f,0x00,0x00,0x62,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
	0x03,0x03,0x00,0x00,0x53,0x56,0x5f,0x50,0x6f,0x73,0x69,0x74,0x69,0x6f,0x6e,0x00,
	0x43,0x4f,0x4c,0x4f,0x52,0x00,0x54,0x45,0x58,0x43,0x4f,0x4f,0x52,0x44,0x00,0xab,
	0x4f,0x53,0x47,0x4e,0x6c,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x08,0x00,0x00,0x00,
	0x50,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x03,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x0f,0x00,0x00,0x00,0x5c,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x0f,0x00,0x00,0x00,
	0x62,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x00,
	0x02,0x00,0x00,0x00,0x03,0x0c,0x00,0x00,0x53,0x56,0x5f,0x50,0x6f,0x73,0x69,0x74,
	0x69,0x6f,0x6e,0x00,0x43,0x4f,0x4c,0x4f,0x52,0x00,0x54,0x45,0x58,0x43,0x4f,0x4f,
	0x52,0x44,0x00,0xab,0x53,0x48,0x44,0x52,0xcc,0x00,0x00,0x00,0x40,0x00,0x02,0x00,
	0x33,0x00,0x00,0x00,0x61,0x00,0x00,0x05,0xf2,0x10,0x20,0x00,0x03,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x5f,0x00,0x00,0x04,0xf2,0x10,0x20,0x00,
	0x03,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x5f,0x00,0x00,0x04,0x32,0x10,0x20,0x00,
	0x03,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x5d,0x18,0x00,0x01,0x5c,0x28,0x00,0x01,
	0x67,0x00,0x00,0x04,0xf2,0x20,0x10,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,
	0x65,0x00,0x00,0x03,0xf2,0x20,0x10,0x00,0x01,0x00,0x00,0x00,0x65,0x00,0x00,0x03,
	0x32,0x20,0x10,0x00,0x02,0x00,0x00,0x00,0x5e,0x00,0x00,0x02,0x03,0x00,0x00,0x00,
	0x36,0x00,0x00,0x08,0xf2,0x20,0x10,0x00,0x00,0x00,0x00,0x00,0x02,0x40,0x00,0x00,
	0x00,0x00,0x00,0xc0,0x00,0x00,0x00,0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x80,0x3f,
	0x36,0x00,0x00,0x06,0xf2,0x20,0x10,0x00,0x01,0x00,0x00,0x00,0x46,0x1e,0x20,0x00,
	0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x36,0x00,0x00,0x06,0x32,0x20,0x10,0x00,
	0x02,0x00,0x00,0x00,0x46,0x10,0x20,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
	0x13,0x00,0x00,0x01,0x3e,0x00,0x00,0x01,0x53,0x54,0x41,0x54,0x74,0x00,0x00,0x00,
	0x05,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x06,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,0x00,0x00,
	0x05,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,
};

static void d3d11_make_junk_gs(void)
{
	if (d3d11_junk_gs)
		return;
	if (FAILED(ID3D11Device_CreateGeometryShader(d3d11_dev, d3d11_junk_gs_code,
			sizeof(d3d11_junk_gs_code), NULL, &d3d11_junk_gs)) && d3d11_errors++ < 8)
		fprintf(stderr, "D3D11: no geometry shader to leave bound\n");
}

/* What a frontend's own drawing leaves on the one immediate context */
static void d3d11_leave_state(void)
{
	static const float red[4] = { 1, 0, 0, 1 };
	D3D11_VIEWPORT vp = { 0, 0, 3, 3, 0, 0.5f };
	D3D11_RECT r = { 0, 0, 1, 1 };

	/* version 1 reads the frame where the core left it, before this */
	ID3D11DeviceContext_ClearState(d3d11_ctx);
	ID3D11DeviceContext_OMSetRenderTargets(d3d11_ctx, 1, &d3d11_junk_rtv, NULL);
	ID3D11DeviceContext_ClearRenderTargetView(d3d11_ctx, d3d11_junk_rtv, red);
	ID3D11DeviceContext_RSSetViewports(d3d11_ctx, 1, &vp);
	ID3D11DeviceContext_RSSetScissorRects(d3d11_ctx, 1, &r);
	ID3D11DeviceContext_IASetPrimitiveTopology(d3d11_ctx, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
	d3d11_make_junk_gs();
	ID3D11DeviceContext_GSSetShader(d3d11_ctx, d3d11_junk_gs, NULL, 0);
	d3d11_used = 1;
}


/* ---- Direct3D 12: the libretro interface, versions 1 and 2 ---- */
static int d3d12_mode, d3d12_v1_only, d3d12_errors;
static unsigned d3d12_slots = 2, d3d12_index, d3d12_max_version = 1;
static ID3D12Device *d3d12_dev;
static ID3D12CommandQueue *d3d12_queue;
static ID3D12CommandAllocator *d3d12_alloc;
static ID3D12GraphicsCommandList *d3d12_list;
static ID3D12Fence *d3d12_fence;
static UINT64 d3d12_fence_value, d3d12_slot_fence[8];
static HANDLE d3d12_event;
static ID3D12Resource *d3d12_readback, *d3d12_copy;
static ID3D12Resource *d3d12_frame;
static ID3D12Fence *d3d12_frame_fence;
static UINT64 d3d12_frame_value;
static UINT d3d12_pitch;
static struct retro_hw_render_interface_d3d12 d3d12_iface;

static void d3d12_wait(UINT64 v)
{
	if (ID3D12Fence_GetCompletedValue(d3d12_fence) >= v)
		return;
	ID3D12Fence_SetEventOnCompletion(d3d12_fence, v, d3d12_event);
	WaitForSingleObject(d3d12_event, INFINITE);
}

static void d3d12i_set_texture(void *h, ID3D12Resource *t, DXGI_FORMAT f)
{
	(void)h; (void)f;
	if (d3d12_iface.interface_version >= 2 && d3d12_errors++ < 8)
		fprintf(stderr, "D3D12: set_texture on version 2\n");
	d3d12_frame = t;
	d3d12_frame_fence = NULL;
}
static void d3d12i_set_texture_fenced(void *h, ID3D12Resource *t, DXGI_FORMAT f, ID3D12Fence *fence, UINT64 v)
{
	(void)h;
	if (f != DXGI_FORMAT_R8G8B8A8_UNORM && d3d12_errors++ < 8)
		fprintf(stderr, "D3D12: frame in format %d\n", (int)f);
	d3d12_frame = t;
	d3d12_frame_fence = fence;
	d3d12_frame_value = v;
}
static unsigned d3d12i_get_sync_index(void *h) { (void)h; return d3d12_index; }
static unsigned d3d12i_get_sync_index_mask(void *h) { (void)h; return (1u << d3d12_slots) - 1; }
static void d3d12i_wait_sync_index(void *h) { (void)h; d3d12_wait(d3d12_slot_fence[d3d12_index]); }

static int make_d3d12_context(void)
{
	D3D12_COMMAND_QUEUE_DESC q;
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	HRESULT hr;

	hr = D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d3d12_dev);
	if (FAILED(hr)) {
		fprintf(stderr, "D3D12CreateDevice failed (0x%08lx)\n", (unsigned long)hr);
		return 1;
	}
	memset(&q, 0, sizeof(q));
	q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	ID3D12Device_CreateCommandQueue(d3d12_dev, &q, &IID_ID3D12CommandQueue, (void **)&d3d12_queue);
	ID3D12Device_CreateCommandAllocator(d3d12_dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&d3d12_alloc);
	ID3D12Device_CreateCommandList(d3d12_dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12_alloc, NULL,
		&IID_ID3D12GraphicsCommandList, (void **)&d3d12_list);
	ID3D12GraphicsCommandList_Close(d3d12_list);
	ID3D12Device_CreateFence(d3d12_dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d3d12_fence);
	d3d12_event = CreateEventA(NULL, FALSE, FALSE, NULL);
	d3d12_pitch = (fb_w * 4 + 255) & ~255u;
	memset(&heap, 0, sizeof(heap));
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	memset(&desc, 0, sizeof(desc));
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	/* the picture, then an upscaler's vectors and depth */
	desc.Width = (UINT64)d3d12_pitch * fb_h * 3;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ID3D12Device_CreateCommittedResource(d3d12_dev, &heap, D3D12_HEAP_FLAG_NONE, &desc,
		D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&d3d12_readback);
	/* version 1's copy, as a frontend makes it */
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width = fb_w;
	desc.Height = fb_h;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	ID3D12Device_CreateCommittedResource(d3d12_dev, &heap, D3D12_HEAP_FLAG_NONE, &desc,
		D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&d3d12_copy);

	memset(&d3d12_iface, 0, sizeof(d3d12_iface));
	d3d12_iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D12;
	d3d12_iface.interface_version = d3d12_v1_only || d3d12_max_version < 2 ? 1 : 2;
	d3d12_iface.handle = &d3d12_iface;
	d3d12_iface.device = d3d12_dev;
	d3d12_iface.queue = d3d12_queue;
	d3d12_iface.required_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	d3d12_iface.set_texture = d3d12i_set_texture;
	d3d12_iface.get_sync_index = d3d12i_get_sync_index;
	d3d12_iface.get_sync_index_mask = d3d12i_get_sync_index_mask;
	d3d12_iface.wait_sync_index = d3d12i_wait_sync_index;
	d3d12_iface.set_texture_fenced = d3d12i_set_texture_fenced;
	if (d3d12_iface.interface_version < 2)
		d3d12_slots = 1;
	printf("context: Direct3D 12, interface version %u, %u sync indexes\n",
		d3d12_iface.interface_version, d3d12_slots);
	return 0;
}

static void destroy_d3d12_context(void)
{
	if (!d3d12_dev)
		return;
	d3d12_fence_value++;
	ID3D12CommandQueue_Signal(d3d12_queue, d3d12_fence, d3d12_fence_value);
	d3d12_wait(d3d12_fence_value);
	ID3D12Resource_Release(d3d12_copy);
	ID3D12Resource_Release(d3d12_readback);
	ID3D12GraphicsCommandList_Release(d3d12_list);
	ID3D12CommandAllocator_Release(d3d12_alloc);
	ID3D12Fence_Release(d3d12_fence);
	ID3D12CommandQueue_Release(d3d12_queue);
	if (ID3D12Device_Release(d3d12_dev) && d3d12_errors++ < 8)
		fprintf(stderr, "D3D12: the core kept something of the device's\n");
	CloseHandle(d3d12_event);
	d3d12_dev = NULL;
	d3d12_frame = NULL;
	d3d12_index = 0;
	d3d12_fence_value = 0;
	memset(d3d12_slot_fence, 0, sizeof(d3d12_slot_fence));
}

static void d3d12_barrier(ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
	D3D12_RESOURCE_BARRIER rb;
	memset(&rb, 0, sizeof(rb));
	rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	rb.Transition.pResource = r;
	rb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	rb.Transition.StateBefore = a;
	rb.Transition.StateAfter = b;
	ID3D12GraphicsCommandList_ResourceBarrier(d3d12_list, 1, &rb);
}

/* The frontend's frame: waits for the core's fence on its queue, then
 * reads the texture - into host memory when the harness wants it, and for
 * version 1 into a copy first, as a frontend must. */
static void d3d12_present(unsigned w, unsigned h, int read)
{
	D3D12_TEXTURE_COPY_LOCATION dst, src;
	ID3D12CommandList *lists[1];
	ID3D12Resource *from = d3d12_frame;

	if (!d3d12_frame)
		return;
	if (d3d12_frame_fence)
		ID3D12CommandQueue_Wait(d3d12_queue, d3d12_frame_fence, d3d12_frame_value);
	ID3D12CommandAllocator_Reset(d3d12_alloc);
	ID3D12GraphicsCommandList_Reset(d3d12_list, d3d12_alloc, NULL);
	if (d3d12_iface.interface_version < 2) {
		d3d12_barrier(d3d12_frame, d3d12_iface.required_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
		ID3D12GraphicsCommandList_CopyResource(d3d12_list, d3d12_copy, d3d12_frame);
		d3d12_barrier(d3d12_frame, D3D12_RESOURCE_STATE_COPY_SOURCE, d3d12_iface.required_state);
		d3d12_barrier(d3d12_copy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		from = d3d12_copy;
	} else
		d3d12_barrier(from, d3d12_iface.required_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
	if (read) {
		memset(&dst, 0, sizeof(dst));
		dst.pResource = d3d12_readback;
		dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		dst.PlacedFootprint.Footprint.Width = w;
		dst.PlacedFootprint.Footprint.Height = h;
		dst.PlacedFootprint.Footprint.Depth = 1;
		dst.PlacedFootprint.Footprint.RowPitch = d3d12_pitch;
		memset(&src, 0, sizeof(src));
		src.pResource = from;
		src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		ID3D12GraphicsCommandList_CopyTextureRegion(d3d12_list, &dst, 0, 0, 0, &src, NULL);
		/* an upscaler's inputs, after it: the vectors, the depth's plane */
		if (ups_have_inputs) {
			int k;
			for (k = 0; k < 2; k++) {
				const struct retro_hw_upscaler_image *img = k ? &ups_inputs.depth : &ups_inputs.motion_vectors;
				ID3D12Resource *res = (ID3D12Resource *)(uintptr_t)img->image;
				D3D12_BOX box;
				d3d12_barrier(res, (D3D12_RESOURCE_STATES)img->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
				dst.PlacedFootprint.Offset = (UINT64)d3d12_pitch * fb_h * (unsigned)(k + 1);
				dst.PlacedFootprint.Footprint.Format = k ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R16G16_FLOAT;
				if (k && img->format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS)
					dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R24G8_TYPELESS;
				dst.PlacedFootprint.Footprint.Width = img->width;
				dst.PlacedFootprint.Footprint.Height = img->height;
				src.pResource = res;
				box.left = 0; box.top = 0; box.front = 0;
				box.right = img->width; box.bottom = img->height; box.back = 1;
				ID3D12GraphicsCommandList_CopyTextureRegion(d3d12_list, &dst, 0, 0, 0, &src, &box);
				d3d12_barrier(res, D3D12_RESOURCE_STATE_COPY_SOURCE, (D3D12_RESOURCE_STATES)img->state);
			}
			dst.PlacedFootprint.Offset = 0;
		}
	}
	if (d3d12_iface.interface_version < 2)
		d3d12_barrier(d3d12_copy, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
	else
		d3d12_barrier(from, D3D12_RESOURCE_STATE_COPY_SOURCE, d3d12_iface.required_state);
	ID3D12GraphicsCommandList_Close(d3d12_list);
	lists[0] = (ID3D12CommandList *)d3d12_list;
	ID3D12CommandQueue_ExecuteCommandLists(d3d12_queue, 1, lists);
	d3d12_fence_value++;
	ID3D12CommandQueue_Signal(d3d12_queue, d3d12_fence, d3d12_fence_value);
	d3d12_slot_fence[d3d12_index] = d3d12_fence_value;
	/* the harness's one list is reused next frame: it must be done */
	d3d12_wait(d3d12_fence_value);
	d3d12_index = (d3d12_index + 1) % d3d12_slots;
}

static void d3d12_read(unsigned w, unsigned h, unsigned char *px)
{
	D3D12_RANGE range = { 0, 0 };
	void *p = NULL;
	unsigned y;

	range.End = (SIZE_T)d3d12_pitch * h;
	memset(px, 0, (size_t)w * h * 4);
	if (FAILED(ID3D12Resource_Map(d3d12_readback, 0, &range, &p)))
		return;
	for (y = 0; y < h; y++)
		memcpy(px + (size_t)y * w * 4, (const unsigned char *)p + (size_t)y * d3d12_pitch, (size_t)w * 4);
	range.End = 0;
	ID3D12Resource_Unmap(d3d12_readback, 0, &range);
}

/* an upscaler's vectors or depth (k 1 or 2), 4 bytes a texel */
static void d3d12_read_at(int k, unsigned w, unsigned h, unsigned char *px)
{
	D3D12_RANGE range = { 0, 0 };
	size_t base = (size_t)d3d12_pitch * fb_h * (unsigned)k;
	void *p = NULL;
	unsigned y;

	range.Begin = base;
	range.End = base + (SIZE_T)d3d12_pitch * h;
	memset(px, 0, (size_t)w * h * 4);
	if (FAILED(ID3D12Resource_Map(d3d12_readback, 0, &range, &p)))
		return;
	for (y = 0; y < h; y++)
		memcpy(px + (size_t)y * w * 4, (const unsigned char *)p + base + (size_t)y * d3d12_pitch, (size_t)w * 4);
	range.Begin = range.End = 0;
	ID3D12Resource_Unmap(d3d12_readback, 0, &range);
}

static int d3d_errors(void) { return d3d9_errors + d3d11_errors + d3d12_errors; }
#else
static int d3d_errors(void) { return 0; }
#endif /* _WIN32 */


/* the context a non-GL mode offers; RETRO_HW_CONTEXT_NONE in GL mode */
static unsigned offered_context(void)
{
	if (vk_mode)
		return RETRO_HW_CONTEXT_VULKAN;
	if (dk_mode)
		return RETRO_HW_CONTEXT_DEKO3D;
	if (mtl_mode)
		return RETRO_HW_CONTEXT_METAL;
#ifdef _WIN32
	if (d3d9_mode)
		return RETRO_HW_CONTEXT_D3D9;
	if (d3d11_mode)
		return RETRO_HW_CONTEXT_D3D11;
	if (d3d12_mode)
		return RETRO_HW_CONTEXT_D3D12;
#endif
	return RETRO_HW_CONTEXT_NONE;
}
static int d3d_mode(void) { return offered_context() != RETRO_HW_CONTEXT_NONE && !vk_mode && !dk_mode && !mtl_mode; }
/* what SET_HW_RENDER takes: the offered API, or in GL mode any GL type */
static unsigned offered_context_or_gl(unsigned asked)
{
	unsigned offered = offered_context();
	if (offered != RETRO_HW_CONTEXT_NONE)
		return offered;
	switch (asked) {
	case RETRO_HW_CONTEXT_OPENGL: case RETRO_HW_CONTEXT_OPENGLES2: case RETRO_HW_CONTEXT_OPENGL_CORE:
	case RETRO_HW_CONTEXT_OPENGLES3: case RETRO_HW_CONTEXT_OPENGLES_VERSION:
		return asked;
	default:
		return RETRO_HW_CONTEXT_NONE;
	}
}

/* HEADLESS_OPTIONS: "key=value ..." answers GET_VARIABLE for those keys */
static const char *option_value(const char *key)
{
	static char buf[1024];
	const char *opts = getenv("HEADLESS_OPTIONS");
	size_t len = strlen(key);
	char *p, *end;

	if (!opts)
		return NULL;
	snprintf(buf, sizeof(buf), "%s", opts);
	for (p = buf; *p; p = end) {
		while (*p == ' ')
			p++;
		end = p + strcspn(p, " ");
		if (*end)
			*end++ = '\0';
		if (!strncmp(p, key, len) && p[len] == '=')
			return p + len + 1;
	}
	return NULL;
}

static bool env_cb(unsigned cmd, void *data)
{
	switch (cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL) {
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = log_cb;
		return true;
	case RETRO_ENVIRONMENT_GET_VFS_INTERFACE & ~RETRO_ENVIRONMENT_EXPERIMENTAL: {
		struct retro_vfs_interface_info *info = data;
		if (!vfs_mode || info->required_interface_version > 3)
			return false;
		info->required_interface_version = 3;
		info->iface = &vfs_iface;
		return true;
	}
	case RETRO_ENVIRONMENT_SHUTDOWN:
		shutdown_requested = 1;
		return true;
	case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER: {
		const char *pref = getenv("HEADLESS_PREFERRED");
		if (offered_context() == RETRO_HW_CONTEXT_NONE || (pref && !strcmp(pref, "none")))
			return false;
		*(unsigned *)data = offered_context();
		return !(pref && !strcmp(pref, "switch-off"));
	}
	case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
#ifdef _WIN32
		if (d3d9_mode) {
			if (!d3d9_dev)
				return false;
			*(const struct retro_hw_render_interface **)data = (const struct retro_hw_render_interface *)&d3d9_iface;
			return true;
		}
		if (d3d11_mode) {
			if (!d3d11_dev)
				return false;
			*(const struct retro_hw_render_interface **)data = (const struct retro_hw_render_interface *)&d3d11_iface;
			return true;
		}
		if (d3d12_mode) {
			if (!d3d12_dev)
				return false;
			*(const struct retro_hw_render_interface **)data = (const struct retro_hw_render_interface *)&d3d12_iface;
			return true;
		}
#endif
		if (dk_mode) {
			if (!dk_interface())
				return false;
			*(const struct retro_hw_render_interface **)data = dk_interface();
			return true;
		}
		if (mtl_mode) {
			if (!mtl_interface())
				return false;
			*(const struct retro_hw_render_interface **)data = mtl_interface();
			return true;
		}
		if (!vk_mode || !vk_dev)
			return false;
		*(const struct retro_hw_render_interface **)data = (const struct retro_hw_render_interface *)&vk_iface;
		return true;
	case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
#ifdef _WIN32
		if (!ups_w || (!vk_mode && !d3d12_mode))
			return false;
		/* asked before the context: the context is made for it */
		if (vk_mode ? !vk_dev : !d3d12_dev) {
#else
		if (!ups_w || !vk_mode)
			return false;
		/* asked before the context: the context is made for it */
		if (!vk_dev) {
#endif
			ups_asked = 1;
			return false;
		}
		if (!ups_asked && ups_errors++ < 8)
			fprintf(stderr, "upscaler: asked for after the context without asking before it\n");
		*(const struct retro_hw_render_upscaler_interface **)data = &ups_iface;
		return true;
	case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT & ~RETRO_ENVIRONMENT_EXPERIMENTAL: {
		struct retro_hw_render_context_negotiation_interface *probe = data;
		probe->interface_version = 0;
#ifdef _WIN32
		if (probe->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11 && !d3d11_v1_only)
			probe->interface_version = 1;
		if (probe->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12 && !d3d12_v1_only)
			probe->interface_version = 1;
#endif
		return true;
	}
	case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE & ~RETRO_ENVIRONMENT_EXPERIMENTAL: {
#ifdef _WIN32
		const struct retro_hw_render_context_negotiation_interface_d3d11 *n = data;
		if (n->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11 && !d3d11_v1_only) {
			d3d11_max_version = n->max_render_interface_version;
			return true;
		}
		if (n->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12 && !d3d12_v1_only) {
			d3d12_max_version = ((const struct retro_hw_render_context_negotiation_interface_d3d12 *)data)->max_render_interface_version;
			return true;
		}
#endif
		return false;
	}
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback *cb = data;
		/* Take the first context type asked for; another API only when
		 * offered. */
		if (have_hw || (unsigned)cb->context_type != offered_context_or_gl(cb->context_type))
			return false;
		hw = *cb;
		cb->get_current_framebuffer = get_fb;
		cb->get_proc_address = get_proc;
		hw.get_current_framebuffer = get_fb;
		hw.get_proc_address = get_proc;
		have_hw = 1;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
		return !frontend_ctx;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
	case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK:
	case RETRO_ENVIRONMENT_SET_GEOMETRY:
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		if (getenv("HEADLESS_SAVES")) {
			*(const char **)data = getenv("HEADLESS_SAVES");
			return true;
		}
		/* fall through */
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = vfs_mode ? vfs_sys_dir : sys_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
		/* run-ahead's hidden frames are neither seen nor heard */
		*(int *)data = ra_hidden ? 4 : getenv("HEADLESS_UNSEEN") ? 2 : 3;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
		if (data)
			*(int *)data = ra_state ? RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
				: RETRO_SAVESTATE_CONTEXT_NORMAL;
		return true;
	case RETRO_ENVIRONMENT_GET_THROTTLE_STATE & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
		if (!ss_rewinding)
			return false;
		((struct retro_throttle_state *)data)->mode = RETRO_THROTTLE_REWINDING;
		((struct retro_throttle_state *)data)->rate = 1.0f;
		return true;
	case RETRO_ENVIRONMENT_GET_EXECUTION_PHASE & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
		if (data)
			*(enum retro_execution_phase *)data = ra_hidden
				? RETRO_EXECUTION_PHASE_SPECULATIVE : RETRO_EXECUTION_PHASE_RETAINED;
		return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
		if (!getenv("HEADLESS_AUDIO") || getenv("HEADLESS_AUDIO_S16"))
			return false;
		((struct retro_audio_sample_float_callback *)data)->batch = audio_batch_float_cb;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *var = data;
		var->value = option_value(var->key);
		return var->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS & ~RETRO_ENVIRONMENT_EXPERIMENTAL:
		return getenv("HEADLESS_PAD_BITMASKS") != NULL;
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	default:
		return false;
	}
}

/* the frame the core handed over, top row first */
static void vk_read(unsigned w, unsigned h, unsigned char *px)
{
	memcpy(px, vk_readptr, (size_t)w * h * 4);
}

static void read_frame(unsigned w, unsigned h, unsigned char *px)
{
#ifdef _WIN32
	if (d3d9_mode) {
		d3d9_read(w, h, px);
		return;
	}
	if (d3d11_mode) {
		d3d11_read(w, h, px);
		return;
	}
	if (d3d12_mode) {
		d3d12_read(w, h, px);
		return;
	}
#endif
	if (vk_mode) {
		vk_read(w, h, px);
		return;
	}
	if (dk_mode) {
		dk_read(w, h, px);
		return;
	}
	if (mtl_mode) {
		mtl_read(w, h, px);
		return;
	}
	p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
	p_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

static void save_ppm(unsigned w, unsigned h)
{
	char path[1200];
	unsigned char *px = malloc((size_t)w * h * 4);
	FILE *f;
	unsigned y, x;

	read_frame(w, h, px);
	snprintf(path, sizeof(path), "%s%u.ppm", out_prefix, frame_no);
	f = fopen(path, "wb");
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for (y = 0; y < h; y++) {
		/* GL rows are bottom-up unless the core renders top-down. */
		const unsigned char *row = px + (size_t)(!vk_mode && !dk_mode && !mtl_mode && !d3d_mode() && hw.bottom_left_origin ? h - 1 - y : y) * w * 4;
		for (x = 0; x < w; x++)
			fwrite(row + x * 4, 1, 3, f);
	}
	fclose(f);
	if (ups_have_inputs) {
		int k;
		for (k = 0; k < 2; k++) {
			size_t n = (size_t)ups_inputs.motion_vectors.width * ups_inputs.motion_vectors.height;
			unsigned char *data = NULL;
			snprintf(path, sizeof(path), "%s%u.%s", out_prefix, frame_no, k ? "depth" : "mv");
			f = fopen(path, "wb");
			fprintf(f, "%u %u %g %g %g %g %u\n", ups_inputs.motion_vectors.width, ups_inputs.motion_vectors.height,
				ups_inputs.jitter_x, ups_inputs.jitter_y, ups_inputs.mv_scale_x, ups_inputs.mv_scale_y,
				ups_inputs.flags);
#ifdef _WIN32
			if (d3d12_mode) {
				data = malloc(n * 4);
				d3d12_read_at(k + 1, ups_inputs.motion_vectors.width, ups_inputs.motion_vectors.height, data);
				fwrite(data, 4, n, f);
				free(data);
			} else
#endif
			fwrite((const unsigned char *)vk_readptr + (size_t)fb_w * fb_h * 4 * (unsigned)(k + 1), 4, n, f);
			(void)data;
			fclose(f);
		}
	}
	for (y = 1; y < w * h && !memcmp(px, px + y * 4, 3); y++)
		;
	if (y == w * h) {
		fprintf(stderr, "frame %u is blank\n", frame_no);
		blank++;
	}
	free(px);
	captures++;
	printf("saved %s\n", path);
}

static uint32_t frame_hash(unsigned w, unsigned h)
{
	unsigned char *px = malloc((size_t)w * h * 4);
	uint32_t hash = 2166136261u;
	size_t i;

	read_frame(w, h, px);
	for (i = 0; i < (size_t)w * h * 4; i++)
		hash = (hash ^ px[i]) * 16777619u;
	free(px);
	return hash;
}

/* What a frontend drawing in the core's context relies on */
static void check_handed_state(void)
{
	static const GLenum caps[] = { GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_BLEND, GL_CULL_FACE, GL_STENCIL_TEST };
	static const char *names[] = { "scissor test", "depth test", "blending", "culling", "stencil test" };
	GLint v;
	unsigned i;

	for (i = 0; i < sizeof(caps) / sizeof(caps[0]); i++)
		if (p_glIsEnabled(caps[i])) {
			if (state_bad++ < 8)
				fprintf(stderr, "frame %u handed over with %s on\n", frame_no, names[i]);
		}
	p_glGetIntegerv(GL_CURRENT_PROGRAM, &v);
	if (v && state_bad++ < 8)
		fprintf(stderr, "frame %u handed over with program %d bound\n", frame_no, v);
	p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &v);
	if (v && state_bad++ < 8)
		fprintf(stderr, "frame %u handed over with buffer %d bound\n", frame_no, v);
}

/* What a frontend's own drawing leaves behind */
static void leave_state(void)
{
	p_glEnable(GL_SCISSOR_TEST);
	p_glScissor(0, 0, 1, 1);
	p_glEnable(GL_DEPTH_TEST);
	p_glDepthFunc(GL_NEVER);
	p_glEnable(GL_BLEND);
	p_glBlendFunc(GL_ZERO, GL_ONE);
	p_glEnable(GL_CULL_FACE);
	p_glCullFace(GL_FRONT_AND_BACK);
	p_glColorMask(0, 0, 1, 0);
	p_glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
	if (hw.context_type != RETRO_HW_CONTEXT_OPENGLES2)
		p_glPixelStorei(GL_UNPACK_ROW_LENGTH, 3);
	p_glActiveTexture(GL_TEXTURE3);
	p_glBindTexture(GL_TEXTURE_2D, junk_tex);
	if (junk_vao)
		p_glBindVertexArray(junk_vao);
	p_glBindBuffer(GL_ARRAY_BUFFER, junk_buf);
}

/* What a frontend's frame does with the core's: runs its commands, then
 * reads its image - here into host memory when the harness wants it. */
static void vk_frame(unsigned w, unsigned h, int read)
{
	VkCommandBuffer cmds[9];
	uint32_t n = 0;
	VkSubmitInfo submit;

	memcpy(cmds, vk_core_cmds, vk_num_core_cmds * sizeof(cmds[0]));
	n = vk_num_core_cmds;
	vk_num_core_cmds = 0;
	if (read && vk_image) {
		VkCommandBufferBeginInfo begin;
		VkImageMemoryBarrier b;
		VkBufferImageCopy copy;

		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkp_ResetCommandBuffer(vk_readcmd, 0);
		vkp_BeginCommandBuffer(vk_readcmd, &begin);
		memset(&b, 0, sizeof(b));
		b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		b.srcAccessMask = 0;
		b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.oldLayout = vk_image->image_layout;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = vk_image->create_info.image;
		b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		b.subresourceRange.levelCount = 1;
		b.subresourceRange.layerCount = 1;
		vkp_CmdPipelineBarrier(vk_readcmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			0, 0, NULL, 0, NULL, 1, &b);
		memset(&copy, 0, sizeof(copy));
		copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		copy.imageSubresource.layerCount = 1;
		copy.imageExtent.width = w;
		copy.imageExtent.height = h;
		copy.imageExtent.depth = 1;
		vkp_CmdCopyImageToBuffer(vk_readcmd, b.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk_readbuf, 1, &copy);
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = 0;
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = vk_image->image_layout;
		vkp_CmdPipelineBarrier(vk_readcmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b);
		/* the upscaler's inputs, after the picture in the read buffer */
		if (ups_have_inputs) {
			int k;
			for (k = 0; k < 2; k++) {
				const struct retro_hw_upscaler_image *img = k ? &ups_inputs.depth : &ups_inputs.motion_vectors;
				VkImage image;
				memcpy(&image, &img->image, sizeof(image));
				b.srcAccessMask = 0;
				b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
				b.oldLayout = (VkImageLayout)img->state;
				b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				b.image = image;
				b.subresourceRange.aspectMask = k ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
				vkp_CmdPipelineBarrier(vk_readcmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
					0, 0, NULL, 0, NULL, 1, &b);
				copy.bufferOffset = (VkDeviceSize)fb_w * fb_h * 4 * (unsigned)(k + 1);
				copy.imageSubresource.aspectMask = b.subresourceRange.aspectMask;
				copy.imageExtent.width = img->width;
				copy.imageExtent.height = img->height;
				vkp_CmdCopyImageToBuffer(vk_readcmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk_readbuf, 1, &copy);
				b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
				b.dstAccessMask = 0;
				b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				b.newLayout = (VkImageLayout)img->state;
				vkp_CmdPipelineBarrier(vk_readcmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
					0, 0, NULL, 0, NULL, 1, &b);
			}
		}
		vkp_EndCommandBuffer(vk_readcmd);
		cmds[n++] = vk_readcmd;
	}
	if (vk_fence_used[vk_index])
		vkp_ResetFences(vk_dev, 1, &vk_fence[vk_index]);
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = n;
	submit.pCommandBuffers = cmds;
	vkp_QueueSubmit(vk_queue, 1, &submit, vk_fence[vk_index]);
	vk_fence_used[vk_index] = 1;
	if (read)
		vkp_WaitForFences(vk_dev, 1, &vk_fence[vk_index], VK_TRUE, UINT64_MAX);
	vk_index = (vk_index + 1) % vk_slots;
}

/* HEADLESS_HASHES=FILE: a line for each frame of each game, "game frame
 * picture sound" - the picture's hash, 0 where there was none, and that of
 * all the game's sound so far */
static FILE *hash_file;
static unsigned hash_game;
static uint32_t hash_picture, hash_sound = 2166136261u;

static int video_calls, frames_mute;	/* retro_runs without a video_refresh */

/* A frontend shows its frames, and so the core is never more than two ahead
 * of the drawing. Without this a software renderer is handed hundreds, and the
 * core stands still for seconds when something waits for them all. */
static void gl_show(void)
{
	void **fence = &gl_shown[frames_seen & 1];

	if (*fence) {
		p_glClientWaitSync(*fence, 1 /* GL_SYNC_FLUSH_COMMANDS_BIT */, ~(uint64_t)0);
		p_glDeleteSync(*fence);
	}
	*fence = p_glFenceSync(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0);
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
	int i;
	(void)pitch;
	video_calls++;
	if (data != RETRO_HW_FRAME_BUFFER_VALID)
		return;
	if (vk_mode) {
		int read = hash_file || (ss_to && !ss_stale && !ra_hidden && frame_no >= ss_from && frame_no < ss_to);

		for (i = 0; i < nwant; i++)
			if ((unsigned)want[i] == frame_no && !ra_hidden && !(ss_pass == 1 && frame_no < ss_to))
				read = 1;
		vk_frame(w, h, read);
	}
	if (dk_mode)
		dk_frame(w, h);
	if (mtl_mode) {
		int read = (hash_file && !ra_hidden)
			|| (ss_to && !ss_stale && !ra_hidden && frame_no >= ss_from && frame_no < ss_to);

		for (i = 0; i < nwant; i++)
			if ((unsigned)want[i] == frame_no && !ra_hidden && !(ss_pass == 1 && frame_no < ss_to))
				read = 1;
		mtl_frame(w, h, read);
	}
#ifdef _WIN32
	if (d3d11_mode && d3d11_locked && d3d11_errors++ < 8)
		fprintf(stderr, "D3D11: video_refresh with the context lock held\n");
	if (d3d9_mode && d3d9_locked && d3d9_errors++ < 8)
		fprintf(stderr, "D3D9: video_refresh with the device held\n");
	if (d3d12_mode) {
		int read = (hash_file && !ra_hidden)
			|| (ss_to && !ss_stale && !ra_hidden && frame_no >= ss_from && frame_no < ss_to);

		for (i = 0; i < nwant; i++)
			if ((unsigned)want[i] == frame_no && !ra_hidden && !(ss_pass == 1 && frame_no < ss_to))
				read = 1;
		d3d12_present(w, h, read);
	}
#endif
	if (frontend_ctx)
		check_handed_state();
	frames_seen++;
	if (ss_to && !ss_stale && !ra_hidden && frame_no >= ss_from && frame_no < ss_to)
		ss_hash[ss_pass][frame_no - ss_from] = frame_hash(w, h);
	if (hash_file && !ra_hidden)
		hash_picture = frame_hash(w, h);
	if (p_glFenceSync)
		gl_show();
	if (ra_hidden || (ss_pass == 1 && frame_no < ss_to))
		return;	/* replayed frames were captured the first time */
	for (i = 0; i < nwant; i++)
		if ((unsigned)want[i] == frame_no)
			save_ppm(w, h);
	if (frontend_ctx)
		leave_state();
#ifdef _WIN32
	if (d3d11_mode) {
		d3d11_leave_state();
		d3d11_index = (d3d11_index + 1) % d3d11_slots;
	}
	if (d3d9_mode) {
		d3d9_leave_state();
		d3d9_index = (d3d9_index + 1) % d3d9_slots;
	}
#endif
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }

/* HEADLESS_AUDIO */
static FILE *audio_file;
static unsigned long audio_frames, audio_bad;
static float audio_peak;

static size_t audio_batch_float_cb(const float *d, size_t n)
{
	size_t i;

	for (i = 0; hash_file && i < n * 2 * sizeof(float); i++)
		hash_sound = (hash_sound ^ ((const unsigned char *)d)[i]) * 16777619u;
	if (!getenv("HEADLESS_AUDIO"))
		return n;
	if (!audio_file && !(audio_file = fopen(getenv("HEADLESS_AUDIO"), "wb")))
		return n;
	for (i = 0; i < n * 2; i++) {
		float a = d[i] < 0 ? -d[i] : d[i];
		if (!(a <= 1.0f))
			audio_bad++;
		else if (a > audio_peak)
			audio_peak = a;
	}
	audio_frames += n;
	fwrite(d, 8, n, audio_file);
	return n;
}

static size_t audio_batch_cb(const int16_t *d, size_t n)
{
	float  f[1024];
	size_t i, at, k;

	if (ra_hidden)
		audio_bad++;	/* nobody asked for this */
	for (at = 0; at < n; at += k) {
		k = n - at < 512 ? n - at : 512;
		for (i = 0; i < k * 2; i++)
			f[i] = d[at * 2 + i] / 32768.0f;
		audio_batch_float_cb(f, k);
	}
	return n;
}
/* HEADLESS_PAD: scripted gamepad on port 0, "FRAME:STATE ..." - from FRAME
 * on, until the next entry, STATE is held: '+'-joined buttons (b y select
 * start up down left right a x l r l2 r2 l3 r3) and full stick pushes
 * (lleft lright lup ldown, rleft rright rup rdown; a "/PERCENT" suffix,
 * as in lup/40, pushes it part of the way), or '-' for nothing. */
#define PAD_MAX_STEPS 256
static struct { unsigned frame; unsigned buttons; int axis[4]; } pad_steps[PAD_MAX_STEPS];
static unsigned pad_nsteps;

static int pad_parse(const char *script)
{
	static const char *const btn[16] = { "b", "y", "select", "start", "up", "down",
		"left", "right", "a", "x", "l", "r", "l2", "r2", "l3", "r3" };
	/* stick name, axis (lx ly rx ry), value */
	static const struct { const char *name; int axis, value; } stick[8] = {
		{ "lleft", 0, -0x7fff }, { "lright", 0, 0x7fff }, { "lup", 1, -0x7fff }, { "ldown", 1, 0x7fff },
		{ "rleft", 2, -0x7fff }, { "rright", 2, 0x7fff }, { "rup", 3, -0x7fff }, { "rdown", 3, 0x7fff } };
	const char *p = script;

	while (*p) {
		char tok[64];
		unsigned frame, k;
		int n = 0;
		char *name, *save = NULL;

		while (*p == ' ' || *p == ',')
			p++;
		if (!*p)
			break;
		if (sscanf(p, "%u:%63s%n", &frame, tok, &n) != 2 || pad_nsteps == PAD_MAX_STEPS
				|| (pad_nsteps && frame <= pad_steps[pad_nsteps - 1].frame))
			return -1;
		p += n;
		memset(&pad_steps[pad_nsteps], 0, sizeof(pad_steps[0]));
		pad_steps[pad_nsteps].frame = frame;
		for (name = strtok_r(tok, "+", &save); name; name = strtok_r(NULL, "+", &save)) {
			int found = !strcmp(name, "-");
			int percent = 100;
			char *slash = strchr(name, '/');
			if (slash) {
				*slash = '\0';
				percent = atoi(slash + 1);
			}
			for (k = 0; k < 16 && !found; k++)
				if (!strcmp(name, btn[k])) {
					pad_steps[pad_nsteps].buttons |= 1u << k;
					found = 1;
				}
			for (k = 0; k < 8 && !found; k++)
				if (!strcmp(name, stick[k].name)) {
					pad_steps[pad_nsteps].axis[stick[k].axis] = stick[k].value * percent / 100;
					found = 1;
				}
			if (!found)
				return -1;
		}
		pad_nsteps++;
	}
	return 0;
}

static void input_poll_cb(void) {}
/* HEADLESS_MOUSE: the motion on this frame, if a step names it */
static int16_t mouse_delta(unsigned id)
{
	const char *script = getenv("HEADLESS_MOUSE");
	unsigned f;
	int dx, dy, n;

	if (!script || (id != RETRO_DEVICE_ID_MOUSE_X && id != RETRO_DEVICE_ID_MOUSE_Y))
		return 0;
	while (sscanf(script, "%u:%d,%d%n", &f, &dx, &dy, &n) == 3)
	{
		if (f == frame_no)
			return (int16_t)(id == RETRO_DEVICE_ID_MOUSE_X ? dx : dy);
		script += n;
		while (*script == ' ')
			script++;
	}
	return 0;
}

static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{
	unsigned k, cur = PAD_MAX_STEPS;

	if (p != 0)
		return 0;
	if (d == RETRO_DEVICE_MOUSE)
		return mouse_delta(id);
	for (k = 0; k < pad_nsteps && pad_steps[k].frame <= frame_no; k++)
		cur = k;
	if (cur == PAD_MAX_STEPS)
		return 0;
	if (d == RETRO_DEVICE_JOYPAD)
		return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t)pad_steps[cur].buttons
			: id < 16 ? (int16_t)((pad_steps[cur].buttons >> id) & 1) : 0;
	if (d == RETRO_DEVICE_ANALOG && i <= RETRO_DEVICE_INDEX_ANALOG_RIGHT && id <= RETRO_DEVICE_ID_ANALOG_Y)
		return (int16_t)pad_steps[cur].axis[i * 2 + id];
	return 0;
}


#define LOAD(lib, name) do { *(void **)&name = dlsym(lib, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); return 1; } } while (0)
#define GLPROC(var, sym) do { *(void **)&var = (void *)eglGetProcAddress(sym); if (!var) { fprintf(stderr, "no %s\n", sym); return 1; } } while (0)

#ifdef HEADLESS_NO_GL
static int make_context(void)
{
	fprintf(stderr, "no OpenGL in this harness\n");
	return 1;
}
#else
static EGLDisplay gl_dpy;
static EGLContext gl_ctx;

static void destroy_gl_context(void)
{
	eglMakeCurrent(gl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(gl_dpy, gl_ctx);
	p_glFenceSync = NULL;
	gl_shown[0] = gl_shown[1] = NULL;	/* gone with it */
}

static int make_context(void)
{
	EGLDisplay dpy;
	EGLConfig cfg;
	EGLContext ctx;
	EGLint n, major, minor;
	EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, 0, EGL_NONE };
	EGLint ctx_attr[16];
	int k = 0, es = hw.context_type == RETRO_HW_CONTEXT_OPENGLES2 ||
		hw.context_type == RETRO_HW_CONTEXT_OPENGLES3 ||
		hw.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION;
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_dpy =
		(PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	GLuint rb[2];

	dpy = get_dpy(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (!eglInitialize(dpy, &major, &minor))
		return 1;
	cfg_attr[3] = es ? EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || !n) {
		/* Surfaceless has no pbuffer configs on some Mesa builds. */
		cfg_attr[0] = EGL_NONE;
		if (!eglChooseConfig(dpy, cfg_attr + 2, &cfg, 1, &n) || !n)
			return 1;
	}
	eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API);
	switch (hw.context_type) {
	case RETRO_HW_CONTEXT_OPENGLES2:
		ctx_attr[k++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[k++] = 2;
		break;
	case RETRO_HW_CONTEXT_OPENGLES3:
		ctx_attr[k++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[k++] = 3;
		break;
	case RETRO_HW_CONTEXT_OPENGL_CORE:
		ctx_attr[k++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[k++] = hw.version_major;
		ctx_attr[k++] = EGL_CONTEXT_MINOR_VERSION; ctx_attr[k++] = hw.version_minor;
		ctx_attr[k++] = EGL_CONTEXT_OPENGL_PROFILE_MASK; ctx_attr[k++] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
		break;
	default:
		ctx_attr[k++] = EGL_CONTEXT_OPENGL_PROFILE_MASK; ctx_attr[k++] = EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT;
		break;
	}
	ctx_attr[k] = EGL_NONE;
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		fprintf(stderr, "context creation failed (%#x)\n", eglGetError());
		return 1;
	}
	gl_dpy = dpy;
	gl_ctx = ctx;

	GLPROC(p_glGenFramebuffers, "glGenFramebuffers");
	GLPROC(p_glBindFramebuffer, "glBindFramebuffer");
	GLPROC(p_glGenRenderbuffers, "glGenRenderbuffers");
	GLPROC(p_glBindRenderbuffer, "glBindRenderbuffer");
	GLPROC(p_glRenderbufferStorage, "glRenderbufferStorage");
	GLPROC(p_glFramebufferRenderbuffer, "glFramebufferRenderbuffer");
	GLPROC(p_glCheckFramebufferStatus, "glCheckFramebufferStatus");
	GLPROC(p_glReadPixels, "glReadPixels");
	GLPROC(p_glFenceSync, "glFenceSync");
	GLPROC(p_glClientWaitSync, "glClientWaitSync");
	GLPROC(p_glDeleteSync, "glDeleteSync");
	GLPROC(p_glGetString, "glGetString");

	if (frontend_ctx) {
		GLPROC(p_glIsEnabled, "glIsEnabled");
		GLPROC(p_glGetIntegerv, "glGetIntegerv");
		GLPROC(p_glEnable, "glEnable");
		GLPROC(p_glScissor, "glScissor");
		GLPROC(p_glDepthFunc, "glDepthFunc");
		GLPROC(p_glBlendFunc, "glBlendFunc");
		GLPROC(p_glCullFace, "glCullFace");
		GLPROC(p_glColorMask, "glColorMask");
		GLPROC(p_glPixelStorei, "glPixelStorei");
		GLPROC(p_glActiveTexture, "glActiveTexture");
		GLPROC(p_glGenTextures, "glGenTextures");
		GLPROC(p_glBindTexture, "glBindTexture");
		GLPROC(p_glGenBuffers, "glGenBuffers");
		GLPROC(p_glBindBuffer, "glBindBuffer");
		p_glGenTextures(1, &junk_tex);
		p_glGenBuffers(1, &junk_buf);
		if (hw.context_type != RETRO_HW_CONTEXT_OPENGLES2) {
			GLPROC(p_glGenVertexArrays, "glGenVertexArrays");
			GLPROC(p_glBindVertexArray, "glBindVertexArray");
			p_glGenVertexArrays(1, &junk_vao);
		}
	}

	p_glGenFramebuffers(1, &fbo);
	p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	p_glGenRenderbuffers(2, rb);
	p_glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
	p_glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, fb_w, fb_h);
	p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
	p_glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
	p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, fb_w, fb_h);
	p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
	if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "FBO incomplete\n");
		return 1;
	}
	printf("context: %s, %s\n", p_glGetString(GL_RENDERER), p_glGetString(GL_VERSION));
	return 0;
}
#endif

static VKAPI_ATTR VkBool32 VKAPI_CALL vk_debug(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
		VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *d, void *user)
{
	(void)type; (void)user;
	if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
		if (vk_errors++ < 20)
			fprintf(stderr, "validation: %s\n", d->pMessage);
	} else if (getenv("HEADLESS_VERBOSE"))
		fprintf(stderr, "validation (warning): %s\n", d->pMessage);
	return VK_FALSE;
}

#define VKI(name) do { *(void **)&vkp_##name = (void *)vk_gipa(vk_inst, "vk" #name); if (!vkp_##name) { fprintf(stderr, "no vk%s\n", #name); return 1; } } while (0)
#define VKD(name) do { *(void **)&vkp_##name = (void *)vkp_GetDeviceProcAddr(vk_dev, "vk" #name); if (!vkp_##name) { fprintf(stderr, "no vk%s\n", #name); return 1; } } while (0)

static int make_vk_context(void)
{
	PFN_vkCreateInstance create_instance;
	PFN_vkEnumeratePhysicalDevices enum_gpus;
	PFN_vkGetPhysicalDeviceQueueFamilyProperties queue_props;
	PFN_vkGetPhysicalDeviceProperties gpu_props;
	PFN_vkGetPhysicalDeviceMemoryProperties mem_props;
	PFN_vkCreateDevice create_device;
	PFN_vkGetDeviceQueue get_queue;
	PFN_vkCreateCommandPool create_pool;
	PFN_vkAllocateCommandBuffers alloc_cmds;
	PFN_vkCreateFence create_fence;
	PFN_vkCreateBuffer create_buffer;
	PFN_vkGetBufferMemoryRequirements buffer_req;
	PFN_vkAllocateMemory alloc_memory;
	PFN_vkBindBufferMemory bind_memory;
	PFN_vkMapMemory map_memory;
	PFN_vkEnumerateInstanceLayerProperties enum_layers;
	PFN_vkCreateDebugUtilsMessengerEXT create_messenger;
	VkApplicationInfo app;
	VkInstanceCreateInfo ici;
	VkDebugUtilsMessengerCreateInfoEXT dbg;
	VkDeviceQueueCreateInfo qci;
	VkDeviceCreateInfo dci;
	VkCommandPoolCreateInfo pci;
	VkCommandBufferAllocateInfo cai;
	VkFenceCreateInfo fci;
	VkBufferCreateInfo bci;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo mai;
	VkPhysicalDeviceMemoryProperties mp;
	VkPhysicalDeviceProperties props;
	VkQueueFamilyProperties qf[16];
	VkLayerProperties layers[64];
	const char *layer = "VK_LAYER_KHRONOS_validation";
	const char *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	uint32_t n = 1, i, nl = 64;
	int validation = 0;
	float prio = 1.0f;
#ifdef _WIN32
	void *lib = dlopen("vulkan-1.dll", 0);
#else
	void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
#endif

	if (!lib || !(*(void **)&vk_gipa = dlsym(lib, "vkGetInstanceProcAddr"))) {
		fprintf(stderr, "no Vulkan loader\n");
		return 1;
	}
	*(void **)&create_instance = (void *)vk_gipa(NULL, "vkCreateInstance");
	*(void **)&enum_layers = (void *)vk_gipa(NULL, "vkEnumerateInstanceLayerProperties");
	if (enum_layers && enum_layers(&nl, layers) >= 0)
		for (i = 0; i < nl; i++)
			if (!strcmp(layers[i].layerName, layer))
				validation = 1;
	memset(&app, 0, sizeof(app));
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = "retro_headless";
	app.apiVersion = VK_API_VERSION_1_1;
	memset(&ici, 0, sizeof(ici));
	ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	ici.pApplicationInfo = &app;
	if (validation) {
		ici.enabledLayerCount = 1;
		ici.ppEnabledLayerNames = &layer;
		ici.enabledExtensionCount = 1;
		ici.ppEnabledExtensionNames = &ext;
	} else
		fprintf(stderr, "warning: no Vulkan validation layer\n");
	if (create_instance(&ici, NULL, &vk_inst) != VK_SUCCESS) {
		fprintf(stderr, "vkCreateInstance failed\n");
		return 1;
	}
	if (validation) {
		*(void **)&create_messenger = (void *)vk_gipa(vk_inst, "vkCreateDebugUtilsMessengerEXT");
		memset(&dbg, 0, sizeof(dbg));
		dbg.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
		dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
		dbg.pfnUserCallback = vk_debug;
		create_messenger(vk_inst, &dbg, NULL, &vk_messenger);
	}
	*(void **)&enum_gpus = (void *)vk_gipa(vk_inst, "vkEnumeratePhysicalDevices");
	*(void **)&queue_props = (void *)vk_gipa(vk_inst, "vkGetPhysicalDeviceQueueFamilyProperties");
	*(void **)&gpu_props = (void *)vk_gipa(vk_inst, "vkGetPhysicalDeviceProperties");
	*(void **)&mem_props = (void *)vk_gipa(vk_inst, "vkGetPhysicalDeviceMemoryProperties");
	*(void **)&create_device = (void *)vk_gipa(vk_inst, "vkCreateDevice");
	*(void **)&vkp_GetDeviceProcAddr = (void *)vk_gipa(vk_inst, "vkGetDeviceProcAddr");
	if (enum_gpus(vk_inst, &n, &vk_gpu) < 0 || !n) {
		fprintf(stderr, "no Vulkan device\n");
		return 1;
	}
	n = 16;
	queue_props(vk_gpu, &n, qf);
	for (vk_family = 0; vk_family < n && !(qf[vk_family].queueFlags & VK_QUEUE_GRAPHICS_BIT); vk_family++)
		;
	memset(&qci, 0, sizeof(qci));
	qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	qci.queueFamilyIndex = vk_family;
	qci.queueCount = 1;
	qci.pQueuePriorities = &prio;
	memset(&dci, 0, sizeof(dci));
	dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;
	if (create_device(vk_gpu, &dci, NULL, &vk_dev) != VK_SUCCESS) {
		fprintf(stderr, "vkCreateDevice failed\n");
		return 1;
	}
	*(void **)&get_queue = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkGetDeviceQueue");
	get_queue(vk_dev, vk_family, 0, &vk_queue);
	VKD(WaitForFences); VKD(ResetFences); VKD(QueueSubmit); VKD(BeginCommandBuffer);
	VKD(EndCommandBuffer); VKD(ResetCommandBuffer); VKD(CmdPipelineBarrier);
	VKD(CmdCopyImageToBuffer); VKD(QueueWaitIdle);
	*(void **)&create_pool = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkCreateCommandPool");
	*(void **)&alloc_cmds = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkAllocateCommandBuffers");
	*(void **)&create_fence = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkCreateFence");
	*(void **)&create_buffer = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkCreateBuffer");
	*(void **)&buffer_req = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkGetBufferMemoryRequirements");
	*(void **)&alloc_memory = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkAllocateMemory");
	*(void **)&bind_memory = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkBindBufferMemory");
	*(void **)&map_memory = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkMapMemory");

	memset(&pci, 0, sizeof(pci));
	pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pci.queueFamilyIndex = vk_family;
	create_pool(vk_dev, &pci, NULL, &vk_pool);
	memset(&cai, 0, sizeof(cai));
	cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cai.commandPool = vk_pool;
	cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cai.commandBufferCount = 1;
	alloc_cmds(vk_dev, &cai, &vk_readcmd);
	memset(&fci, 0, sizeof(fci));
	fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	for (i = 0; i < vk_slots; i++)
		create_fence(vk_dev, &fci, NULL, &vk_fence[i]);

	memset(&bci, 0, sizeof(bci));
	bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	/* the picture, then an upscaler's vectors and depth */
	bci.size = (VkDeviceSize)fb_w * fb_h * 4 * 3;
	bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	create_buffer(vk_dev, &bci, NULL, &vk_readbuf);
	buffer_req(vk_dev, vk_readbuf, &req);
	mem_props(vk_gpu, &mp);
	memset(&mai, 0, sizeof(mai));
	mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	mai.allocationSize = req.size;
	for (i = 0; i < mp.memoryTypeCount; i++)
		if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags &
			(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
			(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
			break;
	mai.memoryTypeIndex = i;
	alloc_memory(vk_dev, &mai, NULL, &vk_readmem);
	bind_memory(vk_dev, vk_readbuf, vk_readmem, 0);
	map_memory(vk_dev, vk_readmem, 0, VK_WHOLE_SIZE, 0, &vk_readptr);

	memset(&vk_iface, 0, sizeof(vk_iface));
	vk_iface.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
	vk_iface.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
	vk_iface.instance = vk_inst;
	vk_iface.gpu = vk_gpu;
	vk_iface.device = vk_dev;
	vk_iface.get_device_proc_addr = vkp_GetDeviceProcAddr;
	vk_iface.get_instance_proc_addr = vk_gipa;
	vk_iface.queue = vk_queue;
	vk_iface.queue_index = vk_family;
	vk_iface.set_image = vki_set_image;
	vk_iface.get_sync_index = vki_get_sync_index;
	vk_iface.get_sync_index_mask = vki_get_sync_index_mask;
	vk_iface.set_command_buffers = vki_set_command_buffers;
	vk_iface.wait_sync_index = vki_wait_sync_index;
	vk_iface.lock_queue = vki_lock_queue;
	vk_iface.unlock_queue = vki_unlock_queue;
	vk_iface.set_signal_semaphore = vki_set_signal_semaphore;

	gpu_props(vk_gpu, &props);
	printf("context: Vulkan on %s, %u sync indexes%s\n", props.deviceName, vk_slots,
		validation ? ", validation on" : "");
	return 0;
}

/* Everything make_vk_context made, after the core has let go of its part */
static void destroy_vk_context(int keep_instance)
{
	PFN_vkDeviceWaitIdle wait_idle;
	PFN_vkDestroyBuffer destroy_buffer;
	PFN_vkFreeMemory free_memory;
	PFN_vkDestroyCommandPool destroy_pool;
	PFN_vkDestroyFence destroy_fence;
	PFN_vkDestroyDevice destroy_device;
	PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger;
	PFN_vkDestroyInstance destroy_instance;
	unsigned i;

	if (!vk_dev)
		return;
	*(void **)&wait_idle = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkDeviceWaitIdle");
	*(void **)&destroy_buffer = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkDestroyBuffer");
	*(void **)&free_memory = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkFreeMemory");
	*(void **)&destroy_pool = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkDestroyCommandPool");
	*(void **)&destroy_fence = (void *)vkp_GetDeviceProcAddr(vk_dev, "vkDestroyFence");
	*(void **)&destroy_device = (void *)vk_gipa(vk_inst, "vkDestroyDevice");
	*(void **)&destroy_messenger = (void *)vk_gipa(vk_inst, "vkDestroyDebugUtilsMessengerEXT");
	*(void **)&destroy_instance = (void *)vk_gipa(vk_inst, "vkDestroyInstance");
	wait_idle(vk_dev);
	destroy_buffer(vk_dev, vk_readbuf, NULL);
	free_memory(vk_dev, vk_readmem, NULL);
	destroy_pool(vk_dev, vk_pool, NULL);
	for (i = 0; i < vk_slots; i++)
		destroy_fence(vk_dev, vk_fence[i], NULL);
	destroy_device(vk_dev, NULL);
	if (vk_messenger && destroy_messenger)
		destroy_messenger(vk_inst, vk_messenger, NULL);
	/* The instance stays, and with it the driver: what the driver's own
	 * threads keep is then named in a leak report, and lsan_vulkan.supp
	 * leaves it out, while anything of the core's still counts. */
	if (!keep_instance)
		destroy_instance(vk_inst, NULL);
	vk_dev = VK_NULL_HANDLE;
	vk_messenger = VK_NULL_HANDLE;
	vk_image = NULL;
	vk_num_core_cmds = 0;
	vk_index = 0;
	memset(vk_fence_used, 0, sizeof(vk_fence_used));
}

static int make_mtl_context(void)
{
	return mtl_context_make((unsigned)atoi(getenv("HEADLESS_METAL")));
}

static int make_dk_context(void)
{
	return dk_context_make((unsigned)atoi(getenv("HEADLESS_DEKO3D")));
}

/* The sockets this process has open: the core's go with its game */
static int sockets_open(void)
{
	int n = 0;
#ifdef __linux__
	char path[64], what[64];
	int fd;

	for (fd = 0; fd < 1024; fd++) {
		ssize_t len;
		snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
		len = readlink(path, what, sizeof(what) - 1);
		if (len > 7 && !strncmp(what, "socket:", 7))
			n++;
	}
#endif
	return n;
}

/* the context of whichever API is offered */
static int make_any_context(void)
{
#ifdef _WIN32
	if (d3d9_mode)
		return make_d3d9_context();
	if (d3d11_mode)
		return make_d3d11_context();
	if (d3d12_mode)
		return make_d3d12_context();
#endif
	return vk_mode ? make_vk_context() : dk_mode ? make_dk_context() : mtl_mode ? make_mtl_context() : make_context();
}

static void destroy_any_context(void)
{
	if (dk_mode)
		dk_context_gone();
	if (mtl_mode)
		mtl_context_gone();
	destroy_vk_context(1);
#ifdef _WIN32
	destroy_d3d9_context();
	destroy_d3d11_context();
	destroy_d3d12_context();
#endif
#ifndef HEADLESS_NO_GL
	if (offered_context() == RETRO_HW_CONTEXT_NONE)
		destroy_gl_context();
#endif
}

/* HEADLESS_THEN_APIS: another API is offered from here on; false if this
 * harness has none of the name */
static bool offer_api(const char *name)
{
	vk_mode = !strcmp(name, "vulkan");
	dk_mode = !strcmp(name, "deko3d");
	mtl_mode = !strcmp(name, "metal");
#ifdef _WIN32
	d3d9_mode = !strcmp(name, "d3d9");
	d3d11_mode = !strcmp(name, "d3d11");
	d3d12_mode = !strcmp(name, "d3d12");
#endif
#ifndef HEADLESS_NO_GL
	if (!strcmp(name, "gl"))
		return true;
#endif
	return offered_context() != RETRO_HW_CONTEXT_NONE;
}

static size_t (*slot_size)(void);
static bool (*slot_save)(void *, size_t);
static bool (*slot_load)(const void *, size_t);

static int state_files(unsigned frame)
{
	const char *p = getenv("HEADLESS_STATES");
	char what[16], path[1024];
	unsigned at;
	int len, bad = 0;

	while (p && sscanf(p, " %15[a-z]:%u:%1023s%n", what, &at, path, &len) == 3) {
		p += len;
		if (at != frame)
			continue;
		if (!strcmp(what, "save")) {
			size_t size = slot_size();
			void *data = calloc(1, size ? size : 1);
			FILE *f = fopen(path, "wb");

			if (!f || !slot_save(data, size) || fwrite(data, 1, size, f) != size) {
				fprintf(stderr, "states: saving before frame %u failed\n", frame);
				bad++;
			}
			if (f)
				fclose(f);
			free(data);
		} else {
			FILE *f = fopen(path, "rb");
			long size = 0;
			void *data = NULL;
			bool ok;

			if (f) {
				fseek(f, 0, SEEK_END);
				size = ftell(f);
				rewind(f);
				data = malloc(size ? size : 1);
				size = (long)fread(data, 1, size, f);
				fclose(f);
			}
			ok = data && slot_load(data, size);
			free(data);
			if (ok != !strcmp(what, "load")) {
				fprintf(stderr, "states: %s was %s before frame %u\n", path, ok ? "loaded" : "refused", frame);
				bad++;
			}
			printf("states: %s %s before frame %u\n", path, ok ? "loaded" : "refused", frame);
		}
	}
	return bad;
}

int main(int argc, char **argv)
{
	int sockets = sockets_open();
	void *core;
	void (*retro_set_environment)(retro_environment_t);
	void (*retro_set_video_refresh)(retro_video_refresh_t);
	void (*retro_set_audio_sample)(retro_audio_sample_t);
	void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
	void (*retro_set_input_poll)(retro_input_poll_t);
	void (*retro_set_input_state)(retro_input_state_t);
	void (*retro_set_controller_port_device)(unsigned, unsigned);
	void (*retro_init)(void);
	void (*retro_deinit)(void);
	bool (*retro_load_game)(const struct retro_game_info *);
	void (*retro_unload_game)(void);
	void (*retro_reset)(void);
	void (*retro_get_system_av_info)(struct retro_system_av_info *);
	void (*retro_run)(void);
	size_t (*retro_serialize_size)(void);
	bool (*retro_serialize)(void *, size_t);
	bool (*retro_unserialize)(const void *, size_t);
	struct retro_game_info game = { 0 };
	unsigned char *state = NULL, *again = NULL, *end[2] = { NULL, NULL };
	size_t state_size = 0, early_size = 0;
	int ss_fail = 0;
	struct retro_system_av_info av;
	unsigned frames, i, reset_at = 0;
	unsigned restarts[8];
	int n_restarts = 0;
	const char *slash;

	if (argc < 5) {
		fprintf(stderr, "usage: %s <core.so> <content> <frames> <out-prefix> [frame...]\n", argv[0]);
		return 2;
	}
	frames = (unsigned)atoi(argv[3]);
	out_prefix = argv[4];
	for (i = 5; i < (unsigned)argc && nwant < 64; i++)
		want[nwant++] = atoi(argv[i]);
	if (!nwant)
		want[nwant++] = (int)frames - 1;

	slash = strrchr(argv[2], '/');
	snprintf(sys_dir, sizeof(sys_dir), "%.*s", slash ? (int)(slash - argv[2]) : 1, slash ? argv[2] : ".");

	core = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
	if (!core) {
		fprintf(stderr, "%s\n", dlerror());
		return 1;
	}
	LOAD(core, retro_set_environment); LOAD(core, retro_set_video_refresh);
	LOAD(core, retro_set_audio_sample); LOAD(core, retro_set_audio_sample_batch);
	LOAD(core, retro_set_input_poll); LOAD(core, retro_set_input_state);
	LOAD(core, retro_set_controller_port_device);
	LOAD(core, retro_init); LOAD(core, retro_deinit);
	LOAD(core, retro_load_game); LOAD(core, retro_unload_game); LOAD(core, retro_reset);
	LOAD(core, retro_get_system_av_info); LOAD(core, retro_run);
	LOAD(core, retro_serialize_size); LOAD(core, retro_serialize);
	LOAD(core, retro_unserialize);
	if (getenv("HEADLESS_HASHES") && !(hash_file = fopen(getenv("HEADLESS_HASHES"), "w"))) {
		fprintf(stderr, "cannot write %s\n", getenv("HEADLESS_HASHES"));
		return 2;
	}
	frontend_ctx = getenv("HEADLESS_FRONTEND_CONTEXT") != NULL;
	vfs_mode = getenv("HEADLESS_VFS") != NULL;
	snprintf(vfs_sys_dir, sizeof(vfs_sys_dir), VFS_PREFIX "%s", sys_dir);
	if (getenv("HEADLESS_CONTEXT_RESET"))
		reset_at = (unsigned)atoi(getenv("HEADLESS_CONTEXT_RESET"));
	if (getenv("HEADLESS_VULKAN")) {
		vk_mode = 1;
		vk_slots = (unsigned)atoi(getenv("HEADLESS_VULKAN"));
		if (vk_slots < 1 || vk_slots > 8)
			vk_slots = 2;
	}
	if (getenv("HEADLESS_DEKO3D"))
		dk_mode = 1;
	if (getenv("HEADLESS_METAL"))
		mtl_mode = 1;
	if (getenv("HEADLESS_UPSCALER") &&
		sscanf(getenv("HEADLESS_UPSCALER"), "%ux%u", &ups_w, &ups_h) != 2) {
		fprintf(stderr, "HEADLESS_UPSCALER wants WxH\n");
		return 1;
	}
#ifdef _WIN32
	if (getenv("HEADLESS_D3D9")) {
		d3d9_mode = 1;
		d3d9_slots = (unsigned)atoi(getenv("HEADLESS_D3D9"));
		if (d3d9_slots < 1 || d3d9_slots > 8)
			d3d9_slots = 2;
	}
	if (getenv("HEADLESS_D3D11")) {
		d3d11_mode = 1;
		d3d11_slots = (unsigned)atoi(getenv("HEADLESS_D3D11"));
		if (d3d11_slots < 1 || d3d11_slots > 8)
			d3d11_slots = 2;
		d3d11_v1_only = getenv("HEADLESS_D3D11_V1") != NULL;
	}
	if (getenv("HEADLESS_D3D12")) {
		d3d12_mode = 1;
		d3d12_slots = (unsigned)atoi(getenv("HEADLESS_D3D12"));
		if (d3d12_slots < 1 || d3d12_slots > 8)
			d3d12_slots = 2;
		d3d12_v1_only = getenv("HEADLESS_D3D12_V1") != NULL;
	}
#endif
	if (getenv("HEADLESS_RESTART")) {
		const char *p = getenv("HEADLESS_RESTART");
		while (*p && n_restarts < (int)(sizeof(restarts) / sizeof(restarts[0]))) {
			char *endp;
			restarts[n_restarts++] = (unsigned)strtoul(p, &endp, 10);
			p = *endp ? endp + 1 : endp;
		}
	}
	if (getenv("HEADLESS_RUNAHEAD")
		&& (sscanf(getenv("HEADLESS_RUNAHEAD"), "%u:%u", &ra_from, &ra_to) != 2
			|| ra_from >= ra_to || ra_to > frames)) {
		fprintf(stderr, "HEADLESS_RUNAHEAD wants N:M with N < M <= frames\n");
		return 2;
	}
	if (getenv("HEADLESS_PAD") && pad_parse(getenv("HEADLESS_PAD"))) {
		fprintf(stderr, "HEADLESS_PAD wants \"FRAME:STATE ...\" with rising frames\n");
		return 2;
	}
	if (getenv("HEADLESS_SAVESTATE")) {
		if (sscanf(getenv("HEADLESS_SAVESTATE"), "%u:%u", &ss_from, &ss_to) != 2
			|| ss_from >= ss_to || ss_to >= frames) {
			fprintf(stderr, "HEADLESS_SAVESTATE wants N:M with N < M < frames\n");
			return 2;
		}
		ss_stale = getenv("HEADLESS_SAVESTATE_STALE") != NULL;
		ss_hash[0] = calloc(ss_to - ss_from, sizeof(uint32_t));
		ss_hash[1] = calloc(ss_to - ss_from, sizeof(uint32_t));
	}

	retro_set_environment(env_cb);
	retro_set_video_refresh(video_cb);
	retro_set_audio_sample(audio_cb);
	retro_set_audio_sample_batch(audio_batch_cb);
	retro_set_input_poll(input_poll_cb);
	retro_set_input_state(input_state_cb);
	retro_init();

	{
		static char vfs_content[1100];

		snprintf(vfs_content, sizeof(vfs_content), VFS_PREFIX "%s", argv[2]);
		game.path = vfs_mode ? vfs_content : argv[2];
	}
	if (!retro_load_game(&game)) {
		fprintf(stderr, "retro_load_game failed\n");
		return 1;
	}
	if (!have_hw) {
		fprintf(stderr, "core did not ask for a hardware context\n");
		return 1;
	}
	/* a frontend plugs a gamepad into port 0 after loading;
	 * HEADLESS_DEVICE=alt or modern picks the other gamepad layouts */
	if (getenv("HEADLESS_MOUSE"))
		retro_set_controller_port_device(0, RETRO_DEVICE_KEYBOARD);
	if (getenv("HEADLESS_PAD"))
	{
		const char *dev = getenv("HEADLESS_DEVICE");
		unsigned id     = RETRO_DEVICE_JOYPAD;
		if (dev && !strcmp(dev, "alt"))
			id = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 1);
		else if (dev && !strcmp(dev, "modern"))
			id = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2);
		retro_set_controller_port_device(0, id);
	}
	retro_get_system_av_info(&av);
	fb_w = av.geometry.max_width ? av.geometry.max_width : av.geometry.base_width;
	fb_h = av.geometry.max_height ? av.geometry.max_height : av.geometry.base_height;
	if (make_any_context())
		return 1;
	if (hw.context_reset)
		hw.context_reset();

	/* run-ahead sizes its buffer before the first frame and keeps it */
	if (ss_to)
		early_size = retro_serialize_size();
	slot_size = retro_serialize_size;
	slot_save = retro_serialize;
	slot_load = retro_unserialize;
	for (frame_no = 0; frame_no < frames; frame_no++) {
		ss_fail += state_files(frame_no);
		if (ss_to && frame_no == ss_from && !ss_pass) {
			state_size = retro_serialize_size();
			/* zeroed: a state may leave the end of the buffer unwritten */
			state = calloc(1, state_size ? state_size : 1);
			again = calloc(1, state_size ? state_size : 1);
			if (!state_size || !retro_serialize(state, state_size)) {
				fprintf(stderr, "savestate: saving at frame %u failed\n", frame_no);
				return 1;
			}
			printf("savestate: %zu bytes at frame %u\n", state_size, frame_no);
			if (state_size != early_size) {
				fprintf(stderr, "savestate: %zu bytes before the first frame, %zu now\n",
					early_size, state_size);
				ss_fail++;
			}
		}
		if (ss_stale && frame_no == ss_to && !ss_pass) {
			ss_rewinding = 1;
			if (retro_unserialize(state, state_size)) {
				fprintf(stderr, "savestate: a state from before a map change was accepted\n");
				ss_fail++;
			}
			ss_rewinding = 0;
			ss_pass = 2;
		}
		/* where the first run got to, and where the replay gets to: every
		 * byte of game state must agree, not just the pictures */
		if (ss_to && !ss_stale && frame_no == ss_to && ss_pass < 2) {
			end[ss_pass] = calloc(1, state_size);
			if (!retro_serialize(end[ss_pass], state_size)) {
				fprintf(stderr, "savestate: saving at frame %u failed\n", frame_no);
				return 1;
			}
			if (ss_pass == 1 && memcmp(end[0], end[1], state_size)) {
				fprintf(stderr, "savestate: the replay ends in a different state\n");
				ss_fail++;
			}
		}
		if (ss_to && !ss_stale && frame_no == ss_to && !ss_pass) {
			/* a state from another session must be turned down untouched */
			memcpy(again, state, state_size);
			again[16] ^= 0x5a;
			ss_rewinding = 1;
			if (retro_unserialize(again, state_size)) {
				fprintf(stderr, "savestate: a foreign state was accepted\n");
				ss_fail++;
			}
			ss_rewinding = 0;
			if (!retro_unserialize(state, state_size)) {
				fprintf(stderr, "savestate: loading at frame %u failed\n", frame_no);
				return 1;
			}
			memset(again, 0, state_size);
			if (!retro_serialize(again, state_size) || memcmp(again, state, state_size)) {
				fprintf(stderr, "savestate: the state saved right after a load differs\n");
				ss_fail++;
			}
			ss_pass = 1;
			frame_no = ss_from;
		}
		if (ra_to && frame_no >= ra_from && frame_no < ra_to) {
			if (!state) {
				state_size = retro_serialize_size();
				state = calloc(1, state_size ? state_size : 1);
			}
			ra_state = 1;
			if (!retro_serialize(state, state_size)) {
				fprintf(stderr, "runahead: saving at frame %u failed\n", frame_no);
				return 1;
			}
			ra_hidden = 1;
			retro_run();
			ra_hidden = 0;
			if (!retro_unserialize(state, state_size)) {
				fprintf(stderr, "runahead: loading at frame %u failed\n", frame_no);
				return 1;
			}
			ra_state = 0;
		}
#ifdef _WIN32
		if (d3d9_mode && reset_at && frame_no == reset_at && !ss_pass) {
			if (hw.context_destroy)
				hw.context_destroy();
			destroy_d3d9_context();
			if (make_d3d9_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
		if (d3d11_mode && reset_at && frame_no == reset_at && !ss_pass) {
			if (hw.context_destroy)
				hw.context_destroy();
			destroy_d3d11_context();
			if (make_d3d11_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
		if (d3d12_mode && reset_at && frame_no == reset_at && !ss_pass) {
			if (hw.context_destroy)
				hw.context_destroy();
			destroy_d3d12_context();
			if (make_d3d12_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
#endif
#ifndef HEADLESS_NO_GL
		if (gl_ctx && reset_at && frame_no == reset_at && !ss_pass) {
			if (hw.context_destroy)
				hw.context_destroy();
			destroy_gl_context();
			if (make_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
#endif
		if (vk_mode && reset_at && frame_no == reset_at && !ss_pass) {
			/* the frontend's video driver goes and comes back */
			if (hw.context_destroy)
				hw.context_destroy();
			/* a new device on a new instance; the old instance stays
			 * loaded, as in destroy_vk_context's note */
			destroy_vk_context(1);
			if (make_vk_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
		if (dk_mode && reset_at && frame_no == reset_at && !ss_pass) {
			dk_context_idle();
			if (hw.context_destroy)
				hw.context_destroy();
			dk_context_gone();
			if (make_dk_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
		if (mtl_mode && reset_at && frame_no == reset_at && !ss_pass) {
			mtl_context_idle();
			if (hw.context_destroy)
				hw.context_destroy();
			mtl_context_gone();
			if (make_mtl_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			printf("context: reset before frame %u\n", frame_no);
		}
		if (n_restarts && !ss_pass) {
			int r;
			for (r = 0; r < n_restarts; r++)
				if (restarts[r] == frame_no) {
					retro_reset();
					printf("restart: before frame %u\n", frame_no);
				}
		}
		video_calls = 0;
		hash_picture = 0;
		retro_run();
		if (hash_file && !ss_pass)
			fprintf(hash_file, "0 %u %08x %08x\n", frame_no, hash_picture, hash_sound);
		if (!video_calls && !getenv("HEADLESS_EXPECT_SHUTDOWN") && frames_mute++ < 8)
			fprintf(stderr, "frame %u: no video_refresh\n", frame_no);
	}
	if (ra_to)
		printf("runahead: frames %u-%u run twice\n", ra_from, ra_to - 1);
	if (ss_stale) {
		printf("savestate: stale state %s\n", ss_fail ? "accepted" : "refused");
	} else if (ss_to) {
		for (i = 0; i < ss_to - ss_from; i++) {
			if (ss_hash[0][i] != ss_hash[1][i]) {
				fprintf(stderr, "savestate: frame %u differs after the load\n", ss_from + i);
				ss_fail++;
			}
		}
		printf("savestate: replayed frames %u-%u, %d problems\n", ss_from, ss_to - 1, ss_fail);
		frames += ss_to - ss_from;
	}

	/* HEADLESS_THEN="content:content ...": each is loaded once the one before is
	 * unloaded, with the core left where it is, as a frontend does that the core
	 * is linked into, and run for 200 frames (HEADLESS_THEN_FRAMES: more). The 190th is saved as frame 1190,
	 * 2190 and so on. HEADLESS_THEN_APIS="api:api ...": what each is offered, of
	 * gl, vulkan, d3d9, d3d11, d3d12, deko3d and metal; the last goes on. */
	if (getenv("HEADLESS_THEN")) {
		char list[4096];
		char apis[256];
		char *p, *next, *api = apis, *next_api;
		unsigned base = 1000, k, then_frames = 200;

		snprintf(list, sizeof(list), "%s", getenv("HEADLESS_THEN"));
		if (getenv("HEADLESS_THEN_FRAMES") && atoi(getenv("HEADLESS_THEN_FRAMES")) > 190)
			then_frames = (unsigned)atoi(getenv("HEADLESS_THEN_FRAMES"));
		snprintf(apis, sizeof(apis), "%s", getenv("HEADLESS_THEN_APIS") ? getenv("HEADLESS_THEN_APIS") : "");
		for (p = list; p && *p; p = next, api = next_api, base += 1000) {
			if ((next_api = api ? strchr(api, ':') : NULL))
				*next_api++ = '\0';
			if ((next = strchr(p, ':')))
				*next++ = '\0';
			if (dk_mode)
				dk_context_idle();
			if (mtl_mode)
				mtl_context_idle();
			if (hw.context_destroy)
				hw.context_destroy();
			retro_unload_game();
			retro_deinit();
			destroy_any_context();
			have_hw = 0;
			if (api && *api && !offer_api(api)) {
				fprintf(stderr, "then: no %s here\n", api);
				return 2;
			}
			retro_set_environment(env_cb);
			retro_init();
			game.path = p;
			if (!retro_load_game(&game)) {
				fprintf(stderr, "then: loading %s failed\n", p);
				return 1;
			}
			if (!have_hw || make_any_context())
				return 1;
			if (hw.context_reset)
				hw.context_reset();
			if (nwant == 64)
				return 1;
			want[nwant++] = base + 190;
			hash_game++;
			hash_sound = 2166136261u;
			for (k = 0; k < then_frames; k++) {
				frame_no = base + k;
				hash_picture = 0;
				retro_run();
				if (hash_file)
					fprintf(hash_file, "%u %u %08x %08x\n", hash_game, k, hash_picture, hash_sound);
			}
			printf("then: %s\n", p);
			fflush(stdout);
		}
	}

	if (hash_file)
		fclose(hash_file);
	if (audio_file) {
		fclose(audio_file);
		printf("audio: %lu frames, peak %.3f, %lu bad samples\n", audio_frames, audio_peak, audio_bad);
	}

	if (dk_mode || mtl_mode) {
		/* (RetroArch's driver goes, and the context with it, before the game) */
		dk_context_idle();
		mtl_context_idle();
		if (hw.context_destroy)
			hw.context_destroy();
	}
	retro_unload_game();
	retro_deinit();
	if (sockets_open() > sockets) {
		fprintf(stderr, "the core left a socket open\n");
		state_bad++;
	}
	if (dk_mode)
		dk_context_gone();
	if (mtl_mode)
		mtl_context_gone();
	destroy_vk_context(1);
#ifdef _WIN32
	destroy_d3d9_context();
	destroy_d3d11_context();
	destroy_d3d12_context();
	if (d3d9_errors)
		fprintf(stderr, "%d Direct3D 9 interface errors\n", d3d9_errors);
	if (d3d11_errors)
		fprintf(stderr, "%d Direct3D 11 interface errors\n", d3d11_errors);
	if (d3d12_errors)
		fprintf(stderr, "%d Direct3D 12 interface errors\n", d3d12_errors);
#endif
	if (dk_errors())
		fprintf(stderr, "%d deko3d errors\n", dk_errors());
	if (mtl_errors())
		fprintf(stderr, "%d Metal errors\n", mtl_errors());
	if (vk_mode && vk_errors)
		fprintf(stderr, "%d Vulkan validation errors\n", vk_errors);
	if (ups_w) {
		printf("upscaler: %u frames handed over with inputs\n", ups_inputs_seen);
		if (!ups_inputs_seen && ups_errors++ < 8)
			fprintf(stderr, "upscaler: no frame was handed over with inputs\n");
	}
	if (vfs_misses)
		fprintf(stderr, "%d paths reached outside the VFS\n", vfs_misses);
	free(state);
	free(again);
	free(end[0]);
	free(end[1]);
	free(ss_hash[0]);
	free(ss_hash[1]);
	printf("%d frames presented, %d saved\n", frames_seen, captures);
	if (getenv("HEADLESS_EXPECT_SHUTDOWN")) {
		printf("shutdown %s, process still running\n", shutdown_requested ? "requested" : "NOT requested");
		return shutdown_requested && !vfs_misses && !audio_bad ? 0 : 1;
	}
	if (state_bad)
		fprintf(stderr, "%d handed-over state problems\n", state_bad);
	if (getenv("HEADLESS_UNSEEN")) {
		if (frames_seen)
			fprintf(stderr, "%d frames drawn that nobody sees\n", frames_seen);
		captures = nwant;
	}
	return (getenv("HEADLESS_UNSEEN") ? !frames_seen : frames_seen > 0) && !frames_mute && captures == nwant && !blank && !ss_fail && !state_bad && !vk_errors && !dk_errors() && !mtl_errors() && !ups_errors && !d3d_errors() && !vfs_misses && !audio_bad ? 0 : 1;
}
