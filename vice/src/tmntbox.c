/*
 * tmntbox.c - draw the collision tests of the C64 TMNT (Ultra/Konami 1990) over the picture.
 *
 * VICE_TMNTBOX=1 turns it on at start; the pad's Back button turns it on and off.
 *
 * Every test is recorded at the moment the game makes it (the CPU hook), with the
 * game's own numbers, and drawn over the next frame. Positions in the game are map
 * cells (8x8 pixels); a cell is turned into screen pixels with the view's top-left
 * cell ($16D4/$16D5) and the fine scroll ($D016/$D011 bits 0-2).
 *
 *   yellow box     (orange while $1736, the ladder flag, is set) where an enemy's cell must be to touch the turtle (player_contact,
 *                  $6752: columns $195D..$1959-1, rows by $1755 and $1736)
 *   red / white    an enemy's cell as player_contact tests it; white = inside the box
 *   cyan box       an enemy's window for a weapon ($6A42): columns ex-4..ex+5, rows ey-2..ey+3
 *   purple         the weapon's cell tested against it; white = a hit
 *   probe cells    the map cells the turtle tests ($3191) and objects test ($38BB):
 *                  red = value 0, white = 3 (solid), green = any other value
 *
 * Only active when TT is in memory (the opcode bytes at each hook are checked).
 */

#include "vice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tmntbox.h"

extern uint8_t mem_ram[];

int tmntbox_on = 0;

#define MAXITEMS 256

/* colours: the C64 palette */
#define C_BOX     7     /* yellow */
#define C_BOXL    8     /* orange: the same box while $1736 (ladder) is set */
#define C_ENEMY   2     /* red */
#define C_HIT     1     /* white */
#define C_WIN     3     /* cyan */
#define C_WEAPON  4     /* purple */
#define C_P0      2     /* red (was grey 12: too faint) */
#define C_P3      1     /* white: solid (was light red 10) */
#define C_PX      5     /* green */

typedef struct {
    int x0, y0, x1, y1;     /* screen cell, inclusive (columns 0-39, rows 0-24) */
    uint8_t colour;
    uint8_t fill;           /* 0 = outline, 1 = filled with a 1-pixel margin, 2 = outline of the inner cell */
} item_t;

static item_t items[2][MAXITEMS];
static int count[2];
static int cur;                         /* the list being collected; the other is drawn */
static int xs, ys;                      /* fine scroll for the frame being drawn */
static int started;
static int idle;                        /* frames in a row without a test */
static unsigned int last_line;          /* the line before: a smaller one starts a frame */
static int xoff = 112;                  /* buf index of sprite X 0 */
static int yfirst = 48;                 /* raster line of character row 0 with ysmooth 0 */

#define RAM(a) (mem_ram[(a) & 0xffff])

static void prof_init(void);            /* the tick profiler, at the end of this file */
static unsigned long p_frame;

static void add(int x0, int y0, int x1, int y1, uint8_t colour, uint8_t fill)
{
    item_t *it;

    if (count[cur] >= MAXITEMS) {
        return;
    }
    it = &items[cur][count[cur]++];
    it->x0 = x0;
    it->y0 = y0;
    it->x1 = x1;
    it->y1 = y1;
    it->colour = colour;
    it->fill = fill;
}

/* a map cell range, turned into screen cells with the view */
static void add_map(int mx0, int my0, int mx1, int my1, uint8_t colour, uint8_t fill)
{
    int vx = RAM(0x16d4), vy = RAM(0x16d5);

    add(mx0 - vx, my0 - vy, mx1 - vx, my1 - vy, colour, fill);
}

/* a screen address of either buffer ($F000/$F400) as a screen cell */
static void add_screen(uint16_t addr, uint8_t colour)
{
    int off;

    if (addr >= 0xf000 && addr < 0xf3e8) {
        off = addr - 0xf000;
    } else if (addr >= 0xf400 && addr < 0xf7e8) {
        off = addr - 0xf400;
    } else {
        return;
    }
    add(off % 40, off / 40, off % 40, off / 40, colour, 2);
}

static uint8_t value_colour(uint8_t v)
{
    return v == 0 ? C_P0 : v == 3 ? C_P3 : C_PX;
}

static int is(uint16_t pc, uint8_t a, uint8_t b, uint8_t c)
{
    return RAM(pc) == a && RAM(pc + 1) == b && RAM(pc + 2) == c;
}

static unsigned long dbg_calls, dbg_hits;

