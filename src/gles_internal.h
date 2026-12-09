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
/* Internal state of the OpenGL ES library. The architecture follows the reference GL
 * (book ch. 10.4, 10.5): GL calls change state and set dirty bits; each draw validates
 * them into state words (state packet blocks), vertex-program stages and constants,
 * which go to the core in front of the primitive header and the vertex words. */
#ifndef GLES_INTERNAL_H
#define GLES_INTERNAL_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "gles_platform.h"
#include "gles_util.h"
#include "GLES/gl.h"
#include "GLES/glext.h"
#include "GLES2/gl2.h"
#include "gles.h"

#define GLES_MAX_LIGHTS    8
#define GLES_STACK_MV      16
#define GLES_STACK_P       4
#define GLES_STACK_T       4
#define GLES_MAX_TEXTURES  32
#define GLES_MAX_PROGRAMS  8
#define GLES_TEX_BLOCKS    64
#define GLES_MAX_TEX_SIZE  256
#define GLES_MAX_BUFFERS   32
#define GLES_BUFFER_POOL   (32 * 1024)

/* dirty bits */
#define D_WORDS     0x0001u   /* state words 0 and 1 */
#define D_TEX       0x0002u   /* texture blocks */
#define D_CLIP      0x0004u
#define D_VIEWPORT  0x0008u
#define D_MATRIX    0x0010u   /* MVP, model-view, normal matrix */
#define D_TEXMAT    0x0020u
#define D_LIGHTS    0x0040u   /* light records, material, light model */
#define D_COLOR     0x0080u   /* current colour constant */
#define D_FOG       0x0100u
#define D_STAGES    0x0200u   /* stage selection */
#define D_ALL       0x03ffu

/* constant map of the programs in vgp/<name>.s */
#define GC_MVP      0
#define GC_MV       4
#define GC_NORMAL   8
#define GC_COLOR    11
#define GC_NEAR     12
#define GC_FAR      13
#define GC_MAT_AMB  14
#define GC_MAT_DIF  15
#define GC_MAT_EMI  16
#define GC_SCENE    17
#define GC_MISC     18
#define GC_EYEZ     19
#define GC_TEXM0    21
#define GC_TEXM1    24
#define GC_FOG      27
#define GC_LBASE    29
#define GC_LIGHT0   32
#define GC_LSTRIDE  7
#define GC_CLEAR    127

/* a vertex program: the fixed-function stage programs and the GL_ARB_vertex_program
 * objects are the same kind of thing, uploaded through gles_vp_bind() */
struct gles_prog {
    const uint32_t *ins;        /* 2 words per instruction */
    uint16_t count;             /* instructions */
    uint16_t first;             /* slot of the first instruction */
    uint32_t stage_mask;
    uint32_t range[16];         /* absolute range words (loop field filled at draw time) */
    uint32_t id;                /* identity for residency (0 = none) */
};

struct gles_arb_prog {
    bool used, valid;
    uint32_t words[2 * GLES_VP_SLOTS];
    struct gles_prog p;
};

struct gles_tex {
    bool used, defined;
    uint16_t w, h;
    uint8_t lw, lh;             /* log2 sizes */
    uint8_t cls;                /* environment class: 0 A, 1 L, 2 LA, 3 RGB, 4 RGBA */
    GLenum format;
    GLenum wrap_s, wrap_t, min_filter, mag_filter;
    int block;                  /* texture-memory block, -1 none */
    uint32_t dev;
    uint32_t *texels;           /* uncached CPU pointer, Morton order */
};

/* the pixel stage: one explicit record, set only by the fixed-function GL calls; the state
 * words and texture blocks are built from it alone (gles_frag_build) */
struct gles_frag {
    struct {
        bool enabled;
        GLuint tex;
        GLenum env_mode;
        GLfloat env_color[4];
    } unit[2];
    bool alpha_test;
    GLenum alpha_func;
    GLfloat alpha_ref;
    bool blend;
    GLenum blend_src, blend_dst;
    bool logic_op;
    GLenum logic_opcode;
    bool depth_test;
    GLenum depth_func;
    bool depth_mask;
    bool color_mask[4];
    bool smooth;
    bool fog;
};

struct gles_light {
    bool enabled;
    GLfloat ambient[4], diffuse[4], specular[4];
    GLfloat position[4];        /* eye space */
    GLfloat spot_dir[3];        /* eye space */
    GLfloat spot_exp, spot_cutoff;
    GLfloat att[3];
};

struct gles_array {
    bool enabled;
    GLint size;
    GLenum type;
    GLsizei stride;
    GLboolean normalized;
    const void *ptr;            /* a byte offset into the buffer when buffer is set */
    GLuint buffer;              /* GL_ARRAY_BUFFER binding when the pointer was given */
};

struct gles_ctx {
    const struct gles_gpu_ops *gpu;
    bool ready, in_frame;
    int width, height;
    GLenum error;
    uint32_t dirty;
    uint32_t epoch;
    struct gles_stats st;

    /* matrices, column-major */
    GLenum matrix_mode;
    GLfloat mv[GLES_STACK_MV][16], proj[GLES_STACK_P][16], texm[2][GLES_STACK_T][16];
    int mv_top, proj_top, tex_top[2];

