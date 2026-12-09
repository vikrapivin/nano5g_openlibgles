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
/* Draws: validation of the dirty state (book ch. 10.4 step
 * 4.4: texture units, light counts, stage selection, program upload, output word, constants,
 * header payload, state words), then the state packet, the primitive header and the vertex
 * words. GL modes map to the headers of book ch. 9.5: TRIANGLES 7, TRIANGLE_STRIP 4,
 * TRIANGLE_FAN 5, LINE_STRIP 6 (LINE_LOOP adds the first vertex again, LINES is one header
 * per segment), POINTS e. glClear draws a target quad through the stage-1 clear program, as
 * clears are drawn as quads (G-77). */
#include "gles_internal.h"
#include "gles-vgp.h"

#define C gles_c
#define F256_255 (256.0f / 255.0f)

/* the fixed-function stage programs */
enum {
    P_CLEAR, P_XFORM, P_XFORMC, P_EYEPOS, P_NORMAL, P_NORMALC, P_NORMALIZE, P_DIRLIGHT,
    P_POSLIGHT, P_LITOUT, P_TEX0, P_TEX0M, P_TEX1, P_TEX1M, P_FOGLIN, P_FOGEXP, P_FOGEXP2, P_COUNT
};

#define FF(name, NAME) { gv_##name, GV_##NAME##_COUNT, GV_##NAME##_FIRST, 1u << GV_##NAME##_STAGE, \
                         { 0 }, 0 }
static struct gles_prog ff[P_COUNT] = {
    FF(clear, CLEAR), FF(xform, XFORM), FF(xformc, XFORMC), FF(eyepos, EYEPOS), FF(normal, NORMAL),
    FF(normalc, NORMALC), FF(normalize, NORMALIZE), FF(dirlight, DIRLIGHT), FF(poslight, POSLIGHT),
    FF(litout, LITOUT), FF(tex0, TEX0), FF(tex0m, TEX0M), FF(tex1, TEX1), FF(tex1m, TEX1M),
    FF(foglin, FOGLIN), FF(fogexp, FOGEXP), FF(fogexp2, FOGEXP2),
};
static const uint8_t ff_stage[P_COUNT] = {
    GV_CLEAR_STAGE, GV_XFORM_STAGE, GV_XFORMC_STAGE, GV_EYEPOS_STAGE, GV_NORMAL_STAGE, GV_NORMALC_STAGE,
    GV_NORMALIZE_STAGE, GV_DIRLIGHT_STAGE, GV_POSLIGHT_STAGE, GV_LITOUT_STAGE, GV_TEX0_STAGE,
    GV_TEX0M_STAGE, GV_TEX1_STAGE, GV_TEX1M_STAGE, GV_FOGLIN_STAGE, GV_FOGEXP_STAGE, GV_FOGEXP2_STAGE,
};
static bool ff_ready;

static void ff_init(void)
{
    for (int i = 0; i < P_COUNT; i++) {
        struct gles_prog *p = &ff[i];
        unsigned s = ff_stage[i];
        p->range[s] = p->first | (uint32_t)(p->first + p->count - 1) << 8;   /* constant base 0 */
        p->id = (uint32_t)i + 1;
    }
    ff_ready = true;
}

/* ---- per-draw vertex layout ---- */
struct layout {
    bool user;
    int hwunit[2];              /* GL unit sampled by hardware unit 0 / 1, -1 none */
    int nunits;
    uint32_t outword, word;     /* output word, attribute layout word */
    unsigned wpv;               /* words per vertex */
    int pos_words;
};

static void make_layout(struct layout *L, bool color_array);

/* ---- constants of the fixed-function programs ---- */
static void const_rows(int at, const GLfloat *m, int rows)
{
    for (int r = 0; r < rows; r++)
        gles_set_const(at + r, m[r], m[4 + r], m[8 + r], m[12 + r]);
}

static void normalize3(GLfloat *v)
{
    GLfloat l = gles_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 0) { v[0] /= l; v[1] /= l; v[2] /= l; }
}

