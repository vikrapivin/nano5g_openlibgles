/*
 * libgles - OpenGL ES 1.1 and ES 2.0-style vertex shaders for the PowerVR MBX Lite
 * with VGP Lite
 * Copyright (C) 2026 Viktor Krapivin
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */
/* MBX Lite + VGP Lite driver for the nano 5G, driven by interrupt 53 as the
 * hardware is designed to run: the handler starts the render at geometry done and
 * wakes the waiting thread at render done; no event is polled.
 *
 * Every register write, its order and its timeout follow the GPU reference
 * (mbx.md, registers.md, memory-and-commands.md, submission-driver.md,
 * vgp-lite-isa.md) and the device-tested sequences built from it (reset, MMU,
 * parameter memory, one frame).
 *
 * Host dependencies: none of its own; the services below are in mbx_hw.c (mbx_hw.h), and the
 * host's part is include/gles_port.h. Registers and the uncached alias: mbx_regs.h.
 * The compiler may call memcpy, memset and memcmp (structure copies); the host's C library or
 * runtime provides them, as for any freestanding program. */
#include "mbx.h"
#include "mbx_hw.h"
#include "mbx_regs.h"
#include "vgp-set.h"          /* the program set of the build's list (tools/vgpasm) */

#define memset __builtin_memset
#define memcmp __builtin_memcmp

/* ---- registers, windows (mbx.md section 4): names in mbx_regs.h ---- */
#define MB         MBX_BASE
#define FIFO_A     MBX_FIFO_A
#define FIFO_C     MBX_FIFO_C
#define RD(a)      (*(volatile uint32_t *)(uintptr_t)(a))
#define WR(a, v)   (*(volatile uint32_t *)(uintptr_t)(a) = (v))

#define IRQ_BIT    MBX_VIC1_BIT        /* VIC1 input 21 */

/* ---- device memory map: device address = offset in the arena ------------
 * The order and spacing are the device-tested arena layout. */
#define L_PARAM    0x01000u    /* parameter memory: seed page + 128 pages = 512 KiB */
#define PARAM_BYTES 0x81000u   /* plus the extra page */
#define L_PTABLE   0x86000u    /* parameter page table, 16 KiB */
#define L_CONTEXT  0x8e000u    /* context buffer */
#define L_LIST0    0x9a000u    /* two tile lists */
#define L_LIST1    0x9e000u
#define L_FB       0xa2000u    /* frame buffers follow, then texture memory */
#define TEX_MAX    0x180000u   /* texture memory cap (the arena beyond arena_size(), when there is room) */
#define DEV_SPACE  0x400000u   /* one MMU level-2 table: 1024 pages of device space */

/* CPU-only buffers behind the GPU area */
#define DL_WORDS   32768u
#define MARK_MAX   2048u

#define FIFO_BURST     93u     /* reserves up to 93 words at a time */
#define FIFO_WAIT_US   50u
#define POLL_US        200000u /* device-test poll budget */
#define RENDER_WAIT_US 100000u

#define SEED_WORDS 26

/* the viewport word block is six words; mask bit 7 of the state packet */
/* output words: bits 31:28 as device-tested for the 2-D and 3-D draws, the lowest enabled stage in
 * 19:16 and the stage-enable mask in 15:0 (the kernels' stages come from the program list) */
#define OUT_2D     (0xb0000000u | VGP_STAGE_D2D << 16 | 1u << VGP_STAGE_D2D)
#define OUT_3D     (0xf0000000u | VGP_STAGE_D3D << 16 | 1u << VGP_STAGE_D3D)
#define STATE_W0   0x22200e80u
#define HDR_PAYLOAD3D 0x20000u

/* PROG_RAW: the low-level interface set range words and constants; the driver's draws send theirs
 * again */
enum { PROG_NONE, PROG_2D, PROG_3D, PROG_RAW };
enum { RES_NONE, RES_BASE, RES_USER };

struct plan {
    unsigned tx, ty, mw, mh, mx, my, X, Y;
    uint32_t ctx_bytes, list_bytes;
    uint32_t scale[4];
    unsigned bpp, stride;
};

static struct {
    uint8_t *base;              /* cached, 4 KiB aligned arena (GPU area first) */
    uint32_t *pt;               /* GPU page table, uncached alias */
    uint32_t *dl;               /* display list */
    uint32_t *marks;            /* window C markers: pos << 1 | value */
    uint32_t gpu_bytes, fb_bytes, arena_pages;
    uint32_t tex_off, tex_bytes;    /* texture memory (device address = offset) */
    int w, h;
    struct plan plan;
    uint32_t saved_gates;
    bool open, alive, frame_open, render_pending, throttle;
    int cur_fb;
    unsigned fails;
    struct mbx_caps caps;
    struct mbx_stats st;
    uint32_t vp[6];             /* viewport words (float bits) */
    int32_t cal[4];             /* the same block in Q8 pixels: x offset, x scale, y offset, y scale */
    uint32_t depth_clear;       /* +0x6dc without the enable bit */
    uint32_t fog_colour;        /* +0x63c source, 0xAARRGGBB; the register gets R and B swapped */
    uint32_t epoch;             /* see mbx_api.vp_epoch */
    /* instruction memory: the base set (the configuration) and what the slots hold now */
    const struct vgp_set *vset;
    int resident;               /* RES_* */
    struct mbx_state raw;     /* last words of each block sent through state() */
    bool raw_state_since_prim;  /* a state packet followed the last primitive */
    /* frame state */
    unsigned dl_n, nmarks, prims;
    int cur_prog, cur_kind;
    bool view_set, consts_set, state_sent, lastc3d;
    int32_t sx, sy, ox, oy;
    struct mbx_consts consts;
    uint32_t t_begin, t_kick;
    int prog3d;
    unsigned throttle_misses;
    /* interrupt state: events seen since they were armed, the set a thread waits for, and
     * whether the handler starts the render at geometry done */
    volatile uint32_t ev_seen, ev_want;
    volatile bool kick_on_geom;
} g;

/* ---- helpers ---- */
#define UNC(off)   ((volatile uint32_t *)MBX_UNCACHED(g.base + (off)))
#define PHYS(p)    ((uint32_t)(uintptr_t)(p))
#define MBX_ABS(v) ((v) < 0 ? -(v) : (v))
#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define DIV_UP(a, b) (((a) + (b) - 1) / (b))

static uint32_t now_us(void) { return mbx_hw_usec(); }

/* ---- events through interrupt 53. The enable
 * word +0x130 holds MBX_EV_ENABLE from the set-up on; the handler clears it (drops the line), handles
 * the events and writes it back. Threads sleep on the events the handler has seen. ---- */

/* forget the events of an earlier phase; call before the write that raises them */
static void ev_arm(uint32_t bits)
{
    int old = mbx_hw_irq_save();
    g.ev_seen &= ~bits;
    mbx_hw_irq_restore(old);
}

/* sleep until every bit of `want` has been seen; true when they were */
static bool ev_wait(uint32_t want, uint32_t us)
{
    uint32_t t0 = now_us();
    int old = mbx_hw_irq_save();
    g.ev_want = want;
    mbx_hw_irq_restore(old);
    /* a release left over from a wait that timed out wakes this one early: check and sleep again */
    while ((g.ev_seen & want) != want) {
        uint32_t used = now_us() - t0;
        if (used >= us)
            break;
        mbx_hw_event_wait(us - used);
    }
    old = mbx_hw_irq_save();
    bool ok = (g.ev_seen & want) == want;
    g.ev_want = 0;
    if (!ok) {
        g.st.to_want = want;
        g.st.to_seen = g.ev_seen;
        g.st.to_status = RD(MB + MBX_R_STATUS);
        g.st.to_enable = RD(MB + MBX_R_EVMASK);
        g.st.to_vic_raw = MBX_VIC1_RAWINTR;
        g.st.to_vic_irq = MBX_VIC1_IRQSTATUS;
        g.st.to_vic_en = MBX_VIC1_INTENABLE;
        g.st.to_vic_edge0 = MBX_VIC1_EDGE0;
    }
    mbx_hw_irq_restore(old);
    return ok;
}

static void kick_render(void);

/* clear the enables (drops the line), read the status ANDed with the saved enables, acknowledge
 * each event (0x4 with 0xc), start the render from the geometry-done case (the render job is
 * written from the interrupt), restore the saved enables. */
