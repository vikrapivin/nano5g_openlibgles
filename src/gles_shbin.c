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
/* The compiled-shader binary (GL_SHADER_BINARY_VGP_N5G, GLES2/gl2.h): what glCompileShader
 * produces, serialised so that glShaderBinary can restore it without the compiler, and the
 * GL_PROGRAM_FORMAT_VGP_N5G program of a linked shader (GLES/glext.h). Part of every build;
 * tools/glslc.c uses the encoder on the host.
 *
 * All values are little-endian, offsets in bytes:
 *   0   u32  magic 'N','5','S','B' (0x4253354e)
 *   4   u32  version, 1
 *   8   u32  total size of the binary
 *  12   u32  FNV-1a (32 bit) of the bytes from offset 16 to the end
 *  16   u16  ninstr, instructions (1..GLSL_MAX_INS)
 *  18   u16  nconst, constant registers in the image (0..GLSL_MAX_CONST)
 *  20   u8   nattr, attribute table entries (0..GLSL_MAX_ATTRIBS)
 *  21   u8   nuni, uniform table entries (0..GLSL_MAX_UNIFORMS)
 *  22   u8   inputs, input registers the program reads
 *  23   u8   outputs, GLSL_OUT_* written
 *  24   u16  arls, address loads inserted
 *  26   u16  nops, hazard padding inserted
 *  28   u8   in_comps[8], declared components of the attribute in v[n]
 *  36   ninstr * 2 u32: instruction words
 *       nconst * 4 u32: constant image (IEEE single bit patterns; uniform registers start at 0)
 *       nattr * 36 bytes: name[32] (NUL padded), u8 type, i8 loc (-1: not active), 2 zero bytes
 *       nuni * 40 bytes: name[32] (NUL padded), u8 type, u8 regs, u16 count, i16 base (-1: not
 *       active), 2 zero bytes
 * The types are those of gles_glsl.h (kind << 3 | components). */
#include "gles_glsl.h"
#include "gles_util.h"

#define SB_MAGIC    0x4253354eu
#define SB_VERSION  1
#define SB_HEAD     36
#define SB_ATTR     36
#define SB_UNI      40

/* the GL_PROGRAM_FORMAT_VGP_N5G program (GLES/glext.h) of the instructions */
int glsl_binary(const struct glsl_program *p, uint32_t *bin)
{
    gles_memset(bin, 0, 20 * sizeof(uint32_t));
    bin[0] = 0x5056354eu;                        /* GLES_VP_MAGIC */
    bin[1] = 1;
    bin[2] = (uint32_t)p->ninstr;
    bin[3] = 1u << GLSL_STAGE;
    bin[4 + GLSL_STAGE] = (uint32_t)(p->ninstr - 1) << 8;
    gles_memcpy(&bin[20], p->words, sizeof(uint32_t) * 2 * (size_t)p->ninstr);
    return 20 + 2 * p->ninstr;
}

static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, v); put16(b + 2, v >> 16); }
static uint32_t get16(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8; }
static uint32_t get32(const uint8_t *b) { return get16(b) | get16(b + 2) << 16; }

static uint32_t checksum(const uint8_t *b, int n)
{
    uint32_t h = 0x811c9dc5u;
    while (n-- > 0)
        h = (h ^ *b++) * 0x01000193u;
    return h;
}

int glsl_shbin_size(const struct glsl_program *p)
{
    return SB_HEAD + 8 * p->ninstr + 16 * p->nconst + SB_ATTR * p->nattr + SB_UNI * p->nuni;
}

int glsl_shbin_encode(const struct glsl_program *p, uint8_t *out)
{
    int total = glsl_shbin_size(p);
    gles_memset(out, 0, (size_t)total);
    put32(out, SB_MAGIC);
    put32(out + 4, SB_VERSION);
    put32(out + 8, (uint32_t)total);
    put16(out + 16, (uint32_t)p->ninstr);
    put16(out + 18, (uint32_t)p->nconst);
    out[20] = (uint8_t)p->nattr;
    out[21] = (uint8_t)p->nuni;
    out[22] = p->inputs;
    out[23] = p->outputs;
    put16(out + 24, p->arls);
    put16(out + 26, p->nops);
    gles_memcpy(out + 28, p->in_comps, GLSL_MAX_ATTRIBS);
    uint8_t *o = out + SB_HEAD;
    for (int i = 0; i < 2 * p->ninstr; i++, o += 4)
        put32(o, p->words[i]);
    for (int i = 0; i < p->nconst; i++)
        for (int k = 0; k < 4; k++, o += 4) {
            uint32_t bits;
            gles_memcpy(&bits, &p->konst[i][k], 4);
            put32(o, bits);
        }
    for (int i = 0; i < p->nattr; i++, o += SB_ATTR) {
        gles_memcpy(o, p->attr[i].name, GLSL_NAME);
        o[32] = p->attr[i].type;
        o[33] = (uint8_t)p->attr[i].loc;
    }
    for (int i = 0; i < p->nuni; i++, o += SB_UNI) {
        gles_memcpy(o, p->uni[i].name, GLSL_NAME);
        o[32] = p->uni[i].type;
        o[33] = p->uni[i].regs;
        put16(o + 34, p->uni[i].count);
        put16(o + 36, (uint16_t)p->uni[i].base);
    }
    put32(out + 12, checksum(out + 16, total - 16));
    return total;
}

