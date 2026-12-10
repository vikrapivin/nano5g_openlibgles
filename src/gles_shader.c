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
/* The OpenGL ES 2.0 shader, program, attribute and uniform calls (GLES2/gl2.h). Vertex
 * shaders only: a program is one vertex shader compiled into a VGP program (glsl_program),
 * loaded through the GL_ARB_vertex_program binary path (gles_vp_load) and drawn through the
 * same user-program path as an ARB program; the pixel stage stays the fixed-function record.
 *
 * A shader is either a binary (glShaderBinary, GL_SHADER_BINARY_VGP_N5G: the compiled shader,
 * made at build time by tools/glslc; gles_shbin.c) or, only in a build with GLES_GLSL, source
 * text that gles_glsl.c compiles on the device. Without GLES_GLSL there is no compiler:
 * glCompileShader reports GL_INVALID_OPERATION.
 *
 * With source, glCompileShader compiles to report errors and glLinkProgram compiles again with
 * the glBindAttribLocation bindings. With a binary the attribute locations are those of the
 * binary (glslc NAME=LOC); glLinkProgram fails when a binding names another location. Uniform
 * values live in the program's constant image (glsl_program.konst), which every draw with the
 * program puts in the constant shadow (only changed registers are uploaded). Shader and
 * program names share one name space: shaders 1..GLES2_MAX_SHADERS, programs above. */
#include "gles_internal.h"
#include "gles_glsl.h"

#define C gles_c

#define GLES2_MAX_SHADERS   8
#define GLES2_MAX_PROGRAMS  4
#define GLES2_MAX_BINARIES  4           /* shaders that hold a binary at one time */
#ifdef GLES_GLSL
#define GLES2_SOURCE_POOL   16384
#endif
#define GLES2_LOG           512
#define GLES2_BINDINGS      8
#define PROG_BASE           (GLES2_MAX_SHADERS + 1)

struct shader {
    bool used, compiled, del;
    uint8_t bslot;                  /* 1 + the index in shprog of its binary, 0 none */
    uint8_t attached;               /* programs it is attached to */
    uint32_t off, len;              /* source in the pool */
    char log[GLES2_LOG];
};

struct binding {
    char name[GLSL_NAME];
    int8_t loc;
};

struct program {
    bool used, linked, del, validated;
    GLuint vs;
    uint32_t version;
    int nbind;
    struct binding bind[GLES2_BINDINGS];
    struct glsl_program cp;
    struct gles_arb_prog arb;
    char log[GLES2_LOG];
};

static struct shader sh[GLES2_MAX_SHADERS];
static struct program pr[GLES2_MAX_PROGRAMS];
static struct glsl_program shprog[GLES2_MAX_BINARIES];     /* the decoded shader binaries */
static uint32_t session;
static uint32_t bin[GLES_VP_HEADER + 2 * GLSL_MAX_INS];
#ifdef GLES_GLSL
static char srcpool[GLES2_SOURCE_POOL];
static uint32_t src_top;
static struct glsl_program scratch;
#endif

#ifdef GLES_GLSL
/* the compiler recurses once per expression and statement level and needs a stack of about 24
 * KiB; the host's run_on_stack hook provides one (a small thread stack may not suffice). Without the
 * hook it runs on the caller's stack. */
#define GLES2_COMPILE_STACK (24 * 1024)
static struct {
    const char *src;
    int len, nb, logsize;
    const struct glsl_binding *b;
    struct glsl_program *p;
    char *log;
    bool ok;
} job;

static void compile_job(void *arg)
{
    (void)arg;
    job.ok = glsl_compile(job.src, job.len, job.b, job.nb, job.p, job.log, job.logsize);
}

static bool compile(const char *src, int len, const struct glsl_binding *b, int nb, struct glsl_program *p,
                    char *log, int logsize)
{
    job.src = src;
    job.len = len;
    job.b = b;
    job.nb = nb;
    job.p = p;
    job.log = log;
    job.logsize = logsize;
    job.ok = false;
    if (gles_plat.run_on_stack) {
        if (gles_plat.run_on_stack(compile_job, NULL, GLES2_COMPILE_STACK) < 0) {
            gles_strlcpy(log, "ERROR: 0:0: no stack for the compiler\n", (size_t)logsize);
            return false;
        }
    } else {
        compile_job(NULL);
    }
    return job.ok;
}
#endif

