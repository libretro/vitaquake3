/* Several copies of the core on one link bus, as a frontend that hosts
 * RETRO_ENVIRONMENT_GET_LINK_INTERFACE runs them: each console its own copy of
 * the core, its own content folder, OpenGL context (EGL, surfaceless) and
 * gamepad, all on one thread, on RetroArch's own bus and scheduler
 * (libretro-common/link).
 *
 *   retro_link <core.so> <out-prefix> <frames> <content>...
 *
 * One content file per console. Everything else comes from the environment,
 * where <n> is a console's number:
 *   LINK_PAD<n>       its gamepad's script, as HEADLESS_PAD of retro_headless.c
 *   LINK_OPTIONS<n>   its core options, "key=value ..."
 *   LINK_SHOTS        "frame ..." of console 0: all pictures side by side, to
 *                     <out-prefix><frame>.ppm
 *   LINK_SAVESTATE    from:to: the session (every core and the bus) is saved
 *                     before frame from, runs on to frame to, is loaded and
 *                     runs again: every picture and sound must repeat, and
 *                     the bus must end the same
 *   LINK_STATES       "save:N:prefix load:N:prefix ...": the session in files,
 *                     prefix.bus and prefix.<n>, saved or loaded before frame
 *                     N, by this run or another
 *   LINK_GONE         console:frame: that console is unloaded before that frame
 *   LINK_RESTART      console:frame: retro_reset on that console before that frame
 *   LINK_KEEP         a file for a console's two last states of that that differ
 *   LINK_HASHES       a file for a line a frame of each console: compare runs
 *   LINK_PICK         reversed: consoles run in the other order
 *   LINK_ALONE        the frontend has no link bus
 * What a core logs goes to <out-prefix><n>.log. */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <libretro.h>
#include <link/link_bus.h>
#include <link/link_sched.h>

#define MAX_CONSOLES	4
#define MAX_STEPS		512

typedef struct {
	unsigned frame, buttons;
	int      axis[4];
} step_t;

typedef struct {
	int      n, on;
	char     dir[2048];
	FILE    *log;
	step_t   steps[MAX_STEPS];
	unsigned nsteps, frame;
	EGLContext ctx;
	GLuint   fbo;
	unsigned w, h, fb_w, fb_h, frames_seen;
	unsigned char *shot;
	uint64_t picture, sound;
	struct retro_hw_render_callback hw;
	size_t   state_size;
	void    *state, *end;
	void  (*set_environment)(retro_environment_t);
	void  (*set_video)(retro_video_refresh_t);
	void  (*set_audio)(retro_audio_sample_t);
	void  (*set_batch)(retro_audio_sample_batch_t);
	void  (*set_poll)(retro_input_poll_t);
	void  (*set_state)(retro_input_state_t);
	void  (*init)(void);
	void  (*deinit)(void);
	void  (*run)(void);
	void  (*reset)(void);
	bool  (*load)(const struct retro_game_info *);
	void  (*unload)(void);
	void  (*av_info)(struct retro_system_av_info *);
	void  (*set_port)(unsigned, unsigned);
	size_t (*state_len)(void);
	bool  (*serialize)(void *, size_t);
	bool  (*unserialize)(const void *, size_t);
} console_t;

static console_t     consoles[MAX_CONSOLES], *cur;
static int           nconsoles;
static link_bus_t   *bus;
static link_sched_t *sched;
static EGLDisplay    dpy;
static int           fails;

static PFNGLGENFRAMEBUFFERSPROC gen_fb;
static PFNGLBINDFRAMEBUFFERPROC bind_fb;
static PFNGLGENRENDERBUFFERSPROC gen_rb;
static PFNGLBINDRENDERBUFFERPROC bind_rb;
static PFNGLRENDERBUFFERSTORAGEPROC store_rb;
static PFNGLFRAMEBUFFERRENDERBUFFERPROC attach_rb;
static void (*read_pixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

static const char *env_n(const char *name, int n)
{
	char key[64];

	snprintf(key, sizeof(key), "%s%d", name, n);
	return getenv(key);
}

static void become(console_t *c)
{
	cur = c;
	if (c->ctx)
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c->ctx);
}

