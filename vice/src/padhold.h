/*
 * padhold.h - hold-to-warp and hold-to-rewind on an Xbox (XInput) pad.
 */

#ifndef VICE_PADHOLD_H
#define VICE_PADHOLD_H

/* call once per frame from the emulation thread */
void padhold_vsync(void);

#endif
