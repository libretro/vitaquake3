/* A frontend's side of libretro's Metal interface: see frontend.h.
 *
 * It goes about frames as RetroArch's Metal driver does. The core's texture
 * is read on the queue the core draws on. The sync index moves on when a new
 * picture has been shown, and a picture stays the frontend's to draw from
 * until its index has come round again: one that the core drew into before
 * that fails the run.
 *
 *   HEADLESS_METAL=n       the number of sync indexes
 *   HEADLESS_METAL_SKIP=n  all but one frame in n are skipped, as in
 *                          fast-forward: not shown, the index held
 * and on the stand-in alone:
 *   HEADLESS_METAL_LAG=n   the GPU gets to a frame's commands n command
 *                          buffers later (2, or as many as there are indexes
 *                          less one), unless the frame is looked at
 *   MTLSIM_TILED=0         not an Apple GPU: depth is not in the tiles' memory
 * There, only the frames that are looked at are drawn; all are checked.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <libretro.h>
#include <libretro_metal.h>

#include "frontend.h"
#ifdef HAVE_MTLSIM
#include "mtlsim.h"
#else
extern id MTLCreateSystemDefaultDevice(void);
#endif

#define MAX_SYNC 8
#define FORMAT_RGBA8 70
#define FORMAT_BGRA8 80

typedef unsigned long nsuint;
typedef struct { nsuint width, height, depth; } mtl_size_t;
typedef struct { nsuint x, y, z; } mtl_origin_t;

static void (*msg)(void) = (void (*)(void))objc_msgSend;
#define SEL_(name) sel_registerName(name)
static id send(id o, const char *name) { return ((id (*)(id, SEL))msg)(o, SEL_(name)); }
static void release(id *o) { if (*o) send(*o, "release"); *o = NULL; }

static id device, queue, texture, readback;
static nsuint readback_size;
static struct retro_hw_render_interface_metal iface;
static unsigned sync_count = 3, sync_index, skip = 1, skipped, lag = 2;
static unsigned frames, shown_count, held;
static int fresh, wrongs;
/* the pictures the frontend may still draw from, by the index they came
 * under, and what each was then */
static struct { id tex; uint64_t was; unsigned w, h; } waiting[MAX_SYNC];

static void wrong(const char *what)
{
	if (wrongs++ < 20)
		fprintf(stderr, "Metal frontend: %s\n", what);
}

static unsigned from_env(const char *name, unsigned otherwise)
{
	const char *v = getenv(name);
	return v ? (unsigned)atoi(v) : otherwise;
}

/* The picture as the frontend draws it: a copy on the core's queue, waited
 * for. rgba or NULL; returns a hash of what the texture holds. */