static void ff_consts(bool color_array, int ndir, int npos, const int *lights, const struct layout *L)
{
    uint32_t d = C.dirty;
    if (d & D_MATRIX) {
        GLfloat mvp[16];
        const GLfloat *mv = C.mv[C.mv_top];
        gles_mat_mul(mvp, C.proj[C.proj_top], mv);
        const_rows(GC_MVP, mvp, 4);
        const_rows(GC_MV, mv, 4);
        /* normal matrix: inverse transpose of the upper 3x3; its rows are the columns of the inverse */
        GLfloat a = mv[0], b = mv[4], c = mv[8], dd = mv[1], e = mv[5], f = mv[9], g = mv[2], h = mv[6], i = mv[10];
        GLfloat A = e * i - f * h, B = -(dd * i - f * g), Cc = dd * h - e * g;
        GLfloat det = a * A + b * B + c * Cc;
        GLfloat inv = det != 0 ? 1.0f / det : 0;
        /* inverse = adj / det; row r of (inverse)^T = column r of inverse */
        gles_set_const(GC_NORMAL + 0, A * inv, -(b * i - c * h) * inv, (b * f - c * e) * inv, 0);
        gles_set_const(GC_NORMAL + 1, B * inv, (a * i - c * g) * inv, -(a * f - c * dd) * inv, 0);
        gles_set_const(GC_NORMAL + 2, Cc * inv, -(a * h - b * g) * inv, (a * e - b * dd) * inv, 0);
    }
    if (d & D_COLOR)
        gles_set_const(GC_COLOR, gles_clampf(C.color[0], 0, 1) * F256_255, gles_clampf(C.color[1], 0, 1) * F256_255,
                       gles_clampf(C.color[2], 0, 1) * F256_255, gles_clampf(C.color[3], 0, 1) * F256_255);
    gles_set_const(GC_NEAR, 0, 0, 1, 1);
    gles_set_const(GC_FAR, 0, 0, -1, 1);
    gles_set_const(GC_MISC, C.mat_shininess, (GLfloat)GC_LSTRIDE, F256_255, 1);
    gles_set_const(GC_EYEZ, 0, 0, 1, 0);
    if ((d & (D_LIGHTS | D_COLOR)) && C.lighting) {
        const GLfloat *amb = C.mat_ambient, *dif = C.mat_diffuse;
        if (C.color_material && !color_array)
            amb = dif = C.color;                /* GL_COLOR_MATERIAL tracks the current colour */
        gles_set_const(GC_MAT_AMB, amb[0], amb[1], amb[2], amb[3]);
        gles_set_const(GC_MAT_DIF, dif[0], dif[1], dif[2], dif[3]);
        gles_set_const(GC_MAT_EMI, C.mat_emission[0], C.mat_emission[1], C.mat_emission[2], 0);
        gles_set_const(GC_SCENE, C.scene_ambient[0], C.scene_ambient[1], C.scene_ambient[2], 0);
        gles_set_const(GC_LBASE, (GLfloat)GC_LIGHT0, 0, 0, 0);
        for (int k = 0; k < ndir + npos; k++) {
            const struct gles_light *l = &C.light[lights[k]];
            int at = GC_LIGHT0 + GC_LSTRIDE * k;
            const GLfloat *ms = C.mat_specular;
            if (k < ndir) {
                GLfloat L[3] = { l->position[0], l->position[1], l->position[2] };
                normalize3(L);
                GLfloat H[3] = { L[0], L[1], L[2] + 1.0f };
                normalize3(H);
                gles_set_const(at + 0, L[0], L[1], L[2], 0);
                gles_set_const(at + 1, H[0], H[1], H[2], 0);
                gles_set_const(at + 5, 0, 0, 0, 0);
                gles_set_const(at + 6, 1, 0, 0, 0);
            } else {
                GLfloat w = l->position[3] != 0 ? l->position[3] : 1;
                bool spot = l->spot_cutoff != 180.0f;
                GLfloat sd[3] = { l->spot_dir[0], l->spot_dir[1], l->spot_dir[2] };
                normalize3(sd);
                gles_set_const(at + 0, l->position[0] / w, l->position[1] / w, l->position[2] / w, 1);
                gles_set_const(at + 1, spot ? 0.0f : 1.0f, 0, 0, 0);
                gles_set_const(at + 5, sd[0], sd[1], sd[2],
                               spot ? gles_cos(l->spot_cutoff * (3.14159265f / 180.0f)) : -2.0f);
                gles_set_const(at + 6, l->att[0], l->att[1], l->att[2], l->spot_exp);
            }
            gles_set_const(at + 2, l->ambient[0], l->ambient[1], l->ambient[2], 0);
            gles_set_const(at + 3, l->diffuse[0], l->diffuse[1], l->diffuse[2], 0);
            gles_set_const(at + 4, l->specular[0] * ms[0], l->specular[1] * ms[1], l->specular[2] * ms[2], 0);
        }
    }
    if (d & D_TEXMAT) {
        for (int hu = 0; hu < 2; hu++) {
            if (L->hwunit[hu] < 0)
                continue;
            const GLfloat *m = C.texm[L->hwunit[hu]][C.tex_top[L->hwunit[hu]]];
            int at = hu ? GC_TEXM1 : GC_TEXM0;
            gles_set_const(at + 0, m[0], m[1], m[2], m[3]);
            gles_set_const(at + 1, m[4], m[5], m[6], m[7]);
            gles_set_const(at + 2, m[12], m[13], m[14], m[15]);
        }
    }
    if (d & D_FOG) {
        GLfloat range = C.fog_end - C.fog_start;
        gles_set_const(GC_FOG, C.fog_end, range != 0 ? 1.0f / range : 0, C.fog_density * 1.44269504f,
                       C.fog_density * 1.20112240f);
    }
}