void mbx_irq_handler(void)
{
    uint32_t en = RD(MB + MBX_R_EVMASK);
    WR(MB + MBX_R_EVMASK, 0);
    g.st.irqs++;
    uint32_t st = RD(MB + MBX_R_STATUS) & en & 0x7ffu;
    if (st & MBX_EV_GEOMETRY)
        WR(MB + MBX_R_EVACK, MBX_EV_GEOMETRY);
    if (st & MBX_EV_RENDER_A)
        WR(MB + MBX_R_EVACK, MBX_EV_RENDER_A | 0x8u);
    if (st & ~(MBX_EV_GEOMETRY | MBX_EV_RENDER_A))
        WR(MB + MBX_R_EVACK, st & ~(MBX_EV_GEOMETRY | MBX_EV_RENDER_A));
    g.ev_seen |= st;
    if ((st & (MBX_EV_RENDER_A | MBX_EV_RENDER_B)) &&
        (g.ev_seen & (MBX_EV_RENDER_A | MBX_EV_RENDER_B)) == (MBX_EV_RENDER_A | MBX_EV_RENDER_B))
        g.st.render_us = now_us() - g.t_kick;
    if ((st & MBX_EV_GEOMETRY) && g.kick_on_geom) {
        g.kick_on_geom = false;
        g.st.geom_us = now_us() - g.t_begin;
        kick_render();
    }
    if (g.ev_want && (g.ev_seen & g.ev_want) == g.ev_want) {
        g.ev_want = 0;
        mbx_hw_event_signal();
    }
    WR(MB + MBX_R_EVMASK, en);
}

static void delay_us(uint32_t us)
{
    uint32_t t0 = now_us();
    while (now_us() - t0 < us) {}
}

/* ---- clock ----
 * Clock gates of the clock-gate word 0x3c500068: MBX 3D bit 6 (id 0x3d), MBX core bit 5 (0x3e),
 * MBX bus bit 7 (0x3c), switched on in the order 3D, core, bus. */
static void gate_set(uint32_t bit, bool enable)    /* a set bit gates the block off */
{
    if (enable)
        MBX_CLKGATE_REG &= ~bit;
    else
        MBX_CLKGATE_REG |= bit;
}

static void gates_on(void)
{
    g.saved_gates = MBX_CLKGATE_REG & MBX_GATE_BITS;
    gate_set(MBX_GATE_3D, true);
    gate_set(MBX_GATE_CORE, true);
    gate_set(MBX_GATE_BUS, true);
}

static void gates_restore(void)
{
    /* only the three MBX bits are touched; neighbouring gates belong to other blocks */
    gate_set(MBX_GATE_3D, !(g.saved_gates & MBX_GATE_3D));
    gate_set(MBX_GATE_CORE, !(g.saved_gates & MBX_GATE_CORE));
    gate_set(MBX_GATE_BUS, !(g.saved_gates & MBX_GATE_BUS));
}

/* ---- identity (registers.md) ----
 * form 1: component bytes at +0xff0..0xffc spell 0xb105f00d, part 0x910 = core type 1, 0x930 = type 2;
 * form 2: +0xf00 top byte 1, bits 23:16 the core type. Device: form 2, type 2. */
static int read_identity(void)
{
    uint32_t cell = (RD(MB + MBX_R_ID_CELL0) & 0xff) | (RD(MB + MBX_R_ID_CELL1) & 0xff) << 8 |
                    (RD(MB + MBX_R_ID_CELL2) & 0xff) << 16 | (RD(MB + MBX_R_ID_CELL3) & 0xff) << 24;
    if (cell == 0xb105f00du) {
        uint32_t part = (RD(MB + MBX_R_ID_PART0) & 0xff) | (RD(MB + MBX_R_ID_PART1) & 0xf) << 8;
        return part == 0x910 ? 1 : part == 0x930 ? 2 : -1;
    }
    uint32_t f00 = RD(MB + MBX_R_ID_F00);
    if ((f00 >> 24) == 1 && ((f00 >> 16) & 0xff) >= 1 && ((f00 >> 16) & 0xff) <= 2)
        return (f00 >> 16) & 0xff;
    return -1;
}

/* ---- reset: 16 cycles of 0x111 / 0 with 500 us waits,
 * acknowledge 0xffff after each, then 0x85c = 0x80. Device-tested. ---- */
static void core_reset(void)
{
    WR(MB + MBX_R_EVMASK, 0);
    for (int i = 0; i < 16; i++) {
        WR(MB + MBX_R_RESET, 0x111);
        delay_us(500);
        WR(MB + MBX_R_RESET, 0);
        delay_us(500);
        WR(MB + MBX_R_EVACK, 0xffff);
    }
    WR(MB + MBX_R_GEO_CTL, 0x80);
}

/* ---- GPU MMU (directory, enable, flush): all eight 4 MiB
 * directory slots point at one 1024-entry table; device page i < arena_pages is arena page i, every
 * other page is the sink page. Device-tested with this table shape. ---- */
static void gpu_mmu(void)
{
    uint32_t base = PHYS(g.base), sink = base + g.gpu_bytes - 0x1000u;
    for (uint32_t i = 0; i < 1024; i++)
        g.pt[i] = i < g.arena_pages ? base + i * 0x1000u : sink;
    for (int i = 0; i < 8; i++)
        WR(MB + MBX_R_MMU_DIR + 4 * i, base + g.gpu_bytes);   /* physical address of the table (the CPU writes it uncached) */
    WR(MB + MBX_R_MMU_CTL, RD(MB + MBX_R_MMU_CTL) & ~1u);
    WR(MB + MBX_R_MMU_CTL, RD(MB + MBX_R_MMU_CTL) | 1u);
    WR(MB + MBX_R_MMU_LO, 0);
    WR(MB + MBX_R_MMU_HI, 0x2000000u >> 12);
    WR(MB + MBX_R_MMU_CTL, RD(MB + MBX_R_MMU_CTL) | 0x100u);
    uint32_t t0 = now_us();
    while ((RD(MB + MBX_R_MMU_CTL) & 0x1000000u) && now_us() - t0 < 1000) {}
}

/* ---- render target plan (tile grid, allocation, Morton order, seed scale). Built as for core
 * type 1, as in the device tests (the unit reports type 2). ---- */
static uint32_t morton(uint32_t x, uint32_t y)
{
    uint32_t v = 0;
    for (int i = 0; i < 16; i++)
        v |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1);
    return v;
}

static uint32_t fixed_float(uint32_t v)         /* positive 16.16 fixed to float bits, truncating */
{
    if (!v)
        return 0;
    uint32_t e = 141;
    while (!(v & 0x40000000u)) {
        v <<= 1;
        e--;
    }
    return e << 23 | (v & 0x3fffffffu) >> 7;
}

static unsigned macro_size(unsigned t)
{
    return t <= 32 ? 4 : t <= 64 ? 8 : t <= 128 ? 16 : 0;
}

static bool make_plan(struct plan *p, int w, int h)
{
    p->tx = DIV_UP((unsigned)w, 8);
    p->ty = DIV_UP((unsigned)h, 16);
    p->mw = macro_size(p->tx);
    p->mh = macro_size(p->ty);
    if (!p->mw || !p->mh)
        return false;
    p->mx = DIV_UP(p->tx, p->mw);
    p->my = DIV_UP(p->ty, p->mh);
    p->X = p->mw * p->mx;
    p->Y = p->mh * p->my;
    uint32_t a = morton(p->X, p->Y), b = morton(p->Y, p->X);
    p->ctx_bytes = ALIGN((a > b ? a : b) * 4, 32);
    p->list_bytes = p->X * p->Y * 8;
    p->bpp = 4;                                 /* frame buffer format 0x14 */
    p->stride = ALIGN((unsigned)w * 4, 4);
    p->scale[0] = fixed_float(p->X * 8 * 0x20000u);
    p->scale[1] = fixed_float(p->Y * 16 * 0x20000u);
    p->scale[2] = fixed_float(p->X * 8 * 64u);
    p->scale[3] = fixed_float(p->Y * 16 * 64u);
    return p->ctx_bytes <= 0x4000 && p->list_bytes <= 0x4000 && p->stride * h <= 0x100000 && w <= 2048 && h <= 1024;
}