void tmntbox_exec(uint16_t pc, uint8_t y)
{
    dbg_calls++;
    if (pc == 0x6752 || pc == 0x3191) {
        dbg_hits++;
    }
    switch (pc) {
        case 0x6752:            /* player_contact: lda $1757 */
            if (is(pc, 0xad, 0x57, 0x17)) {
                int c0 = RAM(0x195d), c1 = RAM(0x1959) - 1;
                int r0, r1, ex = RAM(0x170b), ey = RAM(0x170c), ladder = RAM(0x1736) != 0;

                if (RAM(0x1755) == 1) {
                    r0 = ladder ? RAM(0x196a) : RAM(0x1962);
                    r1 = RAM(0x1964) - 1;
                } else {
                    r0 = ladder ? RAM(0x196a) : RAM(0x1963);
                    r1 = (ladder ? RAM(0x1963) : RAM(0x1964)) - 1;
                }
                add_map(c0, r0, c1, r1, ladder ? C_BOXL : C_BOX, 0);
                add_map(ex, ey, ex, ey,
                        (ex >= c0 && ex <= c1 && ey >= r0 && ey <= r1) ? C_HIT : C_ENEMY, 1);
            }
            break;
        case 0x6a42:            /* weapon test: lda $170b */
            if (is(pc, 0xad, 0x0b, 0x17)) {
                int ex = RAM(0x170b), ey = RAM(0x170c), wx = RAM(0x16ee), wy = RAM(0x16ef);
                int hit = wx > ex - 5 && wx <= ex + 5 && wy > ey - 3 && wy <= ey + 3;

                add_map(ex - 4, ey - 2, ex + 5, ey + 3, C_WIN, 0);
                add_map(wx, wy, wx, wy, hit ? C_HIT : C_WEAPON, 1);
            }
            break;
        case 0x3191:            /* the turtle's map probe: lda ($52),y */
            if (is(pc, 0xb1, 0x52, 0xa8)) {
                uint16_t a = (uint16_t)((RAM(0x52) | RAM(0x53) << 8) + y);

                add_screen(a, value_colour(RAM(0xcf00 + RAM(a))));
            }
            break;
        case 0x38bb:            /* an object's map probe: lda ($5c),y */
            if (is(pc, 0xb1, 0x5c, 0xaa)) {
                uint16_t a = (uint16_t)((RAM(0x5c) | RAM(0x5d) << 8) + y);

                add_screen(a, value_colour(RAM(0xcf00 + RAM(a))));
            }
            break;
        default:
            break;
    }
}

void tmntbox_toggle(void)
{
    tmntbox_on = !tmntbox_on;
    count[0] = count[1] = 0;
}

static void plot(uint8_t *buf, int buf_size, int x, uint8_t c)
{
    int i = x + xoff;

    if (i >= 0 && i < buf_size) {
        buf[i] = c;
    }
}

void tmntbox_line(unsigned int line, uint8_t *buf, int buf_size, uint8_t d011, uint8_t d016)
{
    int k, draw;

    if (!started) {
        const char *e = getenv("VICE_TMNTBOX");
        const char *o = getenv("VICE_TMNTBOX_XOFF");
        const char *v = getenv("VICE_TMNTBOX_YFIRST");

        started = 1;
        prof_init();
        tmntbox_on = e != NULL && *e && *e != '0';
        if (o) {
            xoff = atoi(o);
        }
        if (v) {
            yfirst = atoi(v);
        }
    }
    if (line < last_line) {     /* a new frame: draw what the last one collected */
        static int frames;
        last_line = line;
        p_frame++;
        if (getenv("VICE_TMNTBOX_DEBUG") && (++frames % 50) == 0) {
            fprintf(stderr, "tmntbox: calls %lu hits %lu r6752 %02x on %d items %d xs %d ys %d\n", dbg_calls, dbg_hits, RAM(0x6752), tmntbox_on, count[cur], xs, ys);
            for (int q = 0; q < count[cur] && q < 4; q++) fprintf(stderr, "  item %d,%d-%d,%d c%d f%d\n", items[cur][q].x0, items[cur][q].y0, items[cur][q].x1, items[cur][q].y1, items[cur][q].colour, items[cur][q].fill);
        }
        /* the game runs its tests every other frame (30 Hz): a frame with none keeps
           showing the last tests, for up to 4 frames */
        if (count[cur] > 0 || ++idle > 4) {
            idle = 0;
            cur ^= 1;
        }
        count[cur] = 0;
        return;
    }
    last_line = line;
    if (!tmntbox_on) {
        return;
    }
    if (line == 100) {          /* the playfield's fine scroll (the HUD split is lower) */
        xs = d016 & 7;
        ys = d011 & 7;
    }
    draw = cur ^ 1;
    for (k = 0; k < count[draw]; k++) {
        item_t *it = &items[draw][k];
        int x0, x1, y0, y1, x;

        if (it->x1 < 0 || it->x0 > 39 || it->y1 < 0 || it->y0 > 21) {
            continue;               /* off the playfield (rows 22-24 are the HUD) */
        }
        x0 = 24 + it->x0 * 8 + xs;
        x1 = 24 + it->x1 * 8 + 7 + xs;
        y0 = yfirst + it->y0 * 8 + ys;
        y1 = yfirst + it->y1 * 8 + 7 + ys;
        if (it->fill == 1) {
            x0 += 2; x1 -= 2; y0 += 2; y1 -= 2;
        } else if (it->fill == 2) {
            x0 += 1; x1 -= 1; y0 += 1; y1 -= 1;
        }
        if ((int)line < y0 || (int)line > y1) {
            continue;
        }
        if (it->fill == 1 || (int)line == y0 || (int)line == y1) {
            for (x = x0; x <= x1; x++) {
                plot(buf, buf_size, x, it->colour);
            }
        } else {
            plot(buf, buf_size, x0, it->colour);
            plot(buf, buf_size, x1, it->colour);
        }
    }
}

