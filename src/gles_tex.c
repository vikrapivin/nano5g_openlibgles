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
/* Texture objects. Every GL format is converted on the CPU into format 6 (ARGB8888, 32 bits,
 * drawn on the unit, G-87) in Morton order (book ch. 9.7.1: y on
 * even bits, x on odd bits, the extra bits of the longer side above them; textures smaller
 * than 8 texels are replicated up to 8). The texel word is A << 24 | B << 16 | G << 8 | R:
 * texel byte n reaches frame-buffer byte n (G-88), byte 0 being this library's red lane.
 * The GL format keeps its environment class (A, L, LA, RGB, RGBA), which selects the
 * environment word. Level 0 only: mip levels are accepted and not stored. */
#include "gles_internal.h"

#define C gles_c

void gles_tex_init(void)
{
    C.nblk = 0;
    if (C.gpu->texmem(&C.tm) == 0 && C.tm.size >= 0x100) {
        C.blk[0].off = 0;
        C.blk[0].size = C.tm.size & ~0x7fu;
        C.blk[0].used = false;
        C.nblk = 1;
    }
}

/* block indices moved: find the block of every texture again by its offset */
static void renumber(void)
{
    for (int t = 1; t < GLES_MAX_TEXTURES; t++) {
        struct gles_tex *x = &C.tex[t];
        if (!x->used || x->block < 0)
            continue;
        x->block = -1;
        for (int b = 0; b < C.nblk; b++)
            if (C.blk[b].used && C.blk[b].off == x->dev - C.tm.dev) {
                x->block = b;
                break;
            }
    }
}

/* first fit, 128-byte units */
static int blk_alloc(uint32_t size)
{
    size = (size + 0x7fu) & ~0x7fu;
    for (int i = 0; i < C.nblk; i++) {
        if (C.blk[i].used || C.blk[i].size < size)
            continue;
        if (C.blk[i].size > size && C.nblk < GLES_TEX_BLOCKS) {
            gles_memmove(&C.blk[i + 2], &C.blk[i + 1], (size_t)(C.nblk - i - 1) * sizeof(C.blk[0]));
            C.blk[i + 1].off = C.blk[i].off + size;
            C.blk[i + 1].size = C.blk[i].size - size;
            C.blk[i + 1].used = false;
            C.blk[i].size = size;
            C.nblk++;
            C.blk[i].used = true;
            renumber();
            return i;
        }
        C.blk[i].used = true;
        return i;
    }
    return -1;
}

static void blk_free(int i)
{
    if (i < 0 || i >= C.nblk)
        return;
    C.blk[i].used = false;
    /* merge with free neighbours */
    if (i + 1 < C.nblk && !C.blk[i + 1].used) {
        C.blk[i].size += C.blk[i + 1].size;
        gles_memmove(&C.blk[i + 1], &C.blk[i + 2], (size_t)(C.nblk - i - 2) * sizeof(C.blk[0]));
        C.nblk--;
    }
    if (i > 0 && !C.blk[i - 1].used) {
        C.blk[i - 1].size += C.blk[i].size;
        gles_memmove(&C.blk[i], &C.blk[i + 1], (size_t)(C.nblk - i - 1) * sizeof(C.blk[0]));
        C.nblk--;
        i--;
    }
    renumber();
}

struct gles_tex *gles_tex_get(GLuint name)
{
    if (name == 0 || name >= GLES_MAX_TEXTURES || !C.tex[name].used)
        return NULL;
    return &C.tex[name];
}

void glGenTextures(GLsizei n, GLuint *textures)
{
    if (n < 0) { gles_error(GL_INVALID_VALUE); return; }
    for (GLsizei k = 0; k < n; k++) {
        GLuint name = 0;
        for (GLuint i = 1; i < GLES_MAX_TEXTURES; i++)
            if (!C.tex[i].used) { name = i; break; }
        if (!name) {
            gles_error(GL_OUT_OF_MEMORY);
            textures[k] = 0;
            continue;
        }
        struct gles_tex *t = &C.tex[name];
        gles_memset(t, 0, sizeof(*t));
        t->used = true;
        t->block = -1;
        t->wrap_s = t->wrap_t = GL_REPEAT;
        t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
        t->mag_filter = GL_LINEAR;
        textures[k] = name;
    }
}

