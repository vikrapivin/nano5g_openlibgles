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
/* Vertex programs: range words by stage (book ch. 10.5: only the stages whose range word
 * changed are sent), user programs and GL_ARB_vertex_program.
 *
 * The fixed-function programs are the base program set of the core (the build's program list,
 * vgp-set.h); a draw selects them by handle (gles_vp_ff) and the core keeps the set resident.
 * A user program is either a set of its own (GLES_VP_OWN_SET, the default: loaded from slot 0
 * with all 16 range words, the base set comes back with the next fixed-function draw) or placed
 * beside the base set (GLES_VP_ALONGSIDE: slots VGP_SLOTS.., checked when it is loaded).
 *
 * GL_PROGRAM_FORMAT_ASCII_ARB takes VGP assembly in the syntax of the library's assembler
 * (gles_vgpasm.h, host tool tools/vgpasm.c: "dp4 r3.x, v0, c0", "mul o1, -r2.zyxw, c4.y", "dp3 r6.x, r1, c[a0+0x1c]")
 * with three directives: ".stage N" starts the instructions of stage N (default 2),
 * ".loop N" sets that stage's loop count (1..16), ".cbase N" its constant base (multiple of
 * 16). Lines starting with "!!" and text after ';' or '#' are ignored. */
#include "gles_internal.h"
#include "gles_vgpasm.h"

#define C gles_c

/* per-program state not in gles_prog */
static GLfloat env[GLES_VP_ENV][4];
static GLfloat local[GLES_MAX_PROGRAMS][GLES_VP_LOCAL][4];
static uint32_t prog_version[GLES_MAX_PROGRAMS];

void gles_vp_reset(void)
{
    gles_memset(C.range_known, 0, sizeof(C.range_known));
    C.user_owner = 0;
    C.user_set = false;
    gles_mark_all_consts();
}

void gles_vp_placement(int mode)
{
    C.vp_alongside = mode == GLES_VP_ALONGSIDE;
}

/* range words are collected and sent by gles_vp_flush() */
static uint32_t pend_mask, pend_range[16];

static void stage_range(unsigned stage, uint32_t r)
{
    if (!C.range_known[stage] || C.range_sent[stage] != r) {
        pend_mask |= 1u << stage;
        pend_range[stage] = r;
    }
}

/* a program of the base set: its stage's range word with the loop count */
int gles_vp_ff(unsigned handle, unsigned loops)
{
    if (C.user_set) {                           /* the base set comes back: forget the user set */
        gles_memset(C.range_known, 0, sizeof(C.range_known));
        C.user_owner = 0;
        C.user_set = false;
    }
    const struct vgp_prog *p = &vgp_progs[handle];
    stage_range(p->stage, (p->range & ~0xf0000u) | (uint32_t)((loops ? loops : 1) - 1) << 16);
    return 0;
}

/* a user program: resident (loaded when another program holds its slots) and its range words */
int gles_vp_user(const struct gles_prog *p)
{
    if (!p->alongside && C.gpu->vp_load_user) {
        if (C.user_owner == p->id && C.user_set)
            return 0;
        uint32_t r[16];
        unsigned n = 0;
        for (unsigned s = 0; s < 16; s++)
            if (p->stage_mask & (1u << s))
                r[n++] = p->range[s];
        int rc = C.gpu->vp_load_user(p->ins, p->count, p->stage_mask, r);
        if (rc < 0)
            return rc;
        C.st.prog_slots += p->count;
        C.epoch = C.gpu->vp_epoch();            /* this change is the library's own */
        gles_memset(C.range_known, 0, sizeof(C.range_known));
        C.user_owner = p->id;
        C.user_set = true;
        return 0;
    }
    if (VGP_SLOTS + p->count > 256)
        return GLES_GPU_E_MEM;                  /* an own-set program without vp_load_user */
    if (C.user_owner != p->id || C.user_set) {
        int rc = C.gpu->vp_program(VGP_SLOTS, p->ins, p->count);
        if (rc < 0)
            return rc;
        C.st.prog_slots += p->count;
        C.user_owner = p->id;
        if (C.user_set) {
            gles_memset(C.range_known, 0, sizeof(C.range_known));
            C.user_set = false;
        }
    }
    for (unsigned s = 0; s < 16; s++)
        if (p->stage_mask & (1u << s))
            stage_range(s, p->range[s] + (VGP_SLOTS | VGP_SLOTS << 8));
    return 0;
}

int gles_vp_flush(void)
{
    if (!pend_mask)
        return 0;
    uint32_t words[16];
    unsigned n = 0;
    for (unsigned s = 0; s < 16; s++)
        if (pend_mask & (1u << s))
            words[n++] = pend_range[s];
    int rc = C.gpu->vp_ranges(pend_mask, words);
    if (rc < 0)
        return rc;
    for (unsigned s = 0; s < 16; s++)
        if (pend_mask & (1u << s)) {
            C.range_sent[s] = pend_range[s];
            C.range_known[s] = true;
        }
    C.st.range_words += n;
    pend_mask = 0;
    return 0;
}

