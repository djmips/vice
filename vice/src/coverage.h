/*
 * coverage.h - record every address the CPUs execute (VICE_COVER=<file>), see coverage.c
 */

#ifndef VICE_COVERAGE_H
#define VICE_COVERAGE_H

#include "types.h"

/* origin is the CPU's monitor memspace (e_comp_space, e_disk8_space, ...) */
void coverage_store(int origin, uint16_t addr, uint8_t op, uint8_t lo, uint8_t hi);
void coverage_fix_p2(int origin, uint8_t hi);
/* a C64 CPU store; io_mapped: $D000-$DFFF is I/O in the current memory config */
void coverage_write(uint16_t addr, int io_mapped);
/* a C64 CPU data read (not opcode fetches through LOAD_DUMMY): RAM reads, as for writes */
void coverage_read(uint16_t addr, int io_mapped);
/* every C64 instruction, with its registers: the TMNT loader log (L/E lines) */
void coverage_cpu(int origin, uint16_t pc, uint8_t x, uint8_t y, uint8_t sp);
/* c64mem.c (x64) / c64memsc.c (x64sc): whether $D000-$DFFF is I/O in the current memory config */
int c64mem_io_mapped(void);

#endif
