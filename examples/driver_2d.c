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
/* The driver alone: bring the core up, render a clear and two rectangles, convert the frame to
 * RGB565, shut down. Builds against driver/os_template.c ("make check"); on the device the host
 * replaces the TODO parts. */
#include <stdint.h>
#include "mbx.h"

#define W 240
#define H 376

/* RAM for the core: ordinary memory the CPU also reaches at its uncached alias (mbx_regs.h),
 * mapped 1:1. 2 MiB covers mbx_arena_size(W, H) (about 1.5 MiB) and leaves some texture memory. */
static uint8_t arena[2 * 1024 * 1024] __attribute__((aligned(4096)));

/* what the display shows: row y at screen + y * W */
static uint16_t screen[W * H];

/* draws one frame into frame buffer 0 and converts it to dst; returns 0 or a negative MBX_E_* */
int example_2d(uint16_t *dst)
{
    int rc = mbx_init(arena, sizeof(arena), W, H);
    if (rc)
        return rc;                                  /* MBX_E_NODEV: no core / clocks; MBX_E_TIMEOUT: interrupt not routed */

    rc = mbx_begin_frame(0);                        /* frame buffer 0 */
    if (rc)
        goto out;
    mbx_clear(0xff102030);                          /* colours are 0xAARRGGBB */
    mbx_fill_rect(20, 20, 100, 60, 0xffcc3333);     /* x, y, w, h in pixels */
    mbx_fill_rect(80, 60, 120, 90, 0xff33cc66);
    rc = mbx_end_frame();                           /* streams the list; the interrupt starts the render */
    if (rc)
        goto out;
    rc = mbx_wait();                                /* render done (or timeout: the core was reset) */
    if (rc)
        goto out;
    mbx_present(0, dst);                            /* A:B:G:R words -> RGB565, tightly packed rows */
out:
    mbx_shutdown();
    return rc;
}

#ifndef EXAMPLE_NO_MAIN
int main(void)
{
    return example_2d(screen) ? 1 : 0;
}
#endif
