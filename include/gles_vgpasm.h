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
/* Assembler and disassembler of the nano 5G VGP Lite vertex-processor instruction set.
 *
 * An instruction is two 32-bit words. The text syntax is one instruction per line:
 *
 *     dp4 r3.x, v0, c0          mul o1, -r2.zyxw, c4.y        dp3 r6.x, r1, c[a0+0x1c]
 *     arl a0, r2.x              mov o0, v0
 *
 * Operations: mov add mad mul rcp rsq dp3 dp4 min max slt sge exp log lit dst frc arl ex2 lg2.
 * Destinations are o0..o15 or r0..r15 with an optional write mask (".xz"), sources v0..v15,
 * r0..r15 or c0..c127 or c[a0+N] with an optional negation, and a swizzle of one or four
 * lanes. One constant register (or one relative constant) per instruction.
 *
 * Program text also takes directives; ';' and '#' start a comment, lines starting with "!!"
 * are ignored:
 *     .stage N   the following instructions are stage N (0..15, default 2)
 *     .loop N    that stage's loop count (1..16)
 *     .cbase N   that stage's constant base (0..112, a multiple of 16)
 *
 * No dependency on anything but <stdint.h>, <stdbool.h> and <stddef.h>. */
#ifndef GLES_VGPASM_H
#define GLES_VGPASM_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct gles_vgpasm_error {
    int line;                   /* 1-based line of the text */
    const char *msg;            /* static string */
};

/* One instruction line (no comment, no directive) -> w0, w1. Returns NULL, or the reason. */
const char *gles_vgpasm_line(const char *line, uint32_t *w0, uint32_t *w1);

/* Program text (len bytes) -> max_ins instruction pairs at words[2 * i], the stages used in
 * *stage_mask and one range word per stage in range[16]: first | last << 8 | (loops - 1) << 16 |
 * constant base / 16 << 20, with first and last counted from the first instruction. Returns the
 * instruction count, or -1 with err (optional) filled in. */
int gles_vgpasm_assemble(const char *text, int len, uint32_t *words, int max_ins,
                         uint32_t *stage_mask, uint32_t range[16], struct gles_vgpasm_error *err);

/* One instruction pair -> text that gles_vgpasm_line() turns back into the same words.
 * Returns the length (without the NUL), or -1 when out has no room or the words are no
 * instruction. */
int gles_vgpasm_disasm(uint32_t w0, uint32_t w1, char *out, int size);

#endif