static void write_list(uint32_t off)            /* entries {0x22000000 | macro x | macro y << 8, 0} */
{
    volatile uint32_t *l = UNC(off);
    for (unsigned y = 0; y < g.plan.my; y++)
        for (unsigned x = 0; x < g.plan.mx; x++)
            for (unsigned k = 0; k < g.plan.mw * g.plan.mh; k++) {
                *l++ = 0x22000000u | x * g.plan.mw | (y * g.plan.mh) << 8;
                *l++ = 0;
            }
}

static void write_seed(int fb)                   /* the seed page, patched per frame buffer */
{
    static const uint32_t seed[SEED_WORDS] = {
        0xe0000000, 0xa8800000, 0x0e000000, 0xd6887610, 0x22220e80,
        0, 0, 0, 0, 0, 0,
        0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
        0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t px = g.plan.stride / g.plan.bpp;
    uint32_t a = 0x18000u | ((px & 8) ? 1u : 0u);                 /* format bits 16:14 = 6 */
    uint32_t b = ((L_FB + fb * g.fb_bytes) >> 7) | (px >> 4) << 18;
    volatile uint32_t *s = UNC(L_PARAM);
    for (int i = 0; i < SEED_WORDS; i++)
        s[i] = seed[i];
    s[1] = (s[1] & 0xfffc3ffeu) | a;
    s[2] = (s[2] & 0xfe000000u) | b;
    s[7] = g.plan.scale[0];
    s[10] = g.plan.scale[1];
    s[21] = g.plan.scale[2];
    s[25] = g.plan.scale[3];
}

/* ---- parameter memory: clear event 0x40, six registers in order, wait for status 0x40,
 * acknowledge. Device-tested with bias 1 and 31 pages; 128 pages are used here. ---- */
static bool param_setup(void)
{
    uint32_t pages = (PARAM_BYTES >> 12) - 1;
    write_seed(0);
    volatile uint32_t *t = UNC(L_PTABLE);
    for (unsigned i = 0; i < 0x1000; i++)
        t[i] = 0;
    write_list(L_LIST0);
    write_list(L_LIST1);
    WR(MB + MBX_R_EVACK, MBX_EV_PARAM);
    ev_arm(MBX_EV_PARAM);
    WR(MB + MBX_R_PARAM_PTABLE, L_PTABLE);
    WR(MB + MBX_R_PARAM_FIRST, (L_PARAM >> 12) + 1);
    WR(MB + MBX_R_PARAM_LAST, (L_PARAM >> 12) + 1 + pages - 1);
    WR(MB + MBX_R_PARAM_838, 1);
    WR(MB + MBX_R_PARAM_BASE, L_PARAM);
    WR(MB + MBX_R_PARAM_START, 0x09000000);
    return ev_wait(MBX_EV_PARAM, POLL_US);
}

/* bring the core to the state the first frame needs; used by init and by recovery */
static bool hw_setup(void)
{
    g.epoch++;                                  /* the reset loses program memory (book G-76) */
    g.resident = RES_NONE;
    core_reset();
    WR(MB + MBX_R_EVMASK, MBX_EV_ENABLE);       /* after the interrupt is installed */
    gpu_mmu();
    return param_setup();
}

/* ---- frame ---- */
/* window A credit = (0x7b - occupancy) * 4 bytes with occupancy = status 0x12c bits 23:16 (shared
 * with window B); wait until the request fits and grant at most 0x174 bytes = 93 words per
 * reservation. A wait that expires (50 us) lets the burst through (device-tested: 500 words
 * unthrottled), and after eight expiries in a row the check is dropped for the session; every expiry
 * is counted in the statistics. Returns the number of words (<= want) that may be written now. */
static unsigned fifo_room(unsigned want)
{
    unsigned b = want > FIFO_BURST ? FIFO_BURST : want;
    if (!g.throttle)
        return b;
    uint32_t t0 = now_us();
    for (;;) {
        uint32_t occ = (RD(MB + MBX_R_STATUS) >> 16) & 0xff;
        uint32_t room = occ <= 0x7b ? 0x7b - occ : 0;
        if (room) {
            g.throttle_misses = 0;
            return room < b ? room : b;
        }
        if (now_us() - t0 > FIFO_WAIT_US) {
            g.st.fifo_stalls++;
            if (++g.throttle_misses >= 8)
                g.throttle = false;
            return b;
        }
    }
}

static void fifo_a(const uint32_t *w, unsigned n)
{
    while (n) {
        unsigned b = fifo_room(n);
        for (unsigned i = 0; i < b; i++)
            WR(FIFO_A, w[i]);
        w += b;
        n -= b;
    }
}

/* window C: batch markers (a marker reserves 4 bytes like any word) */
static void fifo_c(uint32_t v)
{
    fifo_room(1);
    WR(FIFO_C, v);
}

static uint32_t clip_word(int x0, int y0, int x1, int y1)   /* 16-pixel tiles */
{
    return 0x20000000u | (uint32_t)(x0 >> 4) << 21 | (uint32_t)(DIV_UP((unsigned)x1, 16) - 1) << 14 |
           (uint32_t)(y0 >> 4) << 7 | (uint32_t)(DIV_UP((unsigned)y1, 16) - 1);
}

static inline void dl_put(uint32_t w) { g.dl[g.dl_n++] = w; }

static bool dl_room(unsigned n)
{
    return g.dl_n + n <= DL_WORDS && g.nmarks < MARK_MAX;
}

static void mark_c(uint32_t v)
{
    g.marks[g.nmarks++] = (g.dl_n << 1) | v;
}

/* the base set into slots 0.. when the slots hold something else (after a reset, a user program's
 * set, or a new base): one instruction packet in the frame */
static int base_resident(void)
{
    unsigned n = g.resident == RES_BASE ? 0 : g.vset->slots;
    if (!dl_room(1 + 2 * n + 64))               /* and the range and constant words that follow */
        return MBX_E_MEM;
    if (!n)
        return 0;
    dl_put(0x90000000u | (n - 1));
    for (unsigned i = 0; i < 2 * n; i++)
        dl_put(g.vset->words[i]);
    g.resident = RES_BASE;
    return 0;
}

/* one program of the built-in set: its stage's range word */
static void put_use(unsigned handle)
{
    const struct vgp_prog *p = &vgp_progs[handle];
    dl_put(0x80000000u | 1u << p->stage);
    dl_put(p->range);
}

static void put_const(unsigned idx, const uint32_t v[4])
{
    dl_put(0xa0000000u | idx << 16 | idx);
    for (int i = 0; i < 4; i++)
        dl_put(v[i]);
}

#define F_ONE      0x3f800000u
#define F_256_255  0x3f808081u
#define F_HALF     0x3f000000u
#define F_SEVEN    0x40e00000u

static int emit_prog2d(void)
{
    static const uint32_t k[4] = { F_SEVEN, F_256_255, F_SEVEN, F_SEVEN };
    int rc = g.vset == &vgp_set ? base_resident() : MBX_E_STATE;   /* the kernels are in the built-in set */
    if (rc)
        return rc;
    /* the 2-D draws enable one stage (OUT_2D): the pass-through, or the transform when it passed
     * its self test */
    if (g.caps.xf2d) {
        uint32_t c0[4] = { mbx_f(g.sx, 16), mbx_f(g.sy, 16), F_ONE, F_ONE };
        uint32_t c1[4] = { mbx_f(g.ox, 0), mbx_f(g.oy, 0), 0, 0 };
        put_use(VGP_SPRITE2D);
        put_const(VGP_C_D2D_XF + 0, c0);
        put_const(VGP_C_D2D_XF + 1, c1);
    } else {
        put_use(VGP_PASS2D);
    }
    put_const(VGP_C_D2D_K, k);
    g.cur_prog = PROG_2D;
    g.epoch++;
    return 0;
}

static int emit_prog3d(int program)
{
    static const uint32_t k0[4] = { 0, 0, F_HALF, F_ONE };
    static const uint32_t k1[4] = { 0, F_256_255, 0, 0 };
    int rc = g.vset == &vgp_set ? base_resident() : MBX_E_STATE;
    if (rc)
        return rc;
    put_use(program == MBX_PROG_LIT ? VGP_LIT3D : VGP_FLAT3D);
    for (unsigned i = 0; i < 4; i++)
        put_const(VGP_C_D3D_MVP + i, &g.consts.mvp[4 * i]);
    put_const(VGP_C_D3D_K + 0, k0);
    put_const(VGP_C_D3D_K + 1, k1);
    if (program == MBX_PROG_LIT) {
        put_const(VGP_C_D3D_LIGHT + 0, g.consts.light);
        put_const(VGP_C_D3D_LIGHT + 1, g.consts.kd);
        put_const(VGP_C_D3D_LIGHT + 2, g.consts.ka);
    }
    g.cur_prog = PROG_3D;
    g.epoch++;
    g.prog3d = program;
    g.state_sent = false;
    return 0;
}

static void emit_state3d(void)
{
    /* state mask 0xb3: word 0, 1, clip, attribute layout, viewport block of six words, exactly
     * the words the mask selects (bit 5 -> +0x118, bit 6 -> +0xe0, bit 7 ->
     * 6 words at +0x394). Device test: this form maps clip space to the formula rectangle on
     * every target and tile plan; with bit 6 set and a zero +0xe0 word, a quad larger than a
     * 64x32 target lost its last 8 rows; an extra word before the viewport shifts it by one. */
    dl_put(0x100000b3u);
    dl_put(STATE_W0);
    dl_put(0xe0000000u);
    dl_put(clip_word(0, 0, g.w, g.h));
    dl_put(g.prog3d == MBX_PROG_LIT ? 0x533u : 0x503u);
    for (int i = 0; i < 6; i++)
        dl_put(g.vp[i]);
    g.state_sent = true;
    g.raw_state_since_prim = true;
}

static int wait_render(void);

static int draw_check(void)
{
    if (!g.frame_open)
        return MBX_E_STATE;
    return 0;
}

int mbx_set_view2d(int32_t sx16, int32_t sy16, int32_t ox, int32_t oy)
{
    /* the view is frame-wide: it is uploaded with the program at the first 2-D draw */
    if (draw_check() || g.cur_prog != PROG_NONE || sx16 == 0 || sy16 == 0)
        return MBX_E_STATE;
    g.sx = sx16; g.sy = sy16; g.ox = ox; g.oy = oy;
    return 0;
}

int mbx_fill_rect(int x, int y, int w, int h, uint32_t argb)
{
    int rc = draw_check();
    if (rc)
        return rc;
    if (w <= 0 || h <= 0)
        return 0;
    /* the clip rectangle (16-pixel tiles) comes from the transformed rectangle */
    int64_t sx = g.sx, sy = g.sy;
    int tx0 = (int)(((int64_t)x * sx) >> 16) + g.ox, tx1 = (int)(((int64_t)(x + w) * sx) >> 16) + g.ox;
    int ty0 = (int)(((int64_t)y * sy) >> 16) + g.oy, ty1 = (int)(((int64_t)(y + h) * sy) >> 16) + g.oy;
    if (tx0 > tx1) { int t = tx0; tx0 = tx1; tx1 = t; }
    if (ty0 > ty1) { int t = ty0; ty0 = ty1; ty1 = t; }
    tx0 -= 1; ty0 -= 1; tx1 += 1; ty1 += 1;
    if (tx0 < 0) tx0 = 0;
    if (ty0 < 0) ty0 = 0;
    if (tx1 > g.w) tx1 = g.w;
    if (ty1 > g.h) ty1 = g.h;
    if (tx0 >= tx1 || ty0 >= ty1)
        return 0;
    int vx0 = x, vy0 = y, vx1 = x + w, vy1 = y + h;
    if (!g.caps.xf2d) {                         /* the core only passes positions through */
        vx0 = (int)(((int64_t)x * sx) >> 16) + g.ox;  vx1 = (int)(((int64_t)(x + w) * sx) >> 16) + g.ox;
        vy0 = (int)(((int64_t)y * sy) >> 16) + g.oy;  vy1 = (int)(((int64_t)(y + h) * sy) >> 16) + g.oy;
    }
    if (g.cur_prog != PROG_2D) {
        int rc = emit_prog2d();
        if (rc)
            return rc;
    }
    if (!dl_room(24))
        return MBX_E_MEM;
    /* solid fill, device-tested:
     * state 0x63 family (mask 0x73), layout 0x503, header 4, output word 0xb00b0800, four vertices
     * (x0,y0) (x0,y1) (x1,y0) (x1,y1) of {x, y, 0, colour}; window C marker 1 closes the batch */
    uint32_t fx0 = mbx_f(vx0, 0), fx1 = mbx_f(vx1, 0), fy0 = mbx_f(vy0, 0), fy1 = mbx_f(vy1, 0);
    g.raw_state_since_prim = false;             /* this fill is a primitive */
    dl_put(0x10000073u);
    dl_put(STATE_W0);
    dl_put(0xe0000000u);
    dl_put(clip_word(tx0, ty0, tx1, ty1));
    dl_put(0x503);
    dl_put(0);
    dl_put(0x40000000u);
    dl_put(OUT_2D);
    dl_put(fx0); dl_put(fy0); dl_put(0); dl_put(argb);
    dl_put(fx0); dl_put(fy1); dl_put(0); dl_put(argb);
    dl_put(fx1); dl_put(fy0); dl_put(0); dl_put(argb);
    dl_put(fx1); dl_put(fy1); dl_put(0); dl_put(argb);
    mark_c(1);
    g.prims++;
    g.lastc3d = false;
    return 0;
}

/* a quad that covers the target after the view transform: the target rectangle mapped back
 * through the view (rounded outward) */
int mbx_clear(uint32_t argb)
{
    if (g.sx == 0 || g.sy == 0)
        return MBX_E_STATE;
    int64_t ax = ((int64_t)(0 - g.ox) << 16) / g.sx, bx = ((int64_t)(g.w - g.ox) << 16) / g.sx;
    int64_t ay = ((int64_t)(0 - g.oy) << 16) / g.sy, by = ((int64_t)(g.h - g.oy) << 16) / g.sy;
    int x0 = (int)(ax < bx ? ax : bx) - 2, x1 = (int)(ax < bx ? bx : ax) + 2;
    int y0 = (int)(ay < by ? ay : by) - 2, y1 = (int)(ay < by ? by : ay) + 2;
    return mbx_fill_rect(x0, y0, x1 - x0, y1 - y0, argb);
}

static int prep3d(int program, const struct mbx_consts *c, unsigned words)
{
    int rc = draw_check();
    if (rc)
        return rc;
    if (!g.caps.d3 || (program == MBX_PROG_LIT && !g.caps.lit))
        return MBX_E_UNSUPPORTED;
    if (c) {
        if (g.consts_set && memcmp(&g.consts, c, sizeof(*c)))
            return MBX_E_STATE;               /* constants are per frame (one upload) */
        g.consts = *c;
        g.consts_set = true;
    } else if (!g.consts_set) {
        return MBX_E_STATE;
    }
    if (g.cur_prog == PROG_3D && g.prog3d != program)
        return MBX_E_STATE;                   /* one 3-D program per frame */
    if (g.cur_prog != PROG_3D) {
        int rc = emit_prog3d(program);
        if (rc)
            return rc;
    }
    if (!dl_room(words + 32))
        return MBX_E_MEM;
    return 0;
}

static void put_vertex(const struct mbx_vertex *v)
{
    dl_put(v->x); dl_put(v->y); dl_put(v->z);
    if (g.prog3d == MBX_PROG_LIT) {
        dl_put(v->nx); dl_put(v->ny); dl_put(v->nz);
    }
    dl_put(v->argb);
}

static void prim3d(const struct mbx_vertex *v, int n)
{
    /* batch mode: state once, each primitive a header + vertices, window C marker 0 between
     * primitives and 1 after the last; otherwise each primitive repeats the state and is
     * its own batch, the device-tested unit */
    if (!g.caps.batch3d || !g.state_sent)
        emit_state3d();
    /* header opcode 4 = the strip header used by the device-tested quads; payload 0x20000 */
    dl_put(0x40000000u | HDR_PAYLOAD3D);
    dl_put(OUT_3D);
    for (int i = 0; i < n; i++)
        put_vertex(&v[i]);
    mark_c(g.caps.batch3d ? 0 : 1);
    g.raw_state_since_prim = false;
    if (!g.caps.batch3d)
        g.state_sent = false;
    g.prims++;
    g.lastc3d = true;
}

int mbx_draw_strip(const struct mbx_vertex *v, int nverts, int program, const struct mbx_consts *c)
{
    if (nverts < 3)
        return 0;
    int vw = program == MBX_PROG_LIT ? 7 : 4;
    int rc = prep3d(program, c, 14 + nverts * vw);
    if (rc)
        return rc;
    prim3d(v, nverts);
    return 0;
}

int mbx_draw_tris(const struct mbx_vertex *v, int ntris, int program, const struct mbx_consts *c)
{
    int vw = program == MBX_PROG_LIT ? 7 : 4;
    int rc = prep3d(program, c, 0);
    if (rc)
        return rc;
    for (int i = 0; i < ntris; i++) {
        if (!dl_room(14 + 3 * vw + 20))
            return MBX_E_MEM;
        prim3d(v + 3 * i, 3);
    }
    return 0;
}

/* begin: new context, geometry registers (0x800 = 1), in the
 * order of the device-tested frame: memory writes, acknowledge, new context, 0x85c, six pairs, 0x800. */
int mbx_begin_frame(int fb)
{
    if (!g.alive)
        return MBX_E_NODEV;
    if (g.frame_open || fb < 0 || fb > 1)
        return MBX_E_STATE;
    if (g.render_pending && wait_render() < 0)
        return MBX_E_TIMEOUT;
    g.t_begin = now_us();
    g.cur_fb = fb;
    for (uint32_t i = 0; i < g.plan.ctx_bytes; i += 4)
        *UNC(L_CONTEXT + i) = 0;
    write_list(L_LIST0);
    write_seed(fb);
    WR(MB + MBX_R_EVACK, 0x174);
    ev_arm(MBX_EV_CONTEXT | MBX_EV_GEOMETRY | MBX_EV_RENDER_A | MBX_EV_RENDER_B);
    WR(MB + MBX_R_CTX_810, 0);
    WR(MB + MBX_R_CTX_NEW, 1);
    if (!ev_wait(MBX_EV_CONTEXT, POLL_US))
        goto fail;
    {
        uint32_t x = g.plan.tx - 1, y = g.plan.ty - 1;
        uint32_t r85c = (x & 0xfe) << 19 | y << 10 | 0x400e1;
        WR(MB + MBX_R_GEO_CTL, (RD(MB + MBX_R_GEO_CTL) & 0x388u) | (r85c & ~0x388u) | 0x80);
        WR(MB + MBX_R_GEO_CONTEXT, L_CONTEXT);
        WR(MB + MBX_R_GEO_LIST, L_LIST0);
        WR(MB + MBX_R_GEO_WIDTH, (uint32_t)(g.w == 2048 ? 2047 : g.w) << 16);
        WR(MB + MBX_R_GEO_HEIGHT, (uint32_t)(g.h == 1024 ? 1023 : g.h) << 16);
        WR(MB + MBX_R_GEO_854, 0x3727c5acu);
        WR(MB + MBX_R_GEO_858, 0x3727c5acu);
        WR(MB + MBX_R_GEO_START, 1);
    }
    g.frame_open = true;
    g.dl_n = g.nmarks = g.prims = 0;
    g.cur_prog = PROG_NONE;
    g.view_set = g.consts_set = g.state_sent = false;
    g.raw_state_since_prim = false;
    g.sx = g.sy = 0x10000;
    g.ox = g.oy = 0;
    return 0;
fail:
    g.st.timeouts++;
    g.fails++;
    g.alive = hw_setup() && g.fails < 3;
    g.st.resets++;
    return MBX_E_TIMEOUT;
}

/* end: stream the list (window A, markers to window C), end word 0xf0000000
 * and return; geometry done interrupts and the handler starts the render (kick_render). The flags
 * are set before the stream, since geometry done can come before this function returns. */
int mbx_end_frame(void)
{
    if (!g.frame_open)
        return MBX_E_STATE;
    g.frame_open = false;
    g.render_pending = true;
    g.kick_on_geom = true;
    if (g.lastc3d && g.caps.batch3d && g.nmarks)
        g.marks[g.nmarks - 1] |= 1;
    unsigned at = 0;
    for (unsigned m = 0; m < g.nmarks; m++) {
        unsigned pos = g.marks[m] >> 1;
        if (pos > at)
            fifo_a(g.dl + at, pos - at);
        at = pos;
        fifo_c(g.marks[m] & 1);
    }
    if (g.dl_n > at)
        fifo_a(g.dl + at, g.dl_n - at);
    static const uint32_t end = 0xf0000000u;
    fifo_a(&end, 1);
    g.st.words = g.dl_n + 1;
    g.st.prims = g.prims;
    return 0;
}

/* render registers in order (0x6ec first), start;
 * runs in the interrupt handler at geometry done */
static void kick_render(void)
{
    {
        uint32_t fbaddr = L_FB + g.cur_fb * g.fb_bytes;
        uint32_t c = g.fog_colour;
        WR(MB + MBX_R_EVACK, 0x4c);
        WR(MB + MBX_R_RND_6EC, 0);
        WR(MB + MBX_R_RND_LIST, L_LIST0);
        WR(MB + MBX_R_RND_610, 0x30001);
        WR(MB + MBX_R_RND_614, 0x1e3ce508);
        WR(MB + MBX_R_RND_618, 0x1e3ce508);
        WR(MB + MBX_R_RND_61C, 0x20007);
        WR(MB + MBX_R_RND_COLOUR, (c & 0xff00ff00u) | (c & 0xff) << 16 | (c >> 16 & 0xff));
        WR(MB + MBX_R_RND_644, 0);
        WR(MB + MBX_R_RND_648, 1);
        WR(MB + MBX_R_RND_64C, 0);
        WR(MB + MBX_R_RND_650, 6);
        WR(MB + MBX_R_RND_WIDTH, (uint32_t)(g.w - 1) << 16);
        WR(MB + MBX_R_RND_HEIGHT, (uint32_t)(g.h - 1) << 16);
        WR(MB + MBX_R_RND_FB, fbaddr);
        WR(MB + MBX_R_RND_STRIDE, g.plan.stride >> 2);
        WR(MB + MBX_R_RND_674, 0);
        WR(MB + MBX_R_RND_6D0, 1);
        WR(MB + MBX_R_RND_DEPTH, g.depth_clear | 1);
        WR(MB + MBX_R_RND_TILES, (g.plan.ty - 1) << 16 | (g.plan.tx - 1));
        WR(MB + MBX_R_RND_PARAM, L_PARAM);
        WR(MB + MBX_R_RND_START, 1);
    }
    g.t_kick = now_us();
}

/* render done = events 0x40 and 0x04 both seen; the handler acknowledged each. Geometry done comes first in the same wait. */
static int wait_render(void)
{
    if (!g.render_pending)
        return 0;
    uint32_t t0 = now_us();
    bool ok = ev_wait(MBX_EV_GEOMETRY | MBX_EV_RENDER_A | MBX_EV_RENDER_B, POLL_US + RENDER_WAIT_US);
    int old = mbx_hw_irq_save();
    g.kick_on_geom = false;
    mbx_hw_irq_restore(old);
    g.render_pending = false;
    g.st.wait_us = now_us() - t0;
    if (!ok) {
        g.st.timeouts++;
        g.fails++;
        g.alive = hw_setup() && g.fails < 3;
        g.st.resets++;
        return MBX_E_TIMEOUT;
    }
    g.fails = 0;
    g.st.frames++;
    /* the core wrote the frame buffer behind the cache */
    mbx_hw_cache_invalidate(g.base + L_FB + g.cur_fb * g.fb_bytes, g.fb_bytes);
    return 0;
}

int mbx_wait(void) { return wait_render(); }

/* converts the 32-bit frame (A:B:G:R, device-tested word order) to RGB565 for a 16-bit display. */
void mbx_present(int fb, uint16_t *dst)
{
    uint32_t t0 = now_us();
    const uint32_t *s = (const uint32_t *)(uintptr_t)(g.base + L_FB + (uint32_t)fb * g.fb_bytes);
    unsigned n = (unsigned)g.w * (unsigned)g.h;
    for (unsigned i = 0; i < n; i += 2) {
        uint32_t a = s[i], b = s[i + 1];
        uint32_t pa = (a & 0xf8) << 8 | ((a >> 5) & 0x7e0) | ((a >> 19) & 0x1f);
        uint32_t pb = (b & 0xf8) << 8 | ((b >> 5) & 0x7e0) | ((b >> 19) & 0x1f);
        ((uint32_t *)dst)[i >> 1] = pa | pb << 16;
    }
    g.st.convert_us = now_us() - t0;
}

/* ---- self test: the pipeline is checked on the unit before any caller relies on it ---- */
static uint32_t pix(int fb, int x, int y)
{
    return ((const uint32_t *)(uintptr_t)(g.base + L_FB + (uint32_t)fb * g.fb_bytes))[y * g.w + x];
}

static void fb_zero(int fb)
{
    volatile uint32_t *p = UNC(L_FB + fb * g.fb_bytes);
    for (uint32_t i = 0; i < g.fb_bytes / 4; i++)
        p[i] = 0;
    mbx_hw_cache_invalidate(g.base + L_FB + fb * g.fb_bytes, g.fb_bytes);
}

static void bbox(int fb, uint32_t bg, int *x0, int *y0, int *x1, int *y1, unsigned *count)
{
    *x0 = g.w; *y0 = g.h; *x1 = *y1 = -1; *count = 0;
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++)
            if (pix(fb, x, y) != bg) {
                (*count)++;
                if (x < *x0) *x0 = x;
                if (x > *x1) *x1 = x;
                if (y < *y0) *y0 = y;
                if (y > *y1) *y1 = y;
            }
}