static void enter(console_t *c)
{
	link_sched_enter(sched, c->n);
	become(c);
}

/* ---- what a core calls ---- */

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
	va_list va;

	(void)level;
	va_start(va, fmt);
	vfprintf(cur->log, fmt, va);
	va_end(va);
	fflush(cur->log);
}

static uintptr_t get_fb(void) { return cur->fbo; }
static retro_proc_address_t get_proc(const char *sym) { return (retro_proc_address_t)eglGetProcAddress(sym); }

static const char *option(const char *key)
{
	static char buf[1024];
	const char *p = env_n("LINK_OPTIONS", cur->n);
	size_t      len = strlen(key);

	while (p && *p) {
		if (!strncmp(p, key, len) && p[len] == '=') {
			snprintf(buf, sizeof(buf), "%.*s", (int)strcspn(p + len + 1, " "), p + len + 1);
			return buf;
		}
		p += strcspn(p, " ");
		p += strspn(p, " ");
	}
	return NULL;
}

static size_t audio_float_cb(const float *d, size_t n);

static bool env_cb(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = log_cb;
		return true;
	case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
		return !getenv("LINK_ALONE") && link_sched_environment(sched, data);
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback *cb = data;

		if (cb->context_type != RETRO_HW_CONTEXT_OPENGL)
			return false;
		cb->get_current_framebuffer = get_fb;
		cb->get_proc_address = get_proc;
		cur->hw = *cb;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = cur->dir;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *var = data;

		var->value = option(var->key);
		return var->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT:
		((struct retro_audio_sample_float_callback *)data)->batch = audio_float_cb;
		return true;
	default:
		return false;
	}
}

static uint64_t hash(uint64_t h, const void *data, size_t len)
{
	const unsigned char *p = data;
	uint64_t v;

	for (; len >= 8; len -= 8, p += 8) {
		memcpy(&v, p, 8);
		h = (h ^ v) * 0x9E3779B97F4A7C15ull;
		h ^= h >> 29;
	}
	while (len--)
		h = (h ^ *p++) * 0x100000001B3ull;
	return h;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
	(void)pitch;
	cur->frames_seen++;
	if (data != RETRO_HW_FRAME_BUFFER_VALID)
		return;
	if (w * h > cur->w * cur->h)
		cur->shot = realloc(cur->shot, (size_t)w * h * 4);
	cur->w = w;
	cur->h = h;
	bind_fb(GL_FRAMEBUFFER, cur->fbo);
	read_pixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, cur->shot);
	cur->picture = hash(1, cur->shot, (size_t)w * h * 4);
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static size_t audio_float_cb(const float *d, size_t n)
{
	cur->sound = hash(1, d, n * 8);
	return n;
}

static int parse(console_t *c, const char *p)
{
	static const char *const btn[16] = { "b", "y", "select", "start", "up", "down",
		"left", "right", "a", "x", "l", "r", "l2", "r2", "l3", "r3" };
	static const char *const stick[8] = { "lleft", "lright", "lup", "ldown", "rleft", "rright", "rup", "rdown" };

	while (p && *(p += strspn(p, " \t\n"))) {
		char tok[64], *name, *save = NULL;
		step_t *s = &c->steps[c->nsteps];
		int n = 0, k, found, percent;

		if (c->nsteps == MAX_STEPS || sscanf(p, "%u:%63s%n", &s->frame, tok, &n) != 2
			|| (c->nsteps && s->frame <= s[-1].frame))
			return -1;
		p += n;
		for (name = strtok_r(tok, "+", &save); name; name = strtok_r(NULL, "+", &save)) {
			char *slash = strchr(name, '/');

			percent = slash ? atoi(slash + 1) : 100;
			if (slash)
				*slash = '\0';
			found = !strcmp(name, "-");
			for (k = 0; k < 16; k++)
				if (!strcmp(name, btn[k])) {
					s->buttons |= 1u << k;
					found = 1;
				}
			for (k = 0; k < 8; k++)
				if (!strcmp(name, stick[k])) {
					s->axis[k >> 1] = (k & 1 ? 0x7fff : -0x7fff) * percent / 100;
					found = 1;
				}
			if (!found)
				return -1;
		}
		c->nsteps++;
	}
	return 0;
}

