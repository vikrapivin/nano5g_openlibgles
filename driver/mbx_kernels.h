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
/* VGP Lite vertex programs of the driver (2-D pass-through and transform, flat and lit 3-D) as
 * instruction words, assembled from mbx_kernels.s. The listing next to each word is its source. */
#ifndef MBX_KERNELS_H
#define MBX_KERNELS_H

/* pass2d: stage 11, slots 101..104, constant base 0x50
 * The 2-D pass-through stage as device-tested: o0 = v0, o1 = colour * c4.y, texture coordinates.
 * c4 = (7, 256/255, 7, 7).
 */
#define MK_PASS2D_STAGE 11
#define MK_PASS2D_FIRST 101
#define MK_PASS2D_COUNT 4
#define MK_PASS2D_CBASE 0x50
static const uint32_t mk_pass2d[] = {
    0xe4e4e401, 0x03c00000,  /* mov o0, v0 */
    0xe455c604, 0x07c40042,  /* mul o1, v2.zyxw, c4.y */
    0xe4e4e401, 0x0fc00003,  /* mov o3, v3 */
    0xe4e4e401, 0x13c00004,  /* mov o4, v4 */
};

/* sprite2d: stage 11, slots 101..105, constant base 0x50
 * 2-D transform: o0 = v0 * c0 + c1 (position, pixels), rest as pass2d.
 * c0 = (sx, sy, 1, 1), c1 = (ox, oy, 0, 0), c4 = (7, 256/255, 7, 7).
 */
#define MK_SPRITE2D_STAGE 11
#define MK_SPRITE2D_FIRST 101
#define MK_SPRITE2D_COUNT 5
#define MK_SPRITE2D_CBASE 0x50
static const uint32_t mk_sprite2d[] = {
    0xe4e4e404, 0x43c40000,  /* mul r0, v0, c0 */
    0xe4e4e402, 0x03c60010,  /* add o0, r0, c1 */
    0xe455c604, 0x07c40042,  /* mul o1, v2.zyxw, c4.y */
    0xe4e4e401, 0x0fc00003,  /* mov o3, v3 */
    0xe4e4e401, 0x13c00004,  /* mov o4, v4 */
};

/* flat3d: stage 2, slots 0..6, constant base 0x0
 * 3-D transform and perspective divide: o0 = (x/w, y/w, 0.5, 1) of MVP * v0, o1 = colour * c5.y.
 * c0..c3 = MVP rows, c4 = (0, 0, 0.5, 1), c5 = (-, 256/255, -, -).
 */
#define MK_FLAT3D_STAGE 2
#define MK_FLAT3D_FIRST 0
#define MK_FLAT3D_COUNT 7
#define MK_FLAT3D_CBASE 0x0
static const uint32_t mk_flat3d[] = {
    0xe4e4e408, 0x4c440000,  /* dp4 r3.x, v0, c0 */
    0xe4e4e408, 0x4c840010,  /* dp4 r3.y, v0, c1 */
    0xe4e4e408, 0x4e040030,  /* dp4 r3.w, v0, c3 */
    0xe4e4ff05, 0x53c20003,  /* rcp r4, r3.w */
    0xe4e4e401, 0x03c10004,  /* mov o0, c4 */
    0xe4e4e404, 0x00ca0043,  /* mul o0.xy, r3, r4 */
    0xe455c604, 0x07c40052,  /* mul o1, v2.zyxw, c5.y */
};

/* lit3d: stage 2, slots 0..12, constant base 0x0
 * flat3d with one directional light: colour = base * (c8 + c7 * max(N.L, 0)); N in v1 (model space).
 * c6 = light direction (towards the light), c7 = (kd, kd, kd, 0), c8 = (ka, ka, ka, 1).
 */
#define MK_LIT3D_STAGE 2
#define MK_LIT3D_FIRST 0
#define MK_LIT3D_COUNT 13
#define MK_LIT3D_CBASE 0x0
static const uint32_t mk_lit3d[] = {
    0xe4e4e408, 0x4c440000,  /* dp4 r3.x, v0, c0 */
    0xe4e4e408, 0x4c840010,  /* dp4 r3.y, v0, c1 */
    0xe4e4e408, 0x4e040030,  /* dp4 r3.w, v0, c3 */
    0xe4e4ff05, 0x53c20003,  /* rcp r4, r3.w */
    0xe4e4e401, 0x03c10004,  /* mov o0, c4 */
    0xe4e4e404, 0x00ca0043,  /* mul o0.xy, r3, r4 */
    0xe4e4e407, 0x58440061,  /* dp3 r6.x, v1, c6 */
    0xe4e4e401, 0x5b810004,  /* mov r6.yzw, c4 */
    0xe4e4e40f, 0x5fc20006,  /* lit r7, r6 */
    0xe4e45504, 0x63c60077,  /* mul r8, r7.y, c7 */
    0xe4e4e402, 0x63c60088,  /* add r8, r8, c8 */
    0xe455c604, 0x67c40052,  /* mul r9, v2.zyxw, c5.y */
    0xe4e4e404, 0x07ca0089,  /* mul o1, r9, r8 */
};

#endif