static uint64_t read_texture(id tex, unsigned char *rgba, unsigned w, unsigned h)
{
	id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
	nsuint tw = ((nsuint (*)(id, SEL))msg)(tex, SEL_("width"));
	nsuint th = ((nsuint (*)(id, SEL))msg)(tex, SEL_("height"));
	nsuint format = ((nsuint (*)(id, SEL))msg)(tex, SEL_("pixelFormat"));
	uint64_t hash = 1469598103934665603ull;
	mtl_origin_t zero;
	mtl_size_t size;
	id cmd, blit;
	const unsigned char *px;
	nsuint i;

	if (w > tw || h > th || (format != FORMAT_RGBA8 && format != FORMAT_BGRA8)) {
		wrong("the core's texture is smaller than its frame, or of a format that is not a frame's");
		send(pool, "drain");
		return 0;
	}
	if (readback_size < (nsuint)w * h * 4) {
		release(&readback);
		readback_size = (nsuint)w * h * 4;
		readback = ((id (*)(id, SEL, nsuint, nsuint))msg)(device, SEL_("newBufferWithLength:options:"), readback_size, 0);
	}
	memset(&zero, 0, sizeof(zero));
	size.width = w; size.height = h; size.depth = 1;
	cmd  = send(queue, "commandBuffer");
	blit = send(cmd, "blitCommandEncoder");
	((void (*)(id, SEL, id, nsuint, nsuint, mtl_origin_t, mtl_size_t, id, nsuint, nsuint, nsuint))msg)(blit,
		SEL_("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
			"toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
		tex, 0, 0, zero, size, readback, 0, (nsuint)w * 4, (nsuint)w * h * 4);
	send(blit, "endEncoding");
	send(cmd, "commit");
	send(cmd, "waitUntilCompleted");
	px = (const unsigned char *)send(readback, "contents");
	for (i = 0; i < (nsuint)w * h * 4; i++)
		hash = (hash ^ px[i]) * 1099511628211ull;
	if (rgba) {
		memcpy(rgba, px, (size_t)w * h * 4);
		if (format == FORMAT_BGRA8)
			for (i = 0; i < (nsuint)w * h; i++) {
				unsigned char b = rgba[i * 4];
				rgba[i * 4] = rgba[i * 4 + 2];
				rgba[i * 4 + 2] = b;
			}
	}
	send(pool, "drain");
	return hash;
}

/* What a picture is, to hold it to: on the stand-in how often it was drawn
 * into, which says so for the frames that are not drawn too */
static uint64_t picture(id tex, unsigned w, unsigned h)
{
#ifdef HAVE_MTLSIM
	(void)w; (void)h;
	mtlsim_advance(queue, 0);
	return mtlsim_writes(tex);
#else
	return read_texture(tex, NULL, w, h);
#endif
}

static void set_texture(void *handle, void *tex)
{
	id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
	(void)handle;
	if (tex)
		send((id)tex, "retain");
	release(&texture);
	texture = (id)tex;
	fresh   = tex != NULL;
	send(pool, "drain");
}
static unsigned get_sync_index(void *handle) { (void)handle; return sync_index; }
static unsigned get_sync_index_mask(void *handle) { (void)handle; return (1u << sync_count) - 1; }
/* a frame is committed when video_refresh returns */
static void wait_sync_index(void *handle) { (void)handle; }

int mtl_context_make(unsigned sync)
{
	sync_count = sync < 1 || sync > MAX_SYNC ? 3 : sync;
	skip = from_env("HEADLESS_METAL_SKIP", 1);
	/* no later than the core has slots to go on with: one more than indexes */
	lag  = from_env("HEADLESS_METAL_LAG", sync_count > 2 ? 2 : sync_count - 1);
	sync_index = skipped = 0;
	fresh = 0;
	memset(waiting, 0, sizeof(waiting));
	if (!(device = MTLCreateSystemDefaultDevice())) {
		fprintf(stderr, "Metal frontend: this machine has no Metal device\n");
		return -1;
	}
	if (!(queue = send(device, "newCommandQueue")))
		return 1;
	iface.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
	iface.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
	iface.handle              = &iface;
	iface.device              = device;
	iface.command_queue       = queue;
	iface.set_texture         = set_texture;
	iface.get_sync_index      = get_sync_index;
	iface.get_sync_index_mask = get_sync_index_mask;
	iface.wait_sync_index     = wait_sync_index;
#ifdef HAVE_MTLSIM
	printf("context: Metal's stand-in, %u sync indexes, the GPU %u command buffers behind\n", sync_count, lag);
#else
	printf("context: Metal, %u sync indexes\n", sync_count);
#endif
	return 0;
}

const void *mtl_interface(void) { return device ? &iface : NULL; }

void mtl_frame(unsigned w, unsigned h, int read)
{
	frames++;
#ifdef HAVE_MTLSIM
	mtlsim_draw = read;
	mtlsim_advance(queue, read ? 0 : lag);
	mtlsim_draw = 0;
#else
	(void)read;
#endif
	if (!texture) {
		wrong("a frame with no picture handed over");
		return;
	}
	if (!fresh)
		return;             /* (the last one, again) */
	if (((nsuint (*)(id, SEL))msg)(texture, SEL_("width")) < w || ((nsuint (*)(id, SEL))msg)(texture, SEL_("height")) < h)
		wrong("a picture smaller than video_refresh was told");
	if (skip > 1 && ++skipped < skip)
		return;             /* not shown: the index stays, the picture is the newest all the same */
	skipped = 0;
	fresh   = 0;
	shown_count++;
	/* the frontend draws from it until its index has come round */
	send(texture, "retain");
	release(&waiting[sync_index].tex);
	waiting[sync_index].tex = texture;
	waiting[sync_index].w   = w;
	waiting[sync_index].h   = h;
	waiting[sync_index].was = picture(texture, w, h);
	sync_index = (sync_index + 1) % sync_count;
	/* video_refresh has committed its uses of the picture of the index it
	 * moves to: here they are */
	if (waiting[sync_index].tex) {
		held++;
		if (picture(waiting[sync_index].tex, waiting[sync_index].w, waiting[sync_index].h) != waiting[sync_index].was)
			wrong("a picture the frontend still draws from was drawn into");
		release(&waiting[sync_index].tex);
	}
}

void mtl_read(unsigned w, unsigned h, unsigned char *rgba)
{
	if (!texture) {
		memset(rgba, 0, (size_t)w * h * 4);
		return;
	}
#ifdef HAVE_MTLSIM
	mtlsim_draw = 1;
#endif
	read_texture(texture, rgba, w, h);
#ifdef HAVE_MTLSIM
	mtlsim_draw = 0;
#endif
}

/* What RetroArch's video driver does as it goes: its last frames are done */
void mtl_context_idle(void)
{
	unsigned i;
#ifdef HAVE_MTLSIM
	if (queue)
		mtlsim_advance(queue, 0);
#endif
	for (i = 0; i < MAX_SYNC; i++)
		release(&waiting[i].tex);
}

void mtl_context_gone(void)
{
	if (!device)
		return;
	if (texture) {
		wrong("the core's texture is still the frontend's after its context went");
		release(&texture);
	}
	release(&readback);
	readback_size = 0;
#ifdef HAVE_MTLSIM
	mtlsim_advance(queue, 0);
	/* the device and the queue are ours */
	if (mtlsim_alive() != 2) {
		fprintf(stderr, "Metal frontend: %u objects were never let go of\n", mtlsim_alive() - 2);
		wrongs++;
	}
	printf("metal: %u frames, %u shown, %u pictures held to what they were, %u triangles drawn, "
		"%u draws in a frame at most, %u samples away from any varying\n",
		frames, shown_count, held, mtlsim_triangles, mtlsim_most_draws, mtlsim_loose_samples);
	mtlsim_report();
#else
	printf("metal: %u frames, %u shown, %u pictures held to what they were\n", frames, shown_count, held);
#endif
	release(&queue);
	release(&device);
}

int mtl_errors(void)
{
#ifdef HAVE_MTLSIM
	return wrongs + (int)mtlsim_errors;
#else
	return wrongs;
#endif
}