static bool texmat_identity(int unit)
{
    const GLfloat *m = C.texm[unit][C.tex_top[unit]];
    for (int i = 0; i < 16; i++)
        if (m[i] != ((i % 5) == 0 ? 1.0f : 0.0f))
            return false;
    return true;
}

/* upload the dirty constants in runs */
static int flush_consts(void)
{
    for (int i = 0; i < 128; ) {
        if (!(C.cdirty[i >> 5] & (1u << (i & 31)))) { i++; continue; }
        int j = i;
        uint32_t w[4 * 16];
        while (j < 128 && j - i < 16 && (C.cdirty[j >> 5] & (1u << (j & 31)))) {
            for (int k = 0; k < 4; k++)
                w[4 * (j - i) + k] = gles_fbits(C.c[j][k]);
            j++;
        }
        int rc = C.gpu->vp_consts((unsigned)i, w, (unsigned)(j - i));
        if (rc < 0)
            return rc;
        C.st.const_vec4 += (uint32_t)(j - i);
        for (int k = i; k < j; k++)
            C.cdirty[k >> 5] &= ~(1u << (k & 31));
        i = j;
    }
    return 0;
}

static uint32_t lowest_stage(uint32_t mask)
{
    return (uint32_t)__builtin_ctz(mask);
}

/* state packet: the blocks that changed; the first packet of a frame carries all of them */
static int push_state(uint32_t changed, bool layout_changed, int nunits)
{
    if (C.dirty & D_VIEWPORT) {
        uint32_t vp[6];
        C.gpu->viewport(C.vp[0], C.vp[1], C.vp[2], C.vp[3],
                        gles_fbits((C.depth_near + C.depth_far) * 0.5f),
                        gles_fbits((C.depth_far - C.depth_near) * 0.5f), vp);
        if (gles_memcmp(vp, C.hw.vp, sizeof(vp))) {
            gles_memcpy(C.hw.vp, vp, sizeof(vp));
            changed |= GLES_GPU_SB_VIEWPORT;
        }
        C.dirty &= ~D_VIEWPORT;
    }
    if (C.dirty & D_CLIP) {
        uint32_t cw = C.scissor ?
            C.gpu->clip_word(C.sc[0], C.height - C.sc[1] - C.sc[3], C.sc[0] + C.sc[2], C.height - C.sc[1]) :
            C.gpu->clip_word(0, 0, C.width, C.height);
        if (cw != C.hw.clip) {
            C.hw.clip = cw;
            changed |= GLES_GPU_SB_CLIP;
        }
        C.dirty &= ~D_CLIP;
    }
    if (layout_changed)
        changed |= GLES_GPU_SB_LAYOUT;
    if (C.first_draw) {
        changed |= GLES_GPU_SB_WORD0 | GLES_GPU_SB_WORD1 | GLES_GPU_SB_CLIP | GLES_GPU_SB_LAYOUT | GLES_GPU_SB_VIEWPORT;
        if (nunits >= 1) changed |= GLES_GPU_SB_TEX0;
        if (nunits >= 2) changed |= GLES_GPU_SB_TEX1;
    }
    if (!changed)
        return 0;
    int rc = C.gpu->state(changed, &C.hw);
    if (rc < 0)
        return rc;
    C.st.state_packets++;
    C.first_draw = false;
    return 0;
}

static void check_epoch(void)
{
    uint32_t e = C.gpu->vp_epoch();
    if (e != C.epoch) {
        C.epoch = e;
        gles_vp_reset();
    }
}