/* ---- names ---- */
static struct shader *get_shader(GLuint n, bool report)
{
    if (n >= 1 && n <= GLES2_MAX_SHADERS && sh[n - 1].used)
        return &sh[n - 1];
    if (report)
        gles_error(n >= PROG_BASE && n < PROG_BASE + GLES2_MAX_PROGRAMS && pr[n - PROG_BASE].used ?
                   GL_INVALID_OPERATION : GL_INVALID_VALUE);
    return NULL;
}

static struct program *get_program(GLuint n, bool report)
{
    if (n >= PROG_BASE && n < PROG_BASE + GLES2_MAX_PROGRAMS && pr[n - PROG_BASE].used)
        return &pr[n - PROG_BASE];
    if (report)
        gles_error(n >= 1 && n <= GLES2_MAX_SHADERS && sh[n - 1].used ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
    return NULL;
}

static GLuint program_name(const struct program *p) { return (GLuint)(p - pr) + PROG_BASE; }

static int str_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void copy_out(const char *src, GLsizei bufsize, GLsizei *length, GLchar *dst)
{
    int n = str_len(src);
    if (bufsize <= 0) {
        if (length) *length = 0;
        return;
    }
    if (n > bufsize - 1) n = bufsize - 1;
    gles_memcpy(dst, src, (size_t)n);
    dst[n] = 0;
    if (length) *length = n;
}

/* ---- the program in use, for the draw ---- */
static struct gles_prog *current_program(void)
{
    struct program *p = get_program(C.glsl_prog, false);
    if (!p || !p->linked || !p->arb.valid)
        return NULL;
    for (int i = 0; i < p->cp.nconst; i++)
        gles_set_const(i, p->cp.konst[i][0], p->cp.konst[i][1], p->cp.konst[i][2], p->cp.konst[i][3]);
    C.user_inputs = p->cp.inputs;
    gles_memcpy(C.in_comps, p->cp.in_comps, sizeof(C.in_comps));
    return &p->arb.p;
}

static void hook(void)
{
    if (session != gles_session) {
        session = gles_session;
        gles_memset(sh, 0, sizeof(sh));
        gles_memset(pr, 0, sizeof(pr));
#ifdef GLES_GLSL
        src_top = 0;
#endif
    }
    C.glsl_current = current_program;
}

static void free_shader(struct shader *s)
{
    gles_memset(s, 0, sizeof(*s));
}

static void free_program(struct program *p)
{
    struct shader *s = get_shader(p->vs, false);
    if (s) {
        s->attached--;
        if (!s->attached && s->del)
            free_shader(s);
    }
    gles_memset(p, 0, sizeof(*p));
}

/* ---- shaders ---- */
GLuint glCreateShader(GLenum type)
{
    hook();
    if (type != GL_VERTEX_SHADER) {
        /* the MBX Lite has no fragment processor: vertex shaders only */
        gles_error(GL_INVALID_ENUM);
        return 0;
    }
    for (int i = 0; i < GLES2_MAX_SHADERS; i++)
        if (!sh[i].used) {
            gles_memset(&sh[i], 0, sizeof(sh[i]));
            sh[i].used = true;
            return (GLuint)i + 1;
        }
    gles_error(GL_OUT_OF_MEMORY);
    return 0;
}

#ifdef GLES_GLSL
/* the live sources moved to the bottom of the pool */
static void compact_sources(void)
{
    uint32_t top = 0;
    for (;;) {
        int next = -1;
        for (int i = 0; i < GLES2_MAX_SHADERS; i++)
            if (sh[i].used && sh[i].len && sh[i].off >= top && (next < 0 || sh[i].off < sh[next].off))
                next = i;
        if (next < 0)
            break;
        if (sh[next].off != top)
            gles_memmove(srcpool + top, srcpool + sh[next].off, sh[next].len);
        sh[next].off = top;
        top += sh[next].len;
    }
    src_top = top;
}
#endif

void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length)
{
    hook();
    struct shader *s = get_shader(shader, true);
    if (!s)
        return;
    if (count < 0) { gles_error(GL_INVALID_VALUE); return; }
#ifdef GLES_GLSL
    uint32_t total = 0;
    for (GLsizei i = 0; i < count; i++)
        total += (uint32_t)(length && length[i] >= 0 ? length[i] : str_len(string[i]));
    s->len = 0;
    if (src_top + total > GLES2_SOURCE_POOL)
        compact_sources();
    if (src_top + total > GLES2_SOURCE_POOL) {
        gles_error(GL_OUT_OF_MEMORY);
        return;
    }
    s->off = src_top;
    for (GLsizei i = 0; i < count; i++) {
        int n = length && length[i] >= 0 ? length[i] : str_len(string[i]);
        gles_memcpy(srcpool + src_top, string[i], (size_t)n);
        src_top += (uint32_t)n;
    }
    s->len = total;
#else
    (void)string;
    (void)length;                   /* no compiler: the text is not kept */
#endif
    s->bslot = 0;
    s->compiled = false;
}

