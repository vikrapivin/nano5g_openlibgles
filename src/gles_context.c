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
/* Context, frame, queries, enables, lighting, fog and rasterisation state.
 *
 * GL features that rest on hardware not yet shown working on the unit (the device round
 * tests them; book ch. 16):
 *   - depth test and depth writes (GPU-Q16): state word 0 bits 11:9 and 7 and render pair
 *     +0x6dc, no depth buffer in memory;
 *   - blending against the frame buffer (GPU-Q17, G-83): the source/destination factor codes
 *     of glBlendFunc (book ch. 4.4.3); ONE/ZERO, ZERO and ONE_MINUS_SRC_ALPHA as source factor are
 *     device results in one-primitive frames only;
 *   - logic op (G-83), partial colour mask (G-88: lane mapping inferred);
 *   - culling (header payload bits 18/19; only bit 18 seen removing a primitive, G-78);
 *   - texturing through the 3-D path (GPU-Q19), the texel alpha lane (GPU-Q15), unit 1 (o4),
 *     the environment words other than the RGB MODULATE one (G-89);
 *   - lines (header 6) and points (header e) through the 3-D path (G-79 was 2-D size words);
 *   - state, constant and program packets between primitives of one frame (G-54, G-83);
 *   - multi-stage programs and the stage loop with relative constant reads (G-104, G-107);
 *   - a four-word position (layout nibble 4).
 * Fog is device-tested (GPU-Q41): state word 0 bits 24 and 23 together, the factor from o2.w,
 * GL_FOG_COLOR in render register +0x63c. */
#include "gles_internal.h"

struct gles_ctx gles_c;
uint32_t gles_session;
#define C gles_c

static const char vendor[] = "libgles";
static const char renderer[] = "PowerVR MBX Lite + VGP Lite";
static const char version[] = "OpenGL ES-CM 1.1";
static const char extensions[] = "GL_ARB_vertex_program GL_OES_fixed_point GL_OES_single_precision";
static const char glsl_version[] = "OpenGL ES GLSL ES 1.00 (vertex shaders only)";