/* the whole validation; fills L and leaves the core ready for the header */
static int validate(struct layout *L, bool color_array)
{
    if (!ff_ready)
        ff_init();
    check_epoch();
    gles_memset(L, 0, sizeof(*L));
    L->hwunit[0] = L->hwunit[1] = -1;
    for (int u = 0; u < 2; u++)
        if (gles_unit_ready(&C.frag, u))
            L->hwunit[L->nunits++] = u;

    struct gles_prog *up = gles_user_program();
    int rc;
    uint32_t stages = 0;
    if (up) {
        L->user = true;
        C.consts_user = true;
        for (unsigned s = 0; s < 16; s++)
            if (up->stage_mask & (1u << s)) {
                rc = gles_vp_use(up, s, ((up->range[s] >> 16) & 15) + 1, true);
                if (rc < 0)
                    return rc;
            }
        stages = up->stage_mask;
    } else {
        if (C.consts_user) {
            C.consts_user = false;
            C.dirty |= D_MATRIX | D_LIGHTS | D_COLOR | D_TEXMAT | D_FOG;
        }
        /* light counts: directional first, then positional and spot (book ch. 5.6.2) */
        int lights[GLES_MAX_LIGHTS], ndir = 0, npos = 0;
        if (C.lighting) {
            for (int i = 0; i < GLES_MAX_LIGHTS; i++)
                if (C.light[i].enabled && C.light[i].position[3] == 0)
                    lights[ndir++] = i;
            for (int i = 0; i < GLES_MAX_LIGHTS; i++)
                if (C.light[i].enabled && C.light[i].position[3] != 0)
                    lights[ndir + npos++] = i;
        }
        bool fog = C.frag.fog;
        int sel[16], nsel = 0;
        unsigned loops[16];
        sel[nsel] = color_array ? P_XFORMC : P_XFORM; loops[nsel++] = 1;
        if ((C.lighting && npos) || fog) { sel[nsel] = P_EYEPOS; loops[nsel++] = 1; }
        if (C.lighting) {
            sel[nsel] = C.color_material && color_array ? P_NORMALC : P_NORMAL; loops[nsel++] = 1;
            if (C.normalize || C.rescale) { sel[nsel] = P_NORMALIZE; loops[nsel++] = 1; }
            if (ndir) { sel[nsel] = P_DIRLIGHT; loops[nsel++] = (unsigned)ndir; }
            if (npos) { sel[nsel] = P_POSLIGHT; loops[nsel++] = (unsigned)npos; }
            sel[nsel] = P_LITOUT; loops[nsel++] = 1;
        }
        if (L->hwunit[0] >= 0) { sel[nsel] = texmat_identity(L->hwunit[0]) ? P_TEX0 : P_TEX0M; loops[nsel++] = 1; }
        if (L->hwunit[1] >= 0) { sel[nsel] = texmat_identity(L->hwunit[1]) ? P_TEX1 : P_TEX1M; loops[nsel++] = 1; }
        if (fog) {
            sel[nsel] = C.fog_mode == GL_LINEAR ? P_FOGLIN : C.fog_mode == GL_EXP2 ? P_FOGEXP2 : P_FOGEXP;
            loops[nsel++] = 1;
        }
        for (int i = 0; i < nsel; i++) {
            rc = gles_vp_use(&ff[sel[i]], ff_stage[sel[i]], loops[i], false);
            if (rc < 0)
                return rc;
            stages |= 1u << ff_stage[sel[i]];
        }
        ff_consts(color_array, ndir, npos, lights, L);
    }
    rc = gles_vp_flush();
    if (rc < 0)
        return rc;
    rc = flush_consts();
    if (rc < 0)
        return rc;
    C.dirty &= ~(D_MATRIX | D_LIGHTS | D_COLOR | D_TEXMAT | D_FOG | D_STAGES);
    L->outword = 0xf0000000u | lowest_stage(stages) << 16 | stages;

    make_layout(L, color_array);
    bool layout_changed = L->word != C.hw.layout;
    C.hw.layout = L->word;
    uint32_t changed = 0;
    gles_frag_build(&C.frag, &C.hw, &changed);
    C.dirty &= ~(D_WORDS | D_TEX);
    return push_state(changed, layout_changed, L->nunits);
}

/* ---- vertex fetch ---- */
/* where element idx of array a starts, NULL when it lies outside its buffer object (the
 * fetch then gives the defaults) */
static const uint8_t *element_ptr(const struct gles_array *a, int idx, int bytes, int stride)
{
    size_t at = (size_t)idx * (size_t)stride;
    if (!a->buffer)
        return (const uint8_t *)a->ptr + at;
    size_t size = 0;
    const uint8_t *base = C.buf_data ? C.buf_data(a->buffer, &size) : NULL;
    size_t off = (size_t)(uintptr_t)a->ptr;
    if (!base || off + at + (size_t)bytes > size)
        return NULL;
    return base + off + at;
}