void glCompileShader(GLuint shader)
{
    hook();
    struct shader *s = get_shader(shader, true);
    if (!s)
        return;
    s->bslot = 0;
#ifdef GLES_GLSL
    s->compiled = compile(srcpool + s->off, (int)s->len, NULL, 0, &scratch, s->log, sizeof(s->log));
#else
    s->compiled = false;
    copy_out("shader compiler not built in (GLES_GLSL)\n", sizeof(s->log), NULL, s->log);
    gles_error(GL_INVALID_OPERATION);
#endif
}

/* the first slot of shprog no shader holds */
static int free_slot(void)
{
    for (int k = 1; k <= GLES2_MAX_BINARIES; k++) {
        int i;
        for (i = 0; i < GLES2_MAX_SHADERS; i++)
            if (sh[i].used && sh[i].bslot == k)
                break;
        if (i == GLES2_MAX_SHADERS)
            return k;
    }
    return 0;
}

void glShaderBinary(GLsizei n, const GLuint *shaders, GLenum binaryformat, const GLvoid *binary, GLsizei length)
{
    hook();
    if (binaryformat != GL_SHADER_BINARY_VGP_N5G) { gles_error(GL_INVALID_ENUM); return; }
    if (n < 0 || length < 0) { gles_error(GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++)
        if (!get_shader(shaders[i], true))
            return;
    /* the shaders lose what they held; a binary that is refused leaves them uncompiled */
    for (GLsizei i = 0; i < n; i++) {
        struct shader *s = get_shader(shaders[i], false);
        s->bslot = 0;
        s->compiled = false;
        s->len = 0;
        s->log[0] = 0;
    }
    if (!n)
        return;
    int first = free_slot();
    if (!first) { gles_error(GL_OUT_OF_MEMORY); return; }
    struct shader *s0 = get_shader(shaders[0], false);
    if (!glsl_shbin_decode((const uint8_t *)binary, length, &shprog[first - 1])) {
        copy_out("ERROR: not a valid GL_SHADER_BINARY_VGP_N5G binary\n", sizeof(s0->log), NULL, s0->log);
        gles_error(GL_INVALID_VALUE);
        return;
    }
    s0->bslot = (uint8_t)first;
    s0->compiled = true;
    for (GLsizei i = 1; i < n; i++) {
        struct shader *s = get_shader(shaders[i], false);
        if (s->bslot)
            continue;               /* the same name twice */
        int k = free_slot();
        if (!k) { gles_error(GL_OUT_OF_MEMORY); return; }
        gles_memcpy(&shprog[k - 1], &shprog[first - 1], sizeof(shprog[0]));
        s->bslot = (uint8_t)k;
        s->compiled = true;
    }
}

void glGetShaderiv(GLuint shader, GLenum pname, GLint *params)
{
    hook();
    struct shader *s = get_shader(shader, true);
    if (!s)
        return;
    switch (pname) {
    case GL_SHADER_TYPE: *params = GL_VERTEX_SHADER; break;
    case GL_DELETE_STATUS: *params = s->del; break;
    case GL_COMPILE_STATUS: *params = s->compiled; break;
    case GL_INFO_LOG_LENGTH: *params = s->log[0] ? str_len(s->log) + 1 : 0; break;
    case GL_SHADER_SOURCE_LENGTH: *params = s->len ? (GLint)s->len + 1 : 0; break;
    default: gles_error(GL_INVALID_ENUM);
    }
}

void glGetShaderInfoLog(GLuint shader, GLsizei bufsize, GLsizei *length, GLchar *infolog)
{
    hook();
    struct shader *s = get_shader(shader, true);
    if (s)
        copy_out(s->log, bufsize, length, infolog);
}

void glGetShaderSource(GLuint shader, GLsizei bufsize, GLsizei *length, GLchar *source)
{
    hook();
    struct shader *s = get_shader(shader, true);
    if (!s || bufsize <= 0)
        return;
    int n = (int)s->len < bufsize - 1 ? (int)s->len : bufsize - 1;
#ifdef GLES_GLSL
    gles_memcpy(source, srcpool + s->off, (size_t)n);
#endif
    source[n] = 0;
    if (length) *length = n;
}

void glGetShaderPrecisionFormat(GLenum shadertype, GLenum precisiontype, GLint *range, GLint *precision)
{
    hook();
    if (shadertype != GL_VERTEX_SHADER) { gles_error(GL_INVALID_ENUM); return; }
    if (precisiontype >= GL_LOW_FLOAT && precisiontype <= GL_HIGH_FLOAT) {
        /* IEEE single precision everywhere (book ch. 5.8) */
        range[0] = 127; range[1] = 127; *precision = 23;
    } else if (precisiontype >= GL_LOW_INT && precisiontype <= GL_HIGH_INT) {
        range[0] = 24; range[1] = 24; *precision = 0;
    } else {
        gles_error(GL_INVALID_ENUM);
    }
}

void glDeleteShader(GLuint shader)
{
    hook();
    if (!shader)
        return;
    struct shader *s = get_shader(shader, true);
    if (!s)
        return;
    if (s->attached) s->del = true;
    else free_shader(s);
}

GLboolean glIsShader(GLuint shader)
{
    hook();
    return get_shader(shader, false) != NULL;
}

void glReleaseShaderCompiler(void) {}

/* ---- programs ---- */
GLuint glCreateProgram(void)
{
    hook();
    for (int i = 0; i < GLES2_MAX_PROGRAMS; i++)
        if (!pr[i].used) {
            gles_memset(&pr[i], 0, sizeof(pr[i]));
            pr[i].used = true;
            return (GLuint)i + PROG_BASE;
        }
    gles_error(GL_OUT_OF_MEMORY);
    return 0;
}

void glAttachShader(GLuint program, GLuint shader)
{
    hook();
    struct program *p = get_program(program, true);
    struct shader *s = p ? get_shader(shader, true) : NULL;
    if (!p || !s)
        return;
    if (p->vs) { gles_error(GL_INVALID_OPERATION); return; }   /* one vertex shader */
    p->vs = shader;
    s->attached++;
}

void glDetachShader(GLuint program, GLuint shader)
{
    hook();
    struct program *p = get_program(program, true);
    struct shader *s = p ? get_shader(shader, true) : NULL;
    if (!p || !s)
        return;
    if (p->vs != shader) { gles_error(GL_INVALID_OPERATION); return; }
    p->vs = 0;
    s->attached--;
    if (!s->attached && s->del)
        free_shader(s);
}

void glGetAttachedShaders(GLuint program, GLsizei maxcount, GLsizei *count, GLuint *shaders)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return;
    GLsizei n = 0;
    if (p->vs && maxcount > 0)
        shaders[n++] = p->vs;
    if (count) *count = n;
}