/* ---- small float helpers (no libm) ---- */
uint32_t gles_fbits(GLfloat f)
{
    union { GLfloat f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

GLfloat gles_sqrt(GLfloat x)
{
    if (x <= 0.0f)
        return 0.0f;
    union { GLfloat f; uint32_t u; } v;
    v.f = x;
    v.u = 0x1fbd1df5u + (v.u >> 1);
    GLfloat y = v.f;
    for (int i = 0; i < 3; i++)
        y = 0.5f * (y + x / y);
    return y;
}

GLfloat gles_sin(GLfloat x)
{
    const GLfloat pi = 3.14159265f, tpi = 6.28318531f;
    int k = (int)(x / tpi);
    x -= (GLfloat)k * tpi;
    if (x > pi) x -= tpi;
    if (x < -pi) x += tpi;
    if (x > pi / 2) x = pi - x;          /* sin(pi - x) */
    if (x < -pi / 2) x = -pi - x;
    GLfloat x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}

GLfloat gles_cos(GLfloat x) { return gles_sin(x + 1.57079633f); }

GLfloat gles_clampf(GLfloat v, GLfloat lo, GLfloat hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

void gles_error(GLenum e)
{
    if (C.error == GL_NO_ERROR)
        C.error = e;
    if (!C.st.first_error)
        C.st.first_error = e;
}

void gles_set_const(int idx, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat *c = C.c[idx & 127];
    if (c[0] == x && c[1] == y && c[2] == z && c[3] == w)
        return;
    c[0] = x; c[1] = y; c[2] = z; c[3] = w;
    C.cdirty[(idx & 127) >> 5] |= 1u << (idx & 31);
}

void gles_mark_all_consts(void)
{
    for (int i = 0; i < 4; i++)
        C.cdirty[i] = 0xffffffffu;
}

/* ---- init and frame ---- */
static void defaults(void)
{
    C.matrix_mode = GL_MODELVIEW;
    gles_mat_identity(C.mv[0]);
    gles_mat_identity(C.proj[0]);
    gles_mat_identity(C.texm[0][0]);
    gles_mat_identity(C.texm[1][0]);
    C.color[0] = C.color[1] = C.color[2] = C.color[3] = 1.0f;
    C.normal[2] = 1.0f;
    C.texcoord[0][3] = C.texcoord[1][3] = 1.0f;
    for (int i = 0; i < 8; i++)
        C.attrib[i][3] = 1.0f;
    C.vp[2] = C.width; C.vp[3] = C.height;
    C.sc[2] = C.width; C.sc[3] = C.height;
    C.depth_far = 1.0f;
    C.clear_depth = 1.0f;
    C.mat_ambient[0] = C.mat_ambient[1] = C.mat_ambient[2] = 0.2f; C.mat_ambient[3] = 1.0f;
    C.mat_diffuse[0] = C.mat_diffuse[1] = C.mat_diffuse[2] = 0.8f; C.mat_diffuse[3] = 1.0f;
    C.mat_specular[3] = 1.0f;
    C.mat_emission[3] = 1.0f;
    C.scene_ambient[0] = C.scene_ambient[1] = C.scene_ambient[2] = 0.2f; C.scene_ambient[3] = 1.0f;
    for (int i = 0; i < GLES_MAX_LIGHTS; i++) {
        struct gles_light *l = &C.light[i];
        l->ambient[3] = 1.0f;
        if (i == 0) {
            l->diffuse[0] = l->diffuse[1] = l->diffuse[2] = l->diffuse[3] = 1.0f;
            l->specular[0] = l->specular[1] = l->specular[2] = l->specular[3] = 1.0f;
        } else {
            l->diffuse[3] = l->specular[3] = 1.0f;
        }
        l->position[2] = 1.0f;
        l->spot_dir[2] = -1.0f;
        l->spot_cutoff = 180.0f;
        l->att[0] = 1.0f;
    }
    C.fog_mode = GL_EXP;
    C.fog_density = 1.0f;
    C.fog_end = 1.0f;
    C.cull_mode = GL_BACK;
    C.front_face = GL_CCW;
    C.point_size = 1.0f;
    C.line_width = 1.0f;
    C.vertex.size = 4; C.vertex.type = GL_FLOAT;
    C.colors.size = 4; C.colors.type = GL_FLOAT;
    C.normals.size = 3; C.normals.type = GL_FLOAT;
    C.texc[0].size = C.texc[1].size = 4;
    C.texc[0].type = C.texc[1].type = GL_FLOAT;
    gles_frag_init(&C.frag);
}

int gles_ctx_init(const struct gles_gpu_ops *gpu)
{
    gles_memset(&C, 0, sizeof(C));
    if (!gpu || !gpu->alive())
        return GLES_GPU_E_NODEV;
    const struct gles_gpu_caps *cp = gpu->caps();
    if (!cp->d3)
        return GLES_GPU_E_UNSUPPORTED;
    C.gpu = gpu;
    gles_session++;
    C.width = cp->width;
    C.height = cp->height;
    defaults();
    gles_tex_init();
    gles_vp_reset();
    C.dirty = D_ALL;
    C.epoch = gpu->vp_epoch() - 1;               /* forces the first upload */
    C.ready = true;
    return 0;
}

/* GL_FOG_COLOR for render register +0x63c: each channel clamped to 0..1 and scaled to a byte,
 * packed 0xAARRGGBB (alpha forced to 0x80); the driver swaps R and B, so the
 * register gets R in bits 7:0 as the frame buffer does (device: GPU-Q41) */
static uint32_t fog_rgba(void)
{
    uint32_t v = 0x80000000u;
    for (int i = 0; i < 3; i++)
        v |= (uint32_t)(gles_clampf(C.fog_color[i], 0, 1) * 255.0f + 0.5f) << (16 - 8 * i);
    return v;
}

int gles_ctx_begin(int fb)
{
    if (!C.ready || C.in_frame) {
        gles_error(GL_INVALID_OPERATION);
        return GLES_GPU_E_STATE;
    }
    int rc = C.gpu->begin_frame(fb);
    if (rc < 0)
        return rc;
    C.gpu->set_depth_clear(gles_fbits(C.clear_depth));
    if (C.gpu->set_fog_colour)
        C.gpu->set_fog_colour(fog_rgba());
    C.in_frame = true;
    C.first_draw = true;
    return 0;
}

int gles_ctx_end(void)
{
    if (!C.in_frame)
        return GLES_GPU_E_STATE;
    C.in_frame = false;
    return 0;
}

void glFlush(void) {}
void glFinish(void) {}

/* ---- queries ---- */
const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)vendor;
    case GL_RENDERER: return (const GLubyte *)renderer;
    case GL_VERSION: return (const GLubyte *)version;
    case GL_EXTENSIONS: return (const GLubyte *)extensions;
    case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte *)glsl_version;
    }
    gles_error(GL_INVALID_ENUM);
    return NULL;
}