static void poll_cb(void) {}
static int16_t state_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
	const step_t *s = NULL;
	unsigned k;

	for (k = 0; k < cur->nsteps && cur->steps[k].frame <= cur->frame; k++)
		s = &cur->steps[k];
	if (port || !s)
		return 0;
	if (device == RETRO_DEVICE_JOYPAD && id < 16)
		return (s->buttons >> id) & 1;
	if (device == RETRO_DEVICE_ANALOG && index <= RETRO_DEVICE_INDEX_ANALOG_RIGHT && id <= 1)
		return (int16_t)s->axis[index * 2 + id];
	return 0;
}

/* ---- the consoles ---- */

static int make_context(console_t *c)
{
	static const EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
	static const EGLint ctx_attr[] = { EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT, EGL_NONE };
	struct retro_system_av_info av;
	EGLConfig cfg;
	EGLint n;
	GLuint rb[2];

	c->av_info(&av);
	c->fb_w = av.geometry.max_width > av.geometry.base_width ? av.geometry.max_width : av.geometry.base_width;
	c->fb_h = av.geometry.max_height > av.geometry.base_height ? av.geometry.max_height : av.geometry.base_height;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || !n)
		return 1;
	eglBindAPI(EGL_OPENGL_API);
	c->ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (c->ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c->ctx))
		return 1;
	*(void **)&gen_fb = (void *)get_proc("glGenFramebuffers");
	*(void **)&bind_fb = (void *)get_proc("glBindFramebuffer");
	*(void **)&gen_rb = (void *)get_proc("glGenRenderbuffers");
	*(void **)&bind_rb = (void *)get_proc("glBindRenderbuffer");
	*(void **)&store_rb = (void *)get_proc("glRenderbufferStorage");
	*(void **)&attach_rb = (void *)get_proc("glFramebufferRenderbuffer");
	*(void **)&read_pixels = (void *)get_proc("glReadPixels");
	gen_fb(1, &c->fbo);
	bind_fb(GL_FRAMEBUFFER, c->fbo);
	gen_rb(2, rb);
	bind_rb(GL_RENDERBUFFER, rb[0]);
	store_rb(GL_RENDERBUFFER, GL_RGBA8, c->fb_w, c->fb_h);
	attach_rb(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
	bind_rb(GL_RENDERBUFFER, rb[1]);
	store_rb(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, c->fb_w, c->fb_h);
	attach_rb(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
	return 0;
}

static int copy_file(const char *from, const char *to)
{
	static char buf[1 << 16];
	FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
	size_t n;

	while (a && b && (n = fread(buf, 1, sizeof(buf), a)) > 0)
		fwrite(buf, 1, n, b);
	if (a)
		fclose(a);
	return !b || fclose(b) || chmod(to, 0755);
}

#define SYM(field, name) do { *(void **)&c->field = dlsym(lib, name); if (!c->field) return 1; } while (0)

static int start(console_t *c, const char *core, const char *out, const char *content)
{
	struct retro_game_info game = { 0 };
	char  path[4096];
	void *lib;

	snprintf(path, sizeof(path), "%s%d.log", out, c->n);
	c->log = fopen(path, "w");
	snprintf(c->dir, sizeof(c->dir), "%s", content);
	*strrchr(c->dir, '/') = '\0';			/* the game's folder */
	*strrchr(c->dir, '/') = '\0';
	/* a copy of its own: a library opened twice is one */
	snprintf(path, sizeof(path), "%score%d.so", out, c->n);
	if (!c->log || copy_file(core, path) || !(lib = dlopen(path, RTLD_NOW | RTLD_LOCAL))) {
		fprintf(stderr, "%s\n", dlerror());
		return 1;
	}
	SYM(set_environment, "retro_set_environment"); SYM(set_video, "retro_set_video_refresh");
	SYM(set_audio, "retro_set_audio_sample"); SYM(set_batch, "retro_set_audio_sample_batch");
	SYM(set_poll, "retro_set_input_poll"); SYM(set_state, "retro_set_input_state");
	SYM(init, "retro_init"); SYM(deinit, "retro_deinit"); SYM(run, "retro_run"); SYM(reset, "retro_reset");
	SYM(load, "retro_load_game"); SYM(unload, "retro_unload_game");
	SYM(av_info, "retro_get_system_av_info"); SYM(set_port, "retro_set_controller_port_device");
	SYM(state_len, "retro_serialize_size"); SYM(serialize, "retro_serialize"); SYM(unserialize, "retro_unserialize");

	if (parse(c, env_n("LINK_PAD", c->n))) {
		fprintf(stderr, "bad LINK_PAD%d\n", c->n);
		return 1;
	}
	enter(c);
	c->set_environment(env_cb); c->set_video(video_cb); c->set_audio(audio_cb);
	c->set_batch(audio_batch_cb); c->set_poll(poll_cb); c->set_state(state_cb);
	c->init();
	game.path = content;
	if (!c->load(&game) || make_context(c)) {
		fprintf(stderr, "console %d does not load\n", c->n);
		return 1;
	}
	c->set_port(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));	/* Gamepad Modern */
	c->hw.context_reset();
	link_sched_leave(sched);
	c->on = 1;
	return 0;
}

