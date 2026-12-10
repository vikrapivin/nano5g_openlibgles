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
/* MBX Lite + VGP Lite driver for the nano 5G (S5L8730): public interface.
 *
 * A frame is begin_frame() -> draw calls -> end_frame() -> wait(). The draw calls only append
 * words to a list in RAM. begin_frame() and end_frame() are the calls that write hardware
 * state; end_frame() returns as soon as the list is streamed, and the interrupt handler starts
 * the render at geometry done, so the caller can convert and show the previous frame while the
 * core works. wait() sleeps until the render is done.
 *
 * Returns are 0 on success and a negative MBX_E_* on failure. After a timeout the driver has
 * reset the core and the frame is lost; the caller draws the next one or falls back to the CPU
 * (mbx_alive()).
 *
 * The driver is single-threaded: one caller at a time, and mbx_irq_handler() from the
 * interrupt-53 entry of the host. What the host must provide is in include/gles_port.h. */
#ifndef MBX_H
#define MBX_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "vgp_set.h"

#define MBX_E_NODEV   (-1)  /* no core, bad identity, or the driver has given up */
#define MBX_E_MEM     (-2)  /* arena too small or too many words in a frame */
#define MBX_E_TIMEOUT (-3)  /* a wait expired; the core was reset */
#define MBX_E_SELFTEST (-4) /* the 2-D self test failed */
#define MBX_E_STATE   (-5)  /* call in the wrong state, or a draw the frame cannot hold */
#define MBX_E_UNSUPPORTED (-6) /* 3-D / lit path failed its self test */

#define MBX_PROG_FLAT 0     /* position + packed colour per vertex */
#define MBX_PROG_LIT  1     /* adds a normal and one directional light */

/* constants of the 3-D programs, IEEE single bit patterns:
 * mvp[16]  rows 0..3 of the model-view-projection matrix, clip = M * (x, y, z, 1)
 * light[4] direction towards the light (model space), kd[4] = (kd, kd, kd, 0), ka[4] = (ka, ka, ka, 1) */
struct mbx_consts {
    uint32_t mvp[16];
    uint32_t light[4], kd[4], ka[4];
};

/* one vertex: position as float bits, normal as float bits (LIT only), colour 0xAARRGGBB */
struct mbx_vertex {
    uint32_t x, y, z;
    uint32_t nx, ny, nz;
    uint32_t argb;
};

struct mbx_caps {
    uint16_t width, height;     /* render target = frame buffer, pixels */
    uint8_t core_type;          /* identity */
    uint8_t xf2d;               /* the 2-D transform program passed its self test */
    uint8_t d3;                 /* 3-D program passed its self test (viewport calibrated) */
    uint8_t lit;                /* lit 3-D program passed */
    uint8_t batch3d;            /* several primitives in one batch passed (else one batch each) */
    uint8_t frames_in_flight;   /* 1 */
    int16_t vp_gain_x, vp_gain_y; /* measured viewport gain, 1/256 */
};

struct mbx_stats {
    uint32_t frames;            /* frames completed */
    uint32_t timeouts;          /* waits that expired */
    uint32_t resets;            /* core resets done by the driver */
    uint32_t fifo_stalls;       /* FIFO bursts written without room being seen */
    uint32_t words;             /* words streamed in the last frame */
    uint32_t prims;             /* primitives in the last frame */
    uint32_t geom_us;           /* last frame: begin..geometry done (stream + tile accelerator) */
    uint32_t render_us;         /* last frame: render started .. render done seen by the handler */
    uint32_t wait_us;           /* last frame: time mbx_wait() blocked (GPU time not overlapped) */
    uint32_t convert_us;        /* last mbx_present() */
    uint32_t selftest_us;
    /* interrupt 53: handler entries, and the registers when the last wait expired (to_want = 0:
     * no wait has expired since init) */
    uint32_t irqs;
    uint32_t to_want, to_seen;  /* events waited for / seen by then */
    uint32_t to_status;         /* core register +0x12c */
    uint32_t to_enable;         /* core register +0x130 */
    uint32_t to_vic_raw;        /* VIC1 raw inputs */
    uint32_t to_vic_irq;        /* VIC1 IRQ status */
    uint32_t to_vic_en;         /* VIC1 enables */
    uint32_t to_vic_edge0;      /* VIC1 edge word 0 */
};

/* primitive headers */
#define MBX_HDR_STRIP  0x4  /* triangle strip */
#define MBX_HDR_FAN    0x5  /* triangle fan */
#define MBX_HDR_LINES  0x6  /* connected line strip; size word = half width (float bits) */
#define MBX_HDR_LIST   0x7  /* triangle list */
#define MBX_HDR_POINTS 0xe  /* independent squares; size word = half extent (float bits) */