/* ===================================================================================
 * The tick profiler (VICE_TMNTPROF=<file.csv>)
 *
 * TT's main loop ends a tick by setting $5BEC and spinning at $2348 (lda $5bec / bne)
 * until the IRQ takes the new sprite zones and clears it; the next tick starts at
 * $234D. So a tick is as many frames as its work needs (2 = 30 FPS, 3 = 20 FPS).
 *
 * One CSV line per tick:
 *   tick      count since start
 *   frame     VIC frame number at the tick's start
 *   frames    VIC frames the tick took
 *   cycles    CPU clock cycles the tick took (all of them: main, IRQ, stolen)
 *   idle      cycles spinning at $25A9 (lda $dd06 / bne): the tick's free time. The loop
 *             top ($1D56) starts CIA2 timer B counting 24 underflows of timer A (latch $03FE,
 *             1,023 cycles), so a tick is at least 24 x 1,023 = 24,552 cycles
 *   fwait     cycles spinning at $2348 (the sprite-zone flag $5BEC)
 *   rwait     cycles in the raster wait at $243E-$245F (only when $174F is set)
 *   irq       cycles inside interrupt handlers (entry to RTI, nesting counted once)
 *   stolen    cycles the VIC-II stole from the CPU (badlines, sprite DMA), any context
 *   busy      cycles - idle - fwait - rwait - irq: the main loop's work
 *   room      the room name ($1716/$1717)
 *   objs      live objects in the room list (type != $ff, flags bit 1 clear)
 *   s174c     $174C at the tick's start (horizontal coarse scroll request: + right, - left)
 *   s174d     $174D at the tick's start
 *
 * Also <file>.pc, rewritten every 300 ticks: cycles per PC, main and IRQ apart, for the
 * whole run (the per-routine breakdown is made from it).
 * =================================================================================== */

CLOCK tmntprof_stolen;          /* added up by the CPU core before each instruction */

int tmntprof_on = 0;

static FILE *prof_f;
static char *prof_pcname;
static CLOCK p_last_clk;
static uint16_t p_last_pc;
static int p_last_ctx;          /* 0 main, 1 irq */
static int p_depth;
static uint8_t p_irqsp[16];
static uint64_t p_pc_main[65536], p_pc_irq[65536], p_pc_post[65536];
static int p_in_tick;
static unsigned long p_tick;
static CLOCK t_clk, t_stolen;
static unsigned long t_frame;
static uint64_t t_idle, t_fwait, t_rwait, t_irq;
static uint8_t t_174c, t_174d;
static CLOCK p_tstart, t_timer;   /* clock at the timer start ($1D5A); start to wait end ($25AE) */
static int t_starts;
static int p_post;                 /* 1 between the wait end ($25AE) and the timer start ($1D5A) */
static uint64_t t_post_main, t_post_irq;

static void prof_init(void)
{
    const char *e = getenv("VICE_TMNTPROF");

    if (e == NULL || *e == 0) {
        return;
    }
    prof_f = fopen(e, "a");
    if (prof_f == NULL) {
        return;
    }
    prof_pcname = malloc(strlen(e) + 4);
    sprintf(prof_pcname, "%s.pc", e);
    fprintf(prof_f, "tick,frame,frames,cycles,idle,fwait,rwait,irq,stolen,busy,room,objs,s174c,s174d,timer,starts,post_main,post_irq,ty,fine,y71,jstate,held,view\n");
    fflush(prof_f);
    tmntprof_on = 1;
}