/* the user program of a draw: the OpenGL ES 2.0 program in use (glUseProgram), else the bound
 * GL_ARB_vertex_program when GL_VERTEX_PROGRAM_ARB is enabled, else NULL */
struct gles_prog *gles_user_program(void)
{
    C.user_glsl = false;
    if (C.glsl_prog && C.glsl_current) {
        struct gles_prog *g = C.glsl_current();
        if (g) {
            C.user_glsl = true;
            return g;
        }
    }
    gles_memset(C.in_comps, 0, sizeof(C.in_comps));
    C.user_inputs = 0;
    if (!C.vp_enabled || !C.vp_bound || C.vp_bound >= GLES_MAX_PROGRAMS)
        return NULL;
    struct gles_arb_prog *a = &C.prog[C.vp_bound];
    if (!a->used || !a->valid)
        return NULL;
    /* program.env and program.local into the constant shadow */
    for (int i = 0; i < GLES_VP_ENV; i++)
        gles_set_const(i, env[i][0], env[i][1], env[i][2], env[i][3]);
    for (int i = 0; i < GLES_VP_LOCAL; i++)
        gles_set_const(GLES_VP_ENV + i, local[C.vp_bound][i][0], local[C.vp_bound][i][1],
                       local[C.vp_bound][i][2], local[C.vp_bound][i][3]);
    return &a->p;
}

int gles_program_words(unsigned program, const uint32_t **words)
{
    if (!program || program >= GLES_MAX_PROGRAMS || !C.prog[program].used || !C.prog[program].valid)
        return 0;
    *words = C.prog[program].words;
    return C.prog[program].p.count;
}

/* ---- GL_ARB_vertex_program ---- */
void glGenProgramsARB(GLsizei n, GLuint *programs)
{
    if (n < 0) { gles_error(GL_INVALID_VALUE); return; }
    for (GLsizei k = 0; k < n; k++) {
        GLuint name = 0;
        for (GLuint i = 1; i < GLES_MAX_PROGRAMS; i++)
            if (!C.prog[i].used) { name = i; break; }
        if (!name) {
            gles_error(GL_OUT_OF_MEMORY);
            programs[k] = 0;
            continue;
        }
        gles_memset(&C.prog[name], 0, sizeof(C.prog[name]));
        gles_memset(local[name], 0, sizeof(local[name]));
        C.prog[name].used = true;
        programs[k] = name;
    }
}

void glDeleteProgramsARB(GLsizei n, const GLuint *programs)
{
    for (GLsizei k = 0; k < n; k++) {
        GLuint p = programs[k];
        if (p == 0 || p >= GLES_MAX_PROGRAMS)
            continue;
        C.prog[p].used = false;
        if (C.vp_bound == p)
            C.vp_bound = 0;
    }
}

GLboolean glIsProgramARB(GLuint program)
{
    return program && program < GLES_MAX_PROGRAMS && C.prog[program].used;
}

void glBindProgramARB(GLenum target, GLuint program)
{
    if (target != GL_VERTEX_PROGRAM_ARB) { gles_error(GL_INVALID_ENUM); return; }
    if (program >= GLES_MAX_PROGRAMS) { gles_error(GL_INVALID_OPERATION); return; }
    if (program && !C.prog[program].used) {
        gles_memset(&C.prog[program], 0, sizeof(C.prog[program]));
        C.prog[program].used = true;
    }
    C.vp_bound = program;
    C.dirty |= D_STAGES;
}

static GLfloat *param_slot(GLenum target, GLuint index, bool is_local)
{
    if (target != GL_VERTEX_PROGRAM_ARB) { gles_error(GL_INVALID_ENUM); return NULL; }
    if (is_local) {
        if (index >= GLES_VP_LOCAL || !C.vp_bound) { gles_error(GL_INVALID_VALUE); return NULL; }
        return local[C.vp_bound][index];
    }
    if (index >= GLES_VP_ENV) { gles_error(GL_INVALID_VALUE); return NULL; }
    return env[index];
}

void glProgramEnvParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat *p = param_slot(target, index, false);
    if (p) { p[0] = x; p[1] = y; p[2] = z; p[3] = w; }
}
void glProgramEnvParameter4fvARB(GLenum target, GLuint index, const GLfloat *v)
{
    glProgramEnvParameter4fARB(target, index, v[0], v[1], v[2], v[3]);
}
void glProgramLocalParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat *p = param_slot(target, index, true);
    if (p) { p[0] = x; p[1] = y; p[2] = z; p[3] = w; }
}
void glProgramLocalParameter4fvARB(GLenum target, GLuint index, const GLfloat *v)
{
    glProgramLocalParameter4fARB(target, index, v[0], v[1], v[2], v[3]);
}

