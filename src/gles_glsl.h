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
/* The compiled form of a vertex shader of the nano 5G OpenGL ES library, and its compiler.
 *
 * The GLSL ES 1.00 vertex-shader compiler (a subset, gles_glsl.c): source text -> one VGP
 * Lite program (stage GLSL_STAGE), its constant image and the uniform and attribute tables.
 * Self-contained C: it builds on the host (tools/glslc.c, GLSL_HOST defined) and, only when
 * the library is built with GLES_GLSL=1, in the library. The language subset, the output
 * convention and the resource rules are documented in GLES2/gl2.h.
 *
 * gles_shbin.c (part of every build) serialises a compiled shader as the
 * GL_SHADER_BINARY_VGP_N5G binary that glShaderBinary loads. */
#ifndef GLES_GLSL_H
#define GLES_GLSL_H
#include <stdint.h>
#include <stdbool.h>

#define GLSL_MAX_INS       128      /* instruction slots of a user program (128..255) */
#define GLSL_MAX_CONST     127      /* c0..c126; c127 is the glClear colour */
#define GLSL_MAX_ATTRIBS   8        /* input registers v0..v7 */
#define GLSL_MAX_UNIFORMS  32
#define GLSL_NAME          32
#define GLSL_STAGE         2        /* the stage the program runs in */

/* types: kind << 3 | components (columns for matrices) */
#define GLSL_K_FLOAT       1
#define GLSL_K_INT         2
#define GLSL_K_BOOL        3
#define GLSL_K_MAT         4
#define GLSL_TYPE(k, n)    ((k) << 3 | (n))

/* outputs written (glsl_program.outputs) */
#define GLSL_OUT_POSITION  0x01
#define GLSL_OUT_COLOR     0x02
#define GLSL_OUT_TEX0      0x04
#define GLSL_OUT_TEX1      0x08
#define GLSL_OUT_FOG       0x10

struct glsl_attrib {
    char name[GLSL_NAME];
    uint8_t type;
    int8_t loc;                 /* input register, -1 when the attribute is not active */
};

struct glsl_uniform {
    char name[GLSL_NAME];
    uint8_t type;
    uint8_t regs;               /* constant registers per element (matrices: columns) */
    uint16_t count;             /* array length, 0 for a single value */
    int16_t base;               /* first constant register, -1 when not active */
};

struct glsl_binding {           /* glBindAttribLocation */
    const char *name;
    int loc;
};

struct glsl_program {
    int ninstr;                             /* instructions (2 words each) */
    uint32_t words[2 * GLSL_MAX_INS];
    int nconst;                             /* constant registers c0..nconst-1 in use */
    float konst[GLSL_MAX_CONST][4];         /* literal values (uniform registers start at 0) */
    int nattr;
    struct glsl_attrib attr[GLSL_MAX_ATTRIBS];
    int nuni;
    struct glsl_uniform uni[GLSL_MAX_UNIFORMS];
    uint8_t inputs;                         /* input registers the program reads */
    uint8_t in_comps[GLSL_MAX_ATTRIBS];     /* declared components of the attribute in v[n] */
    uint8_t outputs;                        /* GLSL_OUT_* */
    uint16_t arls, nops;                    /* address loads and hazard padding inserted */
};

/* Compiles src (len bytes, or up to a NUL when len < 0) with the attribute bindings b[0..nb-1].
 * Returns true and fills p, or false with the errors ("ERROR: 0:<line>: <text>") in log. */
bool glsl_compile(const char *src, int len, const struct glsl_binding *b, int nb,
                  struct glsl_program *p, char *log, int logsize);

/* the program as a GL_PROGRAM_FORMAT_VGP_N5G binary (GLES/glext.h): header and words;
 * bin holds 20 + 2 * GLSL_MAX_INS words; returns the word count (gles_shbin.c) */
int glsl_binary(const struct glsl_program *p, uint32_t *bin);

/* the GL_SHADER_BINARY_VGP_N5G binary (format in gles_shbin.c): size of the encoding of p, the
 * encoding itself (out holds GLSL_SHBIN_MAX bytes; returns the size), and the checked decoding
 * (false for any binary that is not exactly what the encoder writes) */
#define GLSL_SHBIN_MAX  (36 + 8 * GLSL_MAX_INS + 16 * GLSL_MAX_CONST + 36 * GLSL_MAX_ATTRIBS + 40 * GLSL_MAX_UNIFORMS)
int glsl_shbin_size(const struct glsl_program *p);
int glsl_shbin_encode(const struct glsl_program *p, uint8_t *out);
bool glsl_shbin_decode(const uint8_t *bin, int len, struct glsl_program *p);

#endif