void glDeleteTextures(GLsizei n, const GLuint *textures)
{
    for (GLsizei k = 0; k < n; k++) {
        struct gles_tex *t = gles_tex_get(textures[k]);
        if (!t)
            continue;
        for (int u = 0; u < 2; u++)
            if (C.frag.unit[u].tex == textures[k])
                C.frag.unit[u].tex = 0;
        if (t->block >= 0)
            blk_free(t->block);
        t->used = false;
        C.dirty |= D_TEX | D_WORDS | D_STAGES;
    }
}

GLboolean glIsTexture(GLuint texture) { return gles_tex_get(texture) != NULL; }

void glActiveTexture(GLenum texture)
{
    if (texture != GL_TEXTURE0 && texture != GL_TEXTURE1) { gles_error(GL_INVALID_ENUM); return; }
    C.active_unit = (int)(texture - GL_TEXTURE0);
}

void glClientActiveTexture(GLenum texture)
{
    if (texture != GL_TEXTURE0 && texture != GL_TEXTURE1) { gles_error(GL_INVALID_ENUM); return; }
    C.client_unit = (int)(texture - GL_TEXTURE0);
}

void glBindTexture(GLenum target, GLuint texture)
{
    if (target != GL_TEXTURE_2D) { gles_error(GL_INVALID_ENUM); return; }
    if (texture && !gles_tex_get(texture)) {
        /* a name not from glGenTextures: create it, as GL does */
        if (texture >= GLES_MAX_TEXTURES) { gles_error(GL_OUT_OF_MEMORY); return; }
        struct gles_tex *t = &C.tex[texture];
        gles_memset(t, 0, sizeof(*t));
        t->used = true;
        t->block = -1;
        t->wrap_s = t->wrap_t = GL_REPEAT;
        t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
        t->mag_filter = GL_LINEAR;
    }
    C.frag.unit[C.active_unit].tex = texture;
    C.dirty |= D_TEX | D_WORDS | D_STAGES;
}

static int log2_exact(int v)
{
    int l = 0;
    while ((1 << l) < v)
        l++;
    return (1 << l) == v ? l : -1;
}

static uint32_t morton(int x, int y, int lw, int lh)
{
    int n = lw < lh ? lw : lh;
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint32_t)((y >> i) & 1) << (2 * i) | (uint32_t)((x >> i) & 1) << (2 * i + 1);
    if (lw > lh)
        v |= (uint32_t)(x >> n) << (2 * n);
    else if (lh > lw)
        v |= (uint32_t)(y >> n) << (2 * n);
    return v;
}

static int bytes_per_pixel(GLenum format, GLenum type)
{
    if (type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1)
        return 2;
    switch (format) {
    case GL_RGBA: return 4;
    case GL_RGB: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    default: return 1;
    }
}

static bool format_ok(GLenum format, GLenum type)
{
    if (type == GL_UNSIGNED_BYTE)
        return format == GL_RGBA || format == GL_RGB || format == GL_LUMINANCE ||
               format == GL_LUMINANCE_ALPHA || format == GL_ALPHA;
    if (type == GL_UNSIGNED_SHORT_5_6_5)
        return format == GL_RGB;
    if (type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1)
        return format == GL_RGBA;
    return false;
}

