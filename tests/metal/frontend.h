/* The frontend's side of libretro's Metal interface, for retro_headless's
 * HEADLESS_METAL: over the stand-in for Metal (mtlsim.h), or on a Mac over
 * Metal itself. */
#ifndef TESTS_METAL_FRONTEND_H
#define TESTS_METAL_FRONTEND_H

/* @sync sync indexes. 0: made; -1: this machine has no Metal device. */
int mtl_context_make(unsigned sync);
/* The GPU done with everything, before the core lets go of its part */
void mtl_context_idle(void);
void mtl_context_gone(void);
/* What GET_HW_RENDER_INTERFACE gives; NULL with no context */
const void *mtl_interface(void);
/* video_refresh with a frame of @w x @h; @read if it will be looked at */
void mtl_frame(unsigned w, unsigned h, int read);
/* The picture handed over last, RGBA8, its top row first */
void mtl_read(unsigned w, unsigned h, unsigned char *rgba);
/* What was done wrong so far, each said on stderr */
int mtl_errors(void);

#endif
