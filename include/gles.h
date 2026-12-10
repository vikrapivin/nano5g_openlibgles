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
/* OpenGL ES 1.1 (Common profile) on the nano 5G MBX Lite + VGP Lite, with buffer objects and, in
 * GLES2/gl2.h, OpenGL ES 2.0-style vertex shaders (GLSL ES 1.00, compiled on the device; the pixel
 * stage stays fixed-function).
 *
 * A standalone library: the host describes the core, the display and a clock in a struct
 * gles_platform (gles_platform.h) and gives gles_open() the RAM block for the core's arena and
 * texture memory. The library runs the frame pipeline itself (like eglSwapBuffers):
 *
 *     gles_open(&platform, mem, size);
 *     for (;;) {
 *         gles_begin_frame();
 *         ... GL calls ...
 *         gles_swap();            // the GPU renders this frame while the previous one is
 *     }                           // converted into the display buffer and shown
 *     gles_close();
 *
 * Frames are double buffered. gles_swap() ends frame N and starts it on the core; while the core
 * renders it, frame N-1 is converted into the host's RGB565 buffer (rows whose pixels did not
 * change are not sent), the overlay hook draws on top, the changed rows go to the panel through
 * update_rect, and then gles_swap() waits for frame N. GL draw calls outside a frame set
 * GL_INVALID_OPERATION.
 *
 * GL features that rest on hardware not yet shown working on a device are listed in
 * gles_context.c. */
#ifndef GLES_H
#define GLES_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "gles_platform.h"

struct gles_stats {
    /* GL counters */
    uint32_t draws;             /* GL draw calls that reached the core */
    uint32_t prims;             /* primitive headers */
    uint32_t verts;             /* vertices streamed */
    uint32_t state_packets;
    uint32_t const_vec4;        /* constant vectors uploaded */
    uint32_t prog_slots;        /* instruction slots uploaded */
    uint32_t range_words;
    uint32_t gpu_errors;        /* core calls of the draws that failed (frame list full, ...) */
    uint32_t first_error;       /* first GL error since gles_open (0 none) */
    /* pipeline: counts and sums in microseconds over all frames since gles_open */
    uint32_t frames;            /* gles_swap() calls that ended a frame */
    uint32_t pipe_errors;       /* begin_frame / end_frame / wait failures (frame lost) */
    uint32_t build_us;          /* gles_begin_frame() .. start of gles_swap(): the GL calls */
    uint32_t geom_us;           /* core: begin .. geometry done */
    uint32_t render_us;         /* core: render started .. render done */
    uint32_t wait_us;           /* gles_swap() blocked on the core (GPU time not overlapped) */
    uint32_t convert_us;        /* frame N-1 -> display buffer */
    uint32_t overlay_us;        /* the overlay hook */
    uint32_t display_us;        /* update_rect calls */
    uint32_t present_us;        /* convert + overlay + display */
    uint32_t frame_us;          /* gles_begin_frame() .. end of gles_swap() */
    uint32_t displays;          /* frames shown */
    uint32_t display_rows;      /* rows sent to the panel, summed */
};

/* Starts the core through p->gpu in mem/size (the arena; at least gpu.arena_size(width,
 * height)) and the library. p is copied. Returns 0, or a negative GLES_GPU_E_* (the core is not
 * started again on a failure of the library: gles_close() is not needed then). The first frame
 * shown is sent whole. */
int gles_open(const struct gles_platform *p, void *mem, size_t size);
/* stops the core */
void gles_close(void);
/* false once the core has given up */
bool gles_alive(void);

/* frame: the library picks the buffer */
int gles_begin_frame(void);
/* ends the frame, streams it and shows the previous one (see above); waits for the render */
int gles_swap(void);

/* a hook that draws on the display buffer after the previous frame was converted into it (text,
 * a fps counter); it calls gles_mark_rows() for the rows it changed. NULL removes it. */
void gles_set_overlay(void (*draw)(void *ctx), void *ctx);
/* rows y0..y1-1 of the display buffer differ from what the panel shows (y1 exclusive) */
void gles_mark_rows(int y0, int y1);
/* the next display sends every row: call after the host showed a screen of its own */
void gles_display_all(void);

/* the frame the last gles_swap() rendered: width x height words A:B:G:R (R in bits 7:0), or NULL
 * when that frame was lost; valid until the second following gles_begin_frame() */
const uint32_t *gles_frame_pixels(void);

void gles_get_stats(struct gles_stats *out);
/* the core's own statistics and capabilities */
void gles_get_gpu_stats(struct gles_gpu_stats *out);
const struct gles_gpu_caps *gles_get_gpu_caps(void);

/* Where user programs (GL_ARB_vertex_program objects, GLSL programs) go in the core's 256
 * instruction slots; applies to the programs loaded (glProgramStringARB, glLinkProgram) after
 * the call.
 *   GLES_VP_OWN_SET (default): a draw with the program loads it as a set of its own from slot 0
 *     (up to 256 instructions); the next fixed-function draw loads the base set again.
 *   GLES_VP_ALONGSIDE: the program goes into the slots after the base set, which stays loaded;
 *     switching costs only range words. A program longer than the free slots is
 *     GL_OUT_OF_MEMORY when it is loaded. */
#define GLES_VP_OWN_SET   0
#define GLES_VP_ALONGSIDE 1
void gles_vp_placement(int mode);

/* the instruction words of an GL_ARB_vertex_program object as loaded (2 per instruction);
 * returns the instruction count, 0 when the program is not valid */
int gles_program_words(unsigned program, const uint32_t **words);
#endif
