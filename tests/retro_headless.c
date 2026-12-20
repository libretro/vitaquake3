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
 * drawing would, which must not change the core's pictures. */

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
static unsigned ra_from, ra_to, ra_hidden;
static uint32_t *ss_hash[2];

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
		return !frontend_ctx;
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

static uint32_t frame_hash(unsigned w, unsigned h)
{
	unsigned char *px = malloc((size_t)w * h * 4);
	uint32_t hash = 2166136261u;
	size_t i;

	p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
	p_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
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

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
	int i;
	(void)pitch;
	if (data != RETRO_HW_FRAME_BUFFER_VALID)
		return;
	if (frontend_ctx)
		check_handed_state();
	frames_seen++;
	if (ss_to && !ss_stale && !ra_hidden && frame_no >= ss_from && frame_no < ss_to)
		ss_hash[ss_pass][frame_no - ss_from] = frame_hash(w, h);
	if (ra_hidden || (ss_pass == 1 && frame_no < ss_to))
		return;	/* replayed frames were captured the first time */
	for (i = 0; i < nwant; i++)
		if ((unsigned)want[i] == frame_no)
			save_ppm(w, h);
	if (frontend_ctx)
		leave_state();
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
	size_t (*retro_serialize_size)(void);
	bool (*retro_serialize)(void *, size_t);
	bool (*retro_unserialize)(const void *, size_t);
	struct retro_game_info game = { 0 };
	unsigned char *state = NULL, *again = NULL, *end[2] = { NULL, NULL };
	size_t state_size = 0, early_size = 0;
	int ss_fail = 0;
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
	LOAD(core, retro_serialize_size); LOAD(core, retro_serialize);
	LOAD(core, retro_unserialize);
	frontend_ctx = getenv("HEADLESS_FRONTEND_CONTEXT") != NULL;
	if (getenv("HEADLESS_RUNAHEAD")
		&& (sscanf(getenv("HEADLESS_RUNAHEAD"), "%u:%u", &ra_from, &ra_to) != 2
			|| ra_from >= ra_to || ra_to > frames)) {
		fprintf(stderr, "HEADLESS_RUNAHEAD wants N:M with N < M <= frames\n");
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

	/* run-ahead sizes its buffer before the first frame and keeps it */
	if (ss_to)
		early_size = retro_serialize_size();
	for (frame_no = 0; frame_no < frames; frame_no++) {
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
			if (retro_unserialize(state, state_size)) {
				fprintf(stderr, "savestate: a state from before a map change was accepted\n");
				ss_fail++;
			}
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
			if (retro_unserialize(again, state_size)) {
				fprintf(stderr, "savestate: a foreign state was accepted\n");
				ss_fail++;
			}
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
		}
		retro_run();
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

	retro_unload_game();
	retro_deinit();
	free(state);
	free(again);
	free(end[0]);
	free(end[1]);
	free(ss_hash[0]);
	free(ss_hash[1]);
	printf("%d frames presented, %d saved\n", frames_seen, captures);
	if (state_bad)
		fprintf(stderr, "%d handed-over state problems\n", state_bad);
	return frames_seen >= (int)frames && captures == nwant && !blank && !ss_fail && !state_bad ? 0 : 1;
}
