/*
 * padhold.c - hold-to-warp and hold-to-rewind on an Xbox (XInput) pad.
 *
 *   hold RT        warp while held
 *   hold LT + RT   rewind while held; let go to play on from that point
 *
 * The triggers are read with XInput: DirectInput, which the joystick driver
 * uses, reports LT and RT as one shared axis, so it cannot see both held.
 *
 * Rewind: every PH_SNAP_FRAMES frames a snapshot (no ROMs, no disk images) is
 * taken through a CPU trap straight into memory (no file) and kept in a ring,
 * as a whole snapshot or as the compressed difference from the last whole one
 * (see "snapshots"). While rewinding, one
 * older snapshot is restored every PH_STEP_FRAMES frames, and no new ones are
 * taken. The attached disk images are left alone: the snapshots hold no disk
 * contents, so a restore never writes to a .d64.
 *
 * Test without a pad: VICE_PADTEST="w100-400,r600-700" holds "warp" over
 * frames 100-400 and "rewind" over 600-700 (counted in vsync calls), and logs
 * the time of every snapshot write and restore.
 */

#include "vice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#ifdef WINDOWS_COMPILE
#include <windows.h>
#endif

#include "archdep_tick.h"
#include "interrupt.h"
#include "lib.h"
#include "log.h"
#include "machine.h"
#include "maincpu.h"
#include "snapshot.h"
#include "padhold.h"
#include "tmntbox.h"
#include "vsync.h"

#define PH_SNAP_FRAMES  10      /* frames between snapshots */
#define PH_STEP_FRAMES  2       /* frames between restores while rewinding */
#define PH_KEY_EVERY    30      /* one whole snapshot, then 29 deltas */
#define PH_RING         3600    /* snapshots kept: 3600 * 10 frames = 10 min (NTSC), 12 min (PAL);
                                   VICE_PADRING=<n> sets another size, for testing (at least PH_KEY_EVERY + 1) */
#define PH_POLL_US      8000    /* read the pad at most every 8 ms */
#define PH_RETRY_US     2000000 /* look for a pad every 2 s while none is found */
#define PH_TRIGGER      64      /* trigger travel (0-255) that counts as held */

static int ph_state;            /* 0 not started, 1 on */
static log_t ph_log = LOG_DEFAULT;
#define PH_NAME "(rewind memory)"   /* not a file: the snapshot goes to memory */

typedef struct {
    uint8_t *data;              /* zlib-compressed */
    size_t len;                 /* compressed length */
    size_t raw_len;             /* snapshot length */
    int is_key;                 /* 1: whole snapshot, 0: XOR with its key */
    unsigned long serial;       /* 1, 2, 3, ... in the order taken */
    unsigned long key_serial;   /* serial of the key it is XORed with */
} ph_entry_t;

static ph_entry_t *ring;        /* ph_ring entries */
static int ph_ring = PH_RING;
static int ring_head;           /* next slot to write */
static int ring_count;          /* filled slots, newest just before ring_head */
static size_t ring_bytes;       /* compressed bytes held */
static unsigned long serial;
static int since_key;           /* deltas taken since the last key */
static uint8_t *key_raw;        /* the bytes of one key, uncompressed */
static size_t key_raw_len;
static unsigned long key_raw_serial;

static int warp_by_us;          /* warp was switched on by RT, not by the user */
static int rewinding;
static int restore_pending, save_pending;
static unsigned long frame, snap_frame, step_frame;

/* VICE_PADTEST */
static int test_on;
static unsigned long test_w0, test_w1, test_r0, test_r1;
static tick_t test_save_max, test_load_max;

/* ------------------------------------------------------------------------- */
/* XInput, loaded at run time */

#ifdef WINDOWS_COMPILE
typedef struct {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY;
} ph_xgamepad_t;
typedef struct {
    DWORD dwPacketNumber;
    ph_xgamepad_t Gamepad;
} ph_xstate_t;
typedef DWORD (WINAPI *ph_xgetstate_t)(DWORD, ph_xstate_t *);

static ph_xgetstate_t xgetstate;
static int pad_index = -1;
static tick_t pad_next;