static void fetch(const struct gles_array *a, int idx, GLfloat *out, int n)
{
    out[0] = out[1] = out[2] = 0;
    out[3] = 1;
    int size = a->size;
    int comp_bytes = a->type == GL_FLOAT || a->type == GL_FIXED ? 4 :
                     a->type == GL_SHORT || a->type == GL_UNSIGNED_SHORT ? 2 : 1;
    int stride = a->stride ? a->stride : size * comp_bytes;
    const uint8_t *p = element_ptr(a, idx, size * comp_bytes, stride);
    if (!p)
        return;
    for (int k = 0; k < size && k < n; k++) {
        switch (a->type) {
        case GL_FLOAT: { GLfloat f; gles_memcpy(&f, p + 4 * k, 4); out[k] = f; break; }
        case GL_FIXED: { GLfixed x; gles_memcpy(&x, p + 4 * k, 4); out[k] = gles_x2f(x); break; }
        case GL_SHORT: { int16_t s; gles_memcpy(&s, p + 2 * k, 2); out[k] = a->normalized ? s / 32767.0f : s; break; }
        case GL_UNSIGNED_SHORT: { uint16_t s; gles_memcpy(&s, p + 2 * k, 2); out[k] = a->normalized ? s / 65535.0f : s; break; }
        case GL_BYTE: out[k] = a->normalized ? ((int8_t)p[k]) / 127.0f : (GLfloat)(int8_t)p[k]; break;
        default: out[k] = a->normalized ? p[k] / 255.0f : (GLfloat)p[k]; break;
        }
    }
}

static uint32_t pack4(const GLfloat *c, bool bgr)
{
    uint32_t b[4];
    for (int k = 0; k < 4; k++)
        b[k] = (uint32_t)(gles_clampf(c[k], 0, 1) * 255.0f + 0.5f);
    /* fixed function: bytes B, G, R, A, read .zyxw by the programs;
     * generic attributes: bytes x, y, z, w */
    return bgr ? (b[3] << 24 | b[0] << 16 | b[1] << 8 | b[2]) : (b[3] << 24 | b[2] << 16 | b[1] << 8 | b[0]);
}

/* the attribute layout word (one nibble per input register: 2, 3, 4 floats, 5 packed bytes)
 * and the words per vertex */
static void make_layout(struct layout *L, bool color_array)
{
    uint32_t w = 0;
    unsigned n = 0;
    if (L->user && C.user_glsl) {
        /* GLSL: the inputs the shader reads, each with the components it declares (an
         * attribute declared vec3 is sent as three words and reads w = 1, book G-113) */
        for (int i = 0; i < 8; i++) {
            if (!(C.user_inputs & (1u << i)))
                continue;
            const struct gles_array *a = &C.gen[i];
            unsigned decl = C.in_comps[i] ? C.in_comps[i] : 4, k;
            if (a->enabled && a->type == GL_UNSIGNED_BYTE && a->normalized && a->size == 4 && decl == 4)
                k = 5;
            else if (a->enabled)
                k = (unsigned)a->size < decl ? (unsigned)a->size : decl;
            else
                k = decl;
            if (k < 2)
                k = 2;
            w |= k << (4 * i);
            n += k == 5 ? 1 : k;
        }
        if (!w) {
            /* a program that reads no attribute: each vertex still carries a word pair (v0) */
            w = 2;
            n = 2;
        }
    } else if (L->user) {
        for (int i = 0; i < 8; i++) {
            const struct gles_array *a = &C.gen[i];
            unsigned k = 0;
            if (a->enabled)
                k = a->type == GL_UNSIGNED_BYTE && a->normalized && a->size == 4 ? 5 : (unsigned)(a->size < 2 ? 2 : a->size);
            else if (i == 0 && C.vertex.enabled)
                k = C.vertex.size == 4 ? 4 : 3;
            else if (C.attrib_set & (1u << i))
                k = 4;
            w |= k << (4 * i);
            n += k == 5 ? 1 : k;
        }
    } else {
        L->pos_words = C.vertex.size == 4 ? 4 : 3;
        w = (uint32_t)L->pos_words;
        n = (unsigned)L->pos_words;
        if (C.lighting) { w |= 3u << 4; n += 3; }
        if (color_array) { w |= 5u << 8; n += 1; }
        if (L->hwunit[0] >= 0) { w |= 2u << 12; n += 2; }
        if (L->hwunit[1] >= 0) { w |= 2u << 16; n += 2; }
    }
    L->word = w;
    L->wpv = n;
}