void glVertexAttrib4fARB(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (index >= 8) { gles_error(GL_INVALID_VALUE); return; }
    C.attrib[index][0] = x; C.attrib[index][1] = y; C.attrib[index][2] = z; C.attrib[index][3] = w;
    C.attrib_set |= 1u << index;
}

void glVertexAttribPointerARB(GLuint index, GLint size, GLenum type, GLboolean normalized,
                              GLsizei stride, const GLvoid *pointer)
{
    if (index >= 8 || size < 1 || size > 4 || stride < 0) { gles_error(GL_INVALID_VALUE); return; }
    if (type != GL_FLOAT && type != GL_FIXED && type != GL_SHORT && type != GL_BYTE &&
        type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT) {
        gles_error(GL_INVALID_ENUM);
        return;
    }
    gles_array_pointer(&C.gen[index], size, type, stride, pointer, normalized);
}

void glEnableVertexAttribArrayARB(GLuint index)
{
    if (index >= 8) { gles_error(GL_INVALID_VALUE); return; }
    C.gen[index].enabled = true;
}

void glDisableVertexAttribArrayARB(GLuint index)
{
    if (index >= 8) { gles_error(GL_INVALID_VALUE); return; }
    C.gen[index].enabled = false;
}

/* text -> words and range words (relative slots); returns the instruction count or -1 */
static int assemble(const char *text, int len, uint32_t *words, uint32_t *stage_mask, uint32_t range[16])
{
    return gles_vgpasm_assemble(text, len, words, GLES_VP_SLOTS, stage_mask, range, NULL);
}

/* check the ranges (slots from 0) and the size for the placement; the record becomes valid.
 * Returns 0, GL_INVALID_OPERATION or GL_OUT_OF_MEMORY (longer than the slots beside the base set) */
static GLenum finish(struct gles_arb_prog *a, int count, uint32_t mask, uint32_t range[16], uint32_t id)
{
    for (int s = 0; s < 16; s++) {
        if (!(mask & (1u << s)))
            continue;
        uint32_t first = range[s] & 0xff, last = (range[s] >> 8) & 0xff;
        if (first > last || last >= (uint32_t)count)
            return GL_INVALID_OPERATION;
    }
    if (C.vp_alongside && VGP_SLOTS + count > 256)
        return GL_OUT_OF_MEMORY;
    a->p.ins = a->words;
    a->p.count = (uint16_t)count;
    a->p.alongside = C.vp_alongside;
    a->p.stage_mask = mask;
    gles_memcpy(a->p.range, range, sizeof(a->p.range));
    a->p.id = id;
    a->valid = true;
    return 0;
}

/* a GL_PROGRAM_FORMAT_VGP_N5G binary (glext.h) into a program record; the OpenGL ES 2.0 layer
 * loads its compiled programs through here as well */
GLenum gles_vp_load(struct gles_arb_prog *a, const uint32_t *w, int bytes, uint32_t id)
{
    a->valid = false;
    if (bytes < 4 * GLES_VP_HEADER || w[0] != GLES_VP_MAGIC || w[1] != 1)
        return GL_INVALID_OPERATION;
    int count = (int)w[2];
    uint32_t mask = w[3] & 0xffffu, range[16];
    if (count < 1 || count > GLES_VP_SLOTS || bytes < 4 * (GLES_VP_HEADER + 2 * count) || !mask)
        return GL_INVALID_OPERATION;
    gles_memcpy(range, &w[4], sizeof(range));
    gles_memcpy(a->words, &w[GLES_VP_HEADER], (size_t)count * 8);
    return finish(a, count, mask, range, id);
}

void glProgramStringARB(GLenum target, GLenum format, GLsizei len, const GLvoid *string)
{
    if (target != GL_VERTEX_PROGRAM_ARB) { gles_error(GL_INVALID_ENUM); return; }
    if (!C.vp_bound || !string || len <= 0) { gles_error(GL_INVALID_OPERATION); return; }
    struct gles_arb_prog *a = &C.prog[C.vp_bound];
    uint32_t id = 0x100u | C.vp_bound | (prog_version[C.vp_bound] + 1) << 12;
    GLenum err;
    a->valid = false;
    if (format == GL_PROGRAM_FORMAT_VGP_N5G) {
        err = gles_vp_load(a, string, len, id);
    } else if (format == GL_PROGRAM_FORMAT_ASCII_ARB) {
        uint32_t mask = 0, range[16] = { 0 };
        int count = assemble(string, len, a->words, &mask, range);
        err = count > 0 && mask ? finish(a, count, mask, range, id) : GL_INVALID_OPERATION;
    } else {
        gles_error(GL_INVALID_ENUM);
        return;
    }
    if (err) {
        a->valid = false;
        gles_error(err);
        return;
    }
    prog_version[C.vp_bound]++;
    C.dirty |= D_STAGES;
}