GLenum glGetError(void)
{
    GLenum e = C.error;
    C.error = GL_NO_ERROR;
    return e;
}

/* returns the number of values; f receives them as floats, i as integers */
static int get_values(GLenum p, GLfloat *f, GLint *iv)
{
    int n = 1;
    GLint i = 0;
    bool isf = false;
    switch (p) {
    case GL_MAX_LIGHTS: i = GLES_MAX_LIGHTS; break;
    case GL_MAX_CLIP_PLANES: i = 0; break;
    case GL_MAX_TEXTURE_SIZE: i = GLES_MAX_TEX_SIZE; break;
    case GL_MAX_MODELVIEW_STACK_DEPTH: i = GLES_STACK_MV; break;
    case GL_MAX_PROJECTION_STACK_DEPTH: i = GLES_STACK_P; break;
    case GL_MAX_TEXTURE_STACK_DEPTH: i = GLES_STACK_T; break;
    case GL_MAX_TEXTURE_UNITS: i = 2; break;
    case GL_MAX_VERTEX_ATTRIBS_ARB: i = 8; break;
    case GL_MAX_PROGRAM_ENV_PARAMETERS_ARB: i = GLES_VP_ENV; break;
    case GL_MAX_PROGRAM_LOCAL_PARAMETERS_ARB: i = GLES_VP_LOCAL; break;
    case GL_MAX_PROGRAM_INSTRUCTIONS_ARB: i = GLES_VP_SLOTS; break;
    case GL_SUBPIXEL_BITS: i = 0; break;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: i = 8; break;
    case GL_DEPTH_BITS: i = 24; break;
    case GL_STENCIL_BITS: i = 0; break;
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: i = 0; break;
    case GL_MAX_VIEWPORT_DIMS: n = 2; iv[0] = 2048; iv[1] = 1024; f[0] = 2048; f[1] = 1024; return n;
    case GL_VIEWPORT: n = 4; for (int k = 0; k < 4; k++) { iv[k] = C.vp[k]; f[k] = (GLfloat)C.vp[k]; } return n;
    case GL_SCISSOR_BOX: n = 4; for (int k = 0; k < 4; k++) { iv[k] = C.sc[k]; f[k] = (GLfloat)C.sc[k]; } return n;
    case GL_ALIASED_POINT_SIZE_RANGE: case GL_SMOOTH_POINT_SIZE_RANGE:
    case GL_ALIASED_LINE_WIDTH_RANGE: case GL_SMOOTH_LINE_WIDTH_RANGE:
        n = 2; iv[0] = 1; iv[1] = 64; f[0] = 1.0f; f[1] = 64.0f; return n;
    case GL_MATRIX_MODE: i = (GLint)C.matrix_mode; break;
    case GL_MODELVIEW_STACK_DEPTH: i = C.mv_top + 1; break;
    case GL_PROJECTION_STACK_DEPTH: i = C.proj_top + 1; break;
    case GL_TEXTURE_STACK_DEPTH: i = C.tex_top[C.active_unit] + 1; break;
    case GL_ACTIVE_TEXTURE: i = GL_TEXTURE0 + C.active_unit; break;
    case GL_CLIENT_ACTIVE_TEXTURE: i = GL_TEXTURE0 + C.client_unit; break;
    case GL_TEXTURE_BINDING_2D: i = (GLint)C.frag.unit[C.active_unit].tex; break;
    case GL_SHADE_MODEL: i = C.frag.smooth ? GL_SMOOTH : GL_FLAT; break;
    case GL_CULL_FACE_MODE: i = (GLint)C.cull_mode; break;
    case GL_FRONT_FACE: i = (GLint)C.front_face; break;
    case GL_DEPTH_FUNC: i = (GLint)C.frag.depth_func; break;
    case GL_DEPTH_WRITEMASK: i = C.frag.depth_mask; break;
    case GL_ALPHA_TEST_FUNC: i = (GLint)C.frag.alpha_func; break;
    case GL_BLEND_SRC: i = (GLint)C.frag.blend_src; break;
    case GL_BLEND_DST: i = (GLint)C.frag.blend_dst; break;
    case GL_PROGRAM_BINDING_ARB: i = (GLint)C.vp_bound; break;
    case GL_CURRENT_PROGRAM: i = (GLint)C.glsl_prog; break;
    case GL_ARRAY_BUFFER_BINDING: i = (GLint)C.array_buffer; break;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: i = (GLint)C.element_buffer; break;
    case GL_MAX_VERTEX_UNIFORM_VECTORS: i = 127; break;
    case GL_MAX_VARYING_VECTORS: i = 3; break;
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: i = 0; break;
    case GL_MAX_TEXTURE_IMAGE_UNITS: i = 2; break;
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: i = 2; break;
    case GL_MAX_FRAGMENT_UNIFORM_VECTORS: i = 0; break;
#ifdef GLES_GLSL
    case GL_SHADER_COMPILER: i = 1; break;
#else
    case GL_SHADER_COMPILER: i = 0; break;
#endif
    case GL_NUM_SHADER_BINARY_FORMATS: i = 1; break;
    case GL_SHADER_BINARY_FORMATS: i = GL_SHADER_BINARY_VGP_N5G; break;
    case GL_IMPLEMENTATION_COLOR_READ_TYPE_OES: i = GL_UNSIGNED_BYTE; break;
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT_OES: i = GL_RGBA; break;
    case GL_COLOR_WRITEMASK: n = 4; for (int k = 0; k < 4; k++) { iv[k] = C.frag.color_mask[k]; f[k] = iv[k]; } return n;
    case GL_POINT_SIZE: f[0] = C.point_size; isf = true; break;
    case GL_LINE_WIDTH: f[0] = C.line_width; isf = true; break;
    case GL_ALPHA_TEST_REF: f[0] = C.frag.alpha_ref; isf = true; break;
    case GL_DEPTH_CLEAR_VALUE: f[0] = C.clear_depth; isf = true; break;
    case GL_DEPTH_RANGE: n = 2; f[0] = C.depth_near; f[1] = C.depth_far; isf = true; break;
    case GL_COLOR_CLEAR_VALUE: n = 4; for (int k = 0; k < 4; k++) f[k] = C.clear_color[k]; isf = true; break;
    case GL_CURRENT_COLOR: n = 4; for (int k = 0; k < 4; k++) f[k] = C.color[k]; isf = true; break;
    case GL_CURRENT_NORMAL: n = 3; for (int k = 0; k < 3; k++) f[k] = C.normal[k]; isf = true; break;
    case GL_CURRENT_TEXTURE_COORDS: n = 4; for (int k = 0; k < 4; k++) f[k] = C.texcoord[C.active_unit][k]; isf = true; break;
    case GL_LIGHT_MODEL_AMBIENT: n = 4; for (int k = 0; k < 4; k++) f[k] = C.scene_ambient[k]; isf = true; break;
    case GL_MODELVIEW_MATRIX: n = 16; gles_memcpy(f, C.mv[C.mv_top], sizeof(GLfloat) * 16); isf = true; break;
    case GL_PROJECTION_MATRIX: n = 16; gles_memcpy(f, C.proj[C.proj_top], sizeof(GLfloat) * 16); isf = true; break;
    case GL_TEXTURE_MATRIX: n = 16; gles_memcpy(f, C.texm[C.active_unit][C.tex_top[C.active_unit]], sizeof(GLfloat) * 16); isf = true; break;
    default:
        if (p == GL_LIGHTING || p == GL_BLEND || p == GL_DEPTH_TEST || p == GL_ALPHA_TEST ||
            p == GL_CULL_FACE || p == GL_TEXTURE_2D || p == GL_SCISSOR_TEST || p == GL_FOG ||
            p == GL_COLOR_MATERIAL || p == GL_NORMALIZE || p == GL_RESCALE_NORMAL ||
            p == GL_VERTEX_ARRAY || p == GL_COLOR_ARRAY || p == GL_NORMAL_ARRAY ||
            p == GL_TEXTURE_COORD_ARRAY || (p >= GL_LIGHT0 && p <= GL_LIGHT7) ||
            p == GL_VERTEX_PROGRAM_ARB || p == GL_COLOR_LOGIC_OP) {
            i = glIsEnabled(p);
            break;
        }
        return 0;
    }
    if (isf) {
        for (int k = 0; k < n; k++)
            iv[k] = (GLint)f[k];
    } else {
        iv[0] = i;
        f[0] = (GLfloat)i;
    }
    return n;
}