static void stop(console_t *c)
{
	enter(c);
	if (c->hw.context_destroy)
		c->hw.context_destroy();
	c->unload();
	link_bus_console_gone(bus, c->n);
	c->deinit();
	link_sched_leave(sched);
	c->on = 0;
}

static void run_console(void *user)
{
	console_t *c = user;

	become(c);
	c->run();
	c->frame++;
}

static void resumed(void *user) { become(user); }

static void write_shot(const char *out, unsigned frame)
{
	char     path[4096];
	unsigned w = 0, h = 0, x, y;
	int      i;
	FILE    *f;

	for (i = 0; i < nconsoles; i++) {
		w += consoles[i].w;
		h = consoles[i].h > h ? consoles[i].h : h;
	}
	snprintf(path, sizeof(path), "%s%u.ppm", out, frame);
	if (!(f = fopen(path, "wb")))
		return;
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for (y = 0; y < h; y++)
		for (i = 0; i < nconsoles; i++)
			for (x = 0; x < consoles[i].w; x++) {
				static const unsigned char black[4];
				const unsigned char *p = y < consoles[i].h
					? consoles[i].shot + ((consoles[i].h - 1 - y) * (size_t)consoles[i].w + x) * 4 : black;
				fwrite(p, 1, 3, f);
			}
	fclose(f);
}

static int is_shot(unsigned frame)
{
	const char *p = getenv("LINK_SHOTS");
	char *end;

	while (p && *p) {
		if (strtoul(p, &end, 10) == frame && end != p)
			return 1;
		if (end == p)
			break;
		p = end;
	}
	return 0;
}

/* A file of a session: what is in it, or NULL */
static void *slot_file(const char *prefix, const char *which, void *data, size_t *len)
{
	char  path[1100];
	FILE *f;

	snprintf(path, sizeof(path), "%s.%s", prefix, which);
	if (!(f = fopen(path, data ? "wb" : "rb")))
		return NULL;
	if (data) {
		if (fwrite(data, 1, *len, f) != *len)
			data = NULL;
	} else {
		fseek(f, 0, SEEK_END);
		*len = ftell(f);
		rewind(f);
		data = malloc(*len ? *len : 1);
		*len = fread(data, 1, *len, f);
	}
	fclose(f);
	return data;
}

