/* Minimal headless libretro frontend for hardware-rendered cores.
 *
 * Creates the GL or GLES context the core asks for on EGL's surfaceless
 * platform (Mesa llvmpipe needs no display or GPU), renders into an FBO it
 * lends the core, and saves chosen frames as binary PPM.
 *
 *   retro_headless <core.so> <content> <frames> <out-prefix> [frame...]
 *
 * Saves <out-prefix><frame>.ppm for every listed frame (or only the last),
 * and fails if any of them is a single flat colour. */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include "libretro.h"

#ifndef EGL_PLATFORM_SURFACELESS_MESA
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

static void (*p_glGenFramebuffers)(GLsizei, GLuint *);
static void (*p_glBindFramebuffer)(GLenum, GLuint);
static void (*p_glGenRenderbuffers)(GLsizei, GLuint *);
static void (*p_glBindRenderbuffer)(GLenum, GLuint);
static void (*p_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void (*p_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static GLenum (*p_glCheckFramebufferStatus)(GLenum);
static void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static const unsigned char *(*p_glGetString)(GLenum);

static struct retro_hw_render_callback hw;
static int have_hw;
static char sys_dir[1024];
static GLuint fbo;
static unsigned fb_w, fb_h;
static unsigned frame_no;
static int want[64], nwant;
static const char *out_prefix;
static int frames_seen, captures, blank;

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN && !getenv("HEADLESS_VERBOSE"))
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static uintptr_t get_fb(void) { return fbo; }
static retro_proc_address_t get_proc(const char *sym) { return (retro_proc_address_t)eglGetProcAddress(sym); }

static bool env_cb(unsigned cmd, void *data)
{
	switch (cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL) {
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = log_cb;
		return true;
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback *cb = data;
		/* Take the first context type asked for. */
		if (have_hw)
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
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
	case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK:
	case RETRO_ENVIRONMENT_SET_GEOMETRY:
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = sys_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
		*(int *)data = 3;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	default:
		return false;
	}
}

static void save_ppm(unsigned w, unsigned h)
{
	char path[1200];
	unsigned char *px = malloc((size_t)w * h * 4);
	FILE *f;
	unsigned y, x;

	p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
	p_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
	snprintf(path, sizeof(path), "%s%u.ppm", out_prefix, frame_no);
	f = fopen(path, "wb");
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for (y = 0; y < h; y++) {
		/* GL rows are bottom-up unless the core renders top-down. */
		const unsigned char *row = px + (size_t)(hw.bottom_left_origin ? h - 1 - y : y) * w * 4;
		for (x = 0; x < w; x++)
			fwrite(row + x * 4, 1, 3, f);
	}
	fclose(f);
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

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
	int i;
	(void)pitch;
	if (data != RETRO_HW_FRAME_BUFFER_VALID)
		return;
	frames_seen++;
	for (i = 0; i < nwant; i++)
		if ((unsigned)want[i] == frame_no)
			save_ppm(w, h);
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll_cb(void) {}
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id) { (void)p; (void)d; (void)i; (void)id; return 0; }

#define LOAD(lib, name) do { *(void **)&name = dlsym(lib, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); return 1; } } while (0)
#define GLPROC(var, sym) do { *(void **)&var = (void *)eglGetProcAddress(sym); if (!var) { fprintf(stderr, "no %s\n", sym); return 1; } } while (0)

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

	GLPROC(p_glGenFramebuffers, "glGenFramebuffers");
	GLPROC(p_glBindFramebuffer, "glBindFramebuffer");
	GLPROC(p_glGenRenderbuffers, "glGenRenderbuffers");
	GLPROC(p_glBindRenderbuffer, "glBindRenderbuffer");
	GLPROC(p_glRenderbufferStorage, "glRenderbufferStorage");
	GLPROC(p_glFramebufferRenderbuffer, "glFramebufferRenderbuffer");
	GLPROC(p_glCheckFramebufferStatus, "glCheckFramebufferStatus");
	GLPROC(p_glReadPixels, "glReadPixels");
	GLPROC(p_glGetString, "glGetString");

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

int main(int argc, char **argv)
{
	void *core;
	void (*retro_set_environment)(retro_environment_t);
	void (*retro_set_video_refresh)(retro_video_refresh_t);
	void (*retro_set_audio_sample)(retro_audio_sample_t);
	void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
	void (*retro_set_input_poll)(retro_input_poll_t);
	void (*retro_set_input_state)(retro_input_state_t);
	void (*retro_init)(void);
	void (*retro_deinit)(void);
	bool (*retro_load_game)(const struct retro_game_info *);
	void (*retro_unload_game)(void);
	void (*retro_get_system_av_info)(struct retro_system_av_info *);
	void (*retro_run)(void);
	struct retro_game_info game = { 0 };
	struct retro_system_av_info av;
	unsigned frames, i;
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
	LOAD(core, retro_init); LOAD(core, retro_deinit);
	LOAD(core, retro_load_game); LOAD(core, retro_unload_game);
	LOAD(core, retro_get_system_av_info); LOAD(core, retro_run);

	retro_set_environment(env_cb);
	retro_set_video_refresh(video_cb);
	retro_set_audio_sample(audio_cb);
	retro_set_audio_sample_batch(audio_batch_cb);
	retro_set_input_poll(input_poll_cb);
	retro_set_input_state(input_state_cb);
	retro_init();

	game.path = argv[2];
	if (!retro_load_game(&game)) {
		fprintf(stderr, "retro_load_game failed\n");
		return 1;
	}
	if (!have_hw) {
		fprintf(stderr, "core did not ask for a hardware context\n");
		return 1;
	}
	retro_get_system_av_info(&av);
	fb_w = av.geometry.max_width ? av.geometry.max_width : av.geometry.base_width;
	fb_h = av.geometry.max_height ? av.geometry.max_height : av.geometry.base_height;
	if (make_context())
		return 1;
	if (hw.context_reset)
		hw.context_reset();

	for (frame_no = 0; frame_no < frames; frame_no++)
		retro_run();

	retro_unload_game();
	retro_deinit();
	printf("%d frames presented, %d saved\n", frames_seen, captures);
	return frames_seen >= (int)frames && captures == nwant && !blank ? 0 : 1;
}