static bool type_ok(int t)
{
    int k = t >> 3, n = t & 7;
    if (k == GLSL_K_MAT)
        return n >= 2 && n <= 4;
    return k >= GLSL_K_FLOAT && k <= GLSL_K_BOOL && n >= 1 && n <= 4;
}

static bool name_ok(const uint8_t *s)
{
    if (!s[0])
        return false;
    for (int i = 0; i < GLSL_NAME; i++)
        if (!s[i])
            return true;
    return false;
}

bool glsl_shbin_decode(const uint8_t *b, int len, struct glsl_program *p)
{
    if (!b || len < SB_HEAD || get32(b) != SB_MAGIC || get32(b + 4) != SB_VERSION ||
        get32(b + 8) != (uint32_t)len || get32(b + 12) != checksum(b + 16, len - 16))
        return false;
    int ninstr = (int)get16(b + 16), nconst = (int)get16(b + 18), nattr = b[20], nuni = b[21];
    if (ninstr < 1 || ninstr > GLSL_MAX_INS || nconst > GLSL_MAX_CONST || nattr > GLSL_MAX_ATTRIBS ||
        nuni > GLSL_MAX_UNIFORMS || b[23] & ~(GLSL_OUT_POSITION | GLSL_OUT_COLOR | GLSL_OUT_TEX0 |
                                              GLSL_OUT_TEX1 | GLSL_OUT_FOG))
        return false;
    if (SB_HEAD + 8 * ninstr + 16 * nconst + SB_ATTR * nattr + SB_UNI * nuni != len)
        return false;
    for (int i = 0; i < GLSL_MAX_ATTRIBS; i++)
        if (b[28 + i] > 4)
            return false;
    gles_memset(p, 0, sizeof(*p));
    p->ninstr = ninstr;
    p->nconst = nconst;
    p->nattr = nattr;
    p->nuni = nuni;
    p->inputs = b[22];
    p->outputs = b[23];
    p->arls = (uint16_t)get16(b + 24);
    p->nops = (uint16_t)get16(b + 26);
    gles_memcpy(p->in_comps, b + 28, GLSL_MAX_ATTRIBS);
    const uint8_t *o = b + SB_HEAD;
    for (int i = 0; i < 2 * ninstr; i++, o += 4)
        p->words[i] = get32(o);
    for (int i = 0; i < nconst; i++)
        for (int k = 0; k < 4; k++, o += 4) {
            uint32_t bits = get32(o);
            gles_memcpy(&p->konst[i][k], &bits, 4);
        }
    for (int i = 0; i < nattr; i++, o += SB_ATTR) {
        int loc = (int8_t)o[33];
        if (!name_ok(o) || !type_ok(o[32]) || loc < -1 || loc >= GLSL_MAX_ATTRIBS || o[34] || o[35])
            return false;
        gles_memcpy(p->attr[i].name, o, GLSL_NAME);
        p->attr[i].type = o[32];
        p->attr[i].loc = (int8_t)loc;
    }
    for (int i = 0; i < nuni; i++, o += SB_UNI) {
        int regs = o[33], count = (int)get16(o + 34), base = (int16_t)get16(o + 36);
        if (!name_ok(o) || !type_ok(o[32]) || regs < 1 || regs > 4 || count > GLSL_MAX_CONST ||
            base < -1 || o[38] || o[39] ||
            (base >= 0 && base + regs * (count ? count : 1) > nconst))
            return false;
        gles_memcpy(p->uni[i].name, o, GLSL_NAME);
        p->uni[i].type = o[32];
        p->uni[i].regs = (uint8_t)regs;
        p->uni[i].count = (uint16_t)count;
        p->uni[i].base = (int16_t)base;
    }
    return true;
}