/* one source texel -> A << 24 | B << 16 | G << 8 | R */
static uint32_t texel(const uint8_t *p, GLenum format, GLenum type)
{
    uint32_t r, g, b, a = 255;
    if (type == GL_UNSIGNED_SHORT_5_6_5) {
        uint32_t v = p[0] | p[1] << 8;
        r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31;
        r = r << 3 | r >> 2; g = g << 2 | g >> 4; b = b << 3 | b >> 2;
    } else if (type == GL_UNSIGNED_SHORT_4_4_4_4) {
        uint32_t v = p[0] | p[1] << 8;
        r = (v >> 12) * 17; g = ((v >> 8) & 15) * 17; b = ((v >> 4) & 15) * 17; a = (v & 15) * 17;
    } else if (type == GL_UNSIGNED_SHORT_5_5_5_1) {
        uint32_t v = p[0] | p[1] << 8;
        r = (v >> 11) & 31; g = (v >> 6) & 31; b = (v >> 1) & 31; a = (v & 1) ? 255 : 0;
        r = r << 3 | r >> 2; g = g << 3 | g >> 2; b = b << 3 | b >> 2;
    } else {
        switch (format) {
        case GL_RGBA: r = p[0]; g = p[1]; b = p[2]; a = p[3]; break;
        case GL_RGB: r = p[0]; g = p[1]; b = p[2]; break;
        case GL_LUMINANCE: r = g = b = p[0]; break;
        case GL_LUMINANCE_ALPHA: r = g = b = p[0]; a = p[1]; break;
        default: r = g = b = 0; a = p[0]; break;     /* GL_ALPHA */
        }
    }
    return a << 24 | b << 16 | g << 8 | r;
}

static int format_class(GLenum format)
{
    switch (format) {
    case GL_ALPHA: return 0;
    case GL_LUMINANCE: return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: return 3;
    default: return 4;
    }
}

/* the source rows are aligned to 4 bytes (GL_UNPACK_ALIGNMENT default) */
static void store(struct gles_tex *t, int x0, int y0, int w, int h, GLenum format, GLenum type, const uint8_t *src)
{
    int bpp = bytes_per_pixel(format, type);
    int pitch = (w * bpp + 3) & ~3;
    int sw = 1 << t->lw, sh = 1 << t->lh;           /* stored size (>= 8) */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t v = texel(src + y * pitch + x * bpp, format, type);
            /* replicate textures smaller than the stored size */
            for (int ry = y0 + y; ry < sh; ry += t->h)
                for (int rx = x0 + x; rx < sw; rx += t->w)
                    t->texels[morton(rx, ry, t->lw, t->lh)] = v;
        }
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                  GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (target != GL_TEXTURE_2D) { gles_error(GL_INVALID_ENUM); return; }
    if (!format_ok(format, type) || (GLenum)internalformat != format) { gles_error(GL_INVALID_ENUM); return; }
    int lw = log2_exact(width), lh = log2_exact(height);
    if (level < 0 || border != 0 || lw < 0 || lh < 0 || width > GLES_MAX_TEX_SIZE || height > GLES_MAX_TEX_SIZE) {
        gles_error(GL_INVALID_VALUE);
        return;
    }
    struct gles_tex *t = gles_tex_get(C.frag.unit[C.active_unit].tex);
    if (!t) { gles_error(GL_INVALID_OPERATION); return; }
    if (level > 0)
        return;                                     /* mip levels are not stored (level 0 is sampled) */
    if (lw < 3) lw = 3;
    if (lh < 3) lh = 3;
    uint32_t bytes = (uint32_t)4 << (lw + lh);
    if (t->block < 0 || C.blk[t->block].size < bytes) {
        if (t->block >= 0)
            blk_free(t->block);
        t->block = blk_alloc(bytes);
        if (t->block < 0) {
            t->defined = false;
            gles_error(GL_OUT_OF_MEMORY);
            return;
        }
    }
    t->dev = C.tm.dev + C.blk[t->block].off;
    t->texels = (uint32_t *)((uint8_t *)C.tm.cpu + C.blk[t->block].off);
    t->w = (uint16_t)width;
    t->h = (uint16_t)height;
    t->lw = (uint8_t)lw;
    t->lh = (uint8_t)lh;
    t->format = format;
    t->cls = (uint8_t)format_class(format);
    t->defined = true;
    if (pixels)
        store(t, 0, 0, width, height, format, type, pixels);
    else
        gles_memset(t->texels, 0, bytes);
    C.dirty |= D_TEX | D_WORDS | D_STAGES;
}

