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
/* The frame pipeline: opening and closing, double-buffered frames, and showing a frame with only
 * the changed rows sent to the panel.
 *
 * gles_swap() ends frame N on the core (the core streams the list and renders), and while it
 * renders converts frame N-1 from the core's A:B:G:R words into the host's RGB565 buffer. The
 * buffer still holds what the panel shows (the previous frame and its overlay), so a row whose
 * converted pixels differ from it is marked changed; the overlay hook draws on top and marks the
 * rows it drew; the marked rows are sent with update_rect (rows closer than DISPLAY_GAP as one
 * rectangle: a panel update has a fixed cost per rectangle). */
#include "gles_internal.h"
#ifndef GLES_NO_DRIVER
#include "mbx.h"
#include "mbx_gles.h"
#endif

#define C gles_c
#define MAX_ROWS    512
#define DISPLAY_GAP 4

struct gles_platform gles_plat;

static bool opened;
static int cur, prev;
static bool have_prev;
static uint32_t t_begin;
static const uint32_t *last_pixels;
static void (*overlay_fn)(void *ctx);
static void *overlay_ctx;
static uint8_t row_marks[MAX_ROWS];
static bool display_all;

static uint32_t now(void) { return gles_plat.usec(); }

/* ---- conversion and display ---- */
static void convert(const uint32_t *src)
{
    const struct gles_platform *p = &gles_plat;
    int w = C.width < p->width ? C.width : p->width;
    int h = C.height < p->height ? C.height : p->height;
    bool wide = !((uintptr_t)p->fb & 3) && !(p->stride & 1) && !(w & 1);
    for (int y = 0; y < h; y++) {
        const uint32_t *sr = src + y * C.width;
        uint16_t *dr = p->fb + (size_t)y * (size_t)p->stride;
        uint32_t changed = 0;
        if (wide) {
            uint32_t *d = (uint32_t *)(void *)dr;
            for (int x = 0; x < w; x += 2) {
                uint32_t a = sr[x], b = sr[x + 1];      /* A:B:G:R words */
                uint32_t pa = (a & 0xf8) << 8 | ((a >> 5) & 0x7e0) | ((a >> 19) & 0x1f);
                uint32_t pb = (b & 0xf8) << 8 | ((b >> 5) & 0x7e0) | ((b >> 19) & 0x1f);
                uint32_t v = pa | pb << 16;             /* little endian: pixel x in the low half */
                changed |= d[x >> 1] ^ v;
                d[x >> 1] = v;
            }
        } else {
            for (int x = 0; x < w; x++) {
                uint32_t a = sr[x];
                uint16_t v = (uint16_t)((a & 0xf8) << 8 | ((a >> 5) & 0x7e0) | ((a >> 19) & 0x1f));
                changed |= dr[x] ^ v;
                dr[x] = v;
            }
        }
        if (changed)
            row_marks[y] = 1;
    }
}

void gles_mark_rows(int y0, int y1)
{
    if (y0 < 0)
        y0 = 0;
    if (y1 > gles_plat.height)
        y1 = gles_plat.height;
    for (int y = y0; y < y1; y++)
        row_marks[y] = 1;
}

void gles_display_all(void) { display_all = true; }

void gles_set_overlay(void (*draw)(void *ctx), void *ctx)
{
    overlay_fn = draw;
    overlay_ctx = ctx;
}

static int display(void)
{
    const struct gles_platform *p = &gles_plat;
    int rows = 0;
    if (display_all) {
        p->update_rect(0, 0, p->width, p->height);
        display_all = false;
        rows = p->height;
    } else {
        int run0 = -1, last = -1;
        for (int y = 0; y < p->height; y++) {
            if (!row_marks[y])
                continue;
            if (run0 >= 0 && y - last > DISPLAY_GAP) {
                p->update_rect(0, run0, p->width, last + 1 - run0);
                rows += last + 1 - run0;
                run0 = -1;
            }
            if (run0 < 0)
                run0 = y;
            last = y;
        }
        if (run0 >= 0) {
            p->update_rect(0, run0, p->width, last + 1 - run0);
            rows += last + 1 - run0;
        }
    }
    gles_memset(row_marks, 0, sizeof(row_marks));
    C.st.display_rows += (uint32_t)rows;
    C.st.displays++;
    return rows;
}