void glGetIntegerv(GLenum pname, GLint *params)
{
    GLfloat f[16];
    GLint iv[16];
    int n = get_values(pname, f, iv);
    if (!n) { gles_error(GL_INVALID_ENUM); return; }
    /* colours and depth values as integers map 0..1 to the full range (GL rule) */
    bool unit_range = pname == GL_COLOR_CLEAR_VALUE || pname == GL_CURRENT_COLOR ||
                      pname == GL_DEPTH_CLEAR_VALUE || pname == GL_DEPTH_RANGE ||
                      pname == GL_LIGHT_MODEL_AMBIENT;
    for (int k = 0; k < n; k++)
        params[k] = unit_range ? (GLint)(f[k] * 2147483647.0f) : iv[k];
}

void glGetFloatv(GLenum pname, GLfloat *params)
{
    GLfloat f[16];
    GLint iv[16];
    int n = get_values(pname, f, iv);
    if (!n) { gles_error(GL_INVALID_ENUM); return; }
    for (int k = 0; k < n; k++)
        params[k] = f[k];
}

void glGetFixedv(GLenum pname, GLfixed *params)
{
    GLfloat f[16];
    GLint iv[16];
    int n = get_values(pname, f, iv);
    if (!n) { gles_error(GL_INVALID_ENUM); return; }
    for (int k = 0; k < n; k++)
        params[k] = (GLfixed)(f[k] * 65536.0f);
}