/* state packet blocks: mask bit -> words */
#define MBX_SB_WORD0    0x01u  /* state word 0 */
#define MBX_SB_WORD1    0x02u  /* state word 1 */
#define MBX_SB_TEX0     0x04u  /* texture unit 0, three words */
#define MBX_SB_TEX1     0x08u  /* texture unit 1, three words */
#define MBX_SB_CLIP     0x10u  /* clip rectangle word */
#define MBX_SB_LAYOUT   0x20u  /* attribute layout word */
#define MBX_SB_VIEWPORT 0x80u  /* viewport block, six words */
#define MBX_SB_ALL      0xbfu

struct mbx_state {
    uint32_t word0, word1;
    uint32_t tex0[3], tex1[3];
    uint32_t clip, layout;
    uint32_t vp[6];
};

struct mbx_texmem {
    void *cpu;                  /* uncached alias: CPU writes reach the core without a cache clean */
    uint32_t dev;               /* device address of cpu[0] */
    uint32_t size;              /* bytes (0: no texture memory in this arena) */
};

/* ---- bring-up and shutdown ---- */

/* RAM the driver needs for a w x h render target (bytes, without texture memory). Pass at least
 * this much to mbx_init(); more memory beyond it becomes texture memory (up to 1.5 MiB). */
size_t mbx_arena_size(int w, int h);

/* Bring the core up: clocks, identity, reset, MMU, parameter memory, interrupt, self test.
 * mem/size: RAM for the core (the driver aligns it to 4 KiB itself), w/h: render size.
 * Returns 0 or MBX_E_MEM, MBX_E_NODEV, MBX_E_TIMEOUT, MBX_E_SELFTEST. On failure the core is
 * shut down again. Calling it while open shuts down first. */
int  mbx_init(void *mem, size_t size, int w, int h);
void mbx_shutdown(void);
bool mbx_alive(void);
const struct mbx_caps *mbx_get_caps(void);
void mbx_get_stats(struct mbx_stats *out);
uint32_t mbx_usec(void);        /* the microsecond counter (gles_port_usec) */

/* The interrupt-53 handler, called in interrupt context whenever interrupt 53 (VIC1 input 21)
 * fires. The host reaches it through gles_gpu_irq() (gles_port.h). */
void mbx_irq_handler(void);

/* ---- frame cycle ---- */
int mbx_begin_frame(int fb);                 /* fb 0 or 1: the frame buffer to render into */
int mbx_end_frame(void);                     /* streams the list, starts the render, returns */
int mbx_wait(void);                          /* render done (timeout 300 ms, then reset) */

/* frame buffer fb -> RGB565 dst (width pixels per row, tightly packed); call after mbx_wait() */
void mbx_present(int fb, uint16_t *dst);
/* the frame buffer fb as the core wrote it (A:B:G:R words, width x height), after mbx_wait() */
const uint32_t *mbx_frame(int fb);

/* ---- 2-D (pixel coordinates; the view transform is applied by the core) ---- */
int mbx_set_view2d(int32_t sx16, int32_t sy16, int32_t ox, int32_t oy);   /* screen = v * s/65536 + o */
int mbx_clear(uint32_t argb);
int mbx_fill_rect(int x, int y, int w, int h, uint32_t argb);

/* ---- 3-D, ready-made programs ---- */
int mbx_draw_tris(const struct mbx_vertex *v, int ntris, int program, const struct mbx_consts *c);
int mbx_draw_strip(const struct mbx_vertex *v, int nverts, int program, const struct mbx_consts *c);

/* ---- low-level 3-D interface (what the OpenGL ES library uses) ----
 * These calls append the words of the scene grammar to the frame: vertex-program packets,
 * constant packets, state packets, primitive headers and vertex words. They are valid between
 * mbx_begin_frame() and mbx_end_frame(). The driver keeps the multi-primitive rule: two
 * primitives need a state packet between them; when none was sent since the previous primitive
 * and caps->batch3d is 0, mbx_prim() first repeats state word 0. */

/* Vertex programs. Instruction memory holds a program set (include/vgp_set.h): the base set is
 * the set of the build's program list (vgp-set.h, vgp_set) unless mbx_vp_load_set() names
 * another. The driver loads the base set into slots 0.. in the first frame that needs it and
 * again after a core reset or a user program's set; its own draws use its kernels in the
 * built-in set (they return MBX_E_STATE while another base set is loaded). */

/* the base set from the next frame on; NULL: the built-in set. Valid after mbx_init(). */
int mbx_vp_load_set(const struct vgp_set *set);
/* run program handle of the base set: its stage's range word with passes (1..16) */
int mbx_vp_use(unsigned handle, unsigned passes);
/* a user program as a set of its own: count instructions into slots 0.., and all 16 range
 * words (the stages of stage_mask from ranges, lowest stage first; the others empty). The base
 * set is loaded again by the next mbx_vp_ranges() / mbx_vp_use() / driver draw. */
int mbx_vp_load_user(const uint32_t *ins, unsigned count, uint32_t stage_mask, const uint32_t *ranges);
/* instruction packet: count two-word instructions into slots first..first+count-1 (a user
 * program beside the base set: first >= the base set's slots) */
int mbx_vp_program(unsigned first, const uint32_t *ins, unsigned count);
/* range-word packet: one range word per set bit of stage_mask, lowest stage first; the base set
 * is loaded first when the slots hold something else */