static uint32_t *emit_vertex(uint32_t *o, const struct layout *L, int idx, bool color_array)
{
    GLfloat v[4];
    if (L->user) {
        for (int i = 0; i < 8; i++) {
            unsigned k = (L->word >> (4 * i)) & 15;
            if (!k)
                continue;
            const struct gles_array *a = &C.gen[i];
            if (a->enabled)
                fetch(a, idx, v, 4);
            else if (C.user_glsl)
                gles_memcpy(v, C.attrib[i], sizeof(v));
            else if (i == 0 && C.vertex.enabled)
                fetch(&C.vertex, idx, v, 4);
            else
                gles_memcpy(v, C.attrib[i], sizeof(v));
            if (k == 5) {
                *o++ = pack4(v, false);
            } else {
                for (unsigned j = 0; j < k; j++)
                    *o++ = gles_fbits(v[j]);
            }
        }
        return o;
    }
    fetch(&C.vertex, idx, v, 4);
    for (int j = 0; j < L->pos_words; j++)
        *o++ = gles_fbits(v[j]);
    if (C.lighting) {
        if (C.normals.enabled)
            fetch(&C.normals, idx, v, 3);
        else
            gles_memcpy(v, C.normal, 3 * sizeof(GLfloat));
        *o++ = gles_fbits(v[0]); *o++ = gles_fbits(v[1]); *o++ = gles_fbits(v[2]);
    }
    if (color_array) {
        fetch(&C.colors, idx, v, 4);
        if (C.colors.type == GL_UNSIGNED_BYTE) {
            const uint8_t *c = element_ptr(&C.colors, idx, 4, C.colors.stride ? C.colors.stride : 4);
            for (int k = 0; k < 4; k++)
                v[k] = c ? c[k] / 255.0f : 1.0f;
        }
        *o++ = pack4(v, true);
    }
    for (int hu = 0; hu < 2; hu++) {
        int u = L->hwunit[hu];
        if (u < 0)
            continue;
        if (C.texc[u].enabled)
            fetch(&C.texc[u], idx, v, 2);
        else
            gles_memcpy(v, C.texcoord[u], 2 * sizeof(GLfloat));
        *o++ = gles_fbits(v[0]);
        *o++ = gles_fbits(v[1]);
    }
    return o;
}

/* header payload: bit 17 always, cull bits 18 / 19 for the normal
 * orientation (front CCW culls back faces with bit 18, front faces with
 * bit 19; front CW the other way round), polygon-offset units in 15:0 and the sign in 16 */
static uint32_t payload(bool tris)
{
    uint32_t p = 0x20000u;
    if (tris && C.cull && C.cull_mode != GL_FRONT_AND_BACK) {
        bool back = C.cull_mode == GL_BACK;
        bool ccw = C.front_face == GL_CCW;
        p |= (back == ccw) ? 0x40000u : 0x80000u;
    }
    if (tris && C.poly_fill && C.poly_units != 0) {
        GLfloat u = C.poly_units < 0 ? -C.poly_units : C.poly_units;
        uint32_t iu = u > 65535.0f ? 0xffffu : (uint32_t)u;
        p |= iu | (C.poly_units < 0 ? 0x10000u : 0);
    }
    return p;
}

/* one primitive of n vertices from the index list (NULL: first..first+n-1) */
static bool emit_prim(const struct layout *L, unsigned header, uint32_t pl, uint32_t size_word,
                      int first, int n, const int *idx, bool color_array, int closing)
{
    int total = n + (closing >= 0 ? 1 : 0);
    uint32_t *o = C.gpu->prim(header, pl, L->outword, size_word, (unsigned)total * L->wpv);
    if (!o) {
        C.st.gpu_errors++;
        gles_error(GL_OUT_OF_MEMORY);
        return false;
    }
    for (int i = 0; i < n; i++)
        o = emit_vertex(o, L, idx ? idx[i] : first + i, color_array);
    if (closing >= 0)
        o = emit_vertex(o, L, closing, color_array);
    C.st.prims++;
    C.st.verts += (uint32_t)total;
    return true;
}

#define IDX_CHUNK 96

static void draw(GLenum mode, int first, int count, const int *indices)
{
    if (!C.ready || !C.in_frame) { gles_error(GL_INVALID_OPERATION); return; }
    if (mode > GL_TRIANGLE_FAN) { gles_error(GL_INVALID_ENUM); return; }
    if (count < 0) { gles_error(GL_INVALID_VALUE); return; }
    struct gles_prog *up = gles_user_program();
    if (!up && !C.vertex.enabled)
        return;
    if (up && !C.user_glsl && !C.gen[0].enabled && !C.vertex.enabled)
        return;
    bool tris = mode >= GL_TRIANGLES;
    if (tris && C.cull && C.cull_mode == GL_FRONT_AND_BACK)
        return;                                     /* every polygon is culled */
    int minv = mode == GL_POINTS ? 1 : mode <= GL_LINE_STRIP ? 2 : 3;
    if (count < minv)
        return;
    bool color_array = !up && C.colors.enabled;
    struct layout L;
    if (validate(&L, color_array) < 0) {
        C.st.gpu_errors++;
        gles_error(GL_OUT_OF_MEMORY);
        return;
    }
    uint32_t pl = payload(tris);
    C.st.draws++;
    switch (mode) {
    case GL_POINTS:
        emit_prim(&L, GLES_GPU_HDR_POINTS, pl, gles_fbits(C.point_size * 0.5f), first, count, indices, color_array, -1);
        break;
    case GL_LINES:
        for (int i = 0; i + 1 < count; i += 2)
            if (!emit_prim(&L, GLES_GPU_HDR_LINES, pl, gles_fbits(C.line_width * 0.5f), first + i, 2,
                           indices ? indices + i : NULL, color_array, -1))
                break;
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        emit_prim(&L, GLES_GPU_HDR_LINES, pl, gles_fbits(C.line_width * 0.5f), first, count, indices, color_array,
                  mode == GL_LINE_LOOP ? (indices ? indices[0] : first) : -1);
        break;
    case GL_TRIANGLES:
        emit_prim(&L, GLES_GPU_HDR_LIST, pl, 0, first, count - count % 3, indices, color_array, -1);
        break;
    case GL_TRIANGLE_STRIP:
        emit_prim(&L, GLES_GPU_HDR_STRIP, pl, 0, first, count, indices, color_array, -1);
        break;
    case GL_TRIANGLE_FAN:
        emit_prim(&L, GLES_GPU_HDR_FAN, pl, 0, first, count, indices, color_array, -1);
        break;
    }
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (first < 0) { gles_error(GL_INVALID_VALUE); return; }
    draw(mode, first, count, NULL);
}