void glGetBooleanv(GLenum pname, GLboolean *params)
{
    GLfloat f[16];
    GLint iv[16];
    int n = get_values(pname, f, iv);
    if (!n) { gles_error(GL_INVALID_ENUM); return; }
    for (int k = 0; k < n; k++)
        params[k] = f[k] != 0.0f;
}

/* ---- enables ---- */
static bool *enable_flag(GLenum cap)
{
    switch (cap) {
    case GL_LIGHTING: return &C.lighting;
    case GL_COLOR_MATERIAL: return &C.color_material;
    case GL_NORMALIZE: return &C.normalize;
    case GL_RESCALE_NORMAL: return &C.rescale;
    case GL_CULL_FACE: return &C.cull;
    case GL_SCISSOR_TEST: return &C.scissor;
    case GL_BLEND: return &C.frag.blend;
    case GL_ALPHA_TEST: return &C.frag.alpha_test;
    case GL_DEPTH_TEST: return &C.frag.depth_test;
    case GL_COLOR_LOGIC_OP: return &C.frag.logic_op;
    case GL_FOG: return &C.frag.fog;
    case GL_TEXTURE_2D: return &C.frag.unit[C.active_unit].enabled;
    case GL_POLYGON_OFFSET_FILL: return &C.poly_fill;
    case GL_VERTEX_PROGRAM_ARB: return &C.vp_enabled;
    }
    if (cap >= GL_LIGHT0 && cap <= GL_LIGHT7)
        return &C.light[cap - GL_LIGHT0].enabled;
    return NULL;
}

static void set_enable(GLenum cap, bool on)
{
    bool *f = enable_flag(cap);
    if (!f) {
        /* accepted and without effect on this hardware path */
        if (cap == GL_DITHER || cap == GL_MULTISAMPLE || cap == GL_POINT_SMOOTH ||
            cap == GL_LINE_SMOOTH || cap == GL_SAMPLE_ALPHA_TO_COVERAGE ||
            cap == GL_SAMPLE_ALPHA_TO_ONE || cap == GL_SAMPLE_COVERAGE || cap == GL_STENCIL_TEST)
            return;
        gles_error(GL_INVALID_ENUM);
        return;
    }
    if (*f == on)
        return;
    *f = on;
    C.dirty |= D_WORDS | D_TEX | D_STAGES | D_LIGHTS | D_CLIP | D_FOG;
}

void glEnable(GLenum cap) { set_enable(cap, true); }
void glDisable(GLenum cap) { set_enable(cap, false); }