    /* current values */
    GLfloat color[4], normal[3], texcoord[2][4];
    GLfloat attrib[8][4];
    uint8_t attrib_set;         /* generic attributes given by glVertexAttrib4fARB */

    /* arrays */
    struct gles_array vertex, colors, normals, texc[2], gen[8];
    int client_unit, active_unit;

    /* viewport, scissor, clear */
    GLint vp[4], sc[4];
    GLfloat depth_near, depth_far;
    bool scissor;
    GLfloat clear_color[4], clear_depth;

    /* lighting, fog, rasterisation */
    bool lighting, color_material, normalize, rescale;
    struct gles_light light[GLES_MAX_LIGHTS];
    GLfloat mat_ambient[4], mat_diffuse[4], mat_specular[4], mat_emission[4], mat_shininess;
    GLfloat scene_ambient[4];
    GLenum fog_mode;
    GLfloat fog_density, fog_start, fog_end, fog_color[4];
    bool cull;
    GLenum cull_mode, front_face;
    GLfloat point_size, line_width;
    GLfloat poly_factor, poly_units;
    bool poly_fill;

    struct gles_frag frag;
    struct gles_tex tex[GLES_MAX_TEXTURES];

    /* user vertex programs */
    bool vp_enabled;
    GLuint vp_bound;
    struct gles_arb_prog prog[GLES_MAX_PROGRAMS];

    /* OpenGL ES 2.0 layer: the program in use (glUseProgram) and its inputs */
    GLuint glsl_prog;           /* program name, 0 none */
    uint8_t user_inputs;        /* input registers the GLSL program reads */
    uint8_t in_comps[8];        /* their declared components (0: ARB program rules) */
    bool user_glsl;             /* the user program of this draw is a GLSL program */

    /* buffer objects */
    GLuint array_buffer, element_buffer;

    /* set by gles_buffer.c / gles_shader.c once used, so programs without buffer objects or
     * shaders link neither (nor the compiler) */
    const uint8_t *(*buf_data)(GLuint name, size_t *size);
    struct gles_prog *(*glsl_current)(void);

    /* what the core holds (shadowed; resent after an epoch change) */
    GLfloat c[128][4];
    uint32_t cdirty[4];         /* 128 bits */
    uint32_t range_sent[16];
    bool range_known[16];
    uint32_t slot_owner[16];    /* per stage: id of the program whose words are in its slots */
    uint32_t user_owner;        /* id of the user program in slots 128.. */
    struct gles_gpu_state hw;      /* the words last built */
    bool first_draw;            /* no state packet yet in this frame */
    bool consts_user;           /* the constant shadow holds a user program's parameters */
    uint32_t user_stage_mask;   /* stages of the last user program draw */

    /* texture memory */
    struct gles_gpu_texmem tm;
    struct { uint32_t off, size; bool used; } blk[GLES_TEX_BLOCKS];
    int nblk;
};

extern struct gles_ctx gles_c;
extern struct gles_platform gles_plat;      /* the host's platform (copied by gles_open) */

/* gles_context.c */
void gles_error(GLenum e);
int gles_ctx_init(const struct gles_gpu_ops *gpu);   /* GL state and the core's frame buffers */
int gles_ctx_begin(int fb);                          /* open the core's frame fb */
int gles_ctx_end(void);                              /* close the GL side of the frame */
uint32_t gles_fbits(GLfloat f);
GLfloat gles_sqrt(GLfloat x);
GLfloat gles_sin(GLfloat rad);
GLfloat gles_cos(GLfloat rad);
GLfloat gles_clampf(GLfloat v, GLfloat lo, GLfloat hi);
static inline GLfloat gles_x2f(GLfixed x) { return (GLfloat)x * (1.0f / 65536.0f); }
void gles_set_const(int idx, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void gles_mark_all_consts(void);

/* gles_matrix.c */
void gles_mat_mul(GLfloat *out, const GLfloat *a, const GLfloat *b);
void gles_mat_identity(GLfloat *m);
GLfloat *gles_cur_matrix(void);
void gles_xform_point(const GLfloat *m, const GLfloat *in, GLfloat *out);
void gles_xform_dir(const GLfloat *m, const GLfloat *in, GLfloat *out);

/* gles_draw.c: an array pointer (an offset into the bound GL_ARRAY_BUFFER, if any) */
void gles_array_pointer(struct gles_array *a, GLint size, GLenum type, GLsizei stride, const GLvoid *ptr,
                        GLboolean normalized);

/* gles_frag.c: fragment record -> state words and texture blocks */
void gles_frag_build(const struct gles_frag *f, struct gles_gpu_state *hw, uint32_t *changed);
void gles_frag_init(struct gles_frag *f);
bool gles_unit_ready(const struct gles_frag *f, int u);

/* gles_tex.c */
void gles_tex_init(void);
struct gles_tex *gles_tex_get(GLuint name);

extern uint32_t gles_session;     /* incremented by gles_init: library-wide tables reset */

/* gles_vp.c */
bool gles_vp_load(struct gles_arb_prog *a, const uint32_t *bin, int bytes, uint32_t id);
int gles_vp_use(const struct gles_prog *p, unsigned stage, unsigned loops, bool user);
int gles_vp_flush(void);
struct gles_prog *gles_user_program(void);
void gles_vp_reset(void);

#endif
