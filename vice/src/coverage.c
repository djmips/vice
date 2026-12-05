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
 * Writes (the C64 only): each RAM address the CPU stores to is written once per
 * context, as a line
 *     w ADDR CTX
 * CTX is TT's level byte ($16A5) at the time, 0-8, or f for anything else (before
 * the game runs). Stores that go to I/O registers ($D000-$DFFF with I/O mapped in)
 * and stack pushes are not recorded. So the lines give, per level, the RAM the
 * game writes: code and data it loads, buffers, variables.
 *
 * Reads (the C64 only), the same way: each RAM address the CPU reads as data
 * (LDA, CMP, indirect pointers, ...; instruction operands fetched through the
 * same path count too) once per context, as a line
 *     r ADDR CTX
 * Reads of I/O registers and the zero page are not recorded. The VIC-II's own
 * fetches (screen, characters, sprites) are not CPU reads and do not show.
 *
 * File loads (TMNT): each call of the resident loader's entry ($0303) writes
 *     L SEQ NAME DEST LEVEL ROOM IMAGE
 * NAME is the file's two letters (X, Y), DEST its destination ($04/$05), LEVEL
 * and ROOM TT's $16A5 and $1716/$1717, IMAGE the disk image attached to drive 8.
 * When the loader returns to its caller:
 *     E SEQ FIRST LAST STORES
 * the lowest and highest address it wrote from $0400 up (pages 0-3 are the
 * loader's work space) and its number of stores. Lines come
 * in the order things happen, so every c and w line belongs to the last L before
 * it: that tells which loaded module (and which disk side) code ran in.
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

#include <stdarg.h>

#include "attach.h"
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
static uint16_t *written;           /* per C64 address: the contexts it was written in, a bit each */
static uint16_t *readin;            /* per C64 address: the contexts it was read in, a bit each */

extern uint8_t mem_ram[];

#define LOADER_ENTRY 0x0303         /* TMNT's resident loader, called by TT's load_file */
static uint32_t load_seq;
static int load_active;
static uint16_t load_ret, load_first, load_last;
static uint8_t load_sp;
static uint32_t load_stores;

/* append a line to the buffer of new lines */
static void cov_printf(const char *fmt, ...)
{
    va_list ap;
    int n;

    for (;;) {
        va_start(ap, fmt);
        n = vsnprintf(buf + buf_len, buf_size - buf_len, fmt, ap);
        va_end(ap);
        if (n >= 0 && (size_t)n < buf_size - buf_len) {
            buf_len += (size_t)n;
            return;
        }
        {
            char *nb = realloc(buf, buf_size * 2);
            if (nb == NULL) {
                return;
            }
            buf = nb;
            buf_size *= 2;
        }
    }
}

static char cov_char(uint8_t c)
{
    return (c >= 0x20 && c < 0x7f) ? (char)c : '?';
}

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
    written = calloc(0x10000, sizeof *written);
    readin = calloc(0x10000, sizeof *readin);
    buf_size = 1 << 16;
    buf = malloc(buf_size);
    out = fopen(path, "ab");
    if (seen == NULL || written == NULL || readin == NULL || buf == NULL || out == NULL) {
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

void coverage_write(uint16_t addr, int io_mapped)
{
    uint8_t lvl;
    uint16_t bit;

    if (state != 1) {
        if (state != 0 || !cov_start()) {
            return;
        }
    }
    if (io_mapped && addr >= 0xd000 && addr < 0xe000) {
        return;                                     /* an I/O register, not RAM */
    }
    if (load_active && addr >= 0x0400) {           /* pages 0-3: the loader's own work space */
        if (addr < load_first) {
            load_first = addr;
        }
        if (addr > load_last) {
            load_last = addr;
        }
        load_stores++;
    }
    lvl = mem_ram[0x16a5];                          /* TT's level: 0-8 in the game */
    bit = (uint16_t)(1u << (lvl <= 8 ? lvl : 15));
    if (written[addr] & bit) {
        return;
    }
    written[addr] |= bit;
    cov_printf("w %04x %x\n", (unsigned)addr, (unsigned)(lvl <= 8 ? lvl : 15));
}

void coverage_read(uint16_t addr, int io_mapped)
{
    uint8_t lvl;
    uint16_t bit;

    if (state != 1 || addr < 0x0100) {
        return;
    }
    if (io_mapped && addr >= 0xd000 && addr < 0xe000) {
        return;                                     /* an I/O register, not RAM */
    }
    lvl = mem_ram[0x16a5];
    bit = (uint16_t)(1u << (lvl <= 8 ? lvl : 15));
    if (readin[addr] & bit) {
        return;
    }
    readin[addr] |= bit;
    cov_printf("r %04x %x\n", (unsigned)addr, (unsigned)(lvl <= 8 ? lvl : 15));
}

void coverage_cpu(int origin, uint16_t pc, uint8_t x, uint8_t y, uint8_t sp)
{
    if (state != 1 || origin != e_comp_space) {
        return;
    }
    if (load_active) {
        if (pc == load_ret && sp == (uint8_t)(load_sp + 2)) {
            if (load_stores) {
                cov_printf("E %u %04x %04x %u\n", (unsigned)load_seq, (unsigned)load_first,
                           (unsigned)load_last, (unsigned)load_stores);
            } else {
                cov_printf("E %u - - 0\n", (unsigned)load_seq);
            }
            load_active = 0;
        }
        return;
    }
    if (pc == LOADER_ENTRY) {
        const char *img = file_system_get_disk_name(8, 0);
        uint8_t lvl = mem_ram[0x16a5];

        load_seq++;
        load_sp = sp;
        load_ret = (uint16_t)((mem_ram[0x100 + (uint8_t)(sp + 1)] |
                               mem_ram[0x100 + (uint8_t)(sp + 2)] << 8) + 1);
        load_first = 0xffff;
        load_last = 0;
        load_stores = 0;
        load_active = 1;
        cov_printf("L %u %c%c %04x %x %c%c %s\n", (unsigned)load_seq, cov_char(x), cov_char(y),
                   (unsigned)(mem_ram[4] | mem_ram[5] << 8), (unsigned)(lvl <= 8 ? lvl : 15),
                   cov_char(mem_ram[0x1716]), cov_char(mem_ram[0x1717]), img ? img : "-");
    }
}

void coverage_fix_p2(int origin, uint8_t hi)
{
    int sp = origin == e_comp_space ? 0 : origin == e_disk8_space ? 1 : -1;

    if (state == 1 && sp >= 0 && pend_valid[sp]) {
        pend_sig[sp] = (pend_sig[sp] & 0xffff00) | hi;
    }
}