GLboolean glIsEnabled(GLenum cap)
{
    switch (cap) {
    case GL_VERTEX_ARRAY: return C.vertex.enabled;
    case GL_COLOR_ARRAY: return C.colors.enabled;
    case GL_NORMAL_ARRAY: return C.normals.enabled;
    case GL_TEXTURE_COORD_ARRAY: return C.texc[C.client_unit].enabled;
    }
    bool *f = enable_flag(cap);
    if (!f) {
        gles_error(GL_INVALID_ENUM);
        return GL_FALSE;
    }
    return *f;
}

void glHint(GLenum target, GLenum mode)
{
    (void)target;
    if (mode != GL_FASTEST && mode != GL_NICEST && mode != GL_DONT_CARE)
        gles_error(GL_INVALID_ENUM);
}

void glPixelStorei(GLenum pname, GLint param)
{
    if (pname != GL_UNPACK_ALIGNMENT && pname != GL_PACK_ALIGNMENT)
        gles_error(GL_INVALID_ENUM);
    else if (param != 1 && param != 2 && param != 4 && param != 8)
        gles_error(GL_INVALID_VALUE);
}

/* ---- viewport, scissor, clear values ---- */
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (width < 0 || height < 0) { gles_error(GL_INVALID_VALUE); return; }
    C.vp[0] = x; C.vp[1] = y; C.vp[2] = width; C.vp[3] = height;
    C.dirty |= D_VIEWPORT;
}

void glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (width < 0 || height < 0) { gles_error(GL_INVALID_VALUE); return; }
    C.sc[0] = x; C.sc[1] = y; C.sc[2] = width; C.sc[3] = height;
    C.dirty |= D_CLIP;
}

void glDepthRangef(GLclampf n, GLclampf f)
{
    C.depth_near = gles_clampf(n, 0.0f, 1.0f);
    C.depth_far = gles_clampf(f, 0.0f, 1.0f);
    C.dirty |= D_VIEWPORT;
}
void glDepthRangex(GLclampx n, GLclampx f) { glDepthRangef(gles_x2f(n), gles_x2f(f)); }

void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    C.clear_color[0] = gles_clampf(r, 0, 1);
    C.clear_color[1] = gles_clampf(g, 0, 1);
    C.clear_color[2] = gles_clampf(b, 0, 1);
    C.clear_color[3] = gles_clampf(a, 0, 1);
}
void glClearColorx(GLclampx r, GLclampx g, GLclampx b, GLclampx a)
{
    glClearColor(gles_x2f(r), gles_x2f(g), gles_x2f(b), gles_x2f(a));
}
void glClearDepthf(GLclampf d)
{
    C.clear_depth = gles_clampf(d, 0, 1);
    if (C.in_frame)
        C.gpu->set_depth_clear(gles_fbits(C.clear_depth));
}
void glClearDepthx(GLclampx d) { glClearDepthf(gles_x2f(d)); }
void glClearStencil(GLint s) { (void)s; }

/* ---- current values ---- */
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    C.color[0] = r; C.color[1] = g; C.color[2] = b; C.color[3] = a;
    C.dirty |= D_COLOR | D_LIGHTS;
}
void glColor4x(GLfixed r, GLfixed g, GLfixed b, GLfixed a)
{
    glColor4f(gles_x2f(r), gles_x2f(g), gles_x2f(b), gles_x2f(a));
}
void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
    glColor4f(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
}
void glNormal3f(GLfloat x, GLfloat y, GLfloat z)
{
    C.normal[0] = x; C.normal[1] = y; C.normal[2] = z;
}
void glNormal3x(GLfixed x, GLfixed y, GLfixed z) { glNormal3f(gles_x2f(x), gles_x2f(y), gles_x2f(z)); }
void glMultiTexCoord4f(GLenum target, GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
    if (target != GL_TEXTURE0 && target != GL_TEXTURE1) { gles_error(GL_INVALID_ENUM); return; }
    GLfloat *tc = C.texcoord[target - GL_TEXTURE0];
    tc[0] = s; tc[1] = t; tc[2] = r; tc[3] = q;
}
void glMultiTexCoord4x(GLenum target, GLfixed s, GLfixed t, GLfixed r, GLfixed q)
{
    glMultiTexCoord4f(target, gles_x2f(s), gles_x2f(t), gles_x2f(r), gles_x2f(q));
}
void glPointSize(GLfloat size)
{
    if (size <= 0) { gles_error(GL_INVALID_VALUE); return; }
    C.point_size = size;
}
void glPointSizex(GLfixed size) { glPointSize(gles_x2f(size)); }
void glLineWidth(GLfloat width)
{
    if (width <= 0) { gles_error(GL_INVALID_VALUE); return; }
    C.line_width = width;
}
void glLineWidthx(GLfixed width) { glLineWidth(gles_x2f(width)); }