void glLinkProgram(GLuint program)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return;
    p->linked = false;
    p->validated = false;
    p->log[0] = 0;
    struct shader *s = get_shader(p->vs, false);
    if (!s) {
        copy_out("ERROR: no vertex shader attached\n", sizeof(p->log), NULL, p->log);
        return;
    }
    if (s->bslot) {
        gles_memcpy(&p->cp, &shprog[s->bslot - 1], sizeof(p->cp));
        for (int i = 0; i < p->nbind; i++)
            for (int a = 0; a < p->cp.nattr; a++)
                if (p->cp.attr[a].loc >= 0 && p->cp.attr[a].loc != p->bind[i].loc &&
                    !gles_strcmp(p->cp.attr[a].name, p->bind[i].name)) {
                    copy_out("ERROR: glBindAttribLocation differs from the attribute locations of the shader binary\n",
                             sizeof(p->log), NULL, p->log);
                    return;
                }
    } else {
#ifdef GLES_GLSL
        struct glsl_binding b[GLES2_BINDINGS];
        for (int i = 0; i < p->nbind; i++) {
            b[i].name = p->bind[i].name;
            b[i].loc = p->bind[i].loc;
        }
        if (!compile(srcpool + s->off, (int)s->len, b, p->nbind, &p->cp, p->log, sizeof(p->log)))
            return;
#else
        copy_out("ERROR: the shader has no binary (glShaderBinary); shader compiler not built in (GLES_GLSL)\n",
                 sizeof(p->log), NULL, p->log);
        return;
#endif
    }
    int words = glsl_binary(&p->cp, bin);
    p->version++;
    uint32_t id = 0x80000000u | (uint32_t)(p - pr) << 16 | (p->version & 0xffffu);
    GLenum err = gles_vp_load(&p->arb, bin, 4 * words, id);
    if (err) {
        copy_out(err == GL_OUT_OF_MEMORY ? "ERROR: the program does not fit the slots beside the base set\n" :
                 "ERROR: the program does not fit the vertex processor\n", sizeof(p->log), NULL, p->log);
        if (err == GL_OUT_OF_MEMORY)
            gles_error(err);
        return;
    }
    p->linked = true;
    C.dirty |= D_STAGES;
}

