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
/* The program list of the library: every VGP Lite vertex program the driver and the OpenGL ES
 * layer run, in run order. The build (tools/vgpasm -l) turns it into one program set
 * ($(BUILD)/vgp-set.h, see include/vgp_set.h); a build may name another list (VGP_LIST).
 *
 *   VGP_CONST(NAME, n)          a block of n constant entries; blocks get entries from 0 in
 *                               list order; programs read them as c[NAME] or c[NAME+k]
 *   VGP_STEP(NAME, prog, ...)   one stage; steps get stages from 1 in list order, which is the
 *                               order the vertex processor runs them in. The programs of a step
 *                               are alternatives: each has its own slots, a draw picks one.
 *                               prog is vgp/prog.s.
 *
 * Slots are given in list order from 0. The build fails when the set needs more than 256 slots,
 * 15 stages or 128 constant entries. The driver needs its four kernels (pass2d, sprite2d, flat3d,
 * lit3d), the OpenGL ES layer the fixed-function programs. */

/* ---- constants of the driver kernels ---- */
VGP_CONST(D2D_XF,    2)     /* 2-D transform: (sx, sy, 1, 1), (ox, oy, 0, 0) */
VGP_CONST(D2D_K,     1)     /* (7, 256/255, 7, 7) */
VGP_CONST(D3D_MVP,   4)     /* model-view-projection rows */
VGP_CONST(D3D_K,     2)     /* (0, 0, 0.5, 1), (-, 256/255, -, -) */
VGP_CONST(D3D_LIGHT, 3)     /* direction towards the light, (kd, kd, kd, 0), (ka, ka, ka, 1) */

/* ---- constants of the fixed-function pipeline ---- */
VGP_CONST(MVP,       4)     /* model-view-projection rows */
VGP_CONST(MV,        4)     /* model-view rows */
VGP_CONST(NORMAL,    3)     /* normal matrix rows */
VGP_CONST(COLOR,     1)     /* current colour * 256/255 */
VGP_CONST(NEAR,      1)     /* near-plane distance vector */
VGP_CONST(FAR,       1)     /* far-plane distance vector */
VGP_CONST(MAT_AMB,   1)     /* material ambient */
VGP_CONST(MAT_DIF,   1)     /* material diffuse */
VGP_CONST(MAT_EMI,   1)     /* material emission */
VGP_CONST(SCENE,     1)     /* light-model ambient */
VGP_CONST(MISC,      1)     /* (shininess, light stride, 256/255, 1) */
VGP_CONST(EYEZ,      1)     /* (0, 0, 1, 0): the eye direction of the infinite viewer */
VGP_CONST(TEXM0,     3)     /* texture matrix of unit 0: columns 0, 1, 3 */
VGP_CONST(TEXM1,     3)     /* texture matrix of unit 1 */
VGP_CONST(FOG,       1)     /* (end, 1 / (end - start), density * log2(e), density * sqrt(log2(e))) */
VGP_CONST(LBASE,     1)     /* x: the entry of the first light record (LIGHTS) */
VGP_CONST(LIGHTS,    56)    /* 8 light records of 7 entries, read through a0 */
VGP_CONST(CLEAR,     1)     /* glClearColor * 256/255 */

/* ---- driver kernels ---- */
VGP_STEP(D2D,       pass2d, sprite2d)
VGP_STEP(D3D,       flat3d, lit3d)

/* ---- fixed-function pipeline ---- */
VGP_STEP(CLEAR,     clear)
VGP_STEP(POSITION,  xform, xformc)
VGP_STEP(EYEPOS,    eyepos)
VGP_STEP(NORMAL,    normal, normalc)
VGP_STEP(NORMALIZE, normalize)
VGP_STEP(DIRLIGHT,  dirlight)
VGP_STEP(POSLIGHT,  poslight)
VGP_STEP(LITOUT,    litout)
VGP_STEP(TEX0,      tex0, tex0m)
VGP_STEP(TEX1,      tex1, tex1m)
VGP_STEP(FOG,       foglin, fogexp, fogexp2)