/* ---- lighting ---- */
static struct gles_light *light_get(GLenum light)
{
    if (light < GL_LIGHT0 || light > GL_LIGHT7) {
        gles_error(GL_INVALID_ENUM);
        return NULL;
    }
    return &C.light[light - GL_LIGHT0];
}

void glLightfv(GLenum light, GLenum pname, const GLfloat *p)
{
    struct gles_light *l = light_get(light);
    if (!l)
        return;
    switch (pname) {
    case GL_AMBIENT: gles_memcpy(l->ambient, p, sizeof(l->ambient)); break;
    case GL_DIFFUSE: gles_memcpy(l->diffuse, p, sizeof(l->diffuse)); break;
    case GL_SPECULAR: gles_memcpy(l->specular, p, sizeof(l->specular)); break;
    case GL_POSITION: gles_xform_point(C.mv[C.mv_top], p, l->position); break;
    case GL_SPOT_DIRECTION: gles_xform_dir(C.mv[C.mv_top], p, l->spot_dir); break;
    case GL_SPOT_EXPONENT:
        if (p[0] < 0 || p[0] > 128) { gles_error(GL_INVALID_VALUE); return; }
        l->spot_exp = p[0];
        break;
    case GL_SPOT_CUTOFF:
        if ((p[0] < 0 || p[0] > 90) && p[0] != 180) { gles_error(GL_INVALID_VALUE); return; }
        l->spot_cutoff = p[0];
        break;
    case GL_CONSTANT_ATTENUATION: l->att[0] = p[0]; break;
    case GL_LINEAR_ATTENUATION: l->att[1] = p[0]; break;
    case GL_QUADRATIC_ATTENUATION: l->att[2] = p[0]; break;
    default: gles_error(GL_INVALID_ENUM); return;
    }
    C.dirty |= D_LIGHTS | D_STAGES;
}

void glLightf(GLenum light, GLenum pname, GLfloat param)
{
    if (pname != GL_SPOT_EXPONENT && pname != GL_SPOT_CUTOFF && pname != GL_CONSTANT_ATTENUATION &&
        pname != GL_LINEAR_ATTENUATION && pname != GL_QUADRATIC_ATTENUATION) {
        gles_error(GL_INVALID_ENUM);
        return;
    }
    glLightfv(light, pname, &param);
}

static int pcount(GLenum pname)
{
    return (pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR || pname == GL_POSITION ||
            pname == GL_EMISSION || pname == GL_AMBIENT_AND_DIFFUSE || pname == GL_LIGHT_MODEL_AMBIENT ||
            pname == GL_FOG_COLOR) ? 4 : pname == GL_SPOT_DIRECTION ? 3 : 1;
}

void glLightxv(GLenum light, GLenum pname, const GLfixed *p)
{
    GLfloat f[4];
    for (int i = 0; i < pcount(pname); i++)
        f[i] = gles_x2f(p[i]);
    glLightfv(light, pname, f);
}
void glLightx(GLenum light, GLenum pname, GLfixed param) { glLightf(light, pname, gles_x2f(param)); }

void glLightModelfv(GLenum pname, const GLfloat *p)
{
    if (pname == GL_LIGHT_MODEL_AMBIENT) {
        gles_memcpy(C.scene_ambient, p, sizeof(C.scene_ambient));
        C.dirty |= D_LIGHTS;
    } else if (pname == GL_LIGHT_MODEL_TWO_SIDE) {
        if (p[0] != 0.0f)
            gles_error(GL_INVALID_VALUE);       /* one-sided lighting only (see gles.c list) */
    } else {
        gles_error(GL_INVALID_ENUM);
    }
}
void glLightModelf(GLenum pname, GLfloat param) { glLightModelfv(pname, &param); }
void glLightModelxv(GLenum pname, const GLfixed *p)
{
    GLfloat f[4];
    for (int i = 0; i < pcount(pname); i++)
        f[i] = gles_x2f(p[i]);
    glLightModelfv(pname, f);
}
void glLightModelx(GLenum pname, GLfixed param) { glLightModelf(pname, gles_x2f(param)); }