static void present(int fb)
{
    uint32_t t0 = now();
    convert(C.gpu->frame(fb));
    uint32_t t1 = now();
    if (overlay_fn)
        overlay_fn(overlay_ctx);
    uint32_t t2 = now();
    display();
    uint32_t t3 = now();
    C.st.convert_us += t1 - t0;
    C.st.overlay_us += t2 - t1;
    C.st.display_us += t3 - t2;
    C.st.present_us += t3 - t0;
}

/* ---- open, close, frames ---- */
int gles_open(const struct gles_platform *pp, void *mem, size_t size)
{
    const struct gles_gpu_ops *g;
    struct gles_platform lp;
    const struct gles_platform *p = &lp;
    int rc;
    if (opened)
        gles_close();
    if (!pp)
        return GLES_GPU_E_NODEV;
    lp = *pp;
#ifndef GLES_NO_DRIVER
    /* the library's own core driver (driver/) unless the host passes another */
    if (!lp.gpu.init)
        lp.gpu = *mbx_gles_ops();
    if (!lp.usec)
        lp.usec = mbx_usec;
#endif
    if (!p->fb || !p->update_rect || !p->usec || p->width <= 0 || p->height <= 0 || p->stride < p->width)
        return GLES_GPU_E_NODEV;
    g = &p->gpu;
    if (!g->init || !g->shutdown || !g->alive || !g->caps || !g->arena_size || !g->begin_frame ||
        !g->end_frame || !g->wait || !g->get_stats || !g->frame)
        return GLES_GPU_E_NODEV;
    if (p->height > MAX_ROWS || !mem || size < g->arena_size(p->width, p->height))
        return GLES_GPU_E_MEM;
    gles_plat = *p;
    rc = g->init(mem, size, p->width, p->height);
    if (rc < 0)
        return rc;
    rc = gles_ctx_init(&gles_plat.gpu);
    if (rc < 0) {
        g->shutdown();
        return rc;
    }
    opened = true;
    cur = 0;
    prev = 1;
    have_prev = false;
    last_pixels = NULL;
    overlay_fn = NULL;
    overlay_ctx = NULL;
    gles_memset(row_marks, 0, sizeof(row_marks));
    display_all = true;
    return 0;
}

void gles_close(void)
{
    if (!opened)
        return;
    C.ready = false;
    opened = false;
    gles_plat.gpu.shutdown();
}

bool gles_alive(void) { return opened && gles_plat.gpu.alive(); }

int gles_begin_frame(void)
{
    if (!opened) {
        gles_error(GL_INVALID_OPERATION);
        return GLES_GPU_E_STATE;
    }
    t_begin = now();
    int rc = gles_ctx_begin(cur);
    if (rc < 0)
        C.st.pipe_errors++;
    return rc;
}

int gles_swap(void)
{
    if (!opened)
        return GLES_GPU_E_STATE;
    last_pixels = NULL;
    uint32_t t0 = now();
    int rc = gles_ctx_end();
    if (rc < 0) {                       /* no frame is open (gles_begin_frame failed) */
        C.st.pipe_errors++;
        have_prev = false;
        return rc;
    }
    C.st.build_us += t0 - t_begin;
    rc = C.gpu->end_frame();
    if (rc < 0) {
        C.st.pipe_errors++;
        have_prev = false;
    } else {
        if (have_prev)
            present(prev);
        rc = C.gpu->wait();
        if (rc < 0) {
            C.st.pipe_errors++;
            have_prev = false;
        } else {
            prev = cur;
            cur ^= 1;
            have_prev = true;
            last_pixels = C.gpu->frame(prev);
        }
    }
    struct gles_gpu_stats gs;
    C.gpu->get_stats(&gs);
    C.st.wait_us += gs.wait_us;
    C.st.render_us += gs.render_us;
    C.st.geom_us += gs.geom_us;
    C.st.frames++;
    C.st.frame_us += now() - t_begin;
    return rc;
}

const uint32_t *gles_frame_pixels(void) { return last_pixels; }

void gles_get_stats(struct gles_stats *out) { *out = C.st; }

void gles_get_gpu_stats(struct gles_gpu_stats *out)
{
    gles_memset(out, 0, sizeof(*out));
    if (opened)
        gles_plat.gpu.get_stats(out);
}

const struct gles_gpu_caps *gles_get_gpu_caps(void) { return opened ? gles_plat.gpu.caps() : NULL; }