void glValidateProgram(GLuint program)
{
    hook();
    struct program *p = get_program(program, true);
    if (p)
        p->validated = p->linked;
}

void glUseProgram(GLuint program)
{
    hook();
    struct program *old = get_program(C.glsl_prog, false);
    if (program) {
        struct program *p = get_program(program, true);
        if (!p)
            return;
        if (!p->linked) { gles_error(GL_INVALID_OPERATION); return; }
    }
    C.glsl_prog = program;
    C.dirty |= D_STAGES;
    if (old && old->del && program_name(old) != program)
        free_program(old);
}

static int active_attribs(const struct program *p, int *maxlen)
{
    int n = 0;
    for (int i = 0; i < p->cp.nattr; i++)
        if (p->cp.attr[i].loc >= 0) {
            n++;
            int l = str_len(p->cp.attr[i].name) + 1;
            if (maxlen && l > *maxlen) *maxlen = l;
        }
    return n;
}

static int active_uniforms(const struct program *p, int *maxlen)
{
    int n = 0;
    for (int i = 0; i < p->cp.nuni; i++)
        if (p->cp.uni[i].base >= 0) {
            n++;
            int l = str_len(p->cp.uni[i].name) + 1 + (p->cp.uni[i].count ? 3 : 0);
            if (maxlen && l > *maxlen) *maxlen = l;
        }
    return n;
}

void glGetProgramiv(GLuint program, GLenum pname, GLint *params)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return;
    int m = 0;
    switch (pname) {
    case GL_DELETE_STATUS: *params = p->del; break;
    case GL_LINK_STATUS: *params = p->linked; break;
    case GL_VALIDATE_STATUS: *params = p->validated; break;
    case GL_INFO_LOG_LENGTH: *params = p->log[0] ? str_len(p->log) + 1 : 0; break;
    case GL_ATTACHED_SHADERS: *params = p->vs ? 1 : 0; break;
    case GL_ACTIVE_ATTRIBUTES: *params = p->linked ? active_attribs(p, NULL) : 0; break;
    case GL_ACTIVE_ATTRIBUTE_MAX_LENGTH: if (p->linked) active_attribs(p, &m); *params = m; break;
    case GL_ACTIVE_UNIFORMS: *params = p->linked ? active_uniforms(p, NULL) : 0; break;
    case GL_ACTIVE_UNIFORM_MAX_LENGTH: if (p->linked) active_uniforms(p, &m); *params = m; break;
    case GL_PROGRAM_INSTRUCTIONS_ARB: *params = p->linked ? p->cp.ninstr : 0; break;
    case GL_PROGRAM_PARAMETERS_ARB: *params = p->linked ? p->cp.nconst : 0; break;
    default: gles_error(GL_INVALID_ENUM);
    }
}

void glGetProgramInfoLog(GLuint program, GLsizei bufsize, GLsizei *length, GLchar *infolog)
{
    hook();
    struct program *p = get_program(program, true);
    if (p)
        copy_out(p->log, bufsize, length, infolog);
}

void glDeleteProgram(GLuint program)
{
    hook();
    if (!program)
        return;
    struct program *p = get_program(program, true);
    if (!p)
        return;
    if (C.glsl_prog == program) p->del = true;
    else free_program(p);
}

GLboolean glIsProgram(GLuint program)
{
    hook();
    return get_program(program, false) != NULL;
}

/* ---- attributes ---- */
void glBindAttribLocation(GLuint program, GLuint index, const GLchar *name)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return;
    if (index >= GLSL_MAX_ATTRIBS) { gles_error(GL_INVALID_VALUE); return; }
    if (name[0] == 'g' && name[1] == 'l' && name[2] == '_') { gles_error(GL_INVALID_OPERATION); return; }
    int k;
    for (k = 0; k < p->nbind; k++)
        if (!gles_strcmp(p->bind[k].name, name))
            break;
    if (k == p->nbind) {
        if (p->nbind >= GLES2_BINDINGS) { gles_error(GL_OUT_OF_MEMORY); return; }
        p->nbind++;
    }
    gles_strlcpy(p->bind[k].name, name, sizeof(p->bind[k].name));
    p->bind[k].loc = (int8_t)index;
}

GLint glGetAttribLocation(GLuint program, const GLchar *name)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return -1;
    if (!p->linked) { gles_error(GL_INVALID_OPERATION); return -1; }
    for (int i = 0; i < p->cp.nattr; i++)
        if (!gles_strcmp(p->cp.attr[i].name, name))
            return p->cp.attr[i].loc;
    return -1;
}