static void pad_init(void)
{
    static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    size_t i;

    for (i = 0; i < sizeof dlls / sizeof dlls[0] && xgetstate == NULL; i++) {
        HMODULE h = LoadLibraryA(dlls[i]);
        if (h != NULL) {
            xgetstate = (ph_xgetstate_t)(void *)GetProcAddress(h, "XInputGetState");
        }
    }
    if (xgetstate == NULL) {
        log_message(ph_log, "no XInput: RT warp and LT+RT rewind are off");
    }
    /* the first look is due now: a deadline of 0 would be in the future for
       up to 35.8 minutes under the signed comparison in pad_read */
    pad_next = tick_now();
}

/* lt, rt: 1 while held */
static void pad_read(int *lt, int *rt)
{
    static int last_lt, last_rt;
    ph_xstate_t st;
    tick_t now;
    DWORD i;

    *lt = last_lt;
    *rt = last_rt;
    if (xgetstate == NULL) {
        return;
    }
    now = tick_now();
    /* tick_t is 32-bit microseconds and wraps every 71.6 minutes: compare the
       difference, not the values */
    if ((int32_t)(now - pad_next) < 0) {
        return;
    }
    if (pad_index < 0) {
        /* asking for a pad that is not there is slow, so only now and then */
        pad_next = now + PH_RETRY_US;
        for (i = 0; i < 4; i++) {
            if (xgetstate(i, &st) == ERROR_SUCCESS) {
                pad_index = (int)i;
                log_message(ph_log, "XInput pad %d: RT warp, LT+RT rewind", (int)i);
                break;
            }
        }
        if (pad_index < 0) {
            last_lt = last_rt = 0;
            *lt = *rt = 0;
            return;
        }
    }
    pad_next = now + PH_POLL_US;
    if (xgetstate((DWORD)pad_index, &st) != ERROR_SUCCESS) {
        log_message(ph_log, "XInput pad %d gone", pad_index);
        pad_index = -1;
        last_lt = last_rt = 0;
        *lt = *rt = 0;
        return;
    }
    last_lt = *lt = st.Gamepad.bLeftTrigger >= PH_TRIGGER;
    last_rt = *rt = st.Gamepad.bRightTrigger >= PH_TRIGGER;

    /* tmnt-overlay: Back turns the collision boxes on and off */
    {
        static int last_back;
        int back = (st.Gamepad.wButtons & 0x0020) != 0;     /* XINPUT_GAMEPAD_BACK */

        if (back && !last_back) {
            tmntbox_toggle();
            log_message(ph_log, "TMNT boxes %s", tmntbox_on ? "on" : "off");
        }
        last_back = back;
    }
}
static int pad_present(void)
{
    return xgetstate != NULL && pad_index >= 0;
}
#else
static void pad_init(void)
{
}

static int pad_present(void)
{
    return 0;
}

static void pad_read(int *lt, int *rt)
{
    *lt = *rt = 0;
}
#endif

/* ------------------------------------------------------------------------- */
/* snapshots
 *
 * Every PH_KEY_EVERY-th snapshot is kept whole (a key); the ones between are
 * kept as their XOR with the key before them. Both are zlib-compressed. A
 * snapshot barely changes in 10 frames, so a delta is mostly zero bytes and
 * packs small. The ring drops whole groups: when a key goes, the deltas that
 * need it go with it.
 */

static int ring_tail(void)
{
    return (ring_head + ph_ring - ring_count) % ph_ring;
}

static void ring_drop(int slot)
{
    ph_entry_t *e = &ring[slot];

    ring_bytes -= e->len;
    lib_free(e->data);
    memset(e, 0, sizeof *e);
}

/* XOR src into dst over the length they share */
static void xor_into(uint8_t *dst, size_t dst_len, const uint8_t *src, size_t src_len)
{
    size_t i, n = dst_len < src_len ? dst_len : src_len;

    for (i = 0; i < n; i++) {
        dst[i] ^= src[i];
    }
}