static int run_frame(void)
{
    int rc = mbx_end_frame();
    if (rc)
        return rc;
    return mbx_wait();
}

/* 2-D: clear, an exact rectangle (768-pixel form of the device test, scaled), a second rectangle in the
 * same frame. Colours as device-tested (0xff3366cc -> word 0xffcc6633). */
static bool test2d(bool xf)
{
    g.caps.xf2d = xf;
    fb_zero(0);
    if (mbx_begin_frame(0))
        return false;
    mbx_clear(0xff204060);
    mbx_fill_rect(8, 4, 32, 24, 0xff3366cc);
    mbx_fill_rect(100, 50, 40, 30, 0xffcc6633);
    if (run_frame())
        return false;
    unsigned n = 0, bad = 0;
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++) {
            uint32_t want = 0xff604020u;
            if (x >= 8 && x < 40 && y >= 4 && y < 28) want = 0xffcc6633u;
            if (x >= 100 && x < 140 && y >= 50 && y < 80) want = 0xff3366ccu;
            if (pix(0, x, y) != want)
                bad++;
            n++;
        }
    return bad == 0 && n;
}

/* the transform kernel: rectangle (10,10)-(30,20) with scale (0.5, 2) and offset (20, 3) must land at
 * (25,23)-(35,43) */