static void prof_dump_pc(void)
{
    FILE *f = fopen(prof_pcname, "w");
    int a;

    if (f == NULL) {
        return;
    }
    fprintf(f, "pc,main,irq,post\n");
    for (a = 0; a < 65536; a++) {
        if (p_pc_main[a] || p_pc_irq[a] || p_pc_post[a]) {
            fprintf(f, "%04x,%llu,%llu,%llu\n", a, (unsigned long long)p_pc_main[a], (unsigned long long)p_pc_irq[a],
                    (unsigned long long)p_pc_post[a]);
        }
    }
    fclose(f);
}

static int prof_objs(void)
{
    uint16_t p = (uint16_t)(RAM(0x1709) | RAM(0x170a) << 8);
    int n = 0, k;

    for (k = 0; k < 40; k++, p += 27) {
        if (RAM(p) == 0xff) {
            break;
        }
        if (!(RAM(p + 1) & 2)) {
            n++;
        }
    }
    return n;
}

static void prof_tick_start(CLOCK clk)
{
    t_clk = clk;
    t_stolen = tmntprof_stolen;
    t_frame = p_frame;
    t_idle = t_fwait = t_rwait = t_irq = 0;
    t_174c = RAM(0x174c);
    t_174d = RAM(0x174d);
    p_in_tick = 1;
}

void tmntprof_exec(uint16_t pc, uint8_t sp, CLOCK clk)
{
    CLOCK d = clk - p_last_clk;

    if (clk < p_last_clk || d > 2000000) {      /* snapshot load or rewind: start over */
        p_in_tick = 0;
        p_depth = 0;
        d = 0;
    }
    if (p_post) {
        if (p_last_ctx) {
            t_post_irq += d;
        } else {
            t_post_main += d;
            p_pc_post[p_last_pc] += d;
        }
    }
    if (p_last_ctx) {
        p_pc_irq[p_last_pc] += d;
        t_irq += d;
    } else {
        p_pc_main[p_last_pc] += d;
        if (p_last_pc == 0x25a9 || p_last_pc == 0x25ac) {
            t_idle += d;
        } else if (p_last_pc == 0x2348 || p_last_pc == 0x234b) {
            t_fwait += d;
        } else if (p_last_pc >= 0x243e && p_last_pc <= 0x245f) {
            t_rwait += d;
        }
    }
    if (pc == 0x1d5a) {
        p_tstart = clk;
        t_starts++;
        p_post = 0;
    } else if (pc == 0x25ae && p_tstart) {
        t_timer = clk - p_tstart;
        p_post = 1;
    }
    p_last_clk = clk;
    p_last_pc = pc;
    p_last_ctx = p_depth > 0;

    if (pc == 0x234d && p_depth == 0 && is(0x2348, 0xad, 0xec, 0x5b)) {
        if (p_in_tick) {
            uint64_t cyc = clk - t_clk;
            uint64_t busy = cyc - t_idle - t_fwait - t_rwait - t_irq;

            fprintf(prof_f, "%lu,%lu,%lu,%llu,%llu,%llu,%llu,%llu,%llu,%lld,%c%c,%d,%d,%d,%llu,%d,%llu,%llu,%d,%d,%d,%d,%d,%d\n",
                    p_tick, t_frame, p_frame - t_frame, (unsigned long long)cyc,
                    (unsigned long long)t_idle, (unsigned long long)t_fwait, (unsigned long long)t_rwait,
                    (unsigned long long)t_irq, (unsigned long long)(tmntprof_stolen - t_stolen),
                    (long long)busy,
                    (RAM(0x1716) >= 0x20 && RAM(0x1716) < 0x7f) ? RAM(0x1716) : '?',
                    (RAM(0x1717) >= 0x20 && RAM(0x1717) < 0x7f) ? RAM(0x1717) : '?',
                    prof_objs(), (int8_t)t_174c, (int8_t)t_174d, (unsigned long long)t_timer, t_starts, (unsigned long long)t_post_main, (unsigned long long)t_post_irq,
                    RAM(0x16db), RAM(0x16e3), RAM(0x71), RAM(0x172a), RAM(0x172c), RAM(0x1755));
            t_post_main = t_post_irq = 0;
            t_starts = 0;
            fflush(prof_f);
            if (++p_tick % 300 == 0) {
                prof_dump_pc();
            }
        }
        prof_tick_start(clk);
    }
}

void tmntprof_int(uint8_t sp)
{
    if (p_depth < 16) {
        p_irqsp[p_depth] = sp;      /* SP after the 3 pushes */
    }
    p_depth++;
}

void tmntprof_rti(uint8_t sp)
{
    /* at RTI's start SP is where it was after the entry's pushes */
    while (p_depth > 0 && (p_depth > 16 || sp >= p_irqsp[p_depth - 1])) {
        p_depth--;
    }
}