static GLenum gl_type(int t)
{
    static const GLenum fv[] = { 0, GL_FLOAT, GL_FLOAT_VEC2, GL_FLOAT_VEC3, GL_FLOAT_VEC4 };
    static const GLenum iv[] = { 0, GL_INT, GL_INT_VEC2, GL_INT_VEC3, GL_INT_VEC4 };
    static const GLenum bv[] = { 0, GL_BOOL, GL_BOOL_VEC2, GL_BOOL_VEC3, GL_BOOL_VEC4 };
    static const GLenum mv[] = { 0, 0, GL_FLOAT_MAT2, GL_FLOAT_MAT3, GL_FLOAT_MAT4 };
    int n = t & 7;
    switch (t >> 3) {
    case GLSL_K_FLOAT: return fv[n];
    case GLSL_K_INT: return iv[n];
    case GLSL_K_BOOL: return bv[n];
    case GLSL_K_MAT: return mv[n];
    }
    return 0;
}

void glGetActiveAttrib(GLuint program, GLuint index, GLsizei bufsize, GLsizei *length, GLint *size,
                       GLenum *type, GLchar *name)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return;
    GLuint k = 0;
    for (int i = 0; p->linked && i < p->cp.nattr; i++) {
        if (p->cp.attr[i].loc < 0)
            continue;
        if (k++ != index)
            continue;
        copy_out(p->cp.attr[i].name, bufsize, length, name);
        *size = 1;
        *type = gl_type(p->cp.attr[i].type);
        return;
    }
    gles_error(GL_INVALID_VALUE);
}

void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
                           const GLvoid *ptr)
{
    glVertexAttribPointerARB(index, size, type, normalized, stride, ptr);
}
void glEnableVertexAttribArray(GLuint index) { glEnableVertexAttribArrayARB(index); }
void glDisableVertexAttribArray(GLuint index) { glDisableVertexAttribArrayARB(index); }
void glVertexAttrib1f(GLuint i, GLfloat x) { glVertexAttrib4fARB(i, x, 0, 0, 1); }
void glVertexAttrib2f(GLuint i, GLfloat x, GLfloat y) { glVertexAttrib4fARB(i, x, y, 0, 1); }
void glVertexAttrib3f(GLuint i, GLfloat x, GLfloat y, GLfloat z) { glVertexAttrib4fARB(i, x, y, z, 1); }
void glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { glVertexAttrib4fARB(i, x, y, z, w); }
void glVertexAttrib1fv(GLuint i, const GLfloat *v) { glVertexAttrib4fARB(i, v[0], 0, 0, 1); }
void glVertexAttrib2fv(GLuint i, const GLfloat *v) { glVertexAttrib4fARB(i, v[0], v[1], 0, 1); }
void glVertexAttrib3fv(GLuint i, const GLfloat *v) { glVertexAttrib4fARB(i, v[0], v[1], v[2], 1); }
void glVertexAttrib4fv(GLuint i, const GLfloat *v) { glVertexAttrib4fARB(i, v[0], v[1], v[2], v[3]); }

static bool attrib_value(GLuint index, GLenum pname, GLfloat *f)
{
    if (index >= 8) { gles_error(GL_INVALID_VALUE); return false; }
    const struct gles_array *a = &C.gen[index];
    switch (pname) {
    case GL_CURRENT_VERTEX_ATTRIB: gles_memcpy(f, C.attrib[index], 4 * sizeof(GLfloat)); return true;
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED: f[0] = a->enabled; return true;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE: f[0] = (GLfloat)(a->size ? a->size : 4); return true;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE: f[0] = (GLfloat)a->stride; return true;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE: f[0] = (GLfloat)(a->type ? a->type : GL_FLOAT); return true;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: f[0] = a->normalized; return true;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: f[0] = (GLfloat)a->buffer; return true;
    }
    gles_error(GL_INVALID_ENUM);
    return false;
}

void glGetVertexAttribfv(GLuint index, GLenum pname, GLfloat *params)
{
    GLfloat f[4];
    if (attrib_value(index, pname, f))
        gles_memcpy(params, f, (pname == GL_CURRENT_VERTEX_ATTRIB ? 4 : 1) * sizeof(GLfloat));
}

void glGetVertexAttribiv(GLuint index, GLenum pname, GLint *params)
{
    GLfloat f[4];
    if (!attrib_value(index, pname, f))
        return;
    for (int k = 0; k < (pname == GL_CURRENT_VERTEX_ATTRIB ? 4 : 1); k++)
        params[k] = (GLint)f[k];
}