static bool testxf(void)
{
    fb_zero(0);
    if (mbx_begin_frame(0))
        return false;
    mbx_set_view2d(0x8000, 0x20000, 20, 3);
    mbx_clear(0xff000000);
    mbx_fill_rect(10, 10, 20, 10, 0xff3366cc);
    if (run_frame())
        return false;
    int x0, y0, x1, y1;
    unsigned n;
    bbox(0, 0xff000000u, &x0, &y0, &x1, &y1, &n);
    return x0 == 25 && x1 == 34 && y0 == 23 && y1 == 42 && n == 200 &&
           pix(0, 30, 30) == 0xffcc6633u;
}

static void fvert(struct mbx_vertex *v, int fx, int fy, uint32_t argb)   /* x, y in 1/1024 */
{
    v->x = mbx_f(fx, 10); v->y = mbx_f(fy, 10); v->z = F_HALF;
    v->nx = 0; v->ny = 0; v->nz = F_ONE;
    v->argb = argb;
}

static void set_vp(int32_t xo, int32_t xs, int32_t yo, int32_t ys)   /* Q8 pixels */
{
    g.cal[0] = xo; g.cal[1] = xs; g.cal[2] = yo; g.cal[3] = ys;
    g.vp[0] = mbx_f(xo, 8);
    g.vp[1] = mbx_f(xs, 8);
    g.vp[2] = mbx_f(yo, 8);
    g.vp[3] = mbx_f(ys, 8);
    g.vp[4] = F_HALF;                           /* depth offset and scale 0.5 / 0.5 as device-tested */
    g.vp[5] = F_HALF;
}