void glMaterialfv(GLenum face, GLenum pname, const GLfloat *p)
{
    if (face != GL_FRONT_AND_BACK) { gles_error(GL_INVALID_ENUM); return; }
    switch (pname) {
    case GL_AMBIENT: gles_memcpy(C.mat_ambient, p, sizeof(C.mat_ambient)); break;
    case GL_DIFFUSE: gles_memcpy(C.mat_diffuse, p, sizeof(C.mat_diffuse)); break;
    case GL_AMBIENT_AND_DIFFUSE:
        gles_memcpy(C.mat_ambient, p, sizeof(C.mat_ambient));
        gles_memcpy(C.mat_diffuse, p, sizeof(C.mat_diffuse));
        break;
    case GL_SPECULAR: gles_memcpy(C.mat_specular, p, sizeof(C.mat_specular)); break;
    case GL_EMISSION: gles_memcpy(C.mat_emission, p, sizeof(C.mat_emission)); break;
    case GL_SHININESS:
        if (p[0] < 0 || p[0] > 128) { gles_error(GL_INVALID_VALUE); return; }
        C.mat_shininess = p[0];
        break;
    default: gles_error(GL_INVALID_ENUM); return;
    }
    C.dirty |= D_LIGHTS;
}
void glMaterialf(GLenum face, GLenum pname, GLfloat param)
{
    if (pname != GL_SHININESS) { gles_error(GL_INVALID_ENUM); return; }
    glMaterialfv(face, pname, &param);
}
void glMaterialxv(GLenum face, GLenum pname, const GLfixed *p)
{
    GLfloat f[4];
    for (int i = 0; i < pcount(pname); i++)
        f[i] = gles_x2f(p[i]);
    glMaterialfv(face, pname, f);
}
void glMaterialx(GLenum face, GLenum pname, GLfixed param) { glMaterialf(face, pname, gles_x2f(param)); }

void glShadeModel(GLenum mode)
{
    if (mode != GL_FLAT && mode != GL_SMOOTH) { gles_error(GL_INVALID_ENUM); return; }
    C.frag.smooth = mode == GL_SMOOTH;
    C.dirty |= D_WORDS;
}

/* ---- fog ---- */
void glFogfv(GLenum pname, const GLfloat *p)
{
    switch (pname) {
    case GL_FOG_MODE: {
        GLenum m = (GLenum)p[0];
        if (m != GL_LINEAR && m != GL_EXP && m != GL_EXP2) { gles_error(GL_INVALID_ENUM); return; }
        C.fog_mode = m;
        break;
    }
    case GL_FOG_DENSITY:
        if (p[0] < 0) { gles_error(GL_INVALID_VALUE); return; }
        C.fog_density = p[0];
        break;
    case GL_FOG_START: C.fog_start = p[0]; break;
    case GL_FOG_END: C.fog_end = p[0]; break;
    case GL_FOG_COLOR: gles_memcpy(C.fog_color, p, sizeof(C.fog_color)); break;
    default: gles_error(GL_INVALID_ENUM); return;
    }
    C.dirty |= D_FOG | D_STAGES;
}
void glFogf(GLenum pname, GLfloat param) { glFogfv(pname, &param); }
void glFogxv(GLenum pname, const GLfixed *p)
{
    GLfloat f[4];
    int n = pname == GL_FOG_COLOR ? 4 : 1;
    for (int i = 0; i < n; i++)
        f[i] = pname == GL_FOG_MODE ? (GLfloat)p[i] : gles_x2f(p[i]);
    glFogfv(pname, f);
}
void glFogx(GLenum pname, GLfixed param)
{
    GLfloat f = pname == GL_FOG_MODE ? (GLfloat)param : gles_x2f(param);
    glFogfv(pname, &f);
}

/* ---- rasterisation ---- */
void glCullFace(GLenum mode)
{
    if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) { gles_error(GL_INVALID_ENUM); return; }
    C.cull_mode = mode;
}
void glFrontFace(GLenum mode)
{
    if (mode != GL_CW && mode != GL_CCW) { gles_error(GL_INVALID_ENUM); return; }
    C.front_face = mode;
}
void glPolygonOffset(GLfloat factor, GLfloat units)
{
    C.poly_factor = factor;
    C.poly_units = units;
}