/* ---- uniforms ---- */
GLint glGetUniformLocation(GLuint program, const GLchar *name)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return -1;
    if (!p->linked) { gles_error(GL_INVALID_OPERATION); return -1; }
    /* "name" or "name[k]" */
    int n = 0, elem = 0;
    bool idx = false;
    while (name[n] && name[n] != '[') n++;
    if (name[n] == '[') {
        int k = n + 1;
        if (name[k] < '0' || name[k] > '9')
            return -1;
        while (name[k] >= '0' && name[k] <= '9') elem = elem * 10 + (name[k++] - '0');
        if (name[k] != ']' || name[k + 1])
            return -1;
        idx = true;
    }
    for (int u = 0; u < p->cp.nuni; u++) {
        const struct glsl_uniform *g = &p->cp.uni[u];
        if (str_len(g->name) != n || gles_memcmp(g->name, name, (size_t)n))
            continue;
        if (g->base < 0 || (idx && (!g->count || elem >= g->count)))
            return -1;
        return u << 8 | elem;
    }
    return -1;
}

void glGetActiveUniform(GLuint program, GLuint index, GLsizei bufsize, GLsizei *length, GLint *size,
                        GLenum *type, GLchar *name)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return;
    GLuint k = 0;
    for (int i = 0; p->linked && i < p->cp.nuni; i++) {
        const struct glsl_uniform *g = &p->cp.uni[i];
        if (g->base < 0)
            continue;
        if (k++ != index)
            continue;
        char tmp[GLSL_NAME + 4];
        gles_strlcpy(tmp, g->name, sizeof(tmp));
        if (g->count)
            gles_strlcpy(tmp + str_len(tmp), "[0]", sizeof(tmp) - (size_t)str_len(tmp));
        copy_out(tmp, bufsize, length, name);
        *size = g->count ? g->count : 1;
        *type = gl_type(g->type);
        return;
    }
    gles_error(GL_INVALID_VALUE);
}

/* the registers a location names; kind: 0 float, 1 int, 2 matrix; n: components or columns */
static struct program *uniform_target(GLint loc, int kind, int n, GLsizei count, int *base, int *left,
                                      const struct glsl_uniform **out)
{
    hook();
    if (count < 0) { gles_error(GL_INVALID_VALUE); return NULL; }
    struct program *p = get_program(C.glsl_prog, false);
    if (!p || !p->linked) { gles_error(GL_INVALID_OPERATION); return NULL; }
    if (loc == -1)
        return NULL;                            /* ignored, as GL defines */
    int u = loc >> 8, elem = loc & 0xff;
    if (loc < 0 || u >= p->cp.nuni) { gles_error(GL_INVALID_OPERATION); return NULL; }
    const struct glsl_uniform *g = &p->cp.uni[u];
    int t = g->type, k = t >> 3, tn = t & 7;
    bool ok = kind == 2 ? (k == GLSL_K_MAT && tn == n) :
              kind == 1 ? ((k == GLSL_K_INT || k == GLSL_K_BOOL) && tn == n) :
                          ((k == GLSL_K_FLOAT || k == GLSL_K_BOOL) && tn == n);
    if (!ok || g->base < 0 || (elem && elem >= g->count) || (count > 1 && !g->count)) {
        gles_error(GL_INVALID_OPERATION);
        return NULL;
    }
    *base = g->base + elem * g->regs;
    *left = g->count ? g->count - elem : 1;
    *out = g;
    return p;
}

static void uniform_f(GLint loc, int n, GLsizei count, const GLfloat *v)
{
    int base, left;
    const struct glsl_uniform *g;
    struct program *p = uniform_target(loc, 0, n, count, &base, &left, &g);
    if (!p)
        return;
    bool isbool = (g->type >> 3) == GLSL_K_BOOL;
    for (int e = 0; e < count && e < left; e++)
        for (int i = 0; i < n; i++) {
            GLfloat x = v[e * n + i];
            p->cp.konst[base + e][i] = isbool ? (x != 0.0f ? 1.0f : 0.0f) : x;
        }
}

static void uniform_i(GLint loc, int n, GLsizei count, const GLint *v)
{
    int base, left;
    const struct glsl_uniform *g;
    struct program *p = uniform_target(loc, 1, n, count, &base, &left, &g);
    if (!p)
        return;
    bool isbool = (g->type >> 3) == GLSL_K_BOOL;
    for (int e = 0; e < count && e < left; e++)
        for (int i = 0; i < n; i++)
            p->cp.konst[base + e][i] = isbool ? (v[e * n + i] != 0 ? 1.0f : 0.0f) : (GLfloat)v[e * n + i];
}