static void ident_consts(struct mbx_consts *c)
{
    memset(c, 0, sizeof(*c));
    c->mvp[0] = F_ONE; c->mvp[5] = F_ONE; c->mvp[10] = F_ONE; c->mvp[15] = F_ONE;
    c->light[2] = F_ONE;                        /* towards +z */
    c->kd[0] = c->kd[1] = c->kd[2] = F_HALF;
    c->ka[0] = c->ka[1] = c->ka[2] = F_HALF;
    c->ka[3] = F_ONE;
}

/* one quad (clip +-0.5, w = 1) through the flat program; measures its edges */
static bool measure_quad(int prog, uint32_t argb, int *x0, int *y0, int *x1, int *y1, unsigned *n)
{
    struct mbx_vertex v[4];
    struct mbx_consts c;
    ident_consts(&c);
    fb_zero(0);
    if (mbx_begin_frame(0))
        return false;
    fvert(&v[0], -512, 512, argb);
    fvert(&v[1], -512, -512, argb);
    fvert(&v[2], 512, 512, argb);
    fvert(&v[3], 512, -512, argb);
    int drc = mbx_draw_strip(v, 4, prog, &c);
    if (run_frame() || drc)
        return false;
    bbox(0, 0, x0, y0, x1, y1, n);
    return true;
}

/* gain / offset fit of one axis: the measured edges give the actual slope and centre (Q8); the
 * parameters are corrected so that slope and centre reach the targets. */
static void fit_axis(int32_t *po, int32_t *ps, int32_t e0, int32_t e1, int32_t to, int32_t ts)
{
    /* the quad spans ndc -0.5..+0.5 of the axis: edge distance = |slope|. e0 is the edge at ndc -0.5 */
    int32_t sm = (e1 - e0) * 256;                       /* slope Q8 (negative for a flipped axis) */
    int32_t cm = (e0 + e1) * 128;                       /* centre Q8 */
    if (sm == 0)
        return;
    int64_t ns = (int64_t)(*ps) * ts / sm;
    int64_t no = *po + (int64_t)(to - cm) * (*ps) / sm;
    *ps = (int32_t)ns;
    *po = (int32_t)no;
}

static bool calibrate3d(void)
{
    int32_t xo = g.w * 128, xs = g.w * 128, yo = g.h * 128, ys = -g.h * 128;
    int x0, y0, x1, y1;
    unsigned n;
    for (int pass = 0; pass < 3; pass++) {
        set_vp(xo, xs, yo, ys);
        if (!measure_quad(MBX_PROG_FLAT, 0xff3366cc, &x0, &y0, &x1, &y1, &n) || !n)
            return false;
        /* expected: x in [w/4, 3w/4), y in [h/4, 3h/4) */
        int ex0 = g.w / 4, ex1 = g.w * 3 / 4, ey0 = g.h / 4, ey1 = g.h * 3 / 4;
        if (MBX_ABS(x0 - ex0) <= 1 && MBX_ABS(x1 + 1 - ex1) <= 1 && MBX_ABS(y0 - ey0) <= 1 && MBX_ABS(y1 + 1 - ey1) <= 1 &&
            pix(0, (ex0 + ex1) / 2, (ey0 + ey1) / 2) == 0xffcc6633u) {
            g.caps.vp_gain_x = (int16_t)((int64_t)xs * 256 / (g.w * 128));
            g.caps.vp_gain_y = (int16_t)((int64_t)ys * 256 / (-g.h * 128));
            return true;
        }
        /* ndc +0.5 on x is the right edge; on y it is the top edge (flipped axis) */
        fit_axis(&xo, &xs, x0, x1 + 1, g.w * 128, g.w * 128);
        fit_axis(&yo, &ys, y1 + 1, y0, g.h * 128, -g.h * 128);
        if (xs <= 0 || ys >= 0)
            return false;
    }
    return false;
}

static bool test_lit(void)
{
    struct mbx_vertex v[3];
    struct mbx_consts c;
    ident_consts(&c);
    /* light along +z, kd = ka = 0.5 on a front-facing normal: colour * 1.0; a normal turned away: * 0.5 */
    for (int pass = 0; pass < 2; pass++) {
        fb_zero(0);
        if (mbx_begin_frame(0))
            return false;
        fvert(&v[0], -512, 512, 0xff80c0e0);
        fvert(&v[1], -512, -512, 0xff80c0e0);
        fvert(&v[2], 512, 512, 0xff80c0e0);
        for (int i = 0; i < 3; i++)
            v[i].nz = pass ? mbx_f(-1, 0) : F_ONE;
        int drc = mbx_draw_tris(v, 1, MBX_PROG_LIT, &c);
        if (run_frame() || drc)
            return false;
        uint32_t p = pix(0, g.w * 3 / 10, g.h * 4 / 10);
        uint32_t r = p & 0xff;
        if (!pass && (r < 0x7c || r > 0x84))
            return false;                      /* factor 1.0: R 0x80 */
        if (pass && (r < 0x3c || r > 0x44))
            return false;                      /* ambient only, factor 0.5: R 0x40 */
    }
    return true;
}

