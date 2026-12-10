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
/* What the OpenGL ES library needs from its host: the 3-D core (a table of operations), the RGB565
 * display buffer and a rectangle update, a microsecond clock, optionally a bigger stack for the
 * GLSL compiler. The host fills one struct gles_platform and passes it to gles_open().
 *
 * The structures that cross this interface (caps, stats, state words, texture memory) are
 * defined here, with the layout of the nano 5G driver's structures of the same names, so a host
 * with that driver can pass its functions through; a host with another core fills them itself.
 * The library depends on nothing but <stdint.h>, <stdbool.h> and <stddef.h>. */
#ifndef GLES_PLATFORM_H
#define GLES_PLATFORM_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* returns of the core operations and of the pipeline: 0 or a negative value */
#define GLES_GPU_E_NODEV   (-1)  /* no core, bad identity, or the core has given up */
#define GLES_GPU_E_MEM     (-2)  /* arena too small or too many words in a frame */
#define GLES_GPU_E_TIMEOUT (-3)  /* a wait expired; the core was reset */
#define GLES_GPU_E_SELFTEST (-4) /* the self test failed */
#define GLES_GPU_E_STATE   (-5)  /* call in the wrong state, or a draw the frame cannot hold */
#define GLES_GPU_E_UNSUPPORTED (-6) /* the 3-D path is missing */

struct gles_gpu_caps {
    uint16_t width, height;     /* render target = frame buffer, pixels */
    uint8_t core_type;
    uint8_t xf2d;
    uint8_t d3;                 /* the 3-D path passed its self test (required) */
    uint8_t lit;
    uint8_t batch3d;            /* several primitives in one batch work (else one batch each) */
    uint8_t frames_in_flight;
    int16_t vp_gain_x, vp_gain_y;
};

struct gles_gpu_stats {
    uint32_t frames;            /* frames completed */
    uint32_t timeouts;          /* waits that expired */
    uint32_t resets;            /* core resets done by the driver */
    uint32_t fifo_stalls;
    uint32_t words;             /* words streamed in the last frame */
    uint32_t prims;             /* primitives in the last frame */
    uint32_t geom_us;           /* last frame: begin .. geometry done */
    uint32_t render_us;         /* last frame: render started .. render done seen by wait() */
    uint32_t wait_us;           /* last frame: time wait() blocked */
    uint32_t convert_us;
    uint32_t selftest_us;
    uint32_t irqs;
    uint32_t to_want, to_seen, to_status, to_enable;
    uint32_t to_vic_raw, to_vic_irq, to_vic_en, to_vic_edge0;
};

/* state packet blocks: mask bit -> words */
#define GLES_GPU_HDR_STRIP  0x4  /* triangle strip */
#define GLES_GPU_HDR_FAN    0x5  /* triangle fan */
#define GLES_GPU_HDR_LINES  0x6  /* connected line strip; size word = half width (float bits) */
#define GLES_GPU_HDR_LIST   0x7  /* triangle list */
#define GLES_GPU_HDR_POINTS 0xe  /* independent squares; size word = half extent (float bits) */

#define GLES_GPU_SB_WORD0    0x01u
#define GLES_GPU_SB_WORD1    0x02u
#define GLES_GPU_SB_TEX0     0x04u   /* three words */
#define GLES_GPU_SB_TEX1     0x08u   /* three words */
#define GLES_GPU_SB_CLIP     0x10u
#define GLES_GPU_SB_LAYOUT   0x20u
#define GLES_GPU_SB_VIEWPORT 0x80u   /* six words */
#define GLES_GPU_SB_ALL      0xbfu

struct gles_gpu_state {
    uint32_t word0, word1;
    uint32_t tex0[3], tex1[3];
    uint32_t clip, layout;
    uint32_t vp[6];
};

struct gles_gpu_texmem {
    void *cpu;                  /* uncached alias: CPU writes reach the core without a cache clean */
    uint32_t dev;               /* device address of cpu[0] */
    uint32_t size;              /* bytes (0: no texture memory in this arena) */
};

/* The core. A frame is begin_frame() -> the appended packets -> end_frame() (streams the list,
 * starts the render, returns) -> wait() (render done). The calls between begin_frame() and
 * end_frame() only append words to a list. Every call returns 0 or a negative GLES_GPU_E_*. */
