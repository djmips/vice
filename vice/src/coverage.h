/*
 * coverage.h - record every address the CPUs execute (VICE_COVER=<file>), see coverage.c
 */

#ifndef VICE_COVERAGE_H
#define VICE_COVERAGE_H

#include "types.h"

/* origin is the CPU's monitor memspace (e_comp_space, e_disk8_space, ...) */
void coverage_store(int origin, uint16_t addr, uint8_t op, uint8_t lo, uint8_t hi);
void coverage_fix_p2(int origin, uint8_t hi);

#endif