/* two triangles in one frame, batch markers 0 / 1 */
static bool test_multi(void)
{
    struct mbx_vertex v[6];
    struct mbx_consts c;
    ident_consts(&c);
    fb_zero(0);
    if (mbx_begin_frame(0))
        return false;
    fvert(&v[0], -768, 768, 0xff3366cc); fvert(&v[1], -768, 256, 0xff3366cc); fvert(&v[2], -256, 768, 0xff3366cc);
    fvert(&v[3], 256, -256, 0xffcc6633); fvert(&v[4], 256, -768, 0xffcc6633); fvert(&v[5], 768, -256, 0xffcc6633);
    int drc = mbx_draw_tris(v, 2, MBX_PROG_FLAT, &c);
    if (run_frame() || drc)
        return false;
    return pix(0, g.w * 3 / 16 + 4, g.h * 3 / 16 + 4) == 0xffcc6633u &&
           pix(0, g.w * 11 / 16, g.h * 11 / 16) == 0xff3366ccu;
}

static size_t arena_need(int w, int h)
{
    uint32_t fb = ALIGN((uint32_t)w * 4 * (uint32_t)h, 0x1000);
    return ALIGN(L_FB + 2 * fb + 0x1000, 0x1000) + 0x1000 + DL_WORDS * 4 + MARK_MAX * 4 + 0x1000;
}

size_t mbx_arena_size(int w, int h) { return arena_need(w, h); }

void mbx_shutdown(void)
{
    if (!g.open)
        return;
    if (g.render_pending)
        wait_render();
    WR(MB + MBX_R_EVMASK, 0);
    MBX_VIC1_INTENCLEAR = IRQ_BIT;
    mbx_hw_irq_detach();
    WR(MB + MBX_R_RESET, 0x111); delay_us(500);
    WR(MB + MBX_R_RESET, 0);     delay_us(500);
    WR(MB + MBX_R_EVACK, 0xffff);
    WR(MB + MBX_R_MMU_CTL, RD(MB + MBX_R_MMU_CTL) & ~1u);
    gates_restore();
    g.open = g.alive = false;
}

int mbx_init(void *mem, size_t size, int w, int h)
{
    if (g.open)
        mbx_shutdown();
    uint32_t epoch = g.epoch;
    memset(&g, 0, sizeof(g));
    g.epoch = epoch + 1;
    g.vset = &vgp_set;
    mbx_hw_event_init();
    if (size < arena_need(w, h) || !mem)
        return MBX_E_MEM;
    g.w = w; g.h = h;
    if (!make_plan(&g.plan, w, h))
        return MBX_E_MEM;
    g.base = (uint8_t *)ALIGN((uintptr_t)mem, 0x1000);
    g.fb_bytes = ALIGN(g.plan.stride * (uint32_t)h, 0x1000);
    /* texture memory takes the arena beyond arena_size() (up to TEX_MAX and the
     * 4 MiB of device space one MMU level-2 table maps); 128-byte aligned (book ch. 10.10) */
    g.tex_off = ALIGN(L_FB + 2 * g.fb_bytes, 0x1000);
    {
        uint32_t extra = size > arena_need(w, h) ? (uint32_t)(size - arena_need(w, h)) & ~0xfffu : 0;
        uint32_t room = DEV_SPACE - g.tex_off - 0x2000u;
        g.tex_bytes = extra < TEX_MAX ? extra : TEX_MAX;
        if (g.tex_bytes > room)
            g.tex_bytes = room;
    }
    g.gpu_bytes = ALIGN(g.tex_off + g.tex_bytes + 0x1000, 0x1000);
    g.arena_pages = g.gpu_bytes >> 12;
    g.pt = (uint32_t *)MBX_UNCACHED(g.base + g.gpu_bytes);
    g.dl = (uint32_t *)(uintptr_t)(g.base + g.gpu_bytes + 0x1000);
    g.marks = g.dl + DL_WORDS;
    /* the arena may hold dirty lines of earlier users: clean and drop them, then clear it through
     * the uncached alias (device scripts: memset of the arena before the job) */
    mbx_hw_cache_clean_invalidate(g.base, g.gpu_bytes + 0x1000);
    for (uint32_t i = 0; i < g.gpu_bytes / 4; i++)
        UNC(0)[i] = 0;
    g.throttle = true;
    uint32_t t0 = now_us();
    gates_on();
    WR(MB + MBX_R_EVMASK, 0);
    mbx_hw_irq_attach();                        /* the host routes interrupt 53 to mbx_irq_handler() */
    MBX_VIC1_INTENABLE = IRQ_BIT;
    g.open = true;
    g.caps.width = (uint16_t)w;
    g.caps.height = (uint16_t)h;
    int core = read_identity();
    if (core < 0) {
        mbx_shutdown();
        return MBX_E_NODEV;
    }
    g.caps.core_type = (uint8_t)core;
    g.caps.frames_in_flight = 1;
    if (!hw_setup()) {
        mbx_shutdown();
        return MBX_E_TIMEOUT;
    }
    g.alive = true;
    g.sx = g.sy = 0x10000;

    /* 2-D must work; the transform program is optional (the device-tested pass-through remains) */
    if (test2d(true) && testxf()) {
        g.caps.xf2d = 1;
    } else {
        g.caps.xf2d = 0;
        g.alive = hw_setup();
        if (!g.alive || !test2d(false)) {
            mbx_shutdown();
            return MBX_E_SELFTEST;
        }
    }
    /* 3-D: flat program with the viewport fitted to the unit, then lit and batched primitives */
    g.caps.batch3d = 1;
    g.caps.d3 = 1;                              /* the draw calls are refused until a program is accepted */
    set_vp(g.w * 128, g.w * 128, g.h * 128, -g.h * 128);
    if (calibrate3d()) {
        if (!test_multi()) {
            g.caps.batch3d = 0;
            if (!test_multi())
                g.caps.d3 = 0;
        }
        if (g.caps.d3) {
            g.caps.lit = 1;
            if (!test_lit())
                g.caps.lit = 0;
        }
    } else {
        g.caps.d3 = 0;
    }
    if (!g.alive) {
        mbx_shutdown();
        return MBX_E_TIMEOUT;
    }
    g.fails = 0;
    memset(&g.st, 0, sizeof(g.st));
    g.st.selftest_us = now_us() - t0;
    return 0;
}

/* ---- low-level 3-D interface (the OpenGL ES library) ----
 * The words follow the scene grammar: state words, program upload, constant upload, and the
 * primitive headers 4, 5, 6, 7 and e. */
static int raw_open(unsigned words)
{
    if (!g.frame_open)
        return MBX_E_STATE;
    if (!g.alive)
        return MBX_E_NODEV;
    if (!dl_room(words))
        return MBX_E_MEM;
    g.cur_prog = PROG_RAW;
    return 0;
}

int mbx_vp_program(unsigned first, const uint32_t *ins, unsigned count)
{
    if (!count || first + count > 256)
        return MBX_E_STATE;
    int rc = raw_open(1 + 2 * count);
    if (rc)
        return rc;
    if (first < g.vset->slots && g.resident == RES_BASE)
        g.resident = RES_NONE;                  /* written over the base set */
    dl_put(0x90000000u | first << 16 | (first + count - 1));
    for (unsigned i = 0; i < 2 * count; i++)
        dl_put(ins[i]);
    return 0;
}

/* range words point at the base set's slots, so the base set is made resident first */
int mbx_vp_ranges(uint32_t stage_mask, const uint32_t *ranges)
{
    stage_mask &= 0xffffu;
    unsigned n = (unsigned)__builtin_popcount(stage_mask);
    if (!n)
        return 0;
    int rc = raw_open(1 + n);
    if (rc)
        return rc;
    rc = base_resident();
    if (rc)
        return rc;
    dl_put(0x80000000u | stage_mask);
    for (unsigned i = 0; i < n; i++)
        dl_put(ranges[i]);
    return 0;
}