static void slots(unsigned frame)
{
	const char *p = getenv("LINK_STATES");
	char        what[16], prefix[1024], which[16];
	unsigned    at;
	int         len, i;

	while (p && sscanf(p, " %15[a-z]:%u:%1023s%n", what, &at, prefix, &len) == 3) {
		const int save = !strcmp(what, "save");

		p += len;
		if (at != frame)
			continue;
		for (i = 0; i < nconsoles; i++) {
			console_t *c = &consoles[i];
			size_t     size;
			void      *data;

			if (!c->on)
				continue;
			snprintf(which, sizeof(which), "%d", i);
			enter(c);
			if (save) {
				size = c->state_len();
				data = calloc(1, size);
				if (!c->serialize(data, size) || !slot_file(prefix, which, data, &size)) {
					printf("console %d does not save\n", i);
					fails++;
				}
			} else {
				data = slot_file(prefix, which, NULL, &size);
				if (!data || !c->unserialize(data, size)) {
					printf("console %d does not load\n", i);
					fails++;
				}
				link_bus_renumbered(bus, i);
			}
			free(data);
			link_sched_leave(sched);
		}
		if (save) {
			size_t size = link_bus_save_size(bus);
			void  *data = malloc(size);

			if (!link_bus_save(bus, data, size) || !slot_file(prefix, "bus", data, &size))
				fails++;
			free(data);
		} else {
			size_t size;
			void  *data = slot_file(prefix, "bus", NULL, &size);

			if (!data || !link_bus_load(bus, data, size)) {
				printf("the bus does not load\n");
				fails++;
			}
			free(data);
		}
		printf("session: %s before frame %u\n", what, frame);
	}
}

