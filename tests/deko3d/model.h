/* A stand-in for deko3d's library, for the renderer's test off the
 * console: what a host asks of it beside deko3d.h (see model.c). */
#ifndef TESTS_DEKO3D_MODEL_H
#define TESTS_DEKO3D_MODEL_H

#include <stddef.h>
#include <deko3d.h>

/* A shader there is: its DKSH, and the GLSL it was made of. Before
 * dkShaderInitialize. */
void model_shader(const void *dksh, size_t size, const char *path);

/* The GPU does nothing by itself: this runs what has been flushed, but
 * for the last @behind submissions. A fence waited for runs it as well. */
void model_run(unsigned behind);
/* And this what @fence was signalled after, that not being a wait */
void model_run_to(const DkFence *fence);

/* The frontend's queue reads @image: rendering into it is a fault, and
 * so is its memory going */
void model_reads(const DkImage *image, bool on);
/* The frontend may show @image again: its memory going is a fault.
 * NULL: it holds none */
void model_holds(const DkImage *image);

/* Whether @fence stands for commands the queue was flushed of */
bool model_fence_flushed(const DkFence *fence);

/* The picture in @image, RGBA8, its first row first */
void model_read_back(const DkImage *image, void *rgba);

/* What was done wrong, each said on stderr */
extern unsigned model_faults;
extern unsigned model_waits, model_blocks, model_blocks_live;
extern unsigned long model_copies, model_draws;

#endif