void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                     GLsizei height, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (target != GL_TEXTURE_2D || !format_ok(format, type)) { gles_error(GL_INVALID_ENUM); return; }
    struct gles_tex *t = gles_tex_get(C.frag.unit[C.active_unit].tex);
    if (!t || !t->defined) { gles_error(GL_INVALID_OPERATION); return; }
    if (level > 0)
        return;
    if (level < 0 || xoffset < 0 || yoffset < 0 || xoffset + width > t->w || yoffset + height > t->h) {
        gles_error(GL_INVALID_VALUE);
        return;
    }
    if (pixels)
        store(t, xoffset, yoffset, width, height, format, type, pixels);
}

void glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    if (target != GL_TEXTURE_2D) { gles_error(GL_INVALID_ENUM); return; }
    struct gles_tex *t = gles_tex_get(C.frag.unit[C.active_unit].tex);
    if (!t) { gles_error(GL_INVALID_OPERATION); return; }
    GLenum p = (GLenum)param;
    switch (pname) {
    case GL_TEXTURE_WRAP_S:
    case GL_TEXTURE_WRAP_T:
        if (p != GL_REPEAT && p != GL_CLAMP_TO_EDGE) { gles_error(GL_INVALID_ENUM); return; }
        if (pname == GL_TEXTURE_WRAP_S) t->wrap_s = p; else t->wrap_t = p;
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (p != GL_NEAREST && p != GL_LINEAR) { gles_error(GL_INVALID_ENUM); return; }
        t->mag_filter = p;
        break;
    case GL_TEXTURE_MIN_FILTER:
        if (p != GL_NEAREST && p != GL_LINEAR && (p < GL_NEAREST_MIPMAP_NEAREST || p > GL_LINEAR_MIPMAP_LINEAR)) {
            gles_error(GL_INVALID_ENUM);
            return;
        }
        t->min_filter = p;                          /* the hardware shares one linear bit (word 1 bit 31) */
        break;
    case GL_GENERATE_MIPMAP:
        break;
    default:
        gles_error(GL_INVALID_ENUM);
        return;
    }
    C.dirty |= D_TEX;
}
void glTexParameterf(GLenum target, GLenum pname, GLfloat param) { glTexParameteri(target, pname, (GLint)param); }
void glTexParameterx(GLenum target, GLenum pname, GLfixed param) { glTexParameteri(target, pname, (GLint)param); }

void glTexEnvi(GLenum target, GLenum pname, GLint param)
{
    if (target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_MODE) { gles_error(GL_INVALID_ENUM); return; }
    GLenum m = (GLenum)param;
    if (m != GL_MODULATE && m != GL_DECAL && m != GL_BLEND && m != GL_REPLACE && m != GL_ADD) {
        gles_error(GL_INVALID_ENUM);                /* GL_COMBINE is not implemented */
        return;
    }
    C.frag.unit[C.active_unit].env_mode = m;
    C.dirty |= D_TEX | D_WORDS;
}
void glTexEnvf(GLenum target, GLenum pname, GLfloat param) { glTexEnvi(target, pname, (GLint)param); }
void glTexEnvx(GLenum target, GLenum pname, GLfixed param) { glTexEnvi(target, pname, (GLint)param); }
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params)
{
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR) {
        gles_memcpy(C.frag.unit[C.active_unit].env_color, params, 4 * sizeof(GLfloat));
        C.dirty |= D_TEX | D_WORDS;
        return;
    }
    glTexEnvi(target, pname, (GLint)params[0]);
}
