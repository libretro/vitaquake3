/* A frontend's side of libretro's deko3d interface over a stand-in for
 * deko3d: see frontend.h. The GPU is always as far behind as the sync
 * indexes let it: a frame has run by the time its index comes round again, and
 * not before, unless it is waited for. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <libretro_deko3d.h>

#include "model.h"
#include "frontend.h"
#ifdef DKSH2
#include "../../code/renderergl1/tr_dk_dksh2.h"
#else
#include "../../code/renderergl1/tr_dk_dksh.h"
#endif

#ifndef SHADERS
#define SHADERS "code/renderergl1/dk_shaders/"
#endif

#define MAX_SYNC 8

static DkDevice device;
static unsigned sync_count, sync_index, image_width, image_height, frames;
static DkImage last_image, shown[MAX_SYNC];
static DkFence last_fence, shown_fence[MAX_SYNC];
static unsigned waits_before, waits_run;
static bool have_image, have_shown[MAX_SYNC];
static int wrongs;
static struct retro_hw_render_interface_deko3d iface;

static void wrong(const char *what)
{
	if (wrongs++ < 20)
		fprintf(stderr, "deko3d frontend: %s\n", what);
}

static void set_image(void *handle, const struct retro_deko3d_image *image, const DkFence *acquire)
{
	(void)handle;
	if (!image) {
		have_image = false;
		model_holds(NULL);
		return;
	}
	if (!acquire || !model_fence_flushed(acquire))
		wrong("a picture handed over with no fence, or one of commands not on their way");
	if (image->x || image->y)
		wrong("a picture that does not begin where its image does");
	last_image = *image->image;
	if (acquire)
		last_fence = *acquire;
	image_width = image->width;
	image_height = image->height;
	have_image = true;
	model_holds(&last_image);
}
static uint32_t get_sync_index(void *handle) { (void)handle; return sync_index; }
static uint32_t get_sync_index_mask(void *handle) { (void)handle; return (1u << sync_count) - 1; }
/* (nothing, as in RetroArch: the index was waited for before retro_run) */
static void wait_sync_index(void *handle) { (void)handle; }

int dk_context_make(unsigned sync)
{
	static bool known;
	DkDeviceMaker maker;

	if (!known) {
		model_shader(dkr_dksh_vsh, sizeof(dkr_dksh_vsh), SHADERS "generic_vsh.glsl");
		model_shader(dkr_dksh_fsh, sizeof(dkr_dksh_fsh), SHADERS "generic_fsh.glsl");
		model_shader(dkr_dksh_light, sizeof(dkr_dksh_light), SHADERS "light_vsh.glsl");
		model_shader(dkr_dksh_fog, sizeof(dkr_dksh_fog), SHADERS "fog_vsh.glsl");
		model_shader(dkr_dksh_lightmapped_vsh, sizeof(dkr_dksh_lightmapped_vsh), SHADERS "lightmapped_vsh.glsl");
		model_shader(dkr_dksh_lightmapped_fsh, sizeof(dkr_dksh_lightmapped_fsh), SHADERS "lightmapped_fsh.glsl");
		model_shader(dkr_dksh_model, sizeof(dkr_dksh_model), SHADERS "model_vsh.glsl");
		model_shader(dkr_dksh_model_fog, sizeof(dkr_dksh_model_fog), SHADERS "model_fog_vsh.glsl");
		model_shader(dkr_dksh_bones, sizeof(dkr_dksh_bones), SHADERS "bones_vsh.glsl");
		model_shader(dkr_dksh_bones_fog, sizeof(dkr_dksh_bones_fog), SHADERS "bones_fog_vsh.glsl");
		known = true;
	}
	sync_count = sync < 1 || sync > MAX_SYNC ? 2 : sync;
	sync_index = 0;
	have_image = false;
	memset(have_shown, 0, sizeof(have_shown));
	dkDeviceMakerDefaults(&maker);
	maker.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
	device = dkDeviceCreate(&maker);
	if (!device)
		return 1;
	iface.interface_type = RETRO_HW_RENDER_INTERFACE_DEKO3D;
	iface.interface_version = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
	iface.handle = &iface;
	iface.device = device;
	iface.set_image = set_image;
	iface.get_sync_index = get_sync_index;
	iface.get_sync_index_mask = get_sync_index_mask;
	iface.wait_sync_index = wait_sync_index;
	printf("context: deko3d's stand-in, %u sync indexes\n", sync_count);
	return 0;
}

const void *dk_interface(void) { return device ? &iface : NULL; }

void dk_context_idle(void)
{
	unsigned i;
	model_run(0);
	for (i = 0; i < sync_count; i++) {
		if (have_shown[i])
			model_reads(&shown[i], false);
		have_shown[i] = false;
	}
}

void dk_context_gone(void)
{
	if (!device)
		return;
	if (have_image)
		wrong("the context went, and the frontend still has its picture");
	/* (says what is left on it) */
	dkDeviceDestroy(device);
	device = NULL;
	printf("deko3d: %u frames, %lu draws, %lu copies, %u memory blocks, %u waits for the GPU\n",
		frames, model_draws, model_copies, model_blocks, model_waits);
}

void dk_frame(unsigned w, unsigned h)
{
	frames++;
	if (!have_image) {
		wrong("a frame with no picture handed over");
		return;
	}
	if (w != image_width || h != image_height)
		wrong("a picture of another size than video_refresh was told");
	/* the frontend's queue reads the picture until its index comes round */
	shown[sync_index] = last_image;
	shown_fence[sync_index] = last_fence;
	have_shown[sync_index] = true;
	model_reads(&last_image, true);
	sync_index = (sync_index + 1) % sync_count;
	/* (as late as may be: all but the index that begins is still to be drawn) */
	if (have_shown[sync_index]) {
		model_run_to(&shown_fence[sync_index]);
		model_reads(&shown[sync_index], false);
	}
	have_shown[sync_index] = false;
	/* a load may wait for the GPU; a frame after frame of it is a core in step
	 * with it */
	waits_run = model_waits != waits_before ? waits_run + 1 : 0;
	waits_before = model_waits;
	if (waits_run == 4)
		wrong("the core waits for the GPU in every frame");
}

void dk_read(unsigned w, unsigned h, unsigned char *rgba)
{
	unsigned char *all;
	unsigned y;
	if (!have_image) {
		memset(rgba, 0, (size_t)w * h * 4);
		return;
	}
	all = (unsigned char *)malloc((size_t)image_width * image_height * 4);
	model_run(0);
	model_read_back(&last_image, all);
	for (y = 0; y < h; y++)
		memcpy(rgba + (size_t)y * w * 4, all + (size_t)y * image_width * 4, (size_t)w * 4);
	free(all);
}

int dk_errors(void) { return wrongs + (int)model_faults; }