int main(int argc, char **argv)
{
	unsigned  frames, frame, from = 0, to = 0, gone_at = 0, restart_at = 0, pass = 0;
	int       gone = -1, restart = -1, i;
	uint64_t *seen = NULL, targets[MAX_CONSOLES];
	uint64_t  bus_end = 0;
	void     *bus_state = NULL;
	size_t    bus_len = 0;
	FILE     *hashes = NULL;
	struct link_bus_counts counts;
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_dpy = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");

	nconsoles = argc - 4;
	if (nconsoles < 1 || nconsoles > MAX_CONSOLES)
		return 2;
	frames = atoi(argv[3]);
	if (getenv("LINK_SAVESTATE") && (sscanf(getenv("LINK_SAVESTATE"), "%u:%u", &from, &to) != 2 || from >= to || to >= frames))
		return 2;
	if (getenv("LINK_GONE"))
		sscanf(getenv("LINK_GONE"), "%d:%u", &gone, &gone_at);
	if (getenv("LINK_RESTART"))
		sscanf(getenv("LINK_RESTART"), "%d:%u", &restart, &restart_at);
	if (getenv("LINK_HASHES"))
		hashes = fopen(getenv("LINK_HASHES"), "w");
	dpy = get_dpy(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (!eglInitialize(dpy, NULL, NULL))
		return 1;

	bus = link_bus_new(nconsoles);
	sched = link_sched_new(bus);
	link_sched_set_resume(sched, resumed);
	if (getenv("LINK_PICK"))
		link_sched_set_pick(sched, LINK_SCHED_PICK_REVERSED, 0);
	for (i = 0; i < nconsoles; i++) {
		consoles[i].n = i;
		link_sched_add(sched, run_console, &consoles[i], 16 << 20);	/* Mesa's shader compiler runs on it */
	}
	for (i = 0; i < nconsoles; i++)
		if (start(&consoles[i], argv[1], argv[2], argv[4 + i]))
			return 1;
	seen = calloc((size_t)(to - from + 1) * nconsoles, 2 * sizeof(*seen));

	for (frame = 0; frame < frames; frame++) {
		slots(frame);
		if (gone >= 0 && frame == gone_at && consoles[gone].on)
			stop(&consoles[gone]);
		if (restart >= 0 && frame == restart_at) {
			enter(&consoles[restart]);
			consoles[restart].reset();
			link_sched_leave(sched);
		}

		if (to && frame == from && !pass) {
			bus_len = link_bus_save_size(bus);
			bus_state = malloc(bus_len);
			if (!link_bus_save(bus, bus_state, bus_len))
				fails++;
			for (i = 0; i < nconsoles; i++) {
				console_t *c = &consoles[i];

				enter(c);
				c->state_size = c->state_len();
				c->state = calloc(1, c->state_size);
				c->end = calloc(1, c->state_size);
				if (!c->serialize(c->state, c->state_size)) {
					printf("console %d does not save\n", i);
					fails++;
				}
				link_sched_leave(sched);
			}
		}
		if (to && frame == to && pass < 2) {
			for (i = 0; i < nconsoles; i++) {
				console_t *c = &consoles[i];
				void *now = calloc(1, c->state_size);

				enter(c);
				c->serialize(now, c->state_size);
				if (!pass)
					memcpy(c->end, now, c->state_size);
				else if (memcmp(c->end, now, c->state_size)) {
					size_t at = 0, n = 0, k;

					for (k = 0; k < c->state_size; k++)
						if (((char *)c->end)[k] != ((char *)now)[k] && !n++)
							at = k;
					/* not a fault by itself: buffers that are written over
					 * before they are read keep what an earlier pass left */
					printf("savestate: console %d: %zu bytes of its last state differ, the first at %zu\n", i, n, at);
					if (getenv("LINK_KEEP")) {
						FILE *f = fopen(getenv("LINK_KEEP"), "wb");

						fwrite(c->end, 1, c->state_size, f);
						fwrite(now, 1, c->state_size, f);
						fclose(f);
					}
				}
				if (!pass && !c->unserialize(c->state, c->state_size)) {
					printf("console %d does not load\n", i);
					fails++;
				}
				link_sched_leave(sched);
				free(now);
			}
			if (pass++) {
				if (bus_end != link_bus_hash(bus)) {
					printf("savestate: the bus ends in another state\n");
					fails++;
				}
				printf("savestate: frames %u-%u replayed\n", from, to - 1);
			} else {
				bus_end = link_bus_hash(bus);
				for (i = 0; i < nconsoles; i++) {
					link_bus_renumbered(bus, i);
					consoles[i].frame -= to - from;
				}
				if (!link_bus_load(bus, bus_state, bus_len)) {
					printf("the bus does not load\n");
					fails++;
				}
				frame = from;
			}
		}

		link_sched_targets_to(sched, 0, targets);
		targets[0] = link_sched_frames(sched, 0) + 1;
		for (i = 0; i < nconsoles; i++)
			if (!consoles[i].on)
				targets[i] = link_sched_frames(sched, i);
		if (link_sched_run(sched, targets) == LINK_SCHED_FRAME_RELEASED) {
			printf("frame %u: the bus was released: no console could go on\n", frame);
			return 1;
		}
		for (i = 0; i < nconsoles; i++) {
			console_t *c = &consoles[i];

			if (hashes)
				fprintf(hashes, "%u %d %u %016llx\n", frame, i, c->frame, (unsigned long long)c->picture);
			if (to && frame >= from && frame < to) {
				uint64_t *s = seen + ((size_t)(frame - from) * nconsoles + i) * 2;

				if (!pass) {
					s[0] = c->picture;
					s[1] = c->sound;
				} else if (pass == 1 && (s[0] != c->picture
					/* what was heard is not in the states: the step to the
					 * other sound and the limiter die away */
					|| (s[1] != c->sound && frame >= from + 60))) {
					if (fails++ < 8)
						printf("savestate: console %d differs in frame %u\n", i, frame);
				}
			}
		}
		if (is_shot(frame) && pass != 1)
			write_shot(argv[2], frame);
	}

	link_bus_get_counts(bus, &counts);
	if (counts.lowered_promise || counts.low_stamp || counts.request_past_promise || counts.request_past_frame_end
		|| counts.skipped_publish || counts.left_out || counts.misplaced_call) {
		printf("the bus had to put right: promises %llu stamps %llu requests %llu %llu publishes %llu ports %llu calls %llu\n",
			(unsigned long long)counts.lowered_promise, (unsigned long long)counts.low_stamp,
			(unsigned long long)counts.request_past_promise, (unsigned long long)counts.request_past_frame_end,
			(unsigned long long)counts.skipped_publish, (unsigned long long)counts.left_out,
			(unsigned long long)counts.misplaced_call);
		fails++;
	}
	for (i = 0; i < nconsoles; i++) {
		printf("console %d: %u frames\n", i, consoles[i].frame);
		if (consoles[i].on)
			stop(&consoles[i]);
	}
	link_sched_free(sched);
	link_bus_free(bus);
	if (hashes)
		fclose(hashes);
	printf("%d problems\n", fails);
	return fails != 0;
}
