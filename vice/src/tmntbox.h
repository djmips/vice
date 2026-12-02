/*
 * tmntbox.h - collision boxes of the C64 TMNT (1990) drawn over the picture, see tmntbox.c
 */

#ifndef VICE_TMNTBOX_H
#define VICE_TMNTBOX_H

#include "types.h"

extern int tmntbox_on;

/* the C64 CPU is about to run the instruction at pc */
void tmntbox_exec(uint16_t pc, uint8_t y);

/* the VIC-II finished raster line `line`; buf is that line's pixels (colour indices),
   buf[x + xoff] is sprite X coordinate x */
void tmntbox_line(unsigned int line, uint8_t *buf, int buf_size, uint8_t d011, uint8_t d016);

/* the pad's Back button */
void tmntbox_toggle(void);

/* the tick profiler (VICE_TMNTPROF=<file.csv>), see tmntbox.c */
extern int tmntprof_on;
extern CLOCK tmntprof_stolen;                             /* VIC-II stolen cycles, a running total */
void tmntprof_exec(uint16_t pc, uint8_t sp, CLOCK clk);   /* every instruction */
void tmntprof_int(uint8_t sp);                            /* an interrupt is taken */
void tmntprof_rti(uint8_t sp);                            /* RTI starts */

#endif