int mbx_vp_load_set(const struct vgp_set *set)
{
    if (set && (!set->slots || set->slots > 256))
        return MBX_E_STATE;
    g.vset = set ? set : &vgp_set;
    g.resident = RES_NONE;                      /* loaded by the next frame that draws */
    g.epoch++;
    return 0;
}

int mbx_vp_use(unsigned handle, unsigned passes)
{
    if (handle >= g.vset->nprogs || passes < 1 || passes > 16)
        return MBX_E_STATE;
    const struct vgp_prog *p = &g.vset->progs[handle];
    uint32_t r = p->range | (passes - 1) << 16;
    return mbx_vp_ranges(1u << p->stage, &r);
}

int mbx_vp_load_user(const uint32_t *ins, unsigned count, uint32_t stage_mask, const uint32_t *ranges)
{
    stage_mask &= 0xffffu;
    unsigned n = (unsigned)__builtin_popcount(stage_mask);
    if (!count || count > 256 || !n)
        return MBX_E_STATE;
    int rc = raw_open(2 + 2 * count + 16);
    if (rc)
        return rc;
    dl_put(0x90000000u | (count - 1));
    for (unsigned i = 0; i < 2 * count; i++)
        dl_put(ins[i]);
    /* all 16 range words: the program's stages, the others empty */
    dl_put(0x8000ffffu);
    for (unsigned s = 0, k = 0; s < 16; s++)
        dl_put(stage_mask & (1u << s) ? ranges[k++] : 0xffffff00u);
    g.resident = RES_USER;
    g.epoch++;
    return 0;
}

int mbx_vp_consts(unsigned first, const uint32_t *vec4, unsigned count)
{
    if (!count || first + count > 128)
        return MBX_E_STATE;
    int rc = raw_open(1 + 4 * count);
    if (rc)
        return rc;
    dl_put(0xa0000000u | first << 16 | (first + count - 1));
    for (unsigned i = 0; i < 4 * count; i++)
        dl_put(vec4[i]);
    return 0;
}

/* exactly the words the mask selects, in bit order (book G-51, G-52); bit 6 (the +0xe0 word) and
 * bit 8 are refused: their meaning is unknown (G-50, G-53) */
int mbx_send_state(uint32_t mask, const struct mbx_state *st)
{
    mask &= 0x1ffu;
    if (mask & ~MBX_SB_ALL)
        return MBX_E_STATE;
    if (!mask)
        return 0;
    int rc = raw_open(18);
    if (rc)
        return rc;
    dl_put(0x10000000u | mask);
    if (mask & MBX_SB_WORD0) { dl_put(st->word0); g.raw.word0 = st->word0; }
    if (mask & MBX_SB_WORD1) { dl_put(st->word1); g.raw.word1 = st->word1; }
    if (mask & MBX_SB_TEX0)
        for (int i = 0; i < 3; i++) { dl_put(st->tex0[i]); g.raw.tex0[i] = st->tex0[i]; }
    if (mask & MBX_SB_TEX1)
        for (int i = 0; i < 3; i++) { dl_put(st->tex1[i]); g.raw.tex1[i] = st->tex1[i]; }
    if (mask & MBX_SB_CLIP) { dl_put(st->clip); g.raw.clip = st->clip; }
    if (mask & MBX_SB_LAYOUT) { dl_put(st->layout); g.raw.layout = st->layout; }
    if (mask & MBX_SB_VIEWPORT)
        for (int i = 0; i < 6; i++) { dl_put(st->vp[i]); g.raw.vp[i] = st->vp[i]; }
    g.raw_state_since_prim = true;
    return 0;
}

uint32_t *mbx_prim(unsigned header, uint32_t payload, uint32_t outword, uint32_t size_word, unsigned nwords)
{
    if (header != MBX_HDR_STRIP && header != MBX_HDR_FAN && header != MBX_HDR_LINES &&
        header != MBX_HDR_LIST && header != MBX_HDR_POINTS)
        return NULL;
    if (raw_open(nwords + 8))
        return NULL;
    /* the multi-primitive rule (G-54): a frame stalls when two primitives follow each other with
     * no state packet between them; the device-tested packet is state word 0 alone (mask 1) */
    if (g.prims && !g.raw_state_since_prim && !g.caps.batch3d) {
        dl_put(0x10000001u);
        dl_put(g.raw.word0);
    }
    dl_put((uint32_t)header << 28 | (payload & 0x0fffffffu));
    if (header == MBX_HDR_LINES || header == MBX_HDR_POINTS)
        dl_put(size_word);
    dl_put(outword);
    uint32_t *at = g.dl + g.dl_n;
    g.dl_n += nwords;
    /* window C marker after the vertex words (0 = next primitive, 1 = end of batch); one batch per primitive unless batch3d passed */
    g.marks[g.nmarks++] = ((g.dl_n) << 1) | (g.caps.batch3d ? 0u : 1u);
    g.raw_state_since_prim = false;
    g.prims++;
    g.lastc3d = true;
    return at;
}

/* for the normal orientation: x + w/2, w/2, H - (y + h/2), -h/2, applied to
 * the mapping calibrate3d() measured for the full target (the calibration equals the formula
 * when the unit follows it) */
void mbx_viewport(int x, int y, int w, int h, uint32_t zoff, uint32_t zscale, uint32_t vp[6])
{
    int64_t W2 = (int64_t)g.w * 128, H2 = (int64_t)g.h * 128;      /* Q8 half sizes */
    int64_t ixo = (int64_t)x * 256 + (int64_t)w * 128, ixs = (int64_t)w * 128;
    int64_t iyo = (int64_t)(g.h - y) * 256 - (int64_t)h * 128, iys = -(int64_t)h * 128;
    int64_t xs = g.cal[1] ? g.cal[1] : W2, ys = g.cal[3] ? g.cal[3] : -H2;
    int64_t xo = g.cal[1] ? g.cal[0] : W2, yo = g.cal[3] ? g.cal[2] : H2;
    vp[0] = mbx_f((int32_t)(xo + (ixo - W2) * xs / W2), 8);
    vp[1] = mbx_f((int32_t)(ixs * xs / W2), 8);
    vp[2] = mbx_f((int32_t)(yo + (iyo - H2) * ys / -H2), 8);
    vp[3] = mbx_f((int32_t)(iys * ys / -H2), 8);
    vp[4] = zoff;
    vp[5] = zscale;
}

uint32_t mbx_clip_word(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g.w) x1 = g.w;
    if (y1 > g.h) y1 = g.h;
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;
    return clip_word(x0, y0, x1, y1);
}

int mbx_get_texmem(struct mbx_texmem *out)
{
    if (!g.open)
        return MBX_E_NODEV;
    out->cpu = (void *)UNC(g.tex_off);
    out->dev = g.tex_off;
    out->size = g.tex_bytes;
    return 0;
}

void mbx_set_depth_clear(uint32_t bits) { g.depth_clear = bits & ~1u; }
void mbx_set_fog_colour(uint32_t rgba) { g.fog_colour = rgba; }
uint32_t mbx_vp_epoch(void) { return g.epoch; }

const uint32_t *mbx_frame(int fb)
{
    return (const uint32_t *)(uintptr_t)(g.base + L_FB + (uint32_t)(fb & 1) * g.fb_bytes);
}

bool mbx_alive(void) { return g.open && g.alive; }
const struct mbx_caps *mbx_get_caps(void) { return &g.caps; }
void mbx_get_stats(struct mbx_stats *out) { *out = g.st; }
uint32_t mbx_usec(void) { return now_us(); }

const struct mbx_api mbx_api = {
    mbx_init, mbx_shutdown, mbx_alive, mbx_get_caps, mbx_arena_size,
    mbx_begin_frame, mbx_set_view2d, mbx_clear, mbx_fill_rect,
    mbx_draw_tris, mbx_draw_strip, mbx_end_frame, mbx_wait,
    mbx_present, mbx_get_stats, mbx_usec,
    mbx_vp_program, mbx_vp_ranges, mbx_vp_consts, mbx_send_state, mbx_prim,
    mbx_viewport, mbx_clip_word, mbx_get_texmem, mbx_set_depth_clear, mbx_vp_epoch,
    mbx_frame, mbx_set_fog_colour, mbx_vp_load_set, mbx_vp_use, mbx_vp_load_user,
};