static void save_trap(uint16_t addr, void *data)
{
    tick_t t0 = tick_now();
    tick_t t_write;
    uint8_t *raw, *packed;
    size_t raw_len;
    uLongf packed_len;
    int is_key, slot;
    ph_entry_t *e;

    save_pending = 0;
    snapshot_mem_write_begin();
    if (machine_write_snapshot(PH_NAME, 0, 0, 0) < 0) {
        log_message(ph_log, "rewind: snapshot write failed");
        lib_free(snapshot_mem_write_take(&raw_len));
        return;
    }
    t_write = tick_now_delta(t0);
    raw = snapshot_mem_write_take(&raw_len);
    if (raw == NULL) {
        return;
    }

    if (test_on) {
        log_message(ph_log, "rewind: serial %lu crc %08lx clk %lu", serial + 1,
                    (unsigned long)crc32(0L, raw, (uInt)raw_len), (unsigned long)maincpu_clk);
    }
    is_key = (since_key >= PH_KEY_EVERY - 1 || key_raw == NULL);
    if (is_key) {
        /* the new key's own bytes are kept to XOR the next deltas with */
        lib_free(key_raw);
        key_raw = lib_malloc(raw_len);
        memcpy(key_raw, raw, raw_len);
        key_raw_len = raw_len;
        key_raw_serial = serial + 1;
        since_key = 0;
    } else {
        xor_into(raw, raw_len, key_raw, key_raw_len);
        since_key++;
    }

    packed_len = compressBound((uLong)raw_len);
    packed = lib_malloc(packed_len);
    if (compress2(packed, &packed_len, raw, (uLong)raw_len, 1) != Z_OK) {
        log_message(ph_log, "rewind: compress failed");
        lib_free(packed);
        lib_free(raw);
        since_key = PH_KEY_EVERY;       /* start again with a key */
        return;
    }
    lib_free(raw);
    packed = lib_realloc(packed, packed_len);

    /* make room: drop the oldest, and any deltas left without their key */
    if (ring_count == ph_ring) {
        ring_drop(ring_tail());
        ring_count--;
        while (ring_count > 0 && !ring[ring_tail()].is_key) {
            ring_drop(ring_tail());
            ring_count--;
        }
    }

    slot = ring_head;
    e = &ring[slot];
    e->data = packed;
    e->len = packed_len;
    e->raw_len = raw_len;
    e->is_key = is_key;
    e->serial = ++serial;
    e->key_serial = key_raw_serial;
    ring_bytes += packed_len;
    ring_head = (ring_head + 1) % ph_ring;
    ring_count++;

    if (test_on) {
        tick_t dt = tick_now_delta(t0);
        if (dt > test_save_max) {
            test_save_max = dt;
        }
        log_message(ph_log, "rewind: frame %lu saved %s %lu -> %lu bytes in %lu us, %lu us of it the snapshot write (%d kept, %lu KB)",
                    frame, is_key ? "key" : "delta", (unsigned long)raw_len, (unsigned long)packed_len,
                    (unsigned long)dt, (unsigned long)t_write, ring_count, (unsigned long)(ring_bytes >> 10));
    }
}

/* unpack ring entry e; NULL on failure */
static uint8_t *unpack(const ph_entry_t *e)
{
    uint8_t *raw = lib_malloc(e->raw_len);
    uLongf len = (uLongf)e->raw_len;

    if (uncompress(raw, &len, e->data, (uLong)e->len) != Z_OK || len != e->raw_len) {
        lib_free(raw);
        return NULL;
    }
    return raw;
}

