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
/* The driver as a struct gles_gpu_ops: the library's structures (caps, stats, state words,
 * texture memory) have the driver's layout, byte for byte; only the type names differ. */
#include "mbx_gles.h"
#include "mbx.h"

#define SAME(a, b) _Static_assert(sizeof(struct a) == sizeof(struct b), #a)
SAME(gles_gpu_caps, mbx_caps);
SAME(gles_gpu_stats, mbx_stats);
SAME(gles_gpu_state, mbx_state);
SAME(gles_gpu_texmem, mbx_texmem);
_Static_assert(GLES_GPU_E_NODEV == MBX_E_NODEV && GLES_GPU_E_MEM == MBX_E_MEM &&
               GLES_GPU_E_TIMEOUT == MBX_E_TIMEOUT && GLES_GPU_E_STATE == MBX_E_STATE &&
               GLES_GPU_E_UNSUPPORTED == MBX_E_UNSUPPORTED && GLES_GPU_E_SELFTEST == MBX_E_SELFTEST,
               "error codes");
_Static_assert(GLES_GPU_HDR_STRIP == MBX_HDR_STRIP && GLES_GPU_HDR_FAN == MBX_HDR_FAN &&
               GLES_GPU_HDR_LINES == MBX_HDR_LINES && GLES_GPU_HDR_LIST == MBX_HDR_LIST &&
               GLES_GPU_HDR_POINTS == MBX_HDR_POINTS, "headers");
_Static_assert(GLES_GPU_SB_WORD0 == MBX_SB_WORD0 && GLES_GPU_SB_WORD1 == MBX_SB_WORD1 &&
               GLES_GPU_SB_TEX0 == MBX_SB_TEX0 && GLES_GPU_SB_TEX1 == MBX_SB_TEX1 &&
               GLES_GPU_SB_CLIP == MBX_SB_CLIP && GLES_GPU_SB_LAYOUT == MBX_SB_LAYOUT &&
               GLES_GPU_SB_VIEWPORT == MBX_SB_VIEWPORT && GLES_GPU_SB_ALL == MBX_SB_ALL, "state blocks");

static const struct gles_gpu_caps *w_caps(void)
{
    return (const struct gles_gpu_caps *)(const void *)mbx_get_caps();
}

static void w_get_stats(struct gles_gpu_stats *out)
{
    mbx_get_stats((struct mbx_stats *)(void *)out);
}

static int w_state(uint32_t mask, const struct gles_gpu_state *s)
{
    return mbx_send_state(mask, (const struct mbx_state *)(const void *)s);
}

static int w_texmem(struct gles_gpu_texmem *out)
{
    return mbx_get_texmem((struct mbx_texmem *)(void *)out);
}

static const struct gles_gpu_ops ops = {
    .init = mbx_init,
    .shutdown = mbx_shutdown,
    .alive = mbx_alive,
    .caps = w_caps,
    .arena_size = mbx_arena_size,
    .begin_frame = mbx_begin_frame,
    .end_frame = mbx_end_frame,
    .wait = mbx_wait,
    .get_stats = w_get_stats,
    .vp_program = mbx_vp_program,
    .vp_ranges = mbx_vp_ranges,
    .vp_consts = mbx_vp_consts,
    .state = w_state,
    .prim = mbx_prim,
    .viewport = mbx_viewport,
    .clip_word = mbx_clip_word,
    .texmem = w_texmem,
    .set_depth_clear = mbx_set_depth_clear,
    .vp_epoch = mbx_vp_epoch,
    .frame = mbx_frame,
    .set_fog_colour = mbx_set_fog_colour,
    .vp_load_user = mbx_vp_load_user,
};

const struct gles_gpu_ops *mbx_gles_ops(void)
{
    return &ops;
}
