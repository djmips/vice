/*
 * coverage.c - record every address the CPUs execute, with its opcode bytes.
 *
 * Set VICE_COVER=<file> to turn it on. Each instruction address is written to
 * the file once per distinct set of opcode bytes, as a line
 *     c ADDR OPBYTES      (the C64)
 *     8 ADDR OPBYTES      (drive 8)
 * ADDR is 4 hex digits; OPBYTES is 6 hex digits, the opcode and its operand
 * bytes, with the bytes past the instruction's length as 00. Code that is
 * overlaid by other code at the same address gives one line per version.
 *
 * Cost while running: one table lookup and one compare per instruction. Only
 * new lines are written: they collect in memory and are appended to the file
 * (never rewritten) about every 2^22 instructions (about 4 s of C64 time) and
 * at exit.
 */

#include "vice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coverage.h"
#include "monitor.h"

#define COV_SIGS 16                 /* opcode-byte versions kept per address */
#define COV_SPACES 2                /* 0 = C64, 1 = drive 8 */
#define COV_FLUSH_MASK 0x3fffff     /* write the new lines every 2^22 instructions */

static const uint8_t oplen[256] = {
/*        0 1 2 3 4 5 6 7 8 9 A B C D E F */
/* 0 */   1,2,1,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* 1 */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* 2 */   3,2,1,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* 3 */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* 4 */   1,2,1,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* 5 */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* 6 */   1,2,1,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* 7 */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* 8 */   2,2,2,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* 9 */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* A */   2,2,2,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* B */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* C */   2,2,2,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* D */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
/* E */   2,2,2,2,2,2,2,2,1,2,1,2,3,3,3,3,
/* F */   2,2,1,2,2,2,2,2,1,3,1,3,3,3,3,3,
};
static const uint32_t lenmask[4] = { 0, 0xff, 0xffff, 0xffffff };

/* seen[space][addr][i]: an opcode-byte version recorded, | 0x1000000 so 0 is empty */
static uint32_t (*seen)[0x10000][COV_SIGS];
static int state;                   /* 0 not started, 1 on, -1 off */
static FILE *out;
static char *buf;                   /* new lines not written yet */
static size_t buf_len, buf_size;
static uint32_t count, overflow;

/* the instruction fetched last, per space: recorded at the next fetch, so the
   JSR operand fix-up (coverage_fix_p2) lands first */
static int pend_valid[COV_SPACES];
static uint16_t pend_addr[COV_SPACES];
static uint32_t pend_sig[COV_SPACES];

static void cov_flush(void)
{
    if (out != NULL && buf_len > 0) {
        fwrite(buf, 1, buf_len, out);
        fflush(out);
        buf_len = 0;
    }
}

static void cov_add(int space, uint16_t addr, uint32_t sig)
{
    uint32_t *s = seen[space][addr];
    uint32_t v = sig | 0x1000000;
    int i;

    for (i = 0; i < COV_SIGS; i++) {
        if (s[i] == v) {
            return;
        }
        if (s[i] == 0) {
            s[i] = v;
            if (buf_len + 16 > buf_size) {
                char *nb = realloc(buf, buf_size * 2);
                if (nb == NULL) {
                    return;
                }
                buf = nb;
                buf_size *= 2;
            }
            buf_len += (size_t)sprintf(buf + buf_len, "%c %04x %06x\n",
                                       space ? '8' : 'c', (unsigned)addr, (unsigned)sig);
            return;
        }
    }
    overflow++;
}

static void cov_exit(void)
{
    int sp;

    if (state != 1) {
        return;
    }
    for (sp = 0; sp < COV_SPACES; sp++) {
        if (pend_valid[sp]) {
            cov_add(sp, pend_addr[sp], pend_sig[sp]);
            pend_valid[sp] = 0;
        }
    }
    cov_flush();
    if (overflow) {
        fprintf(out, "# %u fetches had more than %d opcode versions at one address\n",
                (unsigned)overflow, COV_SIGS);
    }
    fclose(out);
    out = NULL;
    state = -1;
}

static int cov_start(void)
{
    const char *path = getenv("VICE_COVER");

    state = -1;
    if (path == NULL || path[0] == 0) {
        return 0;
    }
    seen = calloc(COV_SPACES, sizeof *seen);
    buf_size = 1 << 16;
    buf = malloc(buf_size);
    out = fopen(path, "ab");
    if (seen == NULL || buf == NULL || out == NULL) {
        fprintf(stderr, "coverage: cannot start (%s)\n", path);
        return 0;
    }
    atexit(cov_exit);
    state = 1;
    return 1;
}

void coverage_store(int origin, uint16_t addr, uint8_t op, uint8_t lo, uint8_t hi)
{
    int sp;

    if (state != 1) {
        if (state != 0 || !cov_start()) {
            return;
        }
    }
    if (origin == e_comp_space) {
        sp = 0;
    } else if (origin == e_disk8_space) {
        sp = 1;
    } else {
        return;
    }

    if (pend_valid[sp]) {
        uint32_t v = pend_sig[sp] | 0x1000000;
        if (seen[sp][pend_addr[sp]][0] != v) {      /* the usual case is the first test */
            cov_add(sp, pend_addr[sp], pend_sig[sp]);
        }
    }
    pend_valid[sp] = 1;
    pend_addr[sp] = addr;
    pend_sig[sp] = ((uint32_t)op << 16 | (uint32_t)lo << 8 | hi) & ~(lenmask[3 - oplen[op]]) ;

    if ((++count & COV_FLUSH_MASK) == 0) {
        cov_flush();
    }
}

void coverage_fix_p2(int origin, uint8_t hi)
{
    int sp = origin == e_comp_space ? 0 : origin == e_disk8_space ? 1 : -1;

    if (state == 1 && sp >= 0 && pend_valid[sp]) {
        pend_sig[sp] = (pend_sig[sp] & 0xffff00) | hi;
    }
}