static void uniform_m(GLint loc, int n, GLsizei count, GLboolean transpose, const GLfloat *v)
{
    if (transpose) { gles_error(GL_INVALID_VALUE); return; }    /* ES 2.0: GL_FALSE only */
    int base, left;
    const struct glsl_uniform *g;
    struct program *p = uniform_target(loc, 2, n, count, &base, &left, &g);
    if (!p)
        return;
    for (int e = 0; e < count && e < left; e++)
        for (int c = 0; c < n; c++)
            for (int r = 0; r < n; r++)
                p->cp.konst[base + e * n + c][r] = v[e * n * n + c * n + r];
}

void glUniform1f(GLint l, GLfloat x) { uniform_f(l, 1, 1, &x); }
void glUniform2f(GLint l, GLfloat x, GLfloat y) { GLfloat v[2] = { x, y }; uniform_f(l, 2, 1, v); }
void glUniform3f(GLint l, GLfloat x, GLfloat y, GLfloat z) { GLfloat v[3] = { x, y, z }; uniform_f(l, 3, 1, v); }
void glUniform4f(GLint l, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { GLfloat v[4] = { x, y, z, w }; uniform_f(l, 4, 1, v); }
void glUniform1i(GLint l, GLint x) { uniform_i(l, 1, 1, &x); }
void glUniform2i(GLint l, GLint x, GLint y) { GLint v[2] = { x, y }; uniform_i(l, 2, 1, v); }
void glUniform3i(GLint l, GLint x, GLint y, GLint z) { GLint v[3] = { x, y, z }; uniform_i(l, 3, 1, v); }
void glUniform4i(GLint l, GLint x, GLint y, GLint z, GLint w) { GLint v[4] = { x, y, z, w }; uniform_i(l, 4, 1, v); }
void glUniform1fv(GLint l, GLsizei c, const GLfloat *v) { uniform_f(l, 1, c, v); }
void glUniform2fv(GLint l, GLsizei c, const GLfloat *v) { uniform_f(l, 2, c, v); }
void glUniform3fv(GLint l, GLsizei c, const GLfloat *v) { uniform_f(l, 3, c, v); }
void glUniform4fv(GLint l, GLsizei c, const GLfloat *v) { uniform_f(l, 4, c, v); }
void glUniform1iv(GLint l, GLsizei c, const GLint *v) { uniform_i(l, 1, c, v); }
void glUniform2iv(GLint l, GLsizei c, const GLint *v) { uniform_i(l, 2, c, v); }
void glUniform3iv(GLint l, GLsizei c, const GLint *v) { uniform_i(l, 3, c, v); }
void glUniform4iv(GLint l, GLsizei c, const GLint *v) { uniform_i(l, 4, c, v); }
void glUniformMatrix2fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uniform_m(l, 2, c, t, v); }
void glUniformMatrix3fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uniform_m(l, 3, c, t, v); }
void glUniformMatrix4fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uniform_m(l, 4, c, t, v); }

static const struct glsl_uniform *uniform_read(GLuint program, GLint loc, struct program **pp, int *base)
{
    hook();
    struct program *p = get_program(program, true);
    if (!p)
        return NULL;
    int u = loc >> 8, elem = loc & 0xff;
    if (!p->linked || loc < 0 || u >= p->cp.nuni || p->cp.uni[u].base < 0) {
        gles_error(GL_INVALID_OPERATION);
        return NULL;
    }
    *pp = p;
    *base = p->cp.uni[u].base + elem * p->cp.uni[u].regs;
    return &p->cp.uni[u];
}

void glGetUniformfv(GLuint program, GLint location, GLfloat *params)
{
    struct program *p;
    int base;
    const struct glsl_uniform *g = uniform_read(program, location, &p, &base);
    if (!g)
        return;
    int n = g->type & 7, cols = (g->type >> 3) == GLSL_K_MAT ? n : 1;
    for (int c = 0; c < cols; c++)
        for (int r = 0; r < n; r++)
            params[c * n + r] = p->cp.konst[base + c][r];
}

void glGetUniformiv(GLuint program, GLint location, GLint *params)
{
    struct program *p;
    int base;
    const struct glsl_uniform *g = uniform_read(program, location, &p, &base);
    if (!g)
        return;
    int n = g->type & 7, cols = (g->type >> 3) == GLSL_K_MAT ? n : 1;
    for (int c = 0; c < cols; c++)
        for (int r = 0; r < n; r++)
            params[c * n + r] = (GLint)p->cp.konst[base + c][r];
}
