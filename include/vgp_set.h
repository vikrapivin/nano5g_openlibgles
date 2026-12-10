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
/* A VGP Lite program set: the vertex programs of one program list (vgp/programs.h is the
 * library's), packed into instruction slots from 0 by tools/vgpasm. The generated header holds
 * one set and the handles of its programs; the driver loads a set with mbx_vp_load_set() and
 * a program runs when its stage's range word points at its slots (mbx_vp_use()).
 *
 * Range word of a stage: first slot (bits 7:0), last slot (15:8), passes - 1 (19:16),
 * constant base / 16 (23:20). */
#ifndef VGP_SET_H
#define VGP_SET_H
#include <stdint.h>

struct vgp_prog {
    uint8_t stage;              /* the stage of the program's step (its place in the list) */
    uint8_t first;              /* first instruction slot */
    uint16_t count;             /* instructions */
    uint32_t range;             /* range word, one pass */
};

struct vgp_set {
    const uint32_t *words;      /* two words per instruction, slot 0 first */
    uint16_t slots;             /* instructions = slots used, from slot 0 */
    uint16_t nprogs;
    const struct vgp_prog *progs;   /* indexed by the handles of the generated header */
};

#endif
