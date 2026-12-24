/* The frontend's side of libretro's deko3d interface over the stand-in for
 * deko3d (model.c), for retro_headless's HEADLESS_DEKO3D. */
#ifndef TESTS_DEKO3D_FRONTEND_H
#define TESTS_DEKO3D_FRONTEND_H

/* @sync frames until an index comes round again, as many on the way to the
 * GPU. 0: made. */
int dk_context_make(unsigned sync);
/* The GPU done with everything, before the core lets go of its part */
void dk_context_idle(void);
void dk_context_gone(void);
/* What GET_HW_RENDER_INTERFACE gives; NULL with no context */
const void *dk_interface(void);
/* video_refresh with a frame of @w x @h */
void dk_frame(unsigned w, unsigned h);
/* The picture handed over last, RGBA8, its top row first */
void dk_read(unsigned w, unsigned h, unsigned char *rgba);
/* What was done wrong so far, each said on stderr */
int dk_errors(void);

#endif