static void load_trap(uint16_t addr, void *data)
{
    tick_t t0 = tick_now();
    int slot, k, i;
    ph_entry_t *e;
    uint8_t *raw;
    int rc;

    restore_pending = 0;
    if (ring_count == 0) {
        return;
    }
    slot = (ring_head + ph_ring - 1) % ph_ring;     /* the newest one */
    e = &ring[slot];
    raw = unpack(e);
    if (raw == NULL) {
        log_message(ph_log, "rewind: uncompress failed");
        return;
    }
    if (!e->is_key) {
        /* the key it was taken against: the cached one, or found in the ring */
        if (key_raw == NULL || key_raw_serial != e->key_serial) {
            k = -1;
            for (i = 1; i < ring_count; i++) {
                int s = (slot + ph_ring - i) % ph_ring;
                if (ring[s].serial == e->key_serial) {
                    k = s;
                    break;
                }
            }
            lib_free(key_raw);
            key_raw = (k >= 0) ? unpack(&ring[k]) : NULL;
            if (key_raw == NULL) {
                log_message(ph_log, "rewind: key snapshot missing");
                lib_free(raw);
                return;
            }
            key_raw_len = ring[k].raw_len;
            key_raw_serial = ring[k].serial;
        }
        xor_into(raw, e->raw_len, key_raw, key_raw_len);
    }

    if (test_on) {
        log_message(ph_log, "rewind: serial %lu rebuilt crc %08lx", e->serial,
                    (unsigned long)crc32(0L, raw, (uInt)e->raw_len));
    }
    snapshot_mem_read_begin(raw, e->raw_len);
    rc = machine_read_snapshot(PH_NAME, 0);
    snapshot_mem_read_begin(NULL, 0);   /* in case nothing took it */
    lib_free(raw);
    if (rc < 0) {
        log_message(ph_log, "rewind: snapshot read failed");
        return;
    }
    /* keep the oldest one to rewind to; drop each newer one once it is shown */
    if (ring_count > 1) {
        ring_drop(slot);
        ring_head = slot;
        ring_count--;
    }
    /* play goes on from here: the next snapshot is a key, so no delta ever
       refers to a key that a rewind has dropped */
    since_key = PH_KEY_EVERY;
    if (test_on) {
        tick_t dt = tick_now_delta(t0);
        if (dt > test_load_max) {
            test_load_max = dt;
        }
        log_message(ph_log, "rewind: frame %lu restored in %lu us (%d left)",
                    frame, (unsigned long)dt, ring_count);
    }
}

/* ------------------------------------------------------------------------- */

static int ph_start(void)
{
    const char *t = getenv("VICE_PADTEST");

    const char *r = getenv("VICE_PADRING");

    ph_state = 1;
    ph_log = log_open("PadHold");
    if (r != NULL && atoi(r) > PH_KEY_EVERY) {
        ph_ring = atoi(r);
        log_message(ph_log, "rewind: ring of %d snapshots (VICE_PADRING)", ph_ring);
    }
    ring = lib_calloc((size_t)ph_ring, sizeof *ring);
    if (t != NULL && t[0] != 0) {
        test_on = 1;
        if (sscanf(t, "w%lu-%lu,r%lu-%lu", &test_w0, &test_w1, &test_r0, &test_r1) != 4) {
            log_message(ph_log, "VICE_PADTEST not understood: %s", t);
            test_on = 0;
        }
    }
    pad_init();
    return 1;
}

void padhold_vsync(void)
{
    int lt, rt, want_warp, want_rewind;

    if (ph_state == 0) {
        ph_start();
    }
    frame++;

    pad_read(&lt, &rt);
    if (test_on) {
        lt = (frame >= test_r0 && frame <= test_r1);
        rt = lt || (frame >= test_w0 && frame <= test_w1);
        if (frame == test_r1 + 300) {
            log_message(ph_log, "rewind: longest write %lu us, longest restore %lu us",
                        (unsigned long)test_save_max, (unsigned long)test_load_max);
        }
    }
    want_rewind = lt && rt;
    want_warp = rt && !lt;

    /* warp: only switch off what RT switched on */
    if (want_warp && !warp_by_us && !vsync_get_warp_mode()) {
        vsync_set_warp_mode(1);
        warp_by_us = 1;
    } else if (!want_warp && warp_by_us) {
        if (vsync_get_warp_mode()) {
            vsync_set_warp_mode(0);
        }
        warp_by_us = 0;
    }

    if (want_rewind) {
        if (!rewinding) {
            rewinding = 1;
            step_frame = frame;     /* first step at once */
        }
        if (frame >= step_frame && !restore_pending && ring_count > 0) {
            restore_pending = 1;
            interrupt_maincpu_trigger_trap(load_trap, NULL);
            step_frame = frame + PH_STEP_FRAMES;
        }
        return;
    }
    if (rewinding) {
        rewinding = 0;
        snap_frame = frame;         /* take one at once, at the point play goes on from */
    }
    if (frame >= snap_frame && !save_pending && (test_on || pad_present())) {
        save_pending = 1;
        interrupt_maincpu_trigger_trap(save_trap, NULL);
        snap_frame = frame + PH_SNAP_FRAMES;
    }
}