int mbx_vp_ranges(uint32_t stage_mask, const uint32_t *ranges);
/* constant packet: count vec4 (4 words each) into c[first]..c[first+count-1] */
int mbx_vp_consts(unsigned first, const uint32_t *vec4, unsigned count);
/* state packet: mask word, then the blocks of s the mask selects, in bit order (MBX_SB_*) */
int mbx_send_state(uint32_t mask, const struct mbx_state *s);
/* primitive header (MBX_HDR_*) with its payload, output word (stage-enable mask) and, for the
 * line and point headers, the size word; returns where the caller writes exactly nwords vertex
 * words (before any other driver call), or NULL (frame not open / list full) */
uint32_t *mbx_prim(unsigned header, uint32_t payload, uint32_t outword, uint32_t size_word, unsigned nwords);
/* viewport block for the GL box (x, y from the lower left, as glViewport) on the calibrated 3-D
 * mapping, with the two depth words (float bits) */
void mbx_viewport(int x, int y, int w, int h, uint32_t zoff, uint32_t zscale, uint32_t vp[6]);
/* clip rectangle word (16-pixel units, rounded outward) for pixels x0..x1-1, y0..y1-1 from the top */
uint32_t mbx_clip_word(int x0, int y0, int x1, int y1);
/* texture memory: an uncached CPU pointer, its device address (4 KiB aligned) and size */
int mbx_get_texmem(struct mbx_texmem *out);
/* render register +0x6dc: depth clear value (float bits) | 1, from the next frame on (default 0) */
void mbx_set_depth_clear(uint32_t bits);
/* render register +0x63c: the fog colour, from the next frame on (default 0, black). rgba is
 * 0xAARRGGBB; the register gets R and B swapped, i.e. R in bits 7:0 like a
 * frame-buffer word (device: GPU-Q41). Fog needs state word 0 bits 23 and 24 and the factor in
 * o2.w (1 = none, 0 = this colour) */
void mbx_set_fog_colour(uint32_t rgba);
/* changes whenever program memory, range words or constants may no longer hold what the caller
 * uploaded (core reset, a new base set, a user program's set, or the draw_tris/draw_strip/
 * fill_rect/clear programs) */
uint32_t mbx_vp_epoch(void);

/* ---- the same calls as a table, in the order of the original interface ---- */
struct mbx_api {
    int (*init)(void *mem, size_t size, int w, int h);
    void (*shutdown)(void);
    bool (*alive)(void);
    const struct mbx_caps *(*caps)(void);
    size_t (*arena_size)(int w, int h);
    int (*begin_frame)(int fb);
    int (*set_view2d)(int32_t sx16, int32_t sy16, int32_t ox, int32_t oy);
    int (*clear)(uint32_t argb);
    int (*fill_rect)(int x, int y, int w, int h, uint32_t argb);
    int (*draw_tris)(const struct mbx_vertex *v, int ntris, int program, const struct mbx_consts *c);
    int (*draw_strip)(const struct mbx_vertex *v, int nverts, int program, const struct mbx_consts *c);
    int (*end_frame)(void);
    int (*wait)(void);
    void (*present)(int fb, uint16_t *dst);
    void (*get_stats)(struct mbx_stats *out);
    uint32_t (*usec)(void);
    int (*vp_program)(unsigned first, const uint32_t *ins, unsigned count);
    int (*vp_ranges)(uint32_t stage_mask, const uint32_t *ranges);
    int (*vp_consts)(unsigned first, const uint32_t *vec4, unsigned count);
    int (*state)(uint32_t mask, const struct mbx_state *s);
    uint32_t *(*prim)(unsigned header, uint32_t payload, uint32_t outword, uint32_t size_word, unsigned nwords);
    void (*viewport)(int x, int y, int w, int h, uint32_t zoff, uint32_t zscale, uint32_t vp[6]);
    uint32_t (*clip_word)(int x0, int y0, int x1, int y1);
    int (*texmem)(struct mbx_texmem *out);
    void (*set_depth_clear)(uint32_t bits);
    uint32_t (*vp_epoch)(void);
    const uint32_t *(*frame)(int fb);
    void (*set_fog_colour)(uint32_t rgba);
    int (*vp_load_set)(const struct vgp_set *set);
    int (*vp_use)(unsigned handle, unsigned passes);
    int (*vp_load_user)(const uint32_t *ins, unsigned count, uint32_t stage_mask, const uint32_t *ranges);
};
extern const struct mbx_api mbx_api;

/* float bits of v / 2^frac for a signed integer (truncating) */
static inline uint32_t mbx_f(int32_t v, int frac)
{
    uint32_t s = 0, u = (uint32_t)v;
    if (!v)
        return 0;
    if (v < 0) {
        s = 0x80000000u;
        u = (uint32_t)(-v);
    }
    int n = __builtin_clz(u);
    return s | ((uint32_t)(158 - n - frac) << 23) | (((u << n) >> 8) & 0x7fffffu);
}
#endif