/* indices are converted into a bounded scratch list; larger element draws are sent in
 * pieces that keep the primitive's structure (lists by whole primitives) */
static int idx_buf[4096];

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT) { gles_error(GL_INVALID_ENUM); return; }
    if (count < 0) { gles_error(GL_INVALID_VALUE); return; }
    if (C.element_buffer) {
        /* indices: a byte offset into the GL_ELEMENT_ARRAY_BUFFER */
        size_t size = 0, off = (size_t)(uintptr_t)indices;
        const uint8_t *base = C.buf_data ? C.buf_data(C.element_buffer, &size) : NULL;
        size_t bytes = (size_t)count * (type == GL_UNSIGNED_BYTE ? 1 : 2);
        if (!base || off + bytes > size) { gles_error(GL_INVALID_OPERATION); return; }
        GLuint eb = C.element_buffer;
        C.element_buffer = 0;
        glDrawElements(mode, count, type, base + off);
        C.element_buffer = eb;
        return;
    }
    if (count > (GLsizei)(sizeof(idx_buf) / sizeof(idx_buf[0]))) {
        if (mode == GL_TRIANGLES || mode == GL_LINES || mode == GL_POINTS) {
            int unit = mode == GL_TRIANGLES ? 3 : mode == GL_LINES ? 2 : 1;
            int step = (int)(sizeof(idx_buf) / sizeof(idx_buf[0])) / unit * unit;
            size_t isz = type == GL_UNSIGNED_BYTE ? 1 : 2;
            for (int at = 0; at < count; at += step)
                glDrawElements(mode, count - at < step ? count - at : step, type, (const uint8_t *)indices + at * isz);
            return;
        }
        gles_error(GL_OUT_OF_MEMORY);
        return;
    }
    for (GLsizei i = 0; i < count; i++)
        idx_buf[i] = type == GL_UNSIGNED_BYTE ? ((const uint8_t *)indices)[i] : ((const uint16_t *)indices)[i];
    draw(mode, 0, count, idx_buf);
}

/* ---- arrays ---- */
static bool array_type_ok(GLenum type, bool allow_ubyte)
{
    return type == GL_FLOAT || type == GL_FIXED || type == GL_SHORT || type == GL_BYTE ||
           (allow_ubyte && type == GL_UNSIGNED_BYTE);
}

void gles_array_pointer(struct gles_array *a, GLint size, GLenum type, GLsizei stride, const GLvoid *ptr,
                        GLboolean norm)
{
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->ptr = ptr;
    a->normalized = norm;
    a->buffer = C.array_buffer;
}

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (size < 2 || size > 4 || stride < 0) { gles_error(GL_INVALID_VALUE); return; }
    if (!array_type_ok(type, false)) { gles_error(GL_INVALID_ENUM); return; }
    gles_array_pointer(&C.vertex, size, type, stride, pointer, false);
}

void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (size != 4 || stride < 0) { gles_error(GL_INVALID_VALUE); return; }
    if (type != GL_FLOAT && type != GL_FIXED && type != GL_UNSIGNED_BYTE) { gles_error(GL_INVALID_ENUM); return; }
    gles_array_pointer(&C.colors, size, type, stride, pointer, true);
}

void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (stride < 0) { gles_error(GL_INVALID_VALUE); return; }
    if (!array_type_ok(type, false)) { gles_error(GL_INVALID_ENUM); return; }
    gles_array_pointer(&C.normals, 3, type, stride, pointer, true);
}