struct gles_gpu_ops {
    /* mem/size: the arena (RAM the core may use, from gles_open); w/h: render size */
    int (*init)(void *mem, size_t size, int w, int h);
    void (*shutdown)(void);
    bool (*alive)(void);
    const struct gles_gpu_caps *(*caps)(void);
    size_t (*arena_size)(int w, int h);

    int (*begin_frame)(int fb);                 /* fb 0 or 1 */
    int (*end_frame)(void);
    int (*wait)(void);
    void (*get_stats)(struct gles_gpu_stats *out);

    /* instruction packet: count two-word instructions into slots first..first+count-1 */
    int (*vp_program)(unsigned first, const uint32_t *ins, unsigned count);
    /* range-word packet: one range word per set bit of stage_mask, lowest stage first. The
     * library's fixed-function programs are the base program set of the core (the build's
     * program list): the core makes it resident before these range words take effect */
    int (*vp_ranges)(uint32_t stage_mask, const uint32_t *ranges);
    /* constant packet: count vec4 (4 words each) into c[first]..c[first+count-1] */
    int (*vp_consts)(unsigned first, const uint32_t *vec4, unsigned count);
    /* state packet: mask word, then the blocks of s the mask selects, in bit order */
    int (*state)(uint32_t mask, const struct gles_gpu_state *s);
    /* primitive header with its payload, output word (stage-enable mask) and, for the line and
     * point headers, the size word; returns where the caller writes exactly nwords vertex words
     * (before any other call), or NULL (frame not open / list full) */
    uint32_t *(*prim)(unsigned header, uint32_t payload, uint32_t outword, uint32_t size_word, unsigned nwords);
    /* viewport block for the GL box (x, y from the lower left) with the two depth words */
    void (*viewport)(int x, int y, int w, int h, uint32_t zoff, uint32_t zscale, uint32_t vp[6]);
    /* clip rectangle word for pixels x0..x1-1, y0..y1-1 from the top */
    uint32_t (*clip_word)(int x0, int y0, int x1, int y1);
    int (*texmem)(struct gles_gpu_texmem *out);
    /* depth clear value (float bits), from the next frame on */
    void (*set_depth_clear)(uint32_t bits);
    /* changes whenever program memory, range words or constants may no longer hold what the
     * library uploaded (core reset, another program set) */
    uint32_t (*vp_epoch)(void);
    /* the frame buffer fb as the core wrote it: width x height words A:B:G:R (A in bits 31:24,
     * R in 7:0), valid after wait() until the next frame that renders into fb */
    const uint32_t *(*frame)(int fb);
    /* optional (NULL: the core keeps its fog colour): GL_FOG_COLOR for the next frame,
     * 0xAARRGGBB */
    void (*set_fog_colour)(uint32_t rgba);
    /* optional (NULL: user programs only beside the base set, GLES_VP_ALONGSIDE): a user
     * program as a set of its own, count instructions into slots 0.. and all 16 range words (the
     * stages of stage_mask from ranges, lowest stage first; the others empty); the base set is
     * made resident again by the next vp_ranges() */
    int (*vp_load_user)(const uint32_t *ins, unsigned count, uint32_t stage_mask, const uint32_t *ranges);
};

struct gles_platform {
    struct gles_gpu_ops gpu;

    /* the display: RGB565 pixels, row y at fb + y * stride; update_rect makes the panel show a
     * rectangle of fb (x, y, w, h in pixels). The library writes fb itself (the frame, then the
     * overlay) and calls update_rect for the rows that changed. */
    uint16_t *fb;
    int width, height, stride;
    void (*update_rect)(int x, int y, int w, int h);

    /* free-running microsecond counter */
    uint32_t (*usec)(void);

    /* optional: run fn(arg) to completion on a stack of at least stack_bytes and return 0, or
     * return a negative value when that is not possible. The on-device GLSL compiler (built only with GLES_GLSL=1)
     * recurses once per expression and statement level and needs about 24 KiB; without this hook
     * it runs on the caller's stack. Unused in a build without the compiler. */
    int (*run_on_stack)(void (*fn)(void *), void *arg, size_t stack_bytes);
};

#endif