void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (size < 2 || size > 4 || stride < 0) { gles_error(GL_INVALID_VALUE); return; }
    if (!array_type_ok(type, false)) { gles_error(GL_INVALID_ENUM); return; }
    gles_array_pointer(&C.texc[C.client_unit], size, type, stride, pointer, false);
}

static struct gles_array *client_array(GLenum array)
{
    switch (array) {
    case GL_VERTEX_ARRAY: return &C.vertex;
    case GL_COLOR_ARRAY: return &C.colors;
    case GL_NORMAL_ARRAY: return &C.normals;
    case GL_TEXTURE_COORD_ARRAY: return &C.texc[C.client_unit];
    }
    return NULL;
}

void glEnableClientState(GLenum array)
{
    struct gles_array *a = client_array(array);
    if (!a) { gles_error(GL_INVALID_ENUM); return; }
    a->enabled = true;
    C.dirty |= D_STAGES | D_LIGHTS;
}

void glDisableClientState(GLenum array)
{
    struct gles_array *a = client_array(array);
    if (!a) { gles_error(GL_INVALID_ENUM); return; }
    a->enabled = false;
    C.dirty |= D_STAGES | D_LIGHTS;
}

/* ---- glClear: a quad over the target (or the scissor box) through the stage-1 program ---- */
static GLfloat fval(uint32_t bits)
{
    union { uint32_t u; GLfloat f; } v;
    v.u = bits;
    return v.f;
}

void glClear(GLbitfield mask)
{
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) { gles_error(GL_INVALID_VALUE); return; }
    if (!C.ready || !C.in_frame) { gles_error(GL_INVALID_OPERATION); return; }
    bool color = mask & GL_COLOR_BUFFER_BIT, depth = mask & GL_DEPTH_BUFFER_BIT;
    if (depth)
        C.gpu->set_depth_clear(gles_fbits(C.clear_depth));
    if (!color && !depth)
        return;
    if (!color && C.first_draw)
        return;                                     /* each frame starts from the depth clear value */
    if (!ff_ready)
        ff_init();
    check_epoch();
    if (gles_vp_use(&ff[P_CLEAR], GV_CLEAR_STAGE, 1, false) < 0 || gles_vp_flush() < 0)
        goto fail;
    gles_set_const(GC_CLEAR, C.clear_color[0] * F256_255, C.clear_color[1] * F256_255,
                   C.clear_color[2] * F256_255, C.clear_color[3] * F256_255);
    if (flush_consts() < 0)
        goto fail;
    /* the clear's own state words: no blend, no texture, depth ALWAYS with writes when the
     * depth buffer is cleared, colour writes off when only depth is */
    C.hw.word0 = 0x22600000u | (depth ? 0xe00u : 0xe80u) | (color ? 0 : 0x100u);
    C.hw.word1 = 0xe0000000u;
    C.hw.layout = 0x3;
    C.dirty |= D_WORDS | D_TEX;                     /* the next draw sends its own words again */
    if (push_state(GLES_GPU_SB_WORD0 | GLES_GPU_SB_WORD1 | GLES_GPU_SB_LAYOUT, false, 0) < 0)
        goto fail;
    /* target pixels -> clip coordinates through the viewport block in use */
    GLfloat xo = fval(C.hw.vp[0]), xs = fval(C.hw.vp[1]), yo = fval(C.hw.vp[2]), ys = fval(C.hw.vp[3]);
    GLfloat zo = fval(C.hw.vp[4]), zs = fval(C.hw.vp[5]);
    if (xs == 0 || ys == 0)
        goto fail;
    int px0 = 0, py0 = 0, px1 = C.width, py1 = C.height;
    if (C.scissor) {
        px0 = C.sc[0]; px1 = C.sc[0] + C.sc[2];
        py0 = C.height - C.sc[1] - C.sc[3]; py1 = C.height - C.sc[1];
    }
    GLfloat x0 = (px0 - xo) / xs, x1 = (px1 - xo) / xs, y0 = (py0 - yo) / ys, y1 = (py1 - yo) / ys;
    GLfloat z = zs != 0 ? (C.clear_depth - zo) / zs : 0;
    uint32_t *o = C.gpu->prim(GLES_GPU_HDR_STRIP, 0x20000u, 0xf0010002u, 0, 12);
    if (!o)
        goto fail;
    GLfloat q[4][2] = { { x0, y0 }, { x0, y1 }, { x1, y0 }, { x1, y1 } };
    for (int i = 0; i < 4; i++) {
        *o++ = gles_fbits(q[i][0]);
        *o++ = gles_fbits(q[i][1]);
        *o++ = gles_fbits(z);
    }
    C.st.prims++;
    C.st.verts += 4;
    return;
fail:
    C.st.gpu_errors++;
    gles_error(GL_OUT_OF_MEMORY);
}
