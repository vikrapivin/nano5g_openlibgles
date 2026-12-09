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
/* GLSL ES 1.00 vertex shaders (a subset) -> one VGP Lite program.
 *
 * Passes: preprocessor + lexer -> parser (AST) -> code generation by abstract evaluation ->
 * copy propagation, output retargeting, dead-code removal -> resource binding (uniform and
 * literal constants, attribute locations) -> register allocation -> address-register
 * scheduling and encoding.
 *
 * Code generation evaluates the AST: every variable holds a value, either a compile-time
 * constant or run-time operands (one per matrix column: a virtual register, an input, a
 * uniform register, a literal register or the zero register r14, with a swizzle and a negate
 * flag). Functions are inlined, loops are unrolled (their conditions must fold), and an if or
 * ?: on a run-time value evaluates both sides and merges every variable they changed with a
 * select (t * c + e * (1 - c)). A return or continue under a run-time condition runs the rest
 * of the function or loop body inside the other branch, so the paths are merged at the end.
 *
 * The VGP rules kept (book ch. 5, 6): one constant register per instruction (other constants
 * go through a temporary), scalar operations read lane w of the swizzled source, a relative
 * constant read comes 3 or more instructions after its arl (op00 no-ops are inserted when
 * nothing else fits), r14 reads zero, r14/r15 are never written, temporaries r0..r13, at most
 * 128 instructions (slots 128..255) and constants c0..c126. */
#ifdef GLSL_HOST
#include <stdio.h>
#include <stdlib.h>
#endif
#include "gles_glsl.h"
#include "gles_util.h"

/* the large helpers stay out of the recursive expression walk (small frames per level) */
#define NOINL __attribute__((noinline))

/* ---- limits ---- */
#define MAXNODE   1792
#define MAXINS    512
#define MAXVREG   512
#define MAXVAL    192
#define MAXSLOT   192
#define MAXJ      192
#define MAXTL     192
#define MAXSYM    160
#define MAXFUNC   32
#define MAXPARAM  8
#define MAXMACRO  32
#define MAXLIT    127
#define MAXLEVEL  48
#define MAXVER    128
#define MAXNAMES  320
#define NAMEBUF   3072
#define MAXITER   256
#define MAXDEPTH  40
#define MAXINLINE 8
#define NREG      14            /* r0..r13; r14 reads zero, r14/r15 writes are ignored */

/* ---- types ---- */
#define K_F GLSL_K_FLOAT
#define K_I GLSL_K_INT
#define K_B GLSL_K_BOOL
#define K_M GLSL_K_MAT
#define K_S 5                   /* samplers: declared only to report them */
#define TY(k, n) ((uint8_t)((k) << 3 | (n)))
#define TK(t) ((t) >> 3)
#define TN(t) ((t) & 7)
#define T_VOID 0
#define T_FLOAT TY(K_F, 1)
#define T_INT TY(K_I, 1)
#define T_BOOL TY(K_B, 1)
#define T_VEC4 TY(K_F, 4)
#define T_SAMPLER TY(K_S, 1)

/* ---- VGP opcodes (book ch. 5.5) ---- */
enum { OP_NOP = 0x00, OP_MOV = 0x01, OP_ADD, OP_MAD, OP_MUL, OP_RCP, OP_RSQ, OP_DP3, OP_DP4, OP_MIN,
       OP_MAX, OP_SLT, OP_SGE, OP_FRC = 0x11, OP_ARL = 0x12, OP_EX2 = 0x13, OP_LG2 = 0x14 };
enum { CL_LW, CL_SC, CL_D3, CL_D4 };    /* lane-wise, scalar (lane w), dp3, dp4 */

/* ---- operands, values, instructions ---- */
enum { O_ZERO, O_VREG, O_IN, O_LIT, O_UREF, O_UREL, O_C, O_CR };
enum { DK_DEAD, DK_VREG, DK_OUT };

struct opnd {
    uint8_t kind, neg;
    uint8_t sw[4];              /* per result component: the source component (lane for non-vregs) */
    uint16_t idx;               /* vreg, attribute, literal register, uniform << 8 | register offset */
    uint16_t ver;               /* O_UREL: address-register version */
};

struct val {
    uint8_t ty, isk;
    union {
        float k[16];            /* constant: components, column-major */
        struct opnd c[4];       /* run-time: one operand per column */
    } u;
};

struct ins {
    uint8_t op, dk, dmask, ns;
    uint16_t d, line;
    struct opnd s[3];
};

struct vreg {
    uint8_t n, reg, ndef, st;         /* st: 0 not allocated, 1 live, 2 released */
    uint8_t lane[4];
    int16_t first, last;
    int16_t defi;                       /* the instruction that writes it, -1 none, -2 several */
};

enum { N_FLT, N_INT, N_BOOL, N_ID, N_BIN, N_UN, N_ASG, N_PRE, N_POST, N_CALL, N_CTOR, N_IDX, N_FLD,
       N_COND, N_COMMA, N_BLOCK, N_DECL, N_VAR, N_EXPR, N_IF, N_FOR, N_WHILE, N_RET, N_BRK, N_CONT, N_NOP };

struct node {
    uint8_t kind, op, ty, q;
    uint16_t line;
    int16_t a, b, c, d, next;
    union { float f; int32_t i; } v;
};

/* symbol classes */
enum { C_VAR, C_UNIF, C_ATTR, C_OUT, C_NOSUP };

struct sym {
    uint16_t name;
    uint8_t cls, ty, ro, pad;
    uint16_t alen, ref;
};

struct func {
    uint16_t name, line;
    uint8_t ret, np, active, pad;
    uint8_t pq[MAXPARAM], pty[MAXPARAM];
    uint16_t pname[MAXPARAM];
    int16_t body;
};

struct jent { int16_t slot; struct val v; };
struct macro { uint16_t name, len; const char *body; uint8_t active; };
struct tok { int t; int line; union { float f; int32_t i; } v; };
struct lsrc { const char *p, *e; int mac; };
struct uinfo { uint16_t name; uint8_t ty, regs; uint16_t count; int16_t base; uint8_t used; };
struct ainfo { uint16_t name; uint8_t ty; int8_t loc; uint8_t used; };
struct arlent { struct opnd key; uint8_t regs; struct opnd src; };

/* parameter qualifiers */
enum { PQ_IN, PQ_OUT, PQ_INOUT, PQ_CONST };
/* statement results */
enum { S_NORM, S_RET, S_CONT, S_BRK };

/* tokens: characters below 256, these above */
enum {
    T_EOF = 0, T_IDENT = 256, T_FLOATC, T_INTC, T_BOOLC, T_TYPE,
    T_ATTRIBUTE, T_UNIFORM, T_VARYING, T_CONST, T_IN, T_OUT, T_INOUT,
    T_IF, T_ELSE, T_FOR, T_WHILE, T_DO, T_RETURN, T_BREAK, T_CONTINUE, T_DISCARD,
    T_STRUCT, T_PRECISION, T_PREC, T_INVARIANT, T_RESERVED,
    T_INC, T_DEC, T_LE, T_GE, T_EQ, T_NE, T_AND, T_OR, T_XOR, T_ADDA, T_SUBA, T_MULA, T_DIVA,
    T_OPERR
};

struct enc {
    uint32_t w0, w1;
    int8_t wbank, wreg;         /* register written: bank 0 output, 1 temporary; -1 none */
    uint8_t wlanes;
    uint8_t is_arl;
    int16_t aver;               /* address-register version read, -1 none */
    uint16_t line;
    uint64_t reads;             /* temporaries read: bit 4 * reg + lane */
};
/* ---- the whole state, cleared per compile ---- */
static struct {
    /* lexer */
    struct lsrc src[8];
    int nsrc, line, bol, skipping, ncond;
    uint8_t cond_take[16], cond_done[16], cond_outer[16];
    struct macro mac[MAXMACRO];
    int nmac;
    struct tok tk[3];
    /* names */
    char nbuf[NAMEBUF];
    uint16_t noff[MAXNAMES];
    int nnames, nbufused;
    /* AST; the encoder's lists take its place once code generation is over */
    union {
        struct node n[MAXNODE];
        struct { struct enc E[GLSL_MAX_INS + 8], P[MAXINS]; } e;
    } u;
    int nn, glob_first, glob_last, depth;
    int nE, nP;
    struct func fn[MAXFUNC];
    int nfn;
    /* code generation */
    struct sym sym[MAXSYM];
    int nsym;
    struct sym stash[MAXSYM];
    int nstash;
    struct val slot[MAXSLOT];
    uint8_t written[MAXSLOT];
    int nslot;
    struct val vals[MAXVAL];
    int nval;
    struct jent j[MAXJ];
    int nj;
    struct jent tl[MAXTL];
    int ntl;
    int lv_next[MAXLEVEL], lv_sym[MAXLEVEL], lv_par[MAXLEVEL];
    int nlv, pend_par, func_lv, loop_lv, loops_in_func, inline_depth, retslot, ret_ty, branch_depth;
    struct ins ins[MAXINS];
    int nins;
    struct vreg vr[MAXVREG];
    int nvr;
    float litv[MAXLIT][4];
    uint8_t litm[MAXLIT];
    int nlit;
    struct uinfo uni[GLSL_MAX_UNIFORMS];
    int nuni;
    struct ainfo attr[GLSL_MAX_ATTRIBS];
    int nattr;
    struct arlent arl[MAXVER];
    int narl;
    struct { uint16_t ref; uint8_t used; float v[4]; } ulit[32];    /* literals in uniform registers */
    int nulit;
    int pos_slot, col_slot, tex_slot, fog_slot;
    int cur_line;
    /* output */
    char *log;
    int logsize, loglen;
    void *fail[5];              /* __builtin_setjmp buffer */
} S;

/* ---- stack depth (host builds measure it) ---- */
#ifdef GLSL_HOST
static char *stack_top;
size_t glsl_stack_max;
#define STACK_PROBE() do { char probe_; size_t d_ = (size_t)(stack_top - &probe_); \
                           if (d_ > glsl_stack_max) glsl_stack_max = d_; } while (0)
#else
#define STACK_PROBE() ((void)0)
#endif

/* ---- errors ---- */
/* the message texts have at most one %s or %d: formatted here, so no libc */
static int put_str(char *d, int size, int n, const char *s)
{
    for (; *s; s++, n++)
        if (n + 1 < size)
            d[n] = *s;
    return n;
}

static int put_int(char *d, int size, int n, int v)
{
    char t[12];
    int k = 0;
    unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    do { t[k++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0)
        n = put_str(d, size, n, "-");
    while (k)
        if (n++ + 1 < size)
            d[n - 1] = t[--k];
        else
            k--;
    return n;
}

/* fmt with the first %s (a) or %d (i) replaced; returns the length that would be written */
static int fmt1(char *d, int size, const char *fmt, const char *a, int i)
{
    int n = 0;
    for (; *fmt; fmt++) {
        if (fmt[0] == '%' && fmt[1] == 's') { n = put_str(d, size, n, a ? a : ""); fmt++; }
        else if (fmt[0] == '%' && fmt[1] == 'd') { n = put_int(d, size, n, i); fmt++; }
        else { if (n + 1 < size) d[n] = *fmt; n++; }
    }
    if (size > 0)
        d[n < size ? n : size - 1] = 0;
    return n;
}

static void fail_msg(int line, const char *msg)
{
    if (S.log && S.loglen < S.logsize - 1) {
        char num[12];
        int n = fmt1(num, sizeof(num), "%d", 0, line);
        (void)n;
        int len = S.loglen;
        len = put_str(S.log, S.logsize, len, "ERROR: 0:");
        len = put_str(S.log, S.logsize, len, num);
        len = put_str(S.log, S.logsize, len, ": ");
        len = put_str(S.log, S.logsize, len, msg);
        len = put_str(S.log, S.logsize, len, "\n");
        S.loglen = len > S.logsize - 1 ? S.logsize - 1 : len;
        S.log[S.loglen] = 0;
    }
    __builtin_longjmp(S.fail, 1);
}

static void fail_s(int line, const char *fmt, const char *a)
{
    char m[128];
    fmt1(m, sizeof(m), fmt, a, 0);
    fail_msg(line, m);
}

static void fail_d(int line, const char *fmt, int a)
{
    char m[128];
    fmt1(m, sizeof(m), fmt, 0, a);
    fail_msg(line, m);
}

#define FAIL(msg) fail_msg(S.cur_line, msg)

/* ---- small helpers (no libc: gles_util.h) ---- */
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static bool seqn(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return false;
    return b[n] == 0;
}
static bool is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(int c) { return c >= '0' && c <= '9'; }
static uint32_t fbits(float f) { union { float f; uint32_t u; } v; v.f = f; return v.u; }
static float fromb(uint32_t u) { union { float f; uint32_t u; } v; v.u = u; return v.f; }

/* math for constant folding (double, no libm) */
static double m_floor(double x)
{
    if (x != x || x >= 4503599627370496.0 || x <= -4503599627370496.0)
        return x;
    double d = (double)(long long)x;
    return d > x ? d - 1.0 : d;
}
static double m_abs(double x) { return x < 0 ? -x : x; }
static double m_sqrt(double x)
{
    if (!(x > 0))
        return 0;
    double y = (double)fromb((fbits((float)x) >> 1) + 0x1fbd1df5u);
    if (y <= 0) y = 1;
    for (int i = 0; i < 6; i++)
        y = 0.5 * (y + x / y);
    return y;
}
static double m_exp2(double x)
{
    if (x != x) return x;
    if (x >= 128.0) return (double)fromb(0x7f800000u);
    if (x < -149.0) return 0;
    double i = m_floor(x), f = (x - i) * 0.69314718055994531, s = 1, term = 1;
    for (int k = 1; k < 18; k++) {
        term *= f / k;
        s += term;
    }
    for (int n = (int)i; n > 0; n--) s *= 2.0;
    for (int n = (int)i; n < 0; n++) s *= 0.5;
    return s;
}
static double m_log2(double x)
{
    if (x < 0) x = -x;
    if (x == 0) return -(double)fromb(0x7f800000u);
    if (x != x || x > 3.4e38) return x;
    int e = 0;
    while (x >= 2.0) { x *= 0.5; e++; }
    while (x < 1.0) { x *= 2.0; e--; }
    double y = (x - 1) / (x + 1), y2 = y * y, s = 0, p = y;
    for (int k = 1; k < 40; k += 2) {
        s += p / k;
        p *= y2;
    }
    return e + 2.0 * s / 0.69314718055994531;
}
static double m_sin(double x)
{
    const double tpi = 6.283185307179586, pi = 3.141592653589793;
    x -= tpi * m_floor(x / tpi + 0.5);
    if (x > pi / 2) x = pi - x;
    if (x < -pi / 2) x = -pi - x;
    double x2 = x * x, s = x, term = x;
    for (int k = 1; k < 12; k++) {
        term *= -x2 / ((2 * k) * (2 * k + 1));
        s += term;
    }
    return s;
}
static double m_cos(double x) { return m_sin(x + 1.5707963267948966); }

/* ---- names ---- */
static int intern(const char *s, int n)
{
    for (int i = 0; i < S.nnames; i++)
        if (seqn(s, S.nbuf + S.noff[i], n))
            return i;
    if (S.nnames >= MAXNAMES || S.nbufused + n + 1 > NAMEBUF)
        fail_msg(S.line, "too many names");
    S.noff[S.nnames] = (uint16_t)S.nbufused;
    gles_memcpy(S.nbuf + S.nbufused, s, (size_t)n);
    S.nbuf[S.nbufused + n] = 0;
    S.nbufused += n + 1;
    return S.nnames++;
}
static const char *nm(int id) { return S.nbuf + S.noff[id]; }
static int intern_c(const char *s) { return intern(s, slen(s)); }

/* =====================================================================
 * preprocessor and lexer
 * ===================================================================== */
static const struct { const char *s; int t, v; } kw[] = {
    { "attribute", T_ATTRIBUTE, 0 }, { "uniform", T_UNIFORM, 0 }, { "varying", T_VARYING, 0 },
    { "const", T_CONST, 0 }, { "in", T_IN, 0 }, { "out", T_OUT, 0 }, { "inout", T_INOUT, 0 },
    { "if", T_IF, 0 }, { "else", T_ELSE, 0 }, { "for", T_FOR, 0 }, { "while", T_WHILE, 0 },
    { "do", T_DO, 0 }, { "return", T_RETURN, 0 }, { "break", T_BREAK, 0 },
    { "continue", T_CONTINUE, 0 }, { "discard", T_DISCARD, 0 }, { "struct", T_STRUCT, 0 },
    { "precision", T_PRECISION, 0 }, { "lowp", T_PREC, 0 }, { "mediump", T_PREC, 0 },
    { "highp", T_PREC, 0 }, { "invariant", T_INVARIANT, 0 },
    { "true", T_BOOLC, 1 }, { "false", T_BOOLC, 0 },
    { "void", T_TYPE, T_VOID }, { "float", T_TYPE, TY(K_F, 1) }, { "int", T_TYPE, TY(K_I, 1) },
    { "bool", T_TYPE, TY(K_B, 1) }, { "vec2", T_TYPE, TY(K_F, 2) }, { "vec3", T_TYPE, TY(K_F, 3) },
    { "vec4", T_TYPE, TY(K_F, 4) }, { "ivec2", T_TYPE, TY(K_I, 2) }, { "ivec3", T_TYPE, TY(K_I, 3) },
    { "ivec4", T_TYPE, TY(K_I, 4) }, { "bvec2", T_TYPE, TY(K_B, 2) }, { "bvec3", T_TYPE, TY(K_B, 3) },
    { "bvec4", T_TYPE, TY(K_B, 4) }, { "mat2", T_TYPE, TY(K_M, 2) }, { "mat3", T_TYPE, TY(K_M, 3) },
    { "mat4", T_TYPE, TY(K_M, 4) }, { "sampler2D", T_TYPE, T_SAMPLER }, { "samplerCube", T_TYPE, T_SAMPLER },
    { "asm", T_RESERVED, 0 }, { "class", T_RESERVED, 0 }, { "union", T_RESERVED, 0 },
    { "enum", T_RESERVED, 0 }, { "typedef", T_RESERVED, 0 }, { "template", T_RESERVED, 0 },
    { "this", T_RESERVED, 0 }, { "packed", T_RESERVED, 0 }, { "goto", T_RESERVED, 0 },
    { "switch", T_RESERVED, 0 }, { "default", T_RESERVED, 0 }, { "inline", T_RESERVED, 0 },
    { "noinline", T_RESERVED, 0 }, { "volatile", T_RESERVED, 0 }, { "public", T_RESERVED, 0 },
    { "static", T_RESERVED, 0 }, { "extern", T_RESERVED, 0 }, { "external", T_RESERVED, 0 },
    { "interface", T_RESERVED, 0 }, { "flat", T_RESERVED, 0 }, { "long", T_RESERVED, 0 },
    { "short", T_RESERVED, 0 }, { "double", T_RESERVED, 0 }, { "half", T_RESERVED, 0 },
    { "fixed", T_RESERVED, 0 }, { "unsigned", T_RESERVED, 0 }, { "superp", T_RESERVED, 0 },
    { "input", T_RESERVED, 0 }, { "output", T_RESERVED, 0 }, { "sizeof", T_RESERVED, 0 },
    { "cast", T_RESERVED, 0 }, { "namespace", T_RESERVED, 0 }, { "using", T_RESERVED, 0 },
    { "sampler1D", T_RESERVED, 0 }, { "sampler3D", T_RESERVED, 0 }, { "case", T_RESERVED, 0 },
};

static struct macro *find_macro(const char *s, int n)
{
    for (int i = 0; i < S.nmac; i++)
        if (seqn(s, nm(S.mac[i].name), n))
            return &S.mac[i];
    return NULL;
}

/* one directive line: p..e is the text after '#' */
static const char *pp_ident(const char *p, const char *e, const char **id, int *n)
{
    while (p < e && (*p == ' ' || *p == '\t')) p++;
    *id = p;
    while (p < e && (is_alpha(*p) || is_digit(*p))) p++;
    *n = (int)(p - *id);
    return p;
}

/* #if expressions: integers, defined, macros naming integers, ! - * / + - < > <= >= == != && || ( ) */
static const char *ppe_p, *ppe_e;
static int pp_expr(int prec);
static void ppe_ws(void) { while (ppe_p < ppe_e && (*ppe_p == ' ' || *ppe_p == '\t')) ppe_p++; }
static int pp_prim(void)
{
    ppe_ws();
    if (ppe_p >= ppe_e)
        fail_msg(S.line, "#if: missing expression");
    char c = *ppe_p;
    if (c == '(') {
        ppe_p++;
        int v = pp_expr(0);
        ppe_ws();
        if (ppe_p >= ppe_e || *ppe_p != ')')
            fail_msg(S.line, "#if: ')' expected");
        ppe_p++;
        return v;
    }
    if (c == '!') { ppe_p++; return !pp_prim(); }
    if (c == '-') { ppe_p++; return -pp_prim(); }
    if (is_digit(c)) {
        int v = 0;
        while (ppe_p < ppe_e && is_digit(*ppe_p)) v = v * 10 + (*ppe_p++ - '0');
        return v;
    }
    if (is_alpha(c)) {
        const char *id;
        int n;
        ppe_p = pp_ident(ppe_p, ppe_e, &id, &n);
        if (seqn(id, "defined", n)) {
            ppe_ws();
            bool par = ppe_p < ppe_e && *ppe_p == '(';
            if (par) ppe_p++;
            ppe_p = pp_ident(ppe_p, ppe_e, &id, &n);
            if (par) {
                ppe_ws();
                if (ppe_p >= ppe_e || *ppe_p != ')')
                    fail_msg(S.line, "#if: ')' expected");
                ppe_p++;
            }
            return find_macro(id, n) != NULL;
        }
        if (seqn(id, "__VERSION__", n)) return 100;
        if (seqn(id, "GL_ES", n)) return 1;
        struct macro *m = find_macro(id, n);
        if (!m)
            return 0;
        int v = 0, k = 0;
        while (k < m->len && (m->body[k] == ' ' || m->body[k] == '\t')) k++;
        while (k < m->len && is_digit(m->body[k])) v = v * 10 + (m->body[k++] - '0');
        return v;
    }
    fail_msg(S.line, "#if: unsupported expression");
    return 0;
}
static int pp_expr(int prec)
{
    int v = pp_prim();
    for (;;) {
        ppe_ws();
        if (ppe_p >= ppe_e)
            return v;
        const char *p = ppe_p;
        int op = 0, pr = 0, len = 2;
        if (p + 1 < ppe_e && p[0] == '|' && p[1] == '|') { op = 1; pr = 1; }
        else if (p + 1 < ppe_e && p[0] == '&' && p[1] == '&') { op = 2; pr = 2; }
        else if (p + 1 < ppe_e && p[0] == '=' && p[1] == '=') { op = 3; pr = 3; }
        else if (p + 1 < ppe_e && p[0] == '!' && p[1] == '=') { op = 4; pr = 3; }
        else if (p + 1 < ppe_e && p[0] == '<' && p[1] == '=') { op = 5; pr = 4; }
        else if (p + 1 < ppe_e && p[0] == '>' && p[1] == '=') { op = 6; pr = 4; }
        else if (p[0] == '<') { op = 7; pr = 4; len = 1; }
        else if (p[0] == '>') { op = 8; pr = 4; len = 1; }
        else if (p[0] == '+') { op = 9; pr = 5; len = 1; }
        else if (p[0] == '-') { op = 10; pr = 5; len = 1; }
        else if (p[0] == '*') { op = 11; pr = 6; len = 1; }
        else if (p[0] == '/') { op = 12; pr = 6; len = 1; }
        else if (p[0] == ')') return v;
        else fail_msg(S.line, "#if: unsupported operator");
        if (pr <= prec)
            return v;
        ppe_p += len;
        int r = pp_expr(pr);
        switch (op) {
        case 1: v = v || r; break;
        case 2: v = v && r; break;
        case 3: v = v == r; break;
        case 4: v = v != r; break;
        case 5: v = v <= r; break;
        case 6: v = v >= r; break;
        case 7: v = v < r; break;
        case 8: v = v > r; break;
        case 9: v = v + r; break;
        case 10: v = v - r; break;
        case 11: v = v * r; break;
        default:
            if (!r) fail_msg(S.line, "#if: division by zero");
            v = v / r;
        }
    }
}

static void directive(const char *p, const char *e)
{
    const char *id;
    int n;
    p = pp_ident(p, e, &id, &n);
    bool live = !S.skipping;
    if (n == 0) {
        while (p < e && (*p == ' ' || *p == '\t')) p++;
        if (p < e && live)
            fail_msg(S.line, "invalid preprocessor directive");
        return;
    }
    if (seqn(id, "ifdef", n) || seqn(id, "ifndef", n) || seqn(id, "if", n)) {
        if (S.ncond >= 16)
            fail_msg(S.line, "#if nesting too deep");
        int v = 0;
        if (live) {
            if (seqn(id, "if", n)) {
                ppe_p = p; ppe_e = e;
                v = pp_expr(0) != 0;
            } else {
                const char *mid;
                int mn;
                pp_ident(p, e, &mid, &mn);
                v = (find_macro(mid, mn) != NULL) == (n == 5);
            }
        }
        S.cond_outer[S.ncond] = (uint8_t)S.skipping;
        S.cond_take[S.ncond] = (uint8_t)v;
        S.cond_done[S.ncond] = (uint8_t)v;
        S.ncond++;
        S.skipping = S.skipping || !v;
        return;
    }
    if (seqn(id, "elif", n) || seqn(id, "else", n)) {
        if (!S.ncond)
            fail_msg(S.line, "#else or #elif without #if");
        int k = S.ncond - 1, v = 0;
        if (!S.cond_outer[k] && !S.cond_done[k]) {
            if (n == 4 && id[2] == 'i') {
                ppe_p = p; ppe_e = e;
                v = pp_expr(0) != 0;
            } else {
                v = 1;
            }
        }
        S.cond_take[k] = (uint8_t)v;
        S.cond_done[k] |= (uint8_t)v;
        S.skipping = S.cond_outer[k] || !v;
        return;
    }
    if (seqn(id, "endif", n)) {
        if (!S.ncond)
            fail_msg(S.line, "#endif without #if");
        S.ncond--;
        S.skipping = S.cond_outer[S.ncond];
        return;
    }
    if (!live)
        return;
    if (seqn(id, "define", n)) {
        const char *mid;
        int mn;
        p = pp_ident(p, e, &mid, &mn);
        if (!mn)
            fail_msg(S.line, "#define: name expected");
        if (p < e && *p == '(')
            fail_msg(S.line, "function-like macros are not supported");
        if (mn >= 3 && mid[0] == 'G' && mid[1] == 'L' && mid[2] == '_')
            fail_msg(S.line, "macro names beginning with GL_ are reserved");
        struct macro *m = find_macro(mid, mn);
        if (!m) {
            if (S.nmac >= MAXMACRO)
                fail_msg(S.line, "too many macros");
            m = &S.mac[S.nmac++];
            m->name = (uint16_t)intern(mid, mn);
        }
        /* the body ends at a // comment */
        const char *q = p;
        while (q < e && !(q[0] == '/' && q + 1 < e && q[1] == '/')) q++;
        m->body = p;
        m->len = (uint16_t)(q - p);
        return;
    }
    if (seqn(id, "undef", n)) {
        const char *mid;
        int mn;
        pp_ident(p, e, &mid, &mn);
        struct macro *m = find_macro(mid, mn);
        if (m) {
            *m = S.mac[--S.nmac];
        }
        return;
    }
    if (seqn(id, "version", n)) {
        while (p < e && (*p == ' ' || *p == '\t')) p++;
        int v = 0;
        while (p < e && is_digit(*p)) v = v * 10 + (*p++ - '0');
        if (v != 100)
            fail_d(S.line, "#version %d is not supported (GLSL ES 1.00: #version 100)", v);
        return;
    }
    if (seqn(id, "extension", n)) {
        const char *q = p;
        while (q < e && *q != ':') q++;
        if (q < e) {
            const char *b;
            int bn;
            pp_ident(q + 1, e, &b, &bn);
            if (seqn(b, "require", bn) || seqn(b, "enable", bn))
                fail_msg(S.line, "no extensions are supported");
        }
        return;
    }
    if (seqn(id, "pragma", n) || seqn(id, "line", n))
        return;
    if (seqn(id, "error", n))
        fail_msg(S.line, "#error");
    fail_msg(S.line, "unknown preprocessor directive");
}

static void lex(struct tok *t)
{
    for (;;) {
        struct lsrc *s = &S.src[S.nsrc - 1];
        if (s->p >= s->e) {
            if (S.nsrc > 1) {
                if (s->mac >= 0)
                    S.mac[s->mac].active = 0;
                S.nsrc--;
                continue;
            }
            if (S.ncond)
                fail_msg(S.line, "#if without #endif");
            t->t = T_EOF;
            t->line = S.line;
            return;
        }
        char c = *s->p;
        bool top = S.nsrc == 1;
        if (c == '\n') {
            s->p++;
            if (top) { S.line++; S.bol = 1; }
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') { s->p++; continue; }
        if (c == '/' && s->p + 1 < s->e && s->p[1] == '/') {
            while (s->p < s->e && *s->p != '\n') s->p++;
            continue;
        }
        if (c == '/' && s->p + 1 < s->e && s->p[1] == '*') {
            s->p += 2;
            while (s->p < s->e && !(s->p[0] == '*' && s->p + 1 < s->e && s->p[1] == '/')) {
                if (*s->p == '\n' && top)
                    S.line++;
                s->p++;
            }
            if (s->p >= s->e)
                fail_msg(S.line, "unterminated comment");
            s->p += 2;
            continue;
        }
        if (top && S.bol && c == '#') {
            const char *e = s->p + 1;
            while (e < s->e && *e != '\n') e++;
            directive(s->p + 1, e);
            s->p = e;
            continue;
        }
        if (S.skipping) {
            while (s->p < s->e && *s->p != '\n') s->p++;
            continue;
        }
        S.bol = 0;
        t->line = S.line;
        const char *p = s->p;
        if (is_alpha(c)) {
            const char *b = p;
            while (p < s->e && (is_alpha(*p) || is_digit(*p))) p++;
            int n = (int)(p - b);
            s->p = p;
            struct macro *m = find_macro(b, n);
            if (m && !m->active) {
                if (S.nsrc >= 8)
                    fail_msg(S.line, "macros nested too deep");
                m->active = 1;
                struct lsrc *ns = &S.src[S.nsrc++];
                ns->p = m->body;
                ns->e = m->body + m->len;
                ns->mac = (int)(m - S.mac);
                continue;
            }
            if (seqn(b, "__VERSION__", n)) { t->t = T_INTC; t->v.i = 100; return; }
            if (seqn(b, "GL_ES", n)) { t->t = T_INTC; t->v.i = 1; return; }
            if (seqn(b, "__LINE__", n)) { t->t = T_INTC; t->v.i = S.line; return; }
            for (unsigned k = 0; k < sizeof(kw) / sizeof(kw[0]); k++)
                if (seqn(b, kw[k].s, n)) {
                    t->t = kw[k].t;
                    t->v.i = kw[k].v;
                    if (t->t == T_RESERVED)
                        fail_s(S.line, "'%s' is a reserved word", kw[k].s);
                    return;
                }
            t->t = T_IDENT;
            t->v.i = intern(b, n);
            return;
        }
        if (is_digit(c) || (c == '.' && p + 1 < s->e && is_digit(p[1]))) {
            bool isf = false;
            if (c == '0' && p + 1 < s->e && (p[1] == 'x' || p[1] == 'X')) {
                uint32_t v = 0;
                p += 2;
                while (p < s->e) {
                    int d;
                    if (is_digit(*p)) d = *p - '0';
                    else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
                    else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
                    else break;
                    v = v * 16 + (uint32_t)d;
                    p++;
                }
                s->p = p;
                t->t = T_INTC;
                t->v.i = (int32_t)v;
                return;
            }
            double m = 0;
            int ex = 0;
            const char *b = p;
            while (p < s->e && is_digit(*p)) m = m * 10 + (*p++ - '0');
            if (p < s->e && *p == '.') {
                isf = true;
                p++;
                while (p < s->e && is_digit(*p)) { m = m * 10 + (*p++ - '0'); ex--; }
            }
            if (p < s->e && (*p == 'e' || *p == 'E')) {
                const char *q = p + 1;
                int sg = 1, ev = 0;
                if (q < s->e && (*q == '+' || *q == '-')) { sg = *q == '-' ? -1 : 1; q++; }
                if (q < s->e && is_digit(*q)) {
                    while (q < s->e && is_digit(*q)) ev = ev * 10 + (*q++ - '0');
                    ex += sg * ev;
                    isf = true;
                    p = q;
                }
            }
            if (p < s->e && (*p == 'f' || *p == 'F') && isf)
                p++;
            s->p = p;
            if (isf) {
                while (ex > 0) { m *= 10; ex--; }
                while (ex < 0) { m /= 10; ex++; }
                t->t = T_FLOATC;
                t->v.f = (float)m;
            } else {
                /* octal for a leading 0 */
                int32_t v = 0;
                bool oct = b[0] == '0' && p - b > 1;
                for (const char *q = b; q < p; q++)
                    v = v * (oct ? 8 : 10) + (*q - '0');
                t->t = T_INTC;
                t->v.i = v;
            }
            return;
        }
        /* operators */
        char d = p + 1 < s->e ? p[1] : 0;
        int two = 0;
        if (c == '+' && d == '+') two = T_INC;
        else if (c == '-' && d == '-') two = T_DEC;
        else if (c == '<' && d == '=') two = T_LE;
        else if (c == '>' && d == '=') two = T_GE;
        else if (c == '=' && d == '=') two = T_EQ;
        else if (c == '!' && d == '=') two = T_NE;
        else if (c == '&' && d == '&') two = T_AND;
        else if (c == '|' && d == '|') two = T_OR;
        else if (c == '^' && d == '^') two = T_XOR;
        else if (c == '+' && d == '=') two = T_ADDA;
        else if (c == '-' && d == '=') two = T_SUBA;
        else if (c == '*' && d == '=') two = T_MULA;
        else if (c == '/' && d == '=') two = T_DIVA;
        else if ((c == '<' && d == '<') || (c == '>' && d == '>') || (c == '%' && d == '=') ||
                 (c == '&' && d == '=') || (c == '|' && d == '=') || (c == '^' && d == '='))
            two = T_OPERR;
        if (two) {
            s->p += 2;
            if (two == T_OPERR)
                fail_msg(S.line, "this operator is reserved in GLSL ES 1.00");
            t->t = two;
            return;
        }
        if (c == '%' || c == '&' || c == '|' || c == '^' || c == '~')
            fail_s(S.line, "operator '%s' is reserved in GLSL ES 1.00", c == '%' ? "%" : c == '&' ? "&" :
                   c == '|' ? "|" : c == '^' ? "^" : "~");
        if (c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '.' || c == ',' ||
            c == ';' || c == '+' || c == '-' || c == '*' || c == '/' || c == '<' || c == '>' || c == '=' ||
            c == '!' || c == '?' || c == ':') {
            s->p++;
            t->t = c;
            return;
        }
        fail_msg(S.line, "invalid character");
    }
}

/* =====================================================================
 * parser
 * ===================================================================== */
#define TOK (S.tk[0])
static void advance(void)
{
    S.tk[0] = S.tk[1];
    S.tk[1] = S.tk[2];
    lex(&S.tk[2]);
}
static bool accept(int t) { if (TOK.t == t) { advance(); return true; } return false; }
static void expect(int t, const char *what)
{
    if (!accept(t))
        fail_s(TOK.line, "syntax error: '%s' expected", what);
}

static int nnew(int kind, int line)
{
    if (S.nn >= MAXNODE)
        fail_msg(line, "shader too large (syntax tree)");
    struct node *x = &S.u.n[S.nn];
    gles_memset(x, 0, sizeof(*x));
    x->kind = (uint8_t)kind;
    x->line = (uint16_t)line;
    x->a = x->b = x->c = x->d = x->next = -1;
    return S.nn++;
}
#define ND(i) (S.u.n[i])

static int p_expr(void);
static int p_assign(void);
static int p_stmt(void);

static void depth_in(void)
{
    if (++S.depth > MAXDEPTH)
        fail_msg(TOK.line, "expression nested too deep");
}

static int p_args(int callnode)
{
    int first = -1, last = -1;
    if (accept(')'))
        return first;
    if (TOK.t == T_TYPE && TOK.v.i == T_VOID && S.tk[1].t == ')') {
        advance();
        advance();
        return first;
    }
    for (;;) {
        int e = p_assign();
        if (last < 0) first = e; else ND(last).next = (int16_t)e;
        last = e;
        if (accept(')'))
            break;
        expect(',', ",");
    }
    (void)callnode;
    return first;
}

static int p_primary(void)
{
    int line = TOK.line, x;
    switch (TOK.t) {
    case T_FLOATC: x = nnew(N_FLT, line); ND(x).v.f = TOK.v.f; advance(); return x;
    case T_INTC: x = nnew(N_INT, line); ND(x).v.i = TOK.v.i; advance(); return x;
    case T_BOOLC: x = nnew(N_BOOL, line); ND(x).v.i = TOK.v.i; advance(); return x;
    case T_IDENT:
        if (S.tk[1].t == '(') {
            x = nnew(N_CALL, line);
            ND(x).v.i = TOK.v.i;
            advance();
            advance();
            ND(x).a = (int16_t)p_args(x);
            return x;
        }
        x = nnew(N_ID, line);
        ND(x).v.i = TOK.v.i;
        advance();
        return x;
    case T_TYPE:
        x = nnew(N_CTOR, line);
        ND(x).ty = (uint8_t)TOK.v.i;
        advance();
        if (TOK.t == '[')
            fail_msg(line, "array constructors are not supported");
        expect('(', "(");
        ND(x).a = (int16_t)p_args(x);
        return x;
    case T_PREC:
        fail_msg(line, "syntax error: precision qualifier in an expression");
        return -1;
    case '(':
        advance();
        x = p_expr();
        expect(')', ")");
        return x;
    case T_STRUCT:
        fail_msg(line, "structures are not supported");
        return -1;
    }
    fail_msg(line, "syntax error: expression expected");
    return -1;
}

static int p_postfix(void)
{
    int x = p_primary();
    for (;;) {
        int line = TOK.line, y;
        if (accept('[')) {
            y = nnew(N_IDX, line);
            ND(y).a = (int16_t)x;
            ND(y).b = (int16_t)p_expr();
            expect(']', "]");
            x = y;
        } else if (accept('.')) {
            if (TOK.t != T_IDENT)
                fail_msg(line, "syntax error: field name expected");
            if (S.tk[1].t == '(')
                fail_msg(line, "method calls are not supported (use .length only on arrays: not in GLSL ES 1.00)");
            y = nnew(N_FLD, line);
            ND(y).a = (int16_t)x;
            ND(y).v.i = TOK.v.i;
            advance();
            x = y;
        } else if (TOK.t == T_INC || TOK.t == T_DEC) {
            y = nnew(N_POST, line);
            ND(y).op = TOK.t == T_INC ? '+' : '-';
            ND(y).a = (int16_t)x;
            advance();
            x = y;
        } else {
            return x;
        }
    }
}

static int p_unary(void)
{
    int line = TOK.line, x;
    depth_in();
    if (TOK.t == '-' || TOK.t == '+' || TOK.t == '!') {
        x = nnew(N_UN, line);
        ND(x).op = (uint8_t)TOK.t;
        advance();
        ND(x).a = (int16_t)p_unary();
    } else if (TOK.t == T_INC || TOK.t == T_DEC) {
        x = nnew(N_PRE, line);
        ND(x).op = TOK.t == T_INC ? '+' : '-';
        advance();
        ND(x).a = (int16_t)p_unary();
    } else {
        x = p_postfix();
    }
    S.depth--;
    return x;
}

static int bin_prec(int t)
{
    switch (t) {
    case T_OR: return 1;
    case T_XOR: return 2;
    case T_AND: return 3;
    case T_EQ: case T_NE: return 4;
    case '<': case '>': case T_LE: case T_GE: return 5;
    case '+': case '-': return 6;
    case '*': case '/': return 7;
    }
    return 0;
}

static int p_binary(int prec)
{
    int x = p_unary();
    for (;;) {
        int t = TOK.t, pr = bin_prec(t);
        if (!pr || pr <= prec)
            return x;
        int line = TOK.line;
        advance();
        depth_in();
        int y = nnew(N_BIN, line);
        ND(y).op = (uint8_t)(t >= 256 ? t - 256 + 128 : t);
        ND(y).a = (int16_t)x;
        ND(y).b = (int16_t)p_binary(pr);
        S.depth--;
        x = y;
    }
}
/* binary operator codes in node.op: characters, or token - 256 + 128 */
#define BOP(t) ((t) - 256 + 128)

static int p_cond(void)
{
    int x = p_binary(0);
    if (TOK.t == '?') {
        int line = TOK.line;
        advance();
        int y = nnew(N_COND, line);
        ND(y).a = (int16_t)x;
        ND(y).b = (int16_t)p_expr();
        expect(':', ":");
        ND(y).c = (int16_t)p_assign();
        x = y;
    }
    return x;
}

static int p_assign(void)
{
    int x = p_cond();
    int t = TOK.t;
    if (t == '=' || t == T_ADDA || t == T_SUBA || t == T_MULA || t == T_DIVA) {
        int line = TOK.line;
        advance();
        depth_in();
        int y = nnew(N_ASG, line);
        ND(y).op = (uint8_t)(t == '=' ? '=' : t == T_ADDA ? '+' : t == T_SUBA ? '-' : t == T_MULA ? '*' : '/');
        ND(y).a = (int16_t)x;
        ND(y).b = (int16_t)p_assign();
        S.depth--;
        return y;
    }
    return x;
}

static int p_expr(void)
{
    int x = p_assign();
    while (TOK.t == ',') {
        int line = TOK.line;
        advance();
        int y = nnew(N_COMMA, line);
        ND(y).a = (int16_t)x;
        ND(y).b = (int16_t)p_assign();
        x = y;
    }
    return x;
}

/* [precision] type; returns the type code */
static int p_type(void)
{
    accept(T_PREC);
    if (TOK.t == T_STRUCT)
        fail_msg(TOK.line, "structures are not supported");
    if (TOK.t != T_TYPE)
        fail_msg(TOK.line, "syntax error: type expected");
    int t = TOK.v.i;
    advance();
    return t;
}

/* declarators after the type; q: qualifier token (0 none) */
static int p_declarators(int q, int ty, int line)
{
    int d = nnew(N_DECL, line), last = -1;
    for (;;) {
        if (TOK.t != T_IDENT)
            fail_msg(TOK.line, "syntax error: name expected");
        int v = nnew(N_VAR, TOK.line);
        ND(v).v.i = TOK.v.i;
        ND(v).ty = (uint8_t)ty;
        ND(v).q = (uint8_t)(q ? q - T_ATTRIBUTE + 1 : 0);
        advance();
        if (accept('[')) {
            if (TOK.t == ']')
                fail_msg(TOK.line, "arrays need a size");
            ND(v).a = (int16_t)p_expr();
            expect(']', "]");
        }
        if (accept('='))
            ND(v).b = (int16_t)p_assign();
        if (last < 0) ND(d).a = (int16_t)v; else ND(last).next = (int16_t)v;
        last = v;
        if (accept(';'))
            return d;
        expect(',', ", or ;");
    }
}
/* N_VAR.q: 0 none, then token order from T_ATTRIBUTE: 1 attribute, 2 uniform, 3 varying, 4 const */
#define Q_ATTR 1
#define Q_UNIF 2
#define Q_VARY 3
#define Q_CONST 4

static int p_block(void)
{
    int line = TOK.line;
    expect('{', "{");
    int b = nnew(N_BLOCK, line), last = -1;
    while (!accept('}')) {
        if (TOK.t == T_EOF)
            fail_msg(TOK.line, "syntax error: '}' expected");
        int s = p_stmt();
        if (last < 0) ND(b).a = (int16_t)s; else ND(last).next = (int16_t)s;
        last = s;
    }
    return b;
}

static bool decl_start(void)
{
    int t = TOK.t;
    if (t == T_CONST || t == T_PREC || t == T_STRUCT)
        return true;
    if (t == T_ATTRIBUTE || t == T_UNIFORM || t == T_VARYING || t == T_INVARIANT)
        return true;
    return t == T_TYPE && S.tk[1].t == T_IDENT;
}

static int p_stmt(void)
{
    int line = TOK.line, x;
    depth_in();
    switch (TOK.t) {
    case '{': x = p_block(); break;
    case ';': advance(); x = nnew(N_NOP, line); break;
    case T_IF:
        advance();
        x = nnew(N_IF, line);
        expect('(', "(");
        ND(x).a = (int16_t)p_expr();
        expect(')', ")");
        ND(x).b = (int16_t)p_stmt();
        if (accept(T_ELSE))
            ND(x).c = (int16_t)p_stmt();
        break;
    case T_FOR:
        advance();
        x = nnew(N_FOR, line);
        expect('(', "(");
        if (TOK.t == ';') {
            advance();
        } else if (decl_start()) {
            int q = 0;
            if (accept(T_CONST)) q = T_CONST;
            int ty = p_type();
            ND(x).a = (int16_t)p_declarators(q, ty, line);
        } else {
            int e = nnew(N_EXPR, line);
            ND(e).a = (int16_t)p_expr();
            expect(';', ";");
            ND(x).a = (int16_t)e;
        }
        if (TOK.t != ';')
            ND(x).b = (int16_t)p_expr();
        expect(';', ";");
        if (TOK.t != ')')
            ND(x).c = (int16_t)p_expr();
        expect(')', ")");
        ND(x).d = (int16_t)p_stmt();
        break;
    case T_WHILE:
        advance();
        x = nnew(N_WHILE, line);
        expect('(', "(");
        ND(x).b = (int16_t)p_expr();
        expect(')', ")");
        ND(x).d = (int16_t)p_stmt();
        break;
    case T_DO:
        fail_msg(line, "do-while loops are not supported (use a for loop with constant bounds)");
        return -1;
    case T_RETURN:
        advance();
        x = nnew(N_RET, line);
        if (TOK.t != ';')
            ND(x).a = (int16_t)p_expr();
        expect(';', ";");
        break;
    case T_BREAK: advance(); expect(';', ";"); x = nnew(N_BRK, line); break;
    case T_CONTINUE: advance(); expect(';', ";"); x = nnew(N_CONT, line); break;
    case T_DISCARD:
        fail_msg(line, "discard is a fragment-shader statement; there is no fragment stage");
        return -1;
    default:
        if (decl_start()) {
            if (TOK.t == T_ATTRIBUTE || TOK.t == T_UNIFORM || TOK.t == T_VARYING || TOK.t == T_INVARIANT)
                fail_msg(line, "this qualifier is only allowed at global scope");
            if (TOK.t == T_PRECISION) {
                advance();
                accept(T_PREC);
                p_type();
                expect(';', ";");
                x = nnew(N_NOP, line);
                break;
            }
            int q = 0;
            if (accept(T_CONST)) q = T_CONST;
            int ty = p_type();
            x = p_declarators(q, ty, line);
        } else if (TOK.t == T_PRECISION) {
            advance();
            accept(T_PREC);
            p_type();
            expect(';', ";");
            x = nnew(N_NOP, line);
        } else {
            x = nnew(N_EXPR, line);
            ND(x).a = (int16_t)p_expr();
            expect(';', ";");
        }
    }
    S.depth--;
    return x;
}

static const char *const builtin_names[];
static bool is_builtin_name(int id);

static void p_function(int ret, int line)
{
    int name = TOK.v.i;
    if (is_builtin_name(name))
        fail_s(line, "built-in function '%s' cannot be redefined", nm(name));
    advance();
    expect('(', "(");
    struct func f;
    gles_memset(&f, 0, sizeof(f));
    f.name = (uint16_t)name;
    f.ret = (uint8_t)ret;
    f.line = (uint16_t)line;
    f.body = -1;
    if (TOK.t == T_TYPE && TOK.v.i == T_VOID && S.tk[1].t == ')') {
        advance();
    } else if (TOK.t != ')') {
        for (;;) {
            int q = PQ_IN;
            if (accept(T_CONST)) q = PQ_CONST;
            if (accept(T_IN)) { if (q != PQ_CONST) q = PQ_IN; }
            else if (accept(T_OUT)) q = PQ_OUT;
            else if (accept(T_INOUT)) q = PQ_INOUT;
            int ty = p_type();
            if (ty == T_VOID || ty == T_SAMPLER)
                fail_msg(TOK.line, "invalid parameter type");
            int pn = -1;
            if (TOK.t == T_IDENT) {
                pn = TOK.v.i;
                advance();
            }
            if (TOK.t == '[')
                fail_msg(TOK.line, "array parameters are not supported");
            if (f.np >= MAXPARAM)
                fail_msg(TOK.line, "too many parameters");
            f.pq[f.np] = (uint8_t)q;
            f.pty[f.np] = (uint8_t)ty;
            f.pname[f.np] = (uint16_t)(pn < 0 ? 0xffff : pn);
            f.np++;
            if (TOK.t == ')')
                break;
            expect(',', ",");
        }
    }
    expect(')', ")");
    int body = -1;
    if (!accept(';'))
        body = p_block();
    /* a prototype and its definition are one entry */
    for (int i = 0; i < S.nfn; i++) {
        struct func *g = &S.fn[i];
        if (g->name != f.name || g->np != f.np)
            continue;
        bool same = true;
        for (int k = 0; k < f.np; k++)
            if (g->pty[k] != f.pty[k])
                same = false;
        if (!same)
            continue;
        if (g->ret != f.ret)
            fail_msg(line, "function redeclared with another return type");
        if (body >= 0) {
            if (g->body >= 0)
                fail_s(line, "function '%s' is defined twice", nm(name));
            g->body = (int16_t)body;
            gles_memcpy(g->pname, f.pname, sizeof(f.pname));
            gles_memcpy(g->pq, f.pq, sizeof(f.pq));
        }
        return;
    }
    if (S.nfn >= MAXFUNC)
        fail_msg(line, "too many functions");
    f.body = (int16_t)body;
    S.fn[S.nfn++] = f;
}

static void p_unit(void)
{
    while (TOK.t != T_EOF) {
        int line = TOK.line;
        if (accept(T_PRECISION)) {
            accept(T_PREC);
            p_type();
            expect(';', ";");
            continue;
        }
        if (TOK.t == T_INVARIANT && S.tk[1].t == T_IDENT) {
            /* "invariant gl_Position;": the program is deterministic, nothing to do */
            advance();
            while (TOK.t == T_IDENT) {
                advance();
                if (!accept(','))
                    break;
            }
            expect(';', ";");
            continue;
        }
        accept(T_INVARIANT);
        int q = 0;
        if (TOK.t == T_ATTRIBUTE || TOK.t == T_UNIFORM || TOK.t == T_VARYING || TOK.t == T_CONST) {
            q = TOK.t;
            advance();
        }
        int ty = p_type();
        if (TOK.t != T_IDENT) {
            if (TOK.t == ';') { advance(); continue; }
            fail_msg(TOK.line, "syntax error: name expected");
        }
        if (S.tk[1].t == '(') {
            if (q)
                fail_msg(line, "qualifier on a function");
            p_function(ty, line);
            continue;
        }
        int d = p_declarators(q, ty, line);
        if (S.glob_last < 0) S.glob_first = d; else ND(S.glob_last).next = (int16_t)d;
        S.glob_last = d;
    }
}

/* =====================================================================
 * code generation: values and instructions
 * ===================================================================== */
static int rows_of(int t) { return TN(t); }
static int cols_of(int t) { return TK(t) == K_M ? TN(t) : 1; }
static int comps_of(int t) { return rows_of(t) * cols_of(t); }
static int kind_of(int t) { return TK(t) == K_M ? K_F : TK(t); }
static bool is_mat(int t) { return TK(t) == K_M; }

static const char *tname(int t)
{
    static const char *const fv[] = { "?", "float", "vec2", "vec3", "vec4" };
    static const char *const iv[] = { "?", "int", "ivec2", "ivec3", "ivec4" };
    static const char *const bv[] = { "?", "bool", "bvec2", "bvec3", "bvec4" };
    static const char *const mv[] = { "?", "?", "mat2", "mat3", "mat4" };
    if (t == T_VOID) return "void";
    if (t == T_SAMPLER) return "sampler";
    switch (TK(t)) {
    case K_F: return fv[TN(t)];
    case K_I: return iv[TN(t)];
    case K_B: return bv[TN(t)];
    case K_M: return mv[TN(t)];
    }
    return "?";
}

static int op_class(int op)
{
    switch (op) {
    case OP_RCP: case OP_RSQ: case OP_EX2: case OP_LG2: case OP_ARL: return CL_SC;
    case OP_DP3: return CL_D3;
    case OP_DP4: return CL_D4;
    }
    return CL_LW;
}

static struct val *vnew(void)
{
    if (S.nval >= MAXVAL)
        FAIL("expression too complex");
    struct val *v = &S.vals[S.nval++];
    gles_memset(v, 0, sizeof(*v));
    return v;
}

static int new_vreg(int n)
{
    if (S.nvr >= MAXVREG)
        FAIL("shader too large (values)");
    struct vreg *r = &S.vr[S.nvr];
    gles_memset(r, 0, sizeof(*r));
    r->n = (uint8_t)n;
    r->first = r->last = -1;
    r->defi = -1;
    return S.nvr++;
}

static struct opnd mk_op(int kind, int idx, int n)
{
    struct opnd o;
    gles_memset(&o, 0, sizeof(o));
    o.kind = (uint8_t)kind;
    o.idx = (uint16_t)idx;
    for (int i = 0; i < 4; i++)
        o.sw[i] = (uint8_t)(i < n ? i : 0);
    return o;
}

static bool o_isconst(const struct opnd *o) { return o->kind >= O_LIT; }
static bool o_same(const struct opnd *a, const struct opnd *b)
{
    return a->kind == b->kind && a->idx == b->idx && (a->kind != O_UREL || a->ver == b->ver);
}

/* the source components an instruction reads from operand o */
static int used_comps(int op, int dmask, const struct opnd *o, uint8_t *list)
{
    uint8_t seen = 0;
    int n = 0;
    int cl = op_class(op);
    for (int i = 0; i < 4; i++) {
        int c;
        if (cl == CL_LW) { if (!(dmask & (1 << i))) continue; c = o->sw[i]; }
        else if (cl == CL_D3) { if (i > 2) continue; c = o->sw[i]; }
        else if (cl == CL_D4) c = o->sw[i];
        else { if (i) continue; c = o->sw[0]; }
        if (!(seen & (1 << c))) {
            seen |= (uint8_t)(1 << c);
            list[n++] = (uint8_t)c;
        }
    }
    return n;
}

static void emit_raw(int op, int dk, int d, int dmask, int ns, const struct opnd *s);
static int count_uses(int vr);

/* an operand that reads a second constant register: through a temporary */
static struct opnd via_temp(int op, int dmask, struct opnd o)
{
    uint8_t list[4];
    int n = used_comps(op, dmask, &o, list);
    int t = new_vreg(n);
    struct opnd src = o;
    src.neg = 0;
    for (int j = 0; j < 4; j++)
        src.sw[j] = list[j < n ? j : 0];
    emit_raw(OP_MOV, DK_VREG, t, (1 << n) - 1, 1, &src);
    struct opnd r = mk_op(O_VREG, t, n);
    r.neg = o.neg;
    for (int i = 0; i < 4; i++) {
        r.sw[i] = 0;
        for (int j = 0; j < n; j++)
            if (list[j] == o.sw[i])
                r.sw[i] = (uint8_t)j;
    }
    return r;
}

static void emit_raw(int op, int dk, int d, int dmask, int ns, const struct opnd *s)
{
    if (S.nins >= MAXINS)
        FAIL("shader too large (instructions before optimisation)");
    struct ins *x = &S.ins[S.nins++];
    gles_memset(x, 0, sizeof(*x));
    x->op = (uint8_t)op;
    x->dk = (uint8_t)dk;
    x->d = (uint16_t)d;
    x->dmask = (uint8_t)dmask;
    x->ns = (uint8_t)ns;
    x->line = (uint16_t)S.cur_line;
    for (int k = 0; k < ns; k++)
        x->s[k] = s[k];
    if (dk == DK_VREG) {
        struct vreg *v = &S.vr[d];
        v->defi = (int16_t)(v->defi == -1 && dmask == (1 << v->n) - 1 ? S.nins - 1 : -2);
    }
}

/* the instruction that alone computes vreg operand o, or NULL */
static const struct ins *def_of(const struct opnd *o)
{
    if (o->kind != O_VREG || S.vr[o->idx].defi < 0)
        return NULL;
    return &S.ins[S.vr[o->idx].defi];
}

/* a source of instruction x as seen through operand o (swizzle and negate composed) */
static struct opnd through(const struct opnd *o, const struct opnd *src)
{
    struct opnd r = *src;
    r.neg = (uint8_t)(src->neg ^ o->neg);
    for (int l = 0; l < 4; l++)
        r.sw[l] = src->sw[o->sw[l] & 3];
    return r;
}

/* a literal operand moved into the free lanes of uniform register u (O_UREF): the lanes the
 * uniform's own components leave unused (a float, vec2, vec3 or mat3 column) */
static bool lit_into_uniform(int op, int dmask, struct opnd *lit, const struct opnd *u)
{
    if (lit->kind != O_LIT || u->kind != O_UREF)
        return false;
    int ui = u->idx >> 8;
    int rows = rows_of(S.uni[ui].ty);
    if (rows >= 4)
        return false;
    int e = -1;
    for (int i = 0; i < S.nulit; i++)
        if (S.ulit[i].ref == u->idx) e = i;
    if (e < 0) {
        if (S.nulit >= 32)
            return false;
        e = S.nulit++;
        S.ulit[e].ref = u->idx;
        S.ulit[e].used = (uint8_t)((1 << rows) - 1);
    }
    uint8_t list[4], lane[4];
    int n = used_comps(op, dmask, lit, list);
    uint8_t used = S.ulit[e].used;
    float v[4];
    gles_memcpy(v, S.ulit[e].v, sizeof(v));
    for (int j = 0; j < n; j++) {
        float x = S.litv[lit->idx][list[j]];
        int l = -1;
        for (int q = rows; q < 4; q++)
            if ((used & (1 << q)) && fbits(v[q]) == fbits(x)) l = q;
        for (int q = rows; q < 4 && l < 0; q++)
            if (!(used & (1 << q))) { l = q; used |= (uint8_t)(1 << q); v[q] = x; }
        if (l < 0)
            return false;
        lane[j] = (uint8_t)l;
    }
    S.ulit[e].used = used;
    gles_memcpy(S.ulit[e].v, v, sizeof(v));
    struct opnd r = *u;
    r.neg = lit->neg;
    for (int i = 0; i < 4; i++) {
        r.sw[i] = lit->sw[i];
        for (int j = 0; j < n; j++)
            if (list[j] == lit->sw[i]) r.sw[i] = lane[j];
    }
    *lit = r;
    return true;
}

static void emit(int op, int dk, int d, int dmask, int ns, struct opnd s0, struct opnd s1, struct opnd s2)
{
    struct opnd s[3] = { s0, s1, s2 };
    int first = -1;
    for (int k = 0; k < ns; k++) {
        if (!o_isconst(&s[k]))
            continue;
        if (first < 0)
            first = k;
        else if (!o_same(&s[first], &s[k])) {
            if (lit_into_uniform(op, dmask, &s[k], &s[first]))
                continue;
            if (lit_into_uniform(op, dmask, &s[first], &s[k])) {
                first = k;
                continue;
            }
            s[k] = via_temp(op, dmask, s[k]);
        }
    }
    emit_raw(op, dk, d, dmask, ns, s);
}

static struct opnd zop;   /* unused operand */

/* ---- literal registers ---- */
static int lit_lane(int r, float x)
{
    for (int l = 0; l < 4; l++)
        if ((S.litm[r] & (1 << l)) && fbits(S.litv[r][l]) == fbits(x))
            return l;
    return -1;
}

/* an operand reading the n values x (one constant register; all zero -> r14) */
static struct opnd lit_op(const float *x, int n)
{
    bool zero = true;
    for (int i = 0; i < n; i++)
        if (x[i] != 0.0f)
            zero = false;
    if (zero)
        return mk_op(O_ZERO, 0, n);
    /* an exact or negated match without new lanes */
    for (int pass = 0; pass < 2; pass++)
        for (int r = 0; r < S.nlit; r++) {
            struct opnd o = mk_op(O_LIT, r, n);
            o.neg = (uint8_t)pass;
            bool ok = true;
            for (int i = 0; i < n && ok; i++) {
                int l = lit_lane(r, pass ? -x[i] : x[i]);
                if (l < 0) ok = false; else o.sw[i] = (uint8_t)l;
            }
            if (ok)
                return o;
        }
    /* place the missing values in free lanes of one register */
    for (int r = 0; r <= S.nlit; r++) {
        if (r == S.nlit) {
            if (S.nlit >= MAXLIT)
                FAIL("too many constants");
            S.litm[S.nlit++] = 0;
        }
        int need = 0, free_l = 0;
        float distinct[4];
        int nd = 0;
        for (int i = 0; i < n; i++) {
            if (lit_lane(r, x[i]) >= 0)
                continue;
            bool dup = false;
            for (int k = 0; k < nd; k++)
                if (fbits(distinct[k]) == fbits(x[i])) dup = true;
            if (!dup) { distinct[nd++] = x[i]; need++; }
        }
        for (int l = 0; l < 4; l++)
            if (!(S.litm[r] & (1 << l))) free_l++;
        if (need > free_l)
            continue;
        for (int k = 0; k < nd; k++)
            for (int l = 0; l < 4; l++)
                if (!(S.litm[r] & (1 << l))) {
                    S.litm[r] |= (uint8_t)(1 << l);
                    S.litv[r][l] = distinct[k];
                    break;
                }
        struct opnd o = mk_op(O_LIT, r, n);
        for (int i = 0; i < n; i++)
            o.sw[i] = (uint8_t)lit_lane(r, x[i]);
        return o;
    }
    return zop;
}

/* n scalar operands from one register (instructions with two literal sources) */
static void lit_multi(const float *x, int n, struct opnd *out)
{
    struct opnd o = lit_op(x, n);
    for (int i = 0; i < n; i++) {
        out[i] = o;
        out[i].sw[0] = out[i].sw[1] = out[i].sw[2] = out[i].sw[3] = o.sw[i];
    }
}

/* ---- value helpers ---- */
static void v_const(struct val *v, int ty, const float *k)
{
    gles_memset(v, 0, sizeof(*v));
    v->ty = (uint8_t)ty;
    v->isk = 1;
    if (k)
        gles_memcpy(v->u.k, k, sizeof(float) * (size_t)comps_of(ty));
}

static void v_const1(struct val *v, int ty, float x)
{
    float k[16];
    for (int i = 0; i < 16; i++) k[i] = x;
    v_const(v, ty, k);
}

/* a fresh run-time value of type ty: one new vreg per column */
static void v_new(struct val *v, int ty)
{
    gles_memset(v, 0, sizeof(*v));
    v->ty = (uint8_t)ty;
    for (int c = 0; c < cols_of(ty); c++)
        v->u.c[c] = mk_op(O_VREG, new_vreg(rows_of(ty)), rows_of(ty));
}

/* constant component i of column c, a scalar broadcast */
static float kc(const struct val *v, int c, int i)
{
    if (comps_of(v->ty) == 1)
        return v->u.k[0];
    return v->u.k[c * rows_of(v->ty) + i];
}

/* operand for column c with n components (scalars broadcast) */
static struct opnd vop(const struct val *v, int c, int n)
{
    struct opnd o;
    if (v->isk) {
        float x[4];
        for (int i = 0; i < n; i++)
            x[i] = kc(v, c, i);
        return lit_op(x, n);
    }
    if (comps_of(v->ty) == 1) {
        o = v->u.c[0];
        for (int i = 1; i < 4; i++)
            o.sw[i] = o.sw[0];
        return o;
    }
    return v->u.c[is_mat(v->ty) ? c : 0];
}

/* a run-time value whose columns are literal operands (constant made addressable) */
static void v_force(struct val *v)
{
    if (!v->isk)
        return;
    struct val t = *v;
    v->isk = 0;
    for (int c = 0; c < cols_of(t.ty); c++)
        v->u.c[c] = vop(&t, c, rows_of(t.ty));
}

static bool v_eq(const struct val *a, const struct val *b)
{
    if (a->ty != b->ty || a->isk != b->isk)
        return false;
    if (a->isk) {
        for (int i = 0; i < comps_of(a->ty); i++)
            if (fbits(a->u.k[i]) != fbits(b->u.k[i]))
                return false;
        return true;
    }
    for (int c = 0; c < cols_of(a->ty); c++) {
        const struct opnd *x = &a->u.c[c], *y = &b->u.c[c];
        if (!o_same(x, y) || x->neg != y->neg)
            return false;
        for (int i = 0; i < rows_of(a->ty); i++)
            if (x->sw[i] != y->sw[i])
                return false;
    }
    return true;
}

static bool v_isk_all(const struct val *v, float x)
{
    if (!v->isk)
        return false;
    for (int i = 0; i < comps_of(v->ty); i++)
        if (v->u.k[i] != x)
            return false;
    return true;
}

/* column c of a matrix as a vector value */
static void v_col(struct val *r, const struct val *m, int c)
{
    int n = rows_of(m->ty);
    if (m->isk) {
        v_const(r, TY(K_F, n), &m->u.k[c * n]);
        return;
    }
    gles_memset(r, 0, sizeof(*r));
    r->ty = TY(K_F, n);
    r->u.c[0] = m->u.c[c];
}

/* a component of a vreg built by moves alone: the source the move read (a literal as its
 * value); false when the vreg is computed */
static bool look_through(const struct opnd *o, int comp, struct opnd *src, float *k, bool *isk)
{
    if (o->kind != O_VREG || S.vr[o->idx].defi == -1)
        return false;
    int v = o->idx, c = o->sw[comp] & 3;
    const struct ins *hit = NULL;
    for (int i = S.nins - 1; i >= 0; i--) {
        const struct ins *x = &S.ins[i];
        if (x->dk != DK_VREG || x->d != v)
            continue;
        if (x->op != OP_MOV)
            return false;
        if (!hit && (x->dmask & (1 << c)))
            hit = x;
    }
    if (!hit)
        return false;
    struct opnd s = hit->s[0];
    s.neg ^= o->neg;
    uint8_t l = s.sw[c];
    s.sw[0] = s.sw[1] = s.sw[2] = s.sw[3] = l;
    *isk = false;
    if (s.kind == O_LIT) {
        *isk = true;
        *k = (s.neg ? -1.0f : 1.0f) * S.litv[s.idx][l & 3];
    } else if (s.kind == O_ZERO) {
        *isk = true;
        *k = 0.0f;
    }
    *src = s;
    return true;
}

/* component i of a vector (or scalar) value */
static void v_comp(struct val *r, const struct val *v, int i)
{
    int ty = TY(kind_of(v->ty), 1);
    if (v->isk) {
        v_const(r, ty, &v->u.k[comps_of(v->ty) == 1 ? 0 : i]);
        return;
    }
    gles_memset(r, 0, sizeof(*r));
    r->ty = (uint8_t)ty;
    struct opnd o = v->u.c[0];
    int ci = comps_of(v->ty) == 1 ? 0 : i;
    struct opnd src;
    float k;
    bool isk;
    if (look_through(&o, ci, &src, &k, &isk)) {
        if (isk) { v_const(r, ty, &k); return; }
        r->u.c[0] = src;
        return;
    }
    uint8_t s = o.sw[ci];
    o.sw[0] = o.sw[1] = o.sw[2] = o.sw[3] = s;
    r->u.c[0] = o;
}

static void v_neg(struct val *r, const struct val *a)
{
    *r = *a;
    if (a->isk) {
        for (int i = 0; i < comps_of(a->ty); i++)
            r->u.k[i] = -a->u.k[i];
        return;
    }
    for (int c = 0; c < cols_of(a->ty); c++)
        r->u.c[c].neg ^= 1;
}

/* ---- constant folding of the lane-wise opcodes (as the hardware computes them) ---- */
static float fold_lw(int op, float a, float b, float c)
{
    switch (op) {
    case OP_MOV: return a;
    case OP_ADD: return a + b;
    case OP_MUL: return a * b;
    case OP_MAD: return a * b + c;
    case OP_MIN: return a < b ? a : b;
    case OP_MAX: return a > b ? a : b;
    case OP_SLT: return a < b ? 1.0f : 0.0f;
    case OP_SGE: return a >= b ? 1.0f : 0.0f;
    case OP_FRC: return (float)(a - m_floor(a));
    }
    return 0;
}

static float fold_sc(int op, float a)
{
    switch (op) {
    case OP_RCP: return 1.0f / a;
    case OP_RSQ: return (float)(1.0 / m_sqrt(m_abs(a)));
    case OP_EX2: return (float)m_exp2(a);
    case OP_LG2: return (float)m_log2(a);
    }
    return 0;
}

/* lane-wise op over values of result type rty (scalars broadcast); neg: per-source negate */
static void v_lw(struct val *r, int op, int rty, int ns, const struct val *a, const struct val *b,
                 const struct val *c)
{
    const struct val *x[3] = { a, b, c };
    bool allk = true;
    for (int k = 0; k < ns; k++)
        if (!x[k]->isk)
            allk = false;
    int rows = rows_of(rty), cols = cols_of(rty);
    if (allk) {
        float k[16];
        for (int cc = 0; cc < cols; cc++)
            for (int i = 0; i < rows; i++)
                k[cc * rows + i] = fold_lw(op, kc(a, cc, i), ns > 1 ? kc(b, cc, i) : 0, ns > 2 ? kc(c, cc, i) : 0);
        v_const(r, rty, k);
        return;
    }
    struct val t;
    v_new(&t, rty);
    for (int cc = 0; cc < cols; cc++) {
        struct opnd o[3] = { zop, zop, zop };
        for (int k = 0; k < ns; k++)
            o[k] = vop(x[k], cc, rows);
        emit(op, DK_VREG, t.u.c[cc].idx, (1 << rows) - 1, ns, o[0], o[1], o[2]);
    }
    *r = t;
}

/* per-component scalar opcode (rcp, rsq, ex2, lg2) */
static void v_sc(struct val *r, int op, const struct val *a)
{
    int rows = rows_of(a->ty), cols = cols_of(a->ty);
    if (a->isk) {
        float k[16];
        for (int i = 0; i < comps_of(a->ty); i++)
            k[i] = fold_sc(op, a->u.k[i]);
        v_const(r, a->ty, k);
        return;
    }
    if (op == OP_RCP && comps_of(a->ty) == 1) {
        const struct ins *d = def_of(&a->u.c[0]);
        if (d && d->op == OP_RCP) {
            /* rcp(rcp(x)) = x: the operand rcp read (its w lane after the swizzle) */
            struct opnd x = d->s[0];
            x.neg ^= a->u.c[0].neg;
            x.sw[0] = x.sw[1] = x.sw[2] = x.sw[3] = x.sw[0];
            gles_memset(r, 0, sizeof(*r));
            r->ty = TY(K_F, 1);
            r->u.c[0] = x;
            return;
        }
    }
    struct val t;
    v_new(&t, is_mat(a->ty) ? a->ty : TY(K_F, rows));
    for (int cc = 0; cc < cols; cc++)
        for (int i = 0; i < rows; i++) {
            struct opnd o = a->u.c[cc];
            o.sw[0] = o.sw[1] = o.sw[2] = o.sw[3] = o.sw[i];
            emit(op, DK_VREG, t.u.c[cc].idx, 1 << i, 1, o, zop, zop);
        }
    *r = t;
}

/* ---- arithmetic with the usual identities ---- */
static int arith_ty(int ta, int tb, int line)
{
    if (ta == tb)
        return ta;
    int ka = kind_of(ta), kb = kind_of(tb);
    if (ka == K_B || kb == K_B)
        fail_msg(line, "arithmetic on booleans");
    int k = (ka == K_F || kb == K_F) ? K_F : K_I;
    if (is_mat(ta) || is_mat(tb)) {
        if (is_mat(ta) && is_mat(tb))
            fail_msg(line, "matrix sizes do not match");
        if (comps_of(is_mat(ta) ? tb : ta) != 1)
            fail_msg(line, "matrix and vector: only *, and the sizes must match");
        return is_mat(ta) ? ta : tb;
    }
    int na = TN(ta), nb = TN(tb);
    if (na != 1 && nb != 1 && na != nb)
        fail_msg(line, "vector sizes do not match");
    return TY(k, na > nb ? na : nb);
}

static void v_add(struct val *r, const struct val *a, const struct val *b, int line)
{
    int ty = arith_ty(a->ty, b->ty, line);
    if (v_isk_all(b, 0) && comps_of(a->ty) == comps_of(ty)) { *r = *a; r->ty = (uint8_t)ty; return; }
    if (v_isk_all(a, 0) && comps_of(b->ty) == comps_of(ty)) { *r = *b; r->ty = (uint8_t)ty; return; }
    v_lw(r, OP_ADD, ty, 2, a, b, NULL);
}

static void v_sub(struct val *r, const struct val *a, const struct val *b, int line)
{
    struct val nb;
    v_neg(&nb, b);
    v_add(r, a, &nb, line);
}

/* component-wise multiply */
static void v_mulc(struct val *r, const struct val *a, const struct val *b, int line)
{
    int ty = arith_ty(a->ty, b->ty, line);
    if (v_isk_all(b, 1) && comps_of(a->ty) == comps_of(ty)) { *r = *a; r->ty = (uint8_t)ty; return; }
    if (v_isk_all(a, 1) && comps_of(b->ty) == comps_of(ty)) { *r = *b; r->ty = (uint8_t)ty; return; }
    if (v_isk_all(a, 0) || v_isk_all(b, 0)) { v_const1(r, ty, 0); return; }
    if (v_isk_all(b, -1) && comps_of(a->ty) == comps_of(ty)) { v_neg(r, a); r->ty = (uint8_t)ty; return; }
    v_lw(r, OP_MUL, ty, 2, a, b, NULL);
}

/* a * b + c (component-wise) */
static void v_mad(struct val *r, const struct val *a, const struct val *b, const struct val *c, int line)
{
    int ty = arith_ty(arith_ty(a->ty, b->ty, line), c->ty, line);
    if (v_isk_all(a, 0) || v_isk_all(b, 0)) {
        *r = *c;
        if (comps_of(c->ty) != comps_of(ty)) v_lw(r, OP_MOV, ty, 1, c, NULL, NULL);
        r->ty = (uint8_t)ty;
        return;
    }
    if (v_isk_all(c, 0)) { v_mulc(r, a, b, line); return; }
    if (v_isk_all(b, 1)) { v_add(r, a, c, line); return; }
    if (v_isk_all(a, 1)) { v_add(r, b, c, line); return; }
    v_lw(r, OP_MAD, ty, 3, a, b, c);
}

static void v_minmax(struct val *r, int op, const struct val *a, const struct val *b, int line)
{
    v_lw(r, op, arith_ty(a->ty, b->ty, line), 2, a, b, NULL);
}

static void v_frc(struct val *r, const struct val *a) { v_lw(r, OP_FRC, a->ty, 1, a, NULL, NULL); }

static void v_floor(struct val *r, const struct val *a, int line)
{
    struct val f;
    v_frc(&f, a);
    v_sub(r, a, &f, line);
}

/* dot product of two vectors of n components into component comp of vreg d (d < 0: new scalar) */
static void v_dot(struct val *r, const struct val *a, const struct val *b, int line)
{
    if (a->ty != b->ty || is_mat(a->ty) || kind_of(a->ty) != K_F) {
        if (!(TN(a->ty) == TN(b->ty) && !is_mat(a->ty) && !is_mat(b->ty)))
            fail_msg(line, "dot: arguments of different types");
    }
    int n = TN(a->ty);
    if (a->isk && b->isk) {
        float s = 0;
        for (int i = 0; i < n; i++)
            s += a->u.k[i] * b->u.k[i];
        v_const(r, T_FLOAT, &s);
        return;
    }
    if (n == 1) { v_mulc(r, a, b, line); return; }
    if (n == 2) {
        struct val m, x, y;
        v_mulc(&m, a, b, line);
        v_comp(&x, &m, 0);
        v_comp(&y, &m, 1);
        v_add(r, &x, &y, line);
        return;
    }
    struct val t;
    v_new(&t, T_FLOAT);
    emit(n == 3 ? OP_DP3 : OP_DP4, DK_VREG, t.u.c[0].idx, 1, 2, vop(a, 0, n), vop(b, 0, n), zop);
    *r = t;
}

/* reciprocal of a scalar or per component */
static void v_rcp(struct val *r, const struct val *a) { v_sc(r, OP_RCP, a); }

NOINL static void v_div(struct val *r, const struct val *a, const struct val *b, int line)
{
    int ty = arith_ty(a->ty, b->ty, line);
    if (is_mat(b->ty) && is_mat(a->ty)) {
        struct val q;
        v_rcp(&q, b);
        v_mulc(r, a, &q, line);
    } else if (b->isk) {
        float k[16];
        for (int i = 0; i < comps_of(b->ty); i++)
            k[i] = 1.0f / b->u.k[i];
        struct val q;
        v_const(&q, b->ty, k);
        v_mulc(r, a, &q, line);
    } else {
        struct val q;
        v_rcp(&q, b);
        v_mulc(r, a, &q, line);
    }
    if (kind_of(ty) == K_I) {
        /* integer division: toward zero; the run-time quotient is nudged up by 2^-16 relative
         * so exact quotients do not truncate one below */
        struct val q = *r;
        if (q.isk) {
            for (int i = 0; i < comps_of(ty); i++) {
                float x = q.u.k[i];
                q.u.k[i] = (float)(x < 0 ? -m_floor(-x) : m_floor(x));
            }
            *r = q;
        } else {
            struct val nudge, s, c, f, fl, ad, pos;
            v_const1(&nudge, T_FLOAT, 1.0f + 1.0f / 65536.0f);
            v_mulc(&s, &q, &nudge, line);
            /* trunc(s) = floor(s) + (s < 0 && frc(s) > 0) */
            v_frc(&f, &s);
            v_sub(&fl, &s, &f, line);
            struct val z;
            v_const1(&z, T_FLOAT, 0);
            v_lw(&c, OP_SLT, s.ty, 2, &s, &z, NULL);
            v_lw(&pos, OP_SLT, s.ty, 2, &z, &f, NULL);
            v_mulc(&ad, &c, &pos, line);
            v_add(r, &fl, &ad, line);
        }
        r->ty = (uint8_t)ty;
    }
}

/* ---- building vectors from components ---- */
struct csrc { uint8_t isk; float k; struct opnd o; };

static void comp_src(struct csrc *cs, const struct val *v, int i)
{
    int rows = rows_of(v->ty);
    gles_memset(cs, 0, sizeof(*cs));
    if (v->isk) {
        cs->isk = 1;
        cs->k = v->u.k[comps_of(v->ty) == 1 ? 0 : i];
        return;
    }
    int c = comps_of(v->ty) == 1 ? 0 : i / rows, j = comps_of(v->ty) == 1 ? 0 : i % rows;
    cs->o = v->u.c[c];
    cs->o.sw[0] = cs->o.sw[j];
}

static void build_vec(struct val *r, int ty, const struct csrc *cs, int n)
{
    bool allk = true;
    for (int i = 0; i < n; i++)
        if (!cs[i].isk) allk = false;
    if (allk) {
        float k[4];
        for (int i = 0; i < n; i++) k[i] = cs[i].k;
        v_const(r, ty, k);
        return;
    }
    gles_memset(r, 0, sizeof(*r));
    r->ty = (uint8_t)ty;
    /* one operand covers every component: a swizzle, no instruction */
    int first = -1;
    bool one = true;
    for (int i = 0; i < n; i++) {
        if (cs[i].isk) { one = false; continue; }
        if (first < 0) first = i;
        else if (!o_same(&cs[i].o, &cs[first].o) || cs[i].o.neg != cs[first].o.neg) one = false;
    }
    if (one) {
        struct opnd o = cs[first].o;
        for (int i = 0; i < 4; i++)
            o.sw[i] = cs[i < n ? i : 0].o.sw[0];
        r->u.c[0] = o;
        return;
    }
    /* vec4(attribute vec3, 1.0): a three-word attribute arrives with w = 1 (book G-113) */
    if (n == 4 && cs[3].isk && cs[3].k == 1.0f && !cs[0].isk && cs[0].o.kind == O_IN && !cs[0].o.neg &&
        S.attr[cs[0].o.idx].ty == TY(K_F, 3)) {
        bool ok = true;
        for (int i = 0; i < 3; i++)
            if (cs[i].isk || !o_same(&cs[i].o, &cs[0].o) || cs[i].o.neg || cs[i].o.sw[0] != i)
                ok = false;
        if (ok) {
            r->u.c[0] = mk_op(O_IN, cs[0].o.idx, 4);
            return;
        }
    }
    int vr = new_vreg(n);
    uint8_t done = 0;
    for (int i = 0; i < n; i++) {
        if (done & (1 << i) || cs[i].isk)
            continue;
        struct opnd o = cs[i].o;
        int mask = 0;
        for (int j = i; j < n; j++)
            if (!cs[j].isk && !(done & (1 << j)) && o_same(&cs[j].o, &cs[i].o) && cs[j].o.neg == cs[i].o.neg) {
                mask |= 1 << j;
                o.sw[j] = cs[j].o.sw[0];
            }
        done |= (uint8_t)mask;
        emit(OP_MOV, DK_VREG, vr, mask, 1, o, zop, zop);
    }
    float kv[4];
    int pos[4], nk = 0;
    for (int i = 0; i < n; i++)
        if (cs[i].isk) { kv[nk] = cs[i].k; pos[nk++] = i; }
    if (nk) {
        struct opnd l = lit_op(kv, nk), o = l;
        int mask = 0;
        for (int j = 0; j < nk; j++) {
            mask |= 1 << pos[j];
            o.sw[pos[j]] = l.sw[j];
        }
        emit(OP_MOV, DK_VREG, vr, mask, 1, o, zop, zop);
    }
    r->u.c[0] = mk_op(O_VREG, vr, n);
}

/* type conversion of the component kind (same shape) */
static void v_convert(struct val *r, const struct val *a, int ty, int line)
{
    if (rows_of(a->ty) != rows_of(ty) || cols_of(a->ty) != cols_of(ty))
        fail_s(line, "cannot convert to %s", tname(ty));
    int from = kind_of(a->ty), to = kind_of(ty);
    if (from == to || to == K_F || (from == K_B && to == K_I)) {
        *r = *a;
        r->ty = (uint8_t)ty;
        return;
    }
    if (a->isk) {
        float k[16];
        for (int i = 0; i < comps_of(ty); i++) {
            float x = a->u.k[i];
            k[i] = to == K_B ? (x != 0 ? 1.0f : 0.0f) : (float)(x < 0 ? -m_floor(-x) : m_floor(x));
        }
        v_const(r, ty, k);
        return;
    }
    struct val z, t;
    v_const1(&z, T_FLOAT, 0);
    if (to == K_B) {
        /* x != 0: (0 < x) + (x < 0) */
        struct val p, q;
        v_lw(&p, OP_SLT, a->ty, 2, &z, a, NULL);
        v_lw(&q, OP_SLT, a->ty, 2, a, &z, NULL);
        v_add(&t, &p, &q, line);
    } else {
        /* int(x): toward zero */
        struct val f, fl, c, pos, ad;
        v_frc(&f, a);
        v_sub(&fl, a, &f, line);
        v_lw(&c, OP_SLT, a->ty, 2, a, &z, NULL);
        v_lw(&pos, OP_SLT, a->ty, 2, &z, &f, NULL);
        v_mulc(&ad, &c, &pos, line);
        v_add(&t, &fl, &ad, line);
    }
    *r = t;
    r->ty = (uint8_t)ty;
}

/* value of type ty from a: implicit int -> float allowed */
static void v_assignable(struct val *r, const struct val *a, int ty, int line)
{
    if (a->ty == ty) { *r = *a; return; }
    if (rows_of(a->ty) == rows_of(ty) && cols_of(a->ty) == cols_of(ty) && kind_of(ty) == K_F &&
        kind_of(a->ty) == K_I) {
        *r = *a;
        r->ty = (uint8_t)ty;
        return;
    }
    fail_s(line, "type mismatch: %s expected", tname(ty));
}

/* ---- select: c ? t : e with c a scalar 0 / 1 ----
 * e + c * (t - e); when t was computed as e + x this is e + c * x (one mad), and when e is
 * t + x it is e - c * x. Both sides are computed: a select of an infinite or NaN value from
 * the side not taken gives NaN (0 * inf). */
static bool add_of(const struct opnd *o, const struct opnd *base, struct opnd *x)
{
    const struct ins *d = def_of(o);
    if (!d || d->op != OP_ADD || o->neg)
        return false;
    for (int k = 0; k < 2; k++) {
        struct opnd a = through(o, &d->s[k]);
        if (o_same(&a, base) && a.neg == base->neg && !gles_memcmp(a.sw, base->sw, 4)) {
            *x = through(o, &d->s[1 - k]);
            return true;
        }
    }
    return false;
}

static void sel_col(struct opnd *out, int n, const struct val *c, const struct val *t, const struct val *e)
{
    const int col = 0;
    struct opnd co = vop(c, 0, n);
    struct opnd to = vop(t, col, n), eo = vop(e, col, n), x;
    int vr = new_vreg(n), m = (1 << n) - 1;
    if (v_isk_all(e, 0)) {
        emit(OP_MUL, DK_VREG, vr, m, 2, to, co, zop);
    } else if (v_isk_all(t, 0)) {
        co.neg ^= 1;
        emit(OP_MAD, DK_VREG, vr, m, 3, co, eo, eo);
    } else if (!t->isk && add_of(&to, &eo, &x)) {
        emit(OP_MAD, DK_VREG, vr, m, 3, co, x, eo);
    } else if (!e->isk && add_of(&eo, &to, &x)) {
        co.neg ^= 1;
        emit(OP_MAD, DK_VREG, vr, m, 3, co, x, eo);
    } else if (t->isk && e->isk) {
        float d[4], k[4];
        for (int i = 0; i < n; i++) {
            d[i] = kc(t, col, i) - kc(e, col, i);
            k[i] = kc(e, col, i);
        }
        struct opnd dop = lit_op(d, n);
        emit(OP_MAD, DK_VREG, vr, m, 3, co, dop, lit_op(k, n));
    } else {
        int dv = new_vreg(n);
        eo.neg ^= 1;
        emit(OP_ADD, DK_VREG, dv, m, 2, to, eo, zop);
        eo.neg ^= 1;
        emit(OP_MAD, DK_VREG, vr, m, 3, co, mk_op(O_VREG, dv, n), eo);
    }
    *out = mk_op(O_VREG, vr, n);
}

NOINL static void v_select(struct val *r, const struct val *c, const struct val *t, const struct val *e, int line)
{
    (void)line;
    if (v_eq(t, e)) { *r = *t; return; }
    if (c->isk) { *r = c->u.k[0] != 0 ? *t : *e; return; }
    int ty = t->ty;
    struct val res;
    gles_memset(&res, 0, sizeof(res));
    res.ty = (uint8_t)ty;
    for (int col = 0; col < cols_of(ty); col++) {
        struct val tc = *t, ec = *e;
        if (is_mat(ty)) { v_col(&tc, t, col); v_col(&ec, e, col); }
        sel_col(&res.u.c[col], rows_of(ty), c, &tc, &ec);
    }
    *r = res;
}

/* =====================================================================
 * code generation: symbols, slots, statements
 * ===================================================================== */
static int find_sym(int name)
{
    for (int i = S.nsym - 1; i >= 0; i--)
        if (S.sym[i].name == name)
            return i;
    return -1;
}

static struct sym *add_sym(int name, int cls, int ty, int line)
{
    if (S.nsym >= MAXSYM)
        fail_msg(line, "too many symbols");
    struct sym *s = &S.sym[S.nsym++];
    gles_memset(s, 0, sizeof(*s));
    s->name = (uint16_t)name;
    s->cls = (uint8_t)cls;
    s->ty = (uint8_t)ty;
    return s;
}

static int new_slots(int n, int ty, int line)
{
    if (S.nslot + n > MAXSLOT)
        fail_msg(line, "too many variables");
    int s = S.nslot;
    for (int i = 0; i < n; i++) {
        v_const1(&S.slot[s + i], ty, 0);
        S.written[s + i] = 0;
    }
    S.nslot += n;
    return s;
}

static void set_slot(int s, const struct val *v)
{
    if (S.branch_depth) {
        /* inside a run-time if: the old value is kept for the merge */
        if (S.nj >= MAXJ)
            FAIL("too many assignments in conditional code");
        S.j[S.nj].slot = (int16_t)s;
        S.j[S.nj].v = S.slot[s];
        S.nj++;
    }
    S.slot[s] = *v;
    S.written[s] = 1;
}

static struct val *gx(int n);
static int gen_stmt(int s);
static int gen_list(int first);

static int const_int(int n, const char *what)
{
    int mark = S.nval;
    struct val *v = gx(n);
    if (!v->isk || comps_of(v->ty) != 1 || kind_of(v->ty) != K_I)
        fail_s(ND(n).line, "%s must be a constant integer expression", what);
    int r = (int)v->u.k[0];
    S.nval = mark;
    return r;
}

/* ---- uniforms and attributes ---- */
static void v_uniform(struct val *r, int u, int regoff, int ver, bool rel)
{
    struct uinfo *ui = &S.uni[u];
    gles_memset(r, 0, sizeof(*r));
    r->ty = ui->ty;
    for (int c = 0; c < cols_of(ui->ty); c++) {
        r->u.c[c] = mk_op(rel ? O_UREL : O_UREF, u << 8 | (regoff + c), rows_of(ui->ty));
        r->u.c[c].ver = (uint16_t)ver;
    }
}

/* address-register version for the index value (scaled by regs) */
static int arl_version(const struct val *idx, int regs, int line)
{
    struct opnd key = vop(idx, 0, 1);
    for (int v = 0; v < S.narl; v++)
        if (S.arl[v].regs == regs && o_same(&S.arl[v].key, &key) && S.arl[v].key.neg == key.neg &&
            S.arl[v].key.sw[0] == key.sw[0])
            return v;
    if (S.narl >= MAXVER)
        fail_msg(line, "too many run-time array indices");
    struct val s = *idx;
    s.ty = T_FLOAT;
    if (regs > 1) {
        struct val k;
        v_const1(&k, T_FLOAT, (float)regs);
        v_mulc(&s, idx, &k, line);
        s.ty = T_FLOAT;
    }
    struct arlent *a = &S.arl[S.narl];
    a->key = key;
    a->regs = (uint8_t)regs;
    a->src = vop(&s, 0, 1);
    return S.narl++;
}

/* ---- lvalues ---- */
struct lref { int slot, ty, col, n; uint8_t comp[4]; };

static int swizzle_sel(int name, int n, uint8_t *sel, int line)
{
    const char *s = nm(name);
    int len = slen(s), set = -1;
    static const char *const sets[3] = { "xyzw", "rgba", "stpq" };
    if (len < 1 || len > 4)
        fail_s(line, "invalid swizzle '%s'", s);
    for (int i = 0; i < len; i++) {
        int found = -1, fs = -1;
        for (int k = 0; k < 3 && found < 0; k++)
            for (int l = 0; l < 4; l++)
                if (sets[k][l] == s[i]) { found = l; fs = k; break; }
        if (found < 0 || (set >= 0 && fs != set))
            fail_s(line, "invalid swizzle '%s'", s);
        set = fs;
        if (found >= n)
            fail_s(line, "swizzle '%s' selects a component the vector does not have", s);
        sel[i] = (uint8_t)found;
    }
    return len;
}

NOINL static void lres(int n, struct lref *L)
{
    struct node *x = &ND(n);
    S.cur_line = x->line;
    if (x->kind == N_ID) {
        int si = find_sym(x->v.i);
        if (si < 0)
            fail_s(x->line, "undeclared identifier '%s'", nm(x->v.i));
        struct sym *s = &S.sym[si];
        if (s->cls == C_NOSUP)
            fail_s(x->line, "'%s' is not available: no point-size output on this GPU (use glPointSize)", nm(x->v.i));
        if ((s->cls != C_VAR && s->cls != C_OUT) || s->ro)
            fail_s(x->line, "'%s' cannot be assigned", nm(x->v.i));
        if (s->alen)
            fail_s(x->line, "array '%s' cannot be assigned as a whole", nm(x->v.i));
        L->slot = s->ref;
        L->ty = s->ty;
        L->col = -1;
        L->n = 0;
        return;
    }
    if (x->kind == N_IDX) {
        struct node *b = &ND(x->a);
        if (b->kind == N_ID) {
            int si = find_sym(b->v.i);
            if (si >= 0 && S.sym[si].alen) {
                struct sym *s = &S.sym[si];
                if ((s->cls != C_VAR && s->cls != C_OUT) || s->ro)
                    fail_s(x->line, "'%s' cannot be assigned", nm(b->v.i));
                int i = const_int(x->b, "an array index of an assigned array");
                if (i < 0 || i >= s->alen)
                    fail_d(x->line, "array index %d out of range", i);
                L->slot = s->ref + i;
                L->ty = s->ty;
                L->col = -1;
                L->n = 0;
                return;
            }
        }
        lres(x->a, L);
        if (L->n)
            fail_msg(x->line, "cannot index a swizzle");
        int i = const_int(x->b, "a vector or matrix index of an assignment");
        if (is_mat(L->ty) && L->col < 0) {
            if (i < 0 || i >= cols_of(L->ty))
                fail_d(x->line, "matrix column %d out of range", i);
            L->col = i;
            L->ty = TY(K_F, rows_of(L->ty));
            return;
        }
        if (comps_of(L->ty) == 1 || i < 0 || i >= rows_of(L->ty))
            fail_msg(x->line, "invalid index");
        L->n = 1;
        L->comp[0] = (uint8_t)i;
        L->ty = TY(kind_of(L->ty), 1);
        return;
    }
    if (x->kind == N_FLD) {
        lres(x->a, L);
        if (is_mat(L->ty) && L->col < 0)
            fail_msg(x->line, "a matrix has no fields");
        if (comps_of(L->ty) == 1 && !L->n)
            fail_msg(x->line, "scalars cannot be swizzled in GLSL ES 1.00");
        uint8_t sel[4];
        int len = swizzle_sel(x->v.i, L->n ? L->n : rows_of(L->ty), sel, x->line);
        for (int i = 0; i < len; i++)
            for (int k = 0; k < i; k++)
                if (sel[i] == sel[k])
                    fail_msg(x->line, "a swizzle with repeated components cannot be assigned");
        uint8_t comp[4];
        for (int i = 0; i < len; i++)
            comp[i] = L->n ? L->comp[sel[i]] : sel[i];
        gles_memcpy(L->comp, comp, sizeof(comp));
        L->n = len;
        L->ty = TY(kind_of(L->ty), len);
        return;
    }
    fail_msg(x->line, "not an lvalue");
}

/* the value an lref names */
NOINL static void lread(struct val *r, const struct lref *L)
{
    const struct val *v = &S.slot[L->slot];
    struct val col;
    if (L->col >= 0) { v_col(&col, v, L->col); v = &col; }
    if (!L->n) { *r = *v; if (L->col >= 0) r->ty = (uint8_t)TY(K_F, rows_of(v->ty)); return; }
    struct csrc cs[4];
    for (int i = 0; i < L->n; i++)
        comp_src(&cs[i], v, L->comp[i]);
    build_vec(r, L->ty, cs, L->n);
}

NOINL static void lstore(const struct lref *L, const struct val *nv, int line)
{
    struct val v;
    v_assignable(&v, nv, L->ty, line);
    struct val cur = S.slot[L->slot], tgt;
    if (L->col < 0 && !L->n) {
        set_slot(L->slot, &v);
        return;
    }
    struct val base;
    if (L->col >= 0) v_col(&base, &cur, L->col); else base = cur;
    if (L->n) {
        int rows = rows_of(base.ty);
        struct csrc cs[4];
        for (int i = 0; i < rows; i++) {
            int k = -1;
            for (int j = 0; j < L->n; j++)
                if (L->comp[j] == i) k = j;
            if (k >= 0) comp_src(&cs[i], &v, k);
            else comp_src(&cs[i], &base, i);
        }
        build_vec(&tgt, base.ty, cs, rows);
    } else {
        tgt = v;
    }
    if (L->col >= 0) {
        if (cur.isk && tgt.isk) {
            gles_memcpy(&cur.u.k[L->col * rows_of(cur.ty)], tgt.u.k, sizeof(float) * (size_t)rows_of(cur.ty));
        } else {
            v_force(&cur);
            v_force(&tgt);
            cur.u.c[L->col] = tgt.u.c[0];
        }
        set_slot(L->slot, &cur);
    } else {
        tgt.ty = cur.ty;
        set_slot(L->slot, &tgt);
    }
}

/* =====================================================================
 * built-in functions
 * ===================================================================== */
enum {
    B_RADIANS, B_DEGREES, B_SIN, B_COS, B_TAN, B_POW, B_EXP, B_LOG, B_EXP2, B_LOG2, B_SQRT,
    B_INVSQRT, B_ABS, B_SIGN, B_FLOOR, B_CEIL, B_FRACT, B_MOD, B_MIN, B_MAX, B_CLAMP, B_MIX,
    B_STEP, B_SMOOTH, B_LENGTH, B_DIST, B_DOT, B_CROSS, B_NORM, B_FACEF, B_REFLECT,
    B_MCM, B_LT, B_LE, B_GT, B_GE, B_EQ, B_NE, B_ANY, B_ALL, B_NOT, B_COUNT
};
static const char *const builtin_names[] = {
    "radians", "degrees", "sin", "cos", "tan", "pow", "exp", "log", "exp2", "log2", "sqrt",
    "inversesqrt", "abs", "sign", "floor", "ceil", "fract", "mod", "min", "max", "clamp", "mix",
    "step", "smoothstep", "length", "distance", "dot", "cross", "normalize", "faceforward", "reflect",
    "matrixCompMult", "lessThan", "lessThanEqual", "greaterThan", "greaterThanEqual", "equal",
    "notEqual", "any", "all", "not",
};
static const char *const unsupported_builtins[] = {
    "asin", "acos", "atan", "refract", "texture2D", "texture2DProj", "texture2DLod",
    "texture2DProjLod", "textureCube", "textureCubeLod", "dFdx", "dFdy", "fwidth",
};

static int builtin_id(int name)
{
    const char *s = nm(name);
    for (int i = 0; i < B_COUNT; i++) {
        const char *b = builtin_names[i];
        int k = 0;
        while (b[k] && b[k] == s[k]) k++;
        if (!b[k] && !s[k])
            return i;
    }
    return -1;
}

static bool is_builtin_name(int id)
{
    if (builtin_id(id) >= 0)
        return true;
    for (unsigned i = 0; i < sizeof(unsupported_builtins) / sizeof(unsupported_builtins[0]); i++) {
        const char *b = unsupported_builtins[i], *s = nm(id);
        int k = 0;
        while (b[k] && b[k] == s[k]) k++;
        if (!b[k] && !s[k])
            return true;
    }
    return false;
}

/* sin(x) (cosine with quarter = 1): x reduced to [-pi, pi) by frc, then y * P(y^2) (minimax,
 * degree 11, error below 1e-6 on the interval) */
NOINL static void v_sincos(struct val *r, const struct val *x, bool cosine, int line)
{
    if (x->isk) {
        float k[16];
        for (int i = 0; i < comps_of(x->ty); i++)
            k[i] = (float)(cosine ? m_cos(x->u.k[i]) : m_sin(x->u.k[i]));
        v_const(r, x->ty, k);
        return;
    }
    static const float coef[6] = { 0.99999958276748657f, -0.16666553914546967f, 0.0083324080333113670f,
                                   -0.00019808762590400875f, 2.6998475277650870e-06f, -2.0367217246075597e-08f };
    int ty = TY(K_F, TN(x->ty)), n = TN(x->ty);
    float red[4] = { 0.15915494309189535f, cosine ? 0.75f : 0.5f, 6.2831853071795865f, -3.1415926535897932f };
    struct opnd ro[4], c1[4], c2[2];
    lit_multi(red, 4, ro);
    float g1[4] = { coef[5], coef[4], coef[3], coef[2] }, g2[2] = { coef[1], coef[0] };
    lit_multi(g1, 4, c1);
    lit_multi(g2, 2, c2);
    struct val u, f, y, y2, p;
    v_new(&u, ty);
    emit(OP_MAD, DK_VREG, u.u.c[0].idx, (1 << n) - 1, 3, vop(x, 0, n), ro[0], ro[1]);
    v_frc(&f, &u);
    v_new(&y, ty);
    emit(OP_MAD, DK_VREG, y.u.c[0].idx, (1 << n) - 1, 3, vop(&f, 0, n), ro[2], ro[3]);
    v_mulc(&y2, &y, &y, line);
    v_new(&p, ty);
    emit(OP_MAD, DK_VREG, p.u.c[0].idx, (1 << n) - 1, 3, vop(&y2, 0, n), c1[0], c1[1]);
    for (int k = 2; k < 6; k++) {
        struct val q;
        v_new(&q, ty);
        emit(OP_MAD, DK_VREG, q.u.c[0].idx, (1 << n) - 1, 3, vop(&p, 0, n), vop(&y2, 0, n),
             k < 4 ? c1[k] : c2[k - 4]);
        p = q;
    }
    v_mulc(r, &p, &y, line);
}

static void need_float(const struct val *v, int line)
{
    if (kind_of(v->ty) == K_B || is_mat(v->ty))
        fail_msg(line, "argument of a wrong type");
}

static void v_sign(struct val *r, const struct val *x, int ty, int line)
{
    struct val z, p, q;
    v_const1(&z, T_FLOAT, 0);
    v_lw(&p, OP_SLT, ty, 2, &z, x, NULL);
    v_lw(&q, OP_SLT, ty, 2, x, &z, NULL);
    v_sub(r, &p, &q, line);
}

static void v_length(struct val *r, const struct val *a, int line)
{
    struct val d, s;
    if (comps_of(a->ty) == 1) {
        struct val z;
        v_const1(&z, T_FLOAT, 0);
        struct val na;
        v_neg(&na, a);
        v_minmax(r, OP_MAX, a, &na, line);
        r->ty = T_FLOAT;
        return;
    }
    v_dot(&d, a, a, line);
    v_sc(&s, OP_RSQ, &d);
    v_sc(r, OP_RCP, &s);
}

NOINL static void gen_builtin(struct val *r, int id, struct val **a, int na, int line)
{
    static const uint8_t nargs[B_COUNT] = {
        1, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 2, 3, 1, 2, 2, 2, 1, 3, 2,
        2, 2, 2, 2, 2, 2, 2, 1, 1, 1,
    };
    if (na != nargs[id])
        fail_s(line, "wrong number of arguments to '%s'", builtin_names[id]);
    struct val t, u, w;
    int ty = a[0]->ty;
    if (id < B_MCM) {
        /* genType: the widest float argument (step and smoothstep take float edges) */
        int n = 1;
        for (int k = 0; k < na; k++) {
            need_float(a[k], line);
            if (TN(a[k]->ty) > n) n = TN(a[k]->ty);
        }
        for (int k = 0; k < na; k++)
            if (TN(a[k]->ty) != n && TN(a[k]->ty) != 1)
                fail_s(line, "argument sizes of '%s' do not match", builtin_names[id]);
        ty = TY(K_F, n);
    }
    /* float form: the arguments as float values */
    struct val *x = a[0], *y = na > 1 ? a[1] : NULL, *z = na > 2 ? a[2] : NULL;
    switch (id) {
    case B_RADIANS: v_const1(&t, T_FLOAT, 0.017453292519943295f); v_mulc(r, x, &t, line); break;
    case B_DEGREES: v_const1(&t, T_FLOAT, 57.295779513082321f); v_mulc(r, x, &t, line); break;
    case B_SIN: v_sincos(r, x, false, line); break;
    case B_COS: v_sincos(r, x, true, line); break;
    case B_TAN: v_sincos(&t, x, false, line); v_sincos(&u, x, true, line); v_div(r, &t, &u, line); break;
    case B_POW: v_sc(&t, OP_LG2, x); v_mulc(&u, &t, y, line); u.ty = (uint8_t)ty; v_sc(r, OP_EX2, &u); break;
    case B_EXP: v_const1(&t, T_FLOAT, 1.4426950408889634f); v_mulc(&u, x, &t, line); v_sc(r, OP_EX2, &u); break;
    case B_LOG: v_sc(&u, OP_LG2, x); v_const1(&t, T_FLOAT, 0.69314718055994531f); v_mulc(r, &u, &t, line); break;
    case B_EXP2: v_sc(r, OP_EX2, x); break;
    case B_LOG2: v_sc(r, OP_LG2, x); break;
    case B_SQRT: v_sc(&t, OP_RSQ, x); v_sc(r, OP_RCP, &t); break;
    case B_INVSQRT: v_sc(r, OP_RSQ, x); break;
    case B_ABS: v_neg(&t, x); v_minmax(r, OP_MAX, x, &t, line); break;
    case B_SIGN: v_sign(r, x, ty, line); break;
    case B_FLOOR: v_floor(r, x, line); break;
    case B_CEIL: v_neg(&t, x); v_frc(&u, &t); v_add(r, x, &u, line); break;
    case B_FRACT: v_frc(r, x); break;
    case B_MOD: {
        struct val q, fl;
        v_div(&q, x, y, line);
        q.ty = (uint8_t)ty;
        v_floor(&fl, &q, line);
        v_neg(&t, y);
        v_mad(r, &t, &fl, x, line);
        break;
    }
    case B_MIN: v_minmax(r, OP_MIN, x, y, line); break;
    case B_MAX: v_minmax(r, OP_MAX, x, y, line); break;
    case B_CLAMP: v_minmax(&t, OP_MAX, x, y, line); v_minmax(r, OP_MIN, &t, z, line); break;
    case B_MIX: v_sub(&t, y, x, line); v_mad(r, z, &t, x, line); break;
    case B_STEP: v_lw(r, OP_SGE, ty, 2, y, x, NULL); break;
    case B_SMOOTH: {
        struct val d, s, n, c, one, zero, k3, km2, p;
        v_sub(&d, y, x, line);
        v_rcp(&s, &d);
        v_sub(&n, z, x, line);
        v_mulc(&t, &n, &s, line);
        t.ty = (uint8_t)ty;
        v_const1(&zero, T_FLOAT, 0);
        v_const1(&one, T_FLOAT, 1);
        v_minmax(&u, OP_MAX, &t, &zero, line);
        v_minmax(&c, OP_MIN, &u, &one, line);
        v_const1(&k3, T_FLOAT, 3);
        v_const1(&km2, T_FLOAT, -2);
        v_mad(&p, &c, &km2, &k3, line);
        v_mulc(&w, &c, &c, line);
        v_mulc(r, &w, &p, line);
        break;
    }
    case B_LENGTH: v_length(r, x, line); break;
    case B_DIST: v_sub(&t, x, y, line); v_length(r, &t, line); break;
    case B_DOT:
        if (TN(x->ty) != TN(y->ty))
            fail_msg(line, "dot: arguments of different sizes");
        v_dot(r, x, y, line);
        break;
    case B_CROSS:
        if (TN(x->ty) != 3 || TN(y->ty) != 3)
            fail_msg(line, "cross needs two vec3");
        if (x->isk && y->isk) {
            float k[3] = { x->u.k[1] * y->u.k[2] - x->u.k[2] * y->u.k[1], x->u.k[2] * y->u.k[0] - x->u.k[0] * y->u.k[2],
                           x->u.k[0] * y->u.k[1] - x->u.k[1] * y->u.k[0] };
            v_const(r, TY(K_F, 3), k);
        } else {
            /* x.yzx * y.zxy - y.yzx * x.zxy */
            static const uint8_t s1[3] = { 1, 2, 0 }, s2[3] = { 2, 0, 1 };
            struct opnd ox = vop(x, 0, 3), oy = vop(y, 0, 3);
            struct opnd a1 = ox, b1 = oy, a2 = oy, b2 = ox;
            for (int i = 0; i < 3; i++) {
                a1.sw[i] = ox.sw[s1[i]]; b1.sw[i] = oy.sw[s2[i]];
                a2.sw[i] = oy.sw[s1[i]]; b2.sw[i] = ox.sw[s2[i]];
            }
            struct val m, res;
            v_new(&m, TY(K_F, 3));
            emit(OP_MUL, DK_VREG, m.u.c[0].idx, 7, 2, a2, b2, zop);
            v_new(&res, TY(K_F, 3));
            struct opnd mo = m.u.c[0];
            mo.neg = 1;
            emit(OP_MAD, DK_VREG, res.u.c[0].idx, 7, 3, a1, b1, mo);
            *r = res;
        }
        break;
    case B_NORM:
        if (comps_of(x->ty) == 1) { v_sign(r, x, ty, line); break; }
        v_dot(&t, x, x, line);
        v_sc(&u, OP_RSQ, &t);
        v_mulc(r, x, &u, line);
        r->ty = (uint8_t)ty;
        break;
    case B_FACEF: {
        struct val d, c, m, zero, mul2, k;
        v_dot(&d, z, y, line);
        v_const1(&zero, T_FLOAT, 0);
        v_lw(&c, OP_SLT, T_FLOAT, 2, &d, &zero, NULL);
        v_const1(&mul2, T_FLOAT, 2);
        v_const1(&k, T_FLOAT, -1);
        v_mad(&m, &c, &mul2, &k, line);
        v_mulc(r, x, &m, line);
        break;
    }
    case B_REFLECT: {
        struct val d, d2, nn;
        v_dot(&d, y, x, line);
        v_add(&d2, &d, &d, line);
        v_neg(&nn, y);
        v_mad(r, &nn, &d2, x, line);
        r->ty = (uint8_t)ty;
        break;
    }
    case B_MCM:
        if (!is_mat(x->ty) || x->ty != y->ty)
            fail_msg(line, "matrixCompMult needs two matrices of one size");
        v_lw(r, OP_MUL, x->ty, 2, x, y, NULL);
        break;
    case B_LT: case B_LE: case B_GT: case B_GE: case B_EQ: case B_NE: {
        if (x->ty != y->ty || comps_of(x->ty) == 1 || is_mat(x->ty))
            fail_s(line, "'%s' needs two vectors of one type", builtin_names[id]);
        int bt = TY(K_B, TN(x->ty));
        if (id == B_LT) v_lw(r, OP_SLT, bt, 2, x, y, NULL);
        else if (id == B_GE) v_lw(r, OP_SGE, bt, 2, x, y, NULL);
        else if (id == B_GT) v_lw(r, OP_SLT, bt, 2, y, x, NULL);
        else if (id == B_LE) v_lw(r, OP_SGE, bt, 2, y, x, NULL);
        else {
            v_lw(&t, OP_SGE, bt, 2, x, y, NULL);
            v_lw(&u, OP_SGE, bt, 2, y, x, NULL);
            v_mulc(&w, &t, &u, line);
            if (id == B_NE) {
                struct val one;
                v_const1(&one, T_FLOAT, 1);
                v_sub(r, &one, &w, line);
            } else {
                *r = w;
            }
        }
        r->ty = (uint8_t)bt;
        break;
    }
    case B_ANY: case B_ALL: {
        if (kind_of(x->ty) != K_B || comps_of(x->ty) == 1)
            fail_s(line, "'%s' needs a bvec", builtin_names[id]);
        struct val ones, s, lim;
        int n = TN(x->ty);
        v_const1(&ones, TY(K_F, n), 1);
        struct val xf = *x;
        xf.ty = (uint8_t)TY(K_F, n);
        v_dot(&s, &xf, &ones, line);
        if (id == B_ANY) {
            v_const1(&lim, T_FLOAT, 0);
            v_lw(r, OP_SLT, T_BOOL, 2, &lim, &s, NULL);
        } else {
            v_const1(&lim, T_FLOAT, (float)n);
            v_lw(r, OP_SGE, T_BOOL, 2, &s, &lim, NULL);
        }
        r->ty = T_BOOL;
        break;
    }
    case B_NOT: {
        if (kind_of(x->ty) != K_B || comps_of(x->ty) == 1)
            fail_msg(line, "'not' needs a bvec");
        struct val one, xf = *x;
        xf.ty = (uint8_t)TY(K_F, TN(x->ty));
        v_const1(&one, T_FLOAT, 1);
        v_sub(r, &one, &xf, line);
        r->ty = x->ty;
        break;
    }
    }
    if (id < B_LENGTH && id != B_MCM && !is_mat(r->ty))
        r->ty = (uint8_t)ty;
    if (id == B_LENGTH || id == B_DIST || id == B_DOT)
        r->ty = T_FLOAT;
}

/* =====================================================================
 * expressions
 * ===================================================================== */
NOINL static void gen_ctor(struct val *r, int ty, int args, int line)
{
    struct val *a[16];
    int na = 0, total = 0;
    for (int e = args; e >= 0; e = ND(e).next) {
        if (na >= 16)
            fail_msg(line, "too many constructor arguments");
        a[na] = gx(e);
        if (a[na]->ty == T_VOID || a[na]->ty == T_SAMPLER)
            fail_msg(line, "invalid constructor argument");
        total += comps_of(a[na]->ty);
        na++;
    }
    if (!na)
        fail_msg(line, "constructor without arguments");
    if (ty == T_VOID || ty == T_SAMPLER)
        fail_msg(line, "invalid constructor");
    int k = kind_of(ty), rows = rows_of(ty), cols = cols_of(ty), n = comps_of(ty);
    /* each argument converted to the component kind first */
    for (int i = 0; i < na; i++) {
        int at = a[i]->ty;
        int want = is_mat(at) ? at : TY(k == K_M ? K_F : k, TN(at));
        if (is_mat(ty) && !is_mat(at)) want = TY(K_F, TN(at));
        if (want != at) {
            struct val *c = vnew();
            v_convert(c, a[i], want, line);
            a[i] = c;
        }
    }
    if (!is_mat(ty)) {
        if (na == 1 && comps_of(a[0]->ty) == 1) {
            struct csrc cs[4];
            for (int i = 0; i < n; i++) comp_src(&cs[i], a[0], 0);
            build_vec(r, ty, cs, n);
            return;
        }
        if (na == 1 && is_mat(a[0]->ty) && n > 1)
            fail_msg(line, "vector constructor from a matrix");
        struct csrc cs[4];
        int got = 0;
        for (int i = 0; i < na; i++) {
            if (got >= n)
                fail_msg(line, "too many arguments to a constructor");
            for (int j = 0; j < comps_of(a[i]->ty) && got < n; j++)
                comp_src(&cs[got++], a[i], j);
        }
        if (got < n)
            fail_msg(line, "not enough data for the constructor");
        build_vec(r, ty, cs, n);
        return;
    }
    /* matrices */
    struct val res;
    if (na == 1 && comps_of(a[0]->ty) == 1) {
        /* diagonal */
        bool kk = a[0]->isk;
        if (kk) {
            float m[16];
            for (int c = 0; c < cols; c++)
                for (int i = 0; i < rows; i++)
                    m[c * rows + i] = c == i ? a[0]->u.k[0] : 0;
            v_const(r, ty, m);
            return;
        }
        gles_memset(&res, 0, sizeof(res));
        res.ty = (uint8_t)ty;
        for (int c = 0; c < cols; c++) {
            struct csrc cs[4];
            for (int i = 0; i < rows; i++) {
                if (i == c) comp_src(&cs[i], a[0], 0);
                else { gles_memset(&cs[i], 0, sizeof(cs[i])); cs[i].isk = 1; }
            }
            struct val col;
            build_vec(&col, TY(K_F, rows), cs, rows);
            v_force(&col);
            res.u.c[c] = col.u.c[0];
        }
        *r = res;
        return;
    }
    if (na == 1 && is_mat(a[0]->ty)) {
        const struct val *m = a[0];
        int mr = rows_of(m->ty);
        bool allk = m->isk;
        float km[16];
        gles_memset(&res, 0, sizeof(res));
        res.ty = (uint8_t)ty;
        for (int c = 0; c < cols; c++) {
            struct csrc cs[4];
            for (int i = 0; i < rows; i++) {
                if (c < mr && i < mr) {
                    struct val col;
                    v_col(&col, m, c);
                    comp_src(&cs[i], &col, i);
                } else {
                    gles_memset(&cs[i], 0, sizeof(cs[i]));
                    cs[i].isk = 1;
                    cs[i].k = c == i ? 1.0f : 0.0f;
                }
                if (allk) km[c * rows + i] = cs[i].k;
            }
            if (!allk) {
                struct val col;
                build_vec(&col, TY(K_F, rows), cs, rows);
                v_force(&col);
                res.u.c[c] = col.u.c[0];
            }
        }
        if (allk) v_const(r, ty, km); else *r = res;
        return;
    }
    if (total < n)
        fail_msg(line, "not enough data for the constructor");
    struct csrc all[16];
    int got = 0;
    for (int i = 0; i < na; i++) {
        if (is_mat(a[i]->ty))
            fail_msg(line, "a matrix argument must be the only one");
        if (got >= n)
            fail_msg(line, "too many arguments to a constructor");
        for (int j = 0; j < comps_of(a[i]->ty) && got < n; j++)
            comp_src(&all[got++], a[i], j);
    }
    bool allk = true;
    for (int i = 0; i < n; i++)
        if (!all[i].isk) allk = false;
    if (allk) {
        float km[16];
        for (int i = 0; i < n; i++) km[i] = all[i].k;
        v_const(r, ty, km);
        return;
    }
    gles_memset(&res, 0, sizeof(res));
    res.ty = (uint8_t)ty;
    for (int c = 0; c < cols; c++) {
        struct val col;
        build_vec(&col, TY(K_F, rows), &all[c * rows], rows);
        v_force(&col);
        res.u.c[c] = col.u.c[0];
    }
    *r = res;
}

/* matrix and vector products */
NOINL static void v_matmul(struct val *r, const struct val *a, const struct val *b, int line)
{
    int ta = a->ty, tb = b->ty;
    if (is_mat(ta) && is_mat(tb)) {
        if (ta != tb)
            fail_msg(line, "matrix sizes do not match");
        int n = TN(ta);
        struct val res;
        gles_memset(&res, 0, sizeof(res));
        res.ty = (uint8_t)ta;
        bool allk = true;
        float km[16];
        struct val cols[4];
        for (int c = 0; c < n; c++) {
            struct val bc;
            v_col(&bc, b, c);
            v_matmul(&cols[c], a, &bc, line);
            if (!cols[c].isk) allk = false;
        }
        for (int c = 0; c < n; c++) {
            if (allk) {
                gles_memcpy(&km[c * n], cols[c].u.k, sizeof(float) * (size_t)n);
            } else {
                v_force(&cols[c]);
                res.u.c[c] = cols[c].u.c[0];
            }
        }
        if (allk) v_const(r, ta, km); else *r = res;
        return;
    }
    if (is_mat(ta)) {
        /* M * v = sum_j column_j * v_j */
        int n = TN(ta);
        if (comps_of(tb) != n || is_mat(tb))
            fail_msg(line, "matrix * vector: sizes do not match");
        struct val acc, col, vj, t;
        v_col(&col, a, 0);
        v_comp(&vj, b, 0);
        v_mulc(&acc, &col, &vj, line);
        for (int j = 1; j < n; j++) {
            v_col(&col, a, j);
            v_comp(&vj, b, j);
            v_mad(&t, &col, &vj, &acc, line);
            acc = t;
        }
        *r = acc;
        r->ty = (uint8_t)TY(K_F, n);
        return;
    }
    /* v * M: component j = dot(v, column_j) */
    int n = TN(tb);
    if (comps_of(ta) != n)
        fail_msg(line, "vector * matrix: sizes do not match");
    if (a->isk && b->isk) {
        float k[4];
        for (int j = 0; j < n; j++) {
            k[j] = 0;
            for (int i = 0; i < n; i++)
                k[j] += a->u.k[i] * b->u.k[j * n + i];
        }
        v_const(r, TY(K_F, n), k);
        return;
    }
    if (n == 2) {
        struct csrc cs[2];
        struct val d[2], col;
        for (int j = 0; j < 2; j++) {
            v_col(&col, b, j);
            v_dot(&d[j], a, &col, line);
            comp_src(&cs[j], &d[j], 0);
        }
        build_vec(r, TY(K_F, 2), cs, 2);
        return;
    }
    struct val res;
    v_new(&res, TY(K_F, n));
    for (int j = 0; j < n; j++) {
        struct val col;
        v_col(&col, b, j);
        emit(n == 3 ? OP_DP3 : OP_DP4, DK_VREG, res.u.c[0].idx, 1 << j, 2, vop(a, 0, n), vop(&col, 0, n), zop);
    }
    *r = res;
}

static void need_bool(const struct val *v, int line)
{
    if (v->ty != T_BOOL)
        fail_msg(line, "a boolean expression is expected");
}

/* a == b over all components */
NOINL static void v_equal(struct val *r, const struct val *a, const struct val *b, int line)
{
    if (a->ty != b->ty && !(rows_of(a->ty) == rows_of(b->ty) && cols_of(a->ty) == cols_of(b->ty)))
        fail_msg(line, "== and != need operands of one type");
    if (a->isk && b->isk) {
        bool eq = true;
        for (int i = 0; i < comps_of(a->ty); i++)
            if (a->u.k[i] != b->u.k[i]) eq = false;
        v_const1(r, T_BOOL, eq ? 1.0f : 0.0f);
        return;
    }
    struct val acc;
    bool have = false;
    for (int c = 0; c < cols_of(a->ty); c++) {
        struct val ac = *a, bc = *b, ge1, ge2, e, s;
        if (is_mat(a->ty)) { v_col(&ac, a, c); v_col(&bc, b, c); }
        int n = rows_of(ac.ty);
        ac.ty = bc.ty = (uint8_t)TY(K_F, n);
        v_lw(&ge1, OP_SGE, ac.ty, 2, &ac, &bc, NULL);
        v_lw(&ge2, OP_SGE, ac.ty, 2, &bc, &ac, NULL);
        v_mulc(&e, &ge1, &ge2, line);
        if (n > 1) {
            struct val ones, lim, d;
            v_const1(&ones, TY(K_F, n), 1);
            v_dot(&d, &e, &ones, line);
            v_const1(&lim, T_FLOAT, (float)n);
            v_lw(&s, OP_SGE, T_FLOAT, 2, &d, &lim, NULL);
        } else {
            s = e;
        }
        if (have) { struct val t; v_mulc(&t, &acc, &s, line); acc = t; } else { acc = s; have = true; }
    }
    *r = acc;
    r->ty = T_BOOL;
}

static int find_func(int name, struct val **a, int na, int line)
{
    int best = -1;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int i = 0; i < S.nfn; i++) {
            struct func *f = &S.fn[i];
            if (f->name != name || f->np != na)
                continue;
            bool ok = true;
            for (int k = 0; k < na && ok; k++) {
                int want = f->pty[k], have = a[k]->ty;
                if (want == have) continue;
                if (pass && kind_of(want) == K_F && kind_of(have) == K_I && rows_of(want) == rows_of(have) &&
                    cols_of(want) == cols_of(have) && f->pq[k] != PQ_OUT && f->pq[k] != PQ_INOUT)
                    continue;
                ok = false;
            }
            if (ok) { best = i; break; }
        }
    if (best < 0) {
        bool any = false;
        for (int i = 0; i < S.nfn; i++)
            if (S.fn[i].name == name) any = true;
        fail_s(line, any ? "no overload of '%s' matches the arguments" : "undeclared function '%s'", nm(name));
    }
    return best;
}

NOINL static void gen_call(struct val *r, int n)
{
    struct node *x = &ND(n);
    int line = x->line, name = x->v.i;
    struct val *a[MAXPARAM + 4];
    int na = 0;
    int args[MAXPARAM + 4];
    for (int e = x->a; e >= 0; e = ND(e).next) {
        if (na >= MAXPARAM + 4)
            fail_msg(line, "too many arguments");
        args[na] = e;
        a[na++] = gx(e);
    }
    S.cur_line = line;
    int bid = builtin_id(name);
    if (bid >= 0) {
        gen_builtin(r, bid, a, na, line);
        return;
    }
    if (is_builtin_name(name)) {
        const char *s = nm(name);
        if (s[0] == 't' || s[0] == 'd' || s[0] == 'f')
            fail_s(line, "'%s' is not available in the vertex stage of this GPU", s);
        fail_s(line, "built-in function '%s' is not supported", s);
    }
    int fi = find_func(name, a, na, line);
    struct func *f = &S.fn[fi];
    if (f->body < 0)
        fail_s(line, "function '%s' is declared but not defined", nm(name));
    if (f->active)
        fail_s(line, "recursion is not supported ('%s')", nm(name));
    if (S.inline_depth >= MAXINLINE)
        fail_msg(line, "function calls nested too deep");
    /* lvalues of out / inout arguments, resolved before the call */
    struct lref L[MAXPARAM];
    for (int k = 0; k < na; k++)
        if (f->pq[k] == PQ_OUT || f->pq[k] == PQ_INOUT)
            lres(args[k], &L[k]);
    int sym0 = S.nsym, slot0 = S.nslot;
    int ret = new_slots(1, f->ret == T_VOID ? T_FLOAT : f->ret, line);
    int ps[MAXPARAM];
    for (int k = 0; k < na; k++) {
        ps[k] = new_slots(1, f->pty[k], line);
        if (f->pq[k] != PQ_OUT) {
            struct val v;
            v_assignable(&v, a[k], f->pty[k], line);
            S.slot[ps[k]] = v;
        }
    }
    for (int k = 0; k < na; k++)
        if (f->pname[k] != 0xffff) {
            struct sym *s = add_sym(f->pname[k], C_VAR, f->pty[k], line);
            s->ref = (uint16_t)ps[k];
            s->ro = f->pq[k] == PQ_CONST;
        }
    int o_func = S.func_lv, o_loops = S.loops_in_func, o_ret = S.retslot, o_rty = S.ret_ty;
    S.func_lv = S.nlv;
    S.loops_in_func = 0;
    S.retslot = ret;
    S.ret_ty = f->ret;
    S.inline_depth++;
    f->active = 1;
    gen_list(ND(f->body).a);
    f->active = 0;
    S.inline_depth--;
    S.func_lv = o_func;
    S.loops_in_func = o_loops;
    S.retslot = o_ret;
    S.ret_ty = o_rty;
    *r = S.slot[ret];
    if (f->ret == T_VOID)
        r->ty = T_VOID;
    struct val *outs[MAXPARAM];
    for (int k = 0; k < na; k++) {
        outs[k] = vnew();
        *outs[k] = S.slot[ps[k]];
    }
    S.nsym = sym0;
    S.nslot = slot0;
    for (int k = 0; k < na; k++)
        if (f->pq[k] == PQ_OUT || f->pq[k] == PQ_INOUT)
            lstore(&L[k], outs[k], line);
}

NOINL static void gen_index(struct val *r, int n)
{
    struct node *x = &ND(n);
    int line = x->line;
    struct node *b = &ND(x->a);
    if (b->kind == N_ID) {
        int si = find_sym(b->v.i);
        if (si >= 0 && S.sym[si].alen) {
            struct sym *s = &S.sym[si];
            struct val *iv = gx(x->b);
            if (kind_of(iv->ty) != K_I || comps_of(iv->ty) != 1)
                fail_msg(line, "an array index must be an int");
            if (s->cls == C_UNIF) {
                struct uinfo *u = &S.uni[s->ref];
                if (iv->isk) {
                    int i = (int)iv->u.k[0];
                    if (i < 0 || i >= u->count)
                        fail_d(line, "array index %d out of range", i);
                    v_uniform(r, s->ref, i * u->regs, 0, false);
                } else {
                    /* i + k with k constant: one address load for i, k in the offset */
                    int ix = x->b, off = 0;
                    if (ND(ix).kind == N_BIN && (ND(ix).op == '+' || ND(ix).op == '-')) {
                        struct val *kb = gx(ND(ix).b), *ka = ND(ix).op == '+' ? gx(ND(ix).a) : NULL;
                        if (kb->isk && kind_of(kb->ty) == K_I && comps_of(kb->ty) == 1) {
                            off = (int)kb->u.k[0] * (ND(ix).op == '+' ? 1 : -1);
                            ix = ND(ix).a;
                        } else if (ka && ka->isk && kind_of(ka->ty) == K_I && comps_of(ka->ty) == 1) {
                            off = (int)ka->u.k[0];
                            ix = ND(ix).b;
                        }
                    }
                    if (off < 0 || off * u->regs > 127) {
                        off = 0;
                        ix = x->b;
                    }
                    /* int(x) of a float: arl floors (the same for indices >= 0) */
                    struct node *in = &ND(ix);
                    const struct val *src = ix == x->b ? iv : gx(ix);
                    if (in->kind == N_CTOR && in->ty == T_INT && in->a >= 0 && ND(in->a).next < 0) {
                        struct val *f = gx(in->a);
                        if (f->ty == T_FLOAT) src = f;
                    }
                    int ver = arl_version(src, u->regs, line);
                    v_uniform(r, s->ref, off * u->regs, ver, true);
                }
                return;
            }
            if (!iv->isk)
                fail_msg(line, "only uniform arrays can be indexed by a run-time value");
            int i = (int)iv->u.k[0];
            if (i < 0 || i >= s->alen)
                fail_d(line, "array index %d out of range", i);
            *r = S.slot[s->ref + i];
            return;
        }
    }
    struct val *bv = gx(x->a);
    struct val *iv = gx(x->b);
    if (kind_of(iv->ty) != K_I || comps_of(iv->ty) != 1)
        fail_msg(line, "an index must be an int");
    if (is_mat(bv->ty)) {
        if (iv->isk) {
            int i = (int)iv->u.k[0];
            if (i < 0 || i >= cols_of(bv->ty))
                fail_d(line, "matrix column %d out of range", i);
            v_col(r, bv, i);
            return;
        }
        /* a uniform matrix with a run-time column: relative to a0 */
        if (!bv->isk && bv->u.c[0].kind == O_UREF) {
            int u = bv->u.c[0].idx >> 8, off = bv->u.c[0].idx & 0xff;
            int ver = arl_version(iv, 1, line);
            gles_memset(r, 0, sizeof(*r));
            r->ty = (uint8_t)TY(K_F, rows_of(bv->ty));
            r->u.c[0] = mk_op(O_UREL, u << 8 | off, rows_of(bv->ty));
            r->u.c[0].ver = (uint16_t)ver;
            return;
        }
        fail_msg(line, "only uniform matrices can be indexed by a run-time value");
    }
    if (comps_of(bv->ty) == 1)
        fail_msg(line, "a scalar cannot be indexed");
    if (!iv->isk)
        fail_msg(line, "vectors can only be indexed by a constant");
    int i = (int)iv->u.k[0];
    if (i < 0 || i >= rows_of(bv->ty))
        fail_d(line, "vector index %d out of range", i);
    v_comp(r, bv, i);
}

NOINL static void gen_binary(struct val *r, int op, struct val *a, struct val *b, int line)
{
    switch (op) {
    case '+': v_add(r, a, b, line); return;
    case '-': v_sub(r, a, b, line); return;
    case '*':
        if ((is_mat(a->ty) && comps_of(b->ty) > 1) || (is_mat(b->ty) && comps_of(a->ty) > 1)) {
            if (kind_of(a->ty) == K_B || kind_of(b->ty) == K_B)
                fail_msg(line, "arithmetic on booleans");
            v_matmul(r, a, b, line);
        } else {
            v_mulc(r, a, b, line);
        }
        return;
    case '/': v_div(r, a, b, line); return;
    case '<': case '>': case BOP(T_LE): case BOP(T_GE): {
        if (comps_of(a->ty) != 1 || comps_of(b->ty) != 1 || kind_of(a->ty) == K_B || kind_of(b->ty) == K_B)
            fail_msg(line, "relational operators need scalar operands (use lessThan() for vectors)");
        if (op == '<') v_lw(r, OP_SLT, T_BOOL, 2, a, b, NULL);
        else if (op == '>') v_lw(r, OP_SLT, T_BOOL, 2, b, a, NULL);
        else if (op == BOP(T_LE)) v_lw(r, OP_SGE, T_BOOL, 2, b, a, NULL);
        else v_lw(r, OP_SGE, T_BOOL, 2, a, b, NULL);
        r->ty = T_BOOL;
        return;
    }
    case BOP(T_EQ): v_equal(r, a, b, line); return;
    case BOP(T_NE): {
        struct val e, one;
        v_equal(&e, a, b, line);
        v_const1(&one, T_FLOAT, 1);
        e.ty = T_FLOAT;
        v_sub(r, &one, &e, line);
        r->ty = T_BOOL;
        return;
    }
    case BOP(T_AND): need_bool(a, line); need_bool(b, line); v_mulc(r, a, b, line); r->ty = T_BOOL; return;
    case BOP(T_OR): need_bool(a, line); need_bool(b, line); v_minmax(r, OP_MAX, a, b, line); r->ty = T_BOOL; return;
    case BOP(T_XOR): {
        need_bool(a, line);
        need_bool(b, line);
        struct val d;
        v_sub(&d, a, b, line);
        v_mulc(r, &d, &d, line);
        r->ty = T_BOOL;
        return;
    }
    }
    fail_msg(line, "unsupported operator");
}

static struct val *gx(int n)
{
    STACK_PROBE();
    struct node *x = &ND(n);
    int line = x->line;
    S.cur_line = line;
    struct val *r = vnew();
    switch (x->kind) {
    case N_FLT: v_const(r, T_FLOAT, &x->v.f); return r;
    case N_INT: { float f = (float)x->v.i; v_const(r, T_INT, &f); return r; }
    case N_BOOL: { float f = x->v.i ? 1.0f : 0.0f; v_const(r, T_BOOL, &f); return r; }
    case N_ID: {
        int si = find_sym(x->v.i);
        if (si < 0)
            fail_s(line, "undeclared identifier '%s'", nm(x->v.i));
        struct sym *s = &S.sym[si];
        if (s->cls == C_NOSUP)
            fail_s(line, "'%s' is not available: no point-size output on this GPU (use glPointSize)", nm(x->v.i));
        if (s->alen)
            fail_s(line, "array '%s' used without an index", nm(x->v.i));
        if (s->cls == C_UNIF) { v_uniform(r, s->ref, 0, 0, false); return r; }
        if (s->cls == C_ATTR) {
            gles_memset(r, 0, sizeof(*r));
            r->ty = s->ty;
            r->u.c[0] = mk_op(O_IN, s->ref, TN(s->ty));
            return r;
        }
        *r = S.slot[s->ref];
        r->ty = s->ty;
        return r;
    }
    case N_BIN: {
        int op = x->op;
        struct val *a = gx(x->a);
        if ((op == BOP(T_AND) || op == BOP(T_OR)) && a->isk) {
            need_bool(a, line);
            bool v = a->u.k[0] != 0;
            if ((op == BOP(T_AND) && !v) || (op == BOP(T_OR) && v)) { *r = *a; return r; }
            struct val *b = gx(x->b);
            need_bool(b, line);
            *r = *b;
            return r;
        }
        struct val *b = gx(x->b);
        S.cur_line = line;
        gen_binary(r, op, a, b, line);
        return r;
    }
    case N_UN: {
        struct val *a = gx(x->a);
        if (x->op == '-') {
            if (kind_of(a->ty) == K_B) fail_msg(line, "negation of a boolean");
            v_neg(r, a);
        } else if (x->op == '+') {
            *r = *a;
        } else {
            need_bool(a, line);
            struct val one;
            v_const1(&one, T_FLOAT, 1);
            v_sub(r, &one, a, line);
            r->ty = T_BOOL;
        }
        return r;
    }
    case N_ASG: {
        struct lref L;
        lres(x->a, &L);
        struct val *b = gx(x->b);
        S.cur_line = line;
        if (x->op == '=') {
            lstore(&L, b, line);
            v_assignable(r, b, L.ty, line);
            return r;
        }
        struct val cur;
        lread(&cur, &L);
        gen_binary(r, x->op, &cur, b, line);
        lstore(&L, r, line);
        return r;
    }
    case N_PRE: case N_POST: {
        struct lref L;
        lres(x->a, &L);
        struct val cur, one;
        lread(&cur, &L);
        if (kind_of(cur.ty) == K_B) fail_msg(line, "++ / -- on a boolean");
        v_const1(&one, TY(kind_of(cur.ty), 1), 1);
        if (x->op == '+') v_add(r, &cur, &one, line); else v_sub(r, &cur, &one, line);
        r->ty = cur.ty;
        lstore(&L, r, line);
        if (x->kind == N_POST) *r = cur;
        return r;
    }
    case N_CALL: gen_call(r, n); return r;
    case N_CTOR: gen_ctor(r, x->ty, x->a, line); return r;
    case N_IDX: gen_index(r, n); return r;
    case N_FLD: {
        struct val *a = gx(x->a);
        if (is_mat(a->ty))
            fail_msg(line, "a matrix has no fields (use [] for columns)");
        if (comps_of(a->ty) == 1)
            fail_msg(line, "scalars cannot be swizzled in GLSL ES 1.00");
        uint8_t sel[4];
        int len = swizzle_sel(x->v.i, rows_of(a->ty), sel, line);
        struct csrc cs[4];
        for (int i = 0; i < len; i++)
            comp_src(&cs[i], a, sel[i]);
        build_vec(r, TY(kind_of(a->ty), len), cs, len);
        return r;
    }
    case N_COND: {
        struct val *c = gx(x->a);
        need_bool(c, line);
        if (c->isk) {
            *r = *gx(c->u.k[0] != 0 ? x->b : x->c);
            return r;
        }
        struct val *t = gx(x->b), *e = gx(x->c);
        if (t->ty != e->ty) {
            struct val *tt = vnew();
            if (kind_of(t->ty) == K_I && kind_of(e->ty) == K_F) { v_assignable(tt, t, e->ty, line); t = tt; }
            else { v_assignable(tt, e, t->ty, line); e = tt; }
        }
        S.cur_line = line;
        v_select(r, c, t, e, line);
        return r;
    }
    case N_COMMA: gx(x->a); *r = *gx(x->b); return r;
    }
    fail_msg(line, "unsupported expression");
    return r;
}

/* ---- statements ---- */
NOINL static void gen_decl(int d, bool global)
{
    for (int v = ND(d).a; v >= 0; v = ND(v).next) {
        struct node *x = &ND(v);
        int line = x->line, ty = x->ty, q = x->q;
        S.cur_line = line;
        const char *name = nm(x->v.i);
        if (name[0] == 'g' && name[1] == 'l' && name[2] == '_')
            fail_s(line, "names beginning with gl_ are reserved ('%s')", name);
        if (ty == T_VOID)
            fail_msg(line, "variables cannot be void");
        if (ty == T_SAMPLER)
            fail_s(line, "samplers are not available: the vertex stage of this GPU has no texture lookups ('%s')", name);
        if (q == Q_VARY)
            fail_s(line, "varying '%s' has no consumer: there is no fragment stage; write gl_FrontColor, "
                   "gl_TexCoord[0..1] or gl_FogFactor", name);
        int alen = 0;
        if (x->a >= 0) {
            alen = const_int(x->a, "an array size");
            if (alen <= 0)
                fail_msg(line, "array size must be greater than zero");
            if (q == Q_ATTR)
                fail_msg(line, "attribute arrays are not allowed");
            if (x->b >= 0)
                fail_msg(line, "arrays cannot be initialised in GLSL ES 1.00");
        }
        if (q == Q_ATTR) {
            if (!global)
                fail_msg(line, "attributes are global");
            if (kind_of(ty) != K_F || is_mat(ty))
                fail_msg(line, "attributes are float, vec2, vec3 or vec4 here");
            if (x->b >= 0)
                fail_msg(line, "attributes cannot be initialised");
            if (S.nattr >= GLSL_MAX_ATTRIBS)
                fail_msg(line, "too many attributes (8)");
            struct ainfo *a = &S.attr[S.nattr];
            a->name = (uint16_t)x->v.i;
            a->ty = (uint8_t)ty;
            a->loc = -1;
            struct sym *s = add_sym(x->v.i, C_ATTR, ty, line);
            s->ref = (uint16_t)S.nattr++;
            continue;
        }
        if (q == Q_UNIF) {
            if (!global)
                fail_msg(line, "uniforms are global");
            if (x->b >= 0)
                fail_msg(line, "uniforms cannot be initialised in GLSL ES 1.00");
            if (S.nuni >= GLSL_MAX_UNIFORMS)
                fail_msg(line, "too many uniforms");
            struct uinfo *u = &S.uni[S.nuni];
            u->name = (uint16_t)x->v.i;
            u->ty = (uint8_t)ty;
            u->regs = (uint8_t)cols_of(ty);
            u->count = (uint16_t)alen;          /* 0: not an array */
            u->base = -1;
            if (u->regs * (alen ? alen : 1) > GLSL_MAX_CONST)
                fail_s(line, "uniform '%s' is larger than the constant file", name);
            struct sym *s = add_sym(x->v.i, C_UNIF, ty, line);
            s->ref = (uint16_t)S.nuni++;
            s->alen = (uint16_t)alen;
            continue;
        }
        struct val *init = NULL;
        if (x->b >= 0) {
            init = gx(x->b);
            S.cur_line = line;
            struct val *c = vnew();
            v_assignable(c, init, ty, line);
            init = c;
        }
        if (q == Q_CONST) {
            if (!init || !init->isk)
                fail_s(line, "const '%s' needs a constant initialiser", name);
        }
        int sl = new_slots(alen ? alen : 1, ty, line);
        if (init)
            S.slot[sl] = *init;
        struct sym *s = add_sym(x->v.i, C_VAR, ty, line);
        s->ref = (uint16_t)sl;
        s->alen = (uint16_t)alen;
        s->ro = q == Q_CONST;
    }
}

static struct jent *tl_push(int slot, const struct val *v)
{
    if (S.ntl >= MAXTL)
        FAIL("too many variables changed in conditional code");
    S.tl[S.ntl].slot = (int16_t)slot;
    S.tl[S.ntl].v = *v;
    return &S.tl[S.ntl++];
}

/* run the continuation (rest of the enclosing lists) down to and including level bottom */
static int run_cont(int bottom)
{
    STACK_PROBE();
    int lv = S.nlv - 1;
    for (;;) {
        int rest = S.lv_next[lv], par = S.lv_par[lv];
        if (rest >= 0) {
            /* names declared after that level's statement are not visible there */
            int keep = S.nsym, from = S.lv_sym[lv];
            int nst = keep - from;
            if (S.nstash + nst > MAXSYM)
                FAIL("conditional code nested too deep");
            gles_memcpy(&S.stash[S.nstash], &S.sym[from], sizeof(struct sym) * (size_t)nst);
            S.nstash += nst;
            S.nsym = from;
            int o_func = S.func_lv, o_loop = S.loop_lv;
            if (lv == S.func_lv) S.func_lv = S.nlv;
            if (lv == S.loop_lv) S.loop_lv = S.nlv;
            S.pend_par = par;
            int st = gen_list(rest);
            S.func_lv = o_func;
            S.loop_lv = o_loop;
            S.nstash -= nst;
            gles_memcpy(&S.sym[from], &S.stash[S.nstash], sizeof(struct sym) * (size_t)nst);
            S.nsym = keep;
            if (st != S_NORM)
                return st;
        }
        if (lv == bottom)
            return S_NORM;
        lv = par;
        if (lv < 0)
            FAIL("internal error: continuation");
    }
}

/* a branch of a run-time if: run it (with the continuation when cont), collect the changed
 * variables of the outer scope into the then/else list and undo the changes */
static int branch(int stmt, int cont_kind, int slot0, int *tl_start)
{
    int j0 = S.nj, mark = S.nval;
    *tl_start = S.ntl;
    int st = S_NORM;
    S.branch_depth++;
    if (stmt >= 0) {
        int sym0 = S.nsym, sl0 = S.nslot;
        st = gen_stmt(stmt);
        S.nsym = sym0;
        S.nslot = sl0;
    }
    if (st == S_NORM && cont_kind != S_NORM) {
        if (cont_kind == S_RET) {
            if (S.loops_in_func)
                FAIL("return under a run-time condition inside a loop is not supported");
            st = run_cont(S.func_lv);
            if (st == S_NORM) st = S_RET;
        } else {
            st = run_cont(S.loop_lv);
            if (st == S_NORM) st = S_CONT;
        }
    }
    S.branch_depth--;
    for (int k = j0; k < S.nj; k++) {
        int s = S.j[k].slot;
        if (s >= slot0)
            continue;
        bool seen = false;
        for (int t = *tl_start; t < S.ntl; t++)
            if (S.tl[t].slot == s) seen = true;
        if (!seen)
            tl_push(s, &S.slot[s]);
    }
    for (int k = S.nj - 1; k >= j0; k--)
        S.slot[S.j[k].slot] = S.j[k].v;
    S.nj = j0;
    (void)mark;
    return st;
}

static int gen_if_runtime(const struct val *c, int then_s, int else_s, int line)
{
    int slot0 = S.nslot, base = S.ntl;
    int ta, tb, ea, eb;
    int st1 = branch(then_s, S_NORM, slot0, &ta);
    tb = S.ntl;
    int st2 = branch(else_s, S_NORM, slot0, &ea);
    eb = S.ntl;
    if (st1 == S_BRK || st2 == S_BRK)
        fail_msg(line, "break under a run-time condition is not supported");
    if (st1 != S_NORM && st2 == S_NORM) {
        /* the then side ended the function or the iteration: the rest runs on the else side */
        S.ntl = ea;
        st2 = branch(else_s, st1, slot0, &ea);
        eb = S.ntl;
    } else if (st1 == S_NORM && st2 != S_NORM) {
        /* the then side runs again with the rest; the else list moves down first */
        int ne = eb - ea;
        for (int k = 0; k < ne; k++)
            S.tl[base + k] = S.tl[ea + k];
        ea = base;
        eb = base + ne;
        S.ntl = eb;
        st1 = branch(then_s, st2, slot0, &ta);
        tb = S.ntl;
    }
    if (st1 != st2)
        fail_msg(line, "return and continue mixed under run-time conditions");
    /* merge: every slot changed on either side */
    for (int pass = 0; pass < 2; pass++) {
        int from = pass ? ea : ta, to = pass ? eb : tb;
        for (int k = from; k < to; k++) {
            int s = S.tl[k].slot;
            if (pass) {
                bool done = false;
                for (int q = ta; q < tb; q++)
                    if (S.tl[q].slot == s) done = true;
                if (done) continue;
            }
            const struct val *tv = &S.slot[s], *ev = &S.slot[s];
            for (int q = ta; q < tb; q++) if (S.tl[q].slot == s) tv = &S.tl[q].v;
            for (int q = ea; q < eb; q++) if (S.tl[q].slot == s) ev = &S.tl[q].v;
            struct val m;
            int mark = S.nval;
            v_select(&m, c, tv, ev, line);
            m.ty = S.slot[s].ty;
            S.nval = mark;
            set_slot(s, &m);
        }
    }
    S.ntl = base;
    return st1;
}

static int gen_loop(int n)
{
    struct node *x = &ND(n);
    int line = x->line;
    int sym0 = S.nsym, sl0 = S.nslot;
    if (x->kind == N_FOR && x->a >= 0) {
        if (ND(x->a).kind == N_DECL) gen_decl(x->a, false);
        else gx(ND(x->a).a);
    }
    int o_loop = S.loop_lv;
    S.loops_in_func++;
    int st = S_NORM;
    for (int it = 0;; it++) {
        int mark = S.nval;
        if (x->b >= 0) {
            struct val *c = gx(x->b);
            need_bool(c, line);
            if (!c->isk)
                fail_msg(line, "loop conditions must fold to a constant (loops are unrolled)");
            if (c->u.k[0] == 0) { S.nval = mark; break; }
        }
        if (it >= MAXITER)
            fail_d(line, "loops are unrolled: more than %d iterations", MAXITER);
        S.nval = mark;
        int s0 = S.nsym, l0 = S.nslot;
        S.loop_lv = S.nlv;
        int body = x->d;
        st = gen_list(ND(body).kind == N_BLOCK ? ND(body).a : body);
        S.nsym = s0;
        S.nslot = l0;
        if (st == S_BRK) { st = S_NORM; break; }
        if (st == S_RET) break;
        st = S_NORM;
        if (x->c >= 0) {
            mark = S.nval;
            gx(x->c);
            S.nval = mark;
        }
    }
    S.loop_lv = o_loop;
    S.loops_in_func--;
    S.nsym = sym0;
    S.nslot = sl0;
    return st;
}

static int gen_stmt(int n)
{
    struct node *x = &ND(n);
    int line = x->line;
    S.cur_line = line;
    int mark = S.nval, st = S_NORM;
    switch (x->kind) {
    case N_BLOCK: {
        int s0 = S.nsym, l0 = S.nslot;
        st = gen_list(x->a);
        S.nsym = s0;
        S.nslot = l0;
        break;
    }
    case N_DECL: gen_decl(n, false); break;
    case N_EXPR: gx(x->a); break;
    case N_NOP: break;
    case N_IF: {
        struct val *c = gx(x->a);
        need_bool(c, line);
        if (c->isk) {
            int b = c->u.k[0] != 0 ? x->b : x->c;
            if (b >= 0) {
                int s0 = S.nsym, l0 = S.nslot;
                st = gen_stmt(b);
                S.nsym = s0;
                S.nslot = l0;
            }
        } else {
            st = gen_if_runtime(c, x->b, x->c, line);
        }
        break;
    }
    case N_FOR: case N_WHILE: st = gen_loop(n); break;
    case N_RET:
        if (x->a >= 0) {
            if (S.ret_ty == T_VOID)
                fail_msg(line, "a void function cannot return a value");
            struct val *v = gx(x->a), w;
            v_assignable(&w, v, S.ret_ty, line);
            set_slot(S.retslot, &w);
        } else if (S.ret_ty != T_VOID) {
            fail_msg(line, "return without a value");
        }
        st = S_RET;
        break;
    case N_BRK:
        if (S.loop_lv < 0 || !S.loops_in_func) fail_msg(line, "break outside a loop");
        st = S_BRK;
        break;
    case N_CONT:
        if (S.loop_lv < 0 || !S.loops_in_func) fail_msg(line, "continue outside a loop");
        st = S_CONT;
        break;
    default:
        fail_msg(line, "unsupported statement");
    }
    S.nval = mark;
    return st;
}

static int gen_list(int first)
{
    if (S.nlv >= MAXLEVEL)
        FAIL("statements nested too deep");
    int lv = S.nlv++;
    S.lv_par[lv] = S.pend_par != -2 ? S.pend_par : lv - 1;
    S.pend_par = -2;
    int st = S_NORM;
    for (int s = first; s >= 0; s = ND(s).next) {
        S.lv_next[lv] = ND(s).next;
        S.lv_sym[lv] = S.nsym;
        st = gen_stmt(s);
        if (st != S_NORM)
            break;
    }
    S.nlv--;
    return st;
}

/* =====================================================================
 * back end
 * ===================================================================== */
static void for_each_vreg_use(const struct ins *x, void (*f)(int vr, void *ctx), void *ctx)
{
    for (int k = 0; k < x->ns; k++) {
        const struct opnd *o = &x->s[k];
        if (o->kind == O_VREG) f(o->idx, ctx);
        if ((o->kind == O_UREL || o->kind == O_CR) && S.arl[o->ver].src.kind == O_VREG)
            f(S.arl[o->ver].src.idx, ctx);
    }
}

static void mark_needed(int vr, void *ctx) { ((uint8_t *)ctx)[vr] = 1; }

/* dead-code removal over the straight-line program */
static void dce(void)
{
    static uint8_t need[MAXVREG];
    gles_memset(need, 0, sizeof(need));
    for (int i = S.nins - 1; i >= 0; i--) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        if (x->dk == DK_VREG && !need[x->d]) { x->dk = DK_DEAD; continue; }
        for_each_vreg_use(x, mark_needed, need);
    }
}

static int count_uses(int vr)
{
    int n = 0;
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        for (int k = 0; k < x->ns; k++)
            if (x->s[k].kind == O_VREG && x->s[k].idx == vr) n++;
    }
    for (int v = 0; v < S.narl; v++)
        if (S.arl[v].src.kind == O_VREG && S.arl[v].src.idx == vr) n += 100;
    return n;
}

static bool reads_const_other(const struct ins *x, const struct opnd *c, int skip_vr)
{
    for (int k = 0; k < x->ns; k++) {
        const struct opnd *o = &x->s[k];
        if (o->kind == O_VREG && o->idx == skip_vr) continue;
        if (o_isconst(o) && !o_same(o, c)) return true;
    }
    return false;
}

/* mov V, X with V written once in full: uses of V read X */
static void copy_prop(void)
{
    for (int i = 0; i < S.nins; i++) {
        struct ins *m = &S.ins[i];
        if (m->dk != DK_VREG || m->op != OP_MOV) continue;
        int v = m->d;
        if (m->dmask != (1 << S.vr[v].n) - 1) continue;
        int defs = 0;
        for (int k = 0; k < S.nins; k++)
            if (S.ins[k].dk == DK_VREG && S.ins[k].d == v) defs++;
        if (defs != 1) continue;
        struct opnd X = m->s[0];
        if (X.kind == O_VREG && X.idx == v) continue;
        bool ok = true;
        if (o_isconst(&X))
            for (int k = i + 1; k < S.nins && ok; k++) {
                struct ins *u = &S.ins[k];
                if (u->dk == DK_DEAD) continue;
                bool uses = false;
                for (int s = 0; s < u->ns; s++)
                    if (u->s[s].kind == O_VREG && u->s[s].idx == v) uses = true;
                if (uses && reads_const_other(u, &X, v)) ok = false;
            }
        for (int a = 0; a < S.narl && ok; a++)
            if (S.arl[a].src.kind == O_VREG && S.arl[a].src.idx == v && o_isconst(&X))
                ok = false;
        if (!ok) continue;
        for (int k = i + 1; k < S.nins; k++) {
            struct ins *u = &S.ins[k];
            if (u->dk == DK_DEAD) continue;
            for (int s = 0; s < u->ns; s++) {
                struct opnd *o = &u->s[s];
                if (o->kind != O_VREG || o->idx != v) continue;
                struct opnd n = X;
                n.neg = (uint8_t)(X.neg ^ o->neg);
                for (int l = 0; l < 4; l++)
                    n.sw[l] = X.sw[o->sw[l] & 3];
                *o = n;
            }
        }
        for (int a = 0; a < S.narl; a++)
            if (S.arl[a].src.kind == O_VREG && S.arl[a].src.idx == v) {
                struct opnd n = X;
                n.neg = (uint8_t)(X.neg ^ S.arl[a].src.neg);
                for (int l = 0; l < 4; l++)
                    n.sw[l] = X.sw[S.arl[a].src.sw[l] & 3];
                S.arl[a].src = n;
            }
        m->dk = DK_DEAD;
    }
}

static bool op_eq(const struct opnd *a, const struct opnd *b, const uint8_t *comps, int nc)
{
    if (!o_same(a, b) || a->neg != b->neg)
        return false;
    for (int i = 0; i < nc; i++)
        if (a->sw[comps[i]] != b->sw[comps[i]])
            return false;
    return true;
}

static void replace_vreg(int from, int to)
{
    for (int k = 0; k < S.nins; k++) {
        struct ins *u = &S.ins[k];
        if (u->dk == DK_DEAD) continue;
        for (int s = 0; s < u->ns; s++)
            if (u->s[s].kind == O_VREG && u->s[s].idx == from) u->s[s].idx = (uint16_t)to;
    }
    for (int a = 0; a < S.narl; a++)
        if (S.arl[a].src.kind == O_VREG && S.arl[a].src.idx == from) S.arl[a].src.idx = (uint16_t)to;
}

/* common subexpressions: an instruction computing what an earlier one computed */
static void cse(void)
{
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk != DK_VREG || S.vr[x->d].defi != i) continue;
        uint8_t comps[4];
        int nc = 0, cl = op_class(x->op);
        for (int c = 0; c < 4; c++) {
            if (cl == CL_LW ? (x->dmask & (1 << c)) != 0 : cl == CL_D3 ? c < 3 : cl == CL_D4 ? 1 : c == 0)
                comps[nc++] = (uint8_t)c;
        }
        for (int j = 0; j < i; j++) {
            struct ins *y = &S.ins[j];
            if (y->dk != DK_VREG || S.vr[y->d].defi != j || y->op != x->op || y->ns != x->ns ||
                y->dmask != x->dmask || S.vr[y->d].n != S.vr[x->d].n)
                continue;
            bool same = true;
            for (int k = 0; k < x->ns && same; k++)
                same = op_eq(&x->s[k], &y->s[k], comps, nc);
            if (!same) continue;
            replace_vreg(x->d, y->d);
            x->dk = DK_DEAD;
            break;
        }
    }
}

/* add d, a, V with V = mul x, y used only here: mad d, x, y, a */
static void fuse_mad(void)
{
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD || x->op != OP_ADD) continue;
        for (int k = 0; k < 2; k++) {
            struct opnd *o = &x->s[k];
            if (o->kind != O_VREG || S.vr[o->idx].defi < 0) continue;
            struct ins *m = &S.ins[S.vr[o->idx].defi];
            if (m->dk != DK_VREG || m->op != OP_MUL || count_uses(o->idx) != 1) continue;
            struct opnd a = x->s[1 - k], p = through(o, &m->s[0]), q = through(o, &m->s[1]);
            q.neg = 0;
            p.neg = (uint8_t)(m->s[0].neg ^ m->s[1].neg ^ o->neg);
            /* one constant register per instruction */
            const struct opnd *cs[3] = { &p, &q, &a };
            const struct opnd *first = NULL;
            bool ok = true;
            for (int t = 0; t < 3; t++) {
                if (!o_isconst(cs[t])) continue;
                if (!first) first = cs[t];
                else if (!o_same(first, cs[t])) ok = false;
            }
            if (!ok) continue;
            x->op = OP_MAD;
            x->ns = 3;
            x->s[0] = p;
            x->s[1] = q;
            x->s[2] = a;
            m->dk = DK_DEAD;
            break;
        }
    }
}

/* mov oN, V where V feeds only this mov: V's instructions write oN directly */
static void retarget_outputs(void)
{
    for (int i = 0; i < S.nins; i++) {
        struct ins *m = &S.ins[i];
        if (m->dk != DK_OUT || m->op != OP_MOV || m->s[0].kind != O_VREG || m->s[0].neg) continue;
        int v = m->s[0].idx;
        bool ident = true;
        for (int l = 0; l < 4; l++)
            if ((m->dmask & (1 << l)) && m->s[0].sw[l] != l) ident = false;
        if (!ident || count_uses(v) != 1) continue;
        bool ok = true;
        for (int k = 0; k < i; k++) {
            struct ins *d = &S.ins[k];
            if (d->dk == DK_VREG && d->d == v && (d->dmask & ~m->dmask)) ok = false;
        }
        if (!ok) continue;
        for (int k = 0; k < i; k++) {
            struct ins *d = &S.ins[k];
            if (d->dk == DK_VREG && d->d == v) {
                d->dk = DK_OUT;
                d->d = m->d;
            }
        }
        m->dk = DK_DEAD;
    }
}

/* ---- register allocation (lanes of r0..r13) ---- */
static uint8_t reg_used[NREG];

static void live_last(int vr, void *ctx)
{
    int pos = *(int *)ctx;
    if (S.vr[vr].last < pos) S.vr[vr].last = (int16_t)pos;
}

static void vr_release(struct vreg *v)
{
    if (v->st != 1)
        return;
    for (int l = 0; l < v->n; l++)
        reg_used[v->reg] &= (uint8_t)~(1 << v->lane[l]);
    v->st = 2;
}

static void regalloc(void)
{
    gles_memset(reg_used, 0, sizeof(reg_used));
    for (int v = 0; v < S.nvr; v++) {
        S.vr[v].first = S.vr[v].last = -1;
        S.vr[v].st = 0;
    }
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        if (x->dk == DK_VREG && S.vr[x->d].first < 0) S.vr[x->d].first = (int16_t)i;
        for_each_vreg_use(x, live_last, &i);
        if (x->dk == DK_VREG && S.vr[x->d].last < i) S.vr[x->d].last = (int16_t)i;
    }
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        if (x->dk == DK_VREG && S.vr[x->d].first == i && S.vr[x->d].st == 0) {
            struct vreg *d = &S.vr[x->d];
            int n = d->n;
            /* a source of the same size whose last use is here hands its lanes over (a
             * plain copy from it then disappears) */
            int pick = -1;
            for (int k = 0; k < x->ns && pick < 0; k++) {
                const struct opnd *o = &x->s[k];
                if (o->kind == O_VREG && S.vr[o->idx].last == i && S.vr[o->idx].st == 1 && S.vr[o->idx].n == n)
                    pick = o->idx;
            }
            if (pick >= 0) {
                struct vreg *s = &S.vr[pick];
                d->reg = s->reg;
                gles_memcpy(d->lane, s->lane, 4);
                d->st = 1;
                s->st = 2;
                if (x->op == OP_MOV && x->s[0].kind == O_VREG && x->s[0].idx == pick && !x->s[0].neg) {
                    bool ident = true;
                    for (int l = 0; l < n; l++)
                        if ((x->dmask & (1 << l)) && x->s[0].sw[l] != l) ident = false;
                    if (ident) x->dk = DK_DEAD;
                }
            } else {
                /* sources dying here give their lanes back first (reads precede the write) */
                for (int k = 0; k < x->ns; k++) {
                    const struct opnd *o = &x->s[k];
                    if (o->kind == O_VREG && S.vr[o->idx].last == i)
                        vr_release(&S.vr[o->idx]);
                }
                int best = -1, bestfree = 5;
                for (int r = 0; r < NREG; r++) {
                    int fr = 0;
                    for (int l = 0; l < 4; l++) if (!(reg_used[r] & (1 << l))) fr++;
                    if (fr >= n && fr < bestfree) { best = r; bestfree = fr; }
                }
                if (best < 0)
                    fail_msg(x->line, "too many values live at once (the vertex processor has 14 temporaries)");
                d->reg = (uint8_t)best;
                int k = 0;
                for (int l = 0; l < 4 && k < n; l++)
                    if (!(reg_used[best] & (1 << l))) d->lane[k++] = (uint8_t)l;
                for (int l = 0; l < n; l++)
                    reg_used[best] |= (uint8_t)(1 << d->lane[l]);
                d->st = 1;
            }
        }
        /* everything whose last use is here (sources, arl sources, unread results) */
        for (int v = 0; v < S.nvr; v++)
            if (S.vr[v].last == i)
                vr_release(&S.vr[v]);
    }
}

/* ---- resource binding ---- */
static int lit_map[MAXLIT];

static void scan_used(const struct opnd *o)
{
    if (o->kind == O_UREF || o->kind == O_UREL) S.uni[o->idx >> 8].used = 1;
    if (o->kind == O_IN) S.attr[o->idx].used = 1;
    if (o->kind == O_LIT) lit_map[o->idx] = 1;
    if (o->kind == O_UREL) {
        const struct opnd *s = &S.arl[o->ver].src;
        if (s->kind == O_UREF || s->kind == O_UREL) S.uni[s->idx >> 8].used = 1;
        if (s->kind == O_IN) S.attr[s->idx].used = 1;
        if (s->kind == O_LIT) lit_map[s->idx] = 1;
    }
}

static void bind_resources(const struct glsl_binding *b, int nb, struct glsl_program *p)
{
    gles_memset(lit_map, 0, sizeof(lit_map));
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        for (int k = 0; k < x->ns; k++)
            scan_used(&x->s[k]);
    }
    int next = 0;
    for (int u = 0; u < S.nuni; u++) {
        struct uinfo *ui = &S.uni[u];
        int size = ui->regs * (ui->count ? ui->count : 1);
        if (ui->used) {
            ui->base = (int16_t)next;
            next += size;
        }
    }
    for (int l = 0; l < S.nlit; l++)
        lit_map[l] = lit_map[l] ? next++ : -1;
    if (next > GLSL_MAX_CONST)
        fail_d(S.cur_line, "the program needs %d constant registers (127 available)", next);
    p->nconst = next;
    for (int l = 0; l < S.nlit; l++)
        if (lit_map[l] >= 0)
            for (int k = 0; k < 4; k++)
                p->konst[lit_map[l]][k] = (S.litm[l] & (1 << k)) ? S.litv[l][k] : 0;
    for (int e = 0; e < S.nulit; e++) {
        struct uinfo *ui = &S.uni[S.ulit[e].ref >> 8];
        if (!ui->used)
            continue;
        int reg = ui->base + (S.ulit[e].ref & 0xff);
        for (int k = rows_of(ui->ty); k < 4; k++)
            if (S.ulit[e].used & (1 << k))
                p->konst[reg][k] = S.ulit[e].v[k];
    }
    /* attributes: bindings first, then the free locations in declaration order */
    uint8_t taken = 0;
    for (int a = 0; a < S.nattr; a++) {
        struct ainfo *ai = &S.attr[a];
        if (!ai->used) continue;
        for (int k = 0; k < nb; k++) {
            int n = slen(b[k].name);
            if (seqn(b[k].name, nm(ai->name), n) && b[k].loc >= 0 && b[k].loc < GLSL_MAX_ATTRIBS) {
                if (taken & (1 << b[k].loc))
                    fail_s(0, "two active attributes bound to one location ('%s')", nm(ai->name));
                ai->loc = (int8_t)b[k].loc;
                taken |= (uint8_t)(1 << b[k].loc);
            }
        }
    }
    for (int a = 0; a < S.nattr; a++) {
        struct ainfo *ai = &S.attr[a];
        if (!ai->used || ai->loc >= 0) continue;
        for (int l = 0; l < GLSL_MAX_ATTRIBS; l++)
            if (!(taken & (1 << l))) {
                ai->loc = (int8_t)l;
                taken |= (uint8_t)(1 << l);
                break;
            }
    }
}

static void resolve(struct opnd *o)
{
    switch (o->kind) {
    case O_LIT: o->kind = O_C; o->idx = (uint16_t)lit_map[o->idx]; break;
    case O_UREF: o->kind = O_C; o->idx = (uint16_t)(S.uni[o->idx >> 8].base + (o->idx & 0xff)); break;
    case O_UREL: o->kind = O_CR; o->idx = (uint16_t)(S.uni[o->idx >> 8].base + (o->idx & 0xff)); break;
    case O_IN: o->idx = (uint16_t)S.attr[o->idx].loc; break;
    }
}

/* ---- encoding ----
 * The instructions are encoded in order; before the first relative read of a new address
 * version an arl goes in as early as its source allows. When fewer than two instructions
 * separate it from that read, later independent instructions are moved up into the gap, and
 * op00 no-ops fill what remains (book ch. 6.4: a read 1 or 2 instructions after the arl stops
 * the vertex processor). */

static int src_lane(const struct opnd *o, int comp)
{
    if (o->kind == O_VREG) return S.vr[o->idx].lane[comp & 3];
    return comp & 3;
}

static uint64_t enc_src(uint32_t *w0, uint32_t *w1, int k, const struct opnd *o, const uint8_t sel[4], int nlanes)
{
    int bank, index;
    switch (o->kind) {
    case O_VREG: bank = 2; index = S.vr[o->idx].reg; break;
    case O_ZERO: bank = 2; index = 14; break;
    case O_IN: bank = 0; index = o->idx; break;
    default: bank = 1; index = o->idx; break;
    }
    uint32_t sw = (uint32_t)(sel[0] | sel[1] << 2 | sel[2] << 4 | sel[3] << 6);
    *w0 |= sw << (8 + 8 * k);
    if (o->neg) *w0 |= 1u << (5 + k);
    *w1 |= (uint32_t)(index & 15) << (4 * k) | (uint32_t)bank << (16 + 2 * k);
    if (bank == 1)
        *w1 |= (uint32_t)((index >> 4) & 7) << 12 | (o->kind == O_CR ? 1u << 15 : 0);
    uint64_t r = 0;
    if (o->kind == O_VREG)
        for (int l = 0; l < nlanes; l++)
            r |= 1ull << (4 * index + sel[l]);
    return r;
}

#define E (S.u.e.E)
#define P (S.u.e.P)
#define nE (S.nE)
#define nP (S.nP)

static void put(const struct enc *e)
{
    if (nE >= (int)(sizeof(E) / sizeof(E[0])))
        fail_d(e->line, "the program needs more than %d instructions", GLSL_MAX_INS);
    E[nE++] = *e;
}

static void put_at(const struct enc *e, int at)
{
    if (nE >= (int)(sizeof(E) / sizeof(E[0])))
        fail_d(e->line, "the program needs more than %d instructions", GLSL_MAX_INS);
    for (int k = nE; k > at; k--) E[k] = E[k - 1];
    E[at] = *e;
    nE++;
}

static uint64_t wmask(const struct enc *e)
{
    return e->wbank == 1 ? (uint64_t)e->wlanes << (4 * e->wreg) : 0;
}

/* P[j] can run before P[from..j-1] */
static bool movable(int from, int j)
{
    const struct enc *m = &P[j];
    if (m->aver >= 0 || m->is_arl)
        return false;
    for (int k = from; k < j; k++) {
        const struct enc *q = &P[k];
        if (wmask(q) & m->reads) return false;                    /* reads a result of q */
        if (wmask(m) & (q->reads | wmask(q))) return false;       /* overwrites what q reads or writes */
        if (m->wbank == 0 && q->wbank == 0 && m->wreg == q->wreg && (m->wlanes & q->wlanes)) return false;
    }
    return true;
}

static void encode_one(const struct ins *x, struct enc *e)
{
    gles_memset(e, 0, sizeof(*e));
    e->aver = -1;
    e->wbank = -1;
    e->line = x->line;
    for (int k = 0; k < x->ns; k++)
        if (x->s[k].kind == O_CR) e->aver = (int16_t)x->s[k].ver;
    uint32_t w0 = x->op, w1 = 0;
    int dl[4], wl = 0;
    if (x->dk == DK_VREG) {
        struct vreg *d = &S.vr[x->d];
        for (int c = 0; c < 4; c++) dl[c] = d->lane[c];
        e->wbank = 1;
        e->wreg = (int8_t)d->reg;
        w1 |= 1u << 30 | (uint32_t)d->reg << 26;
    } else {
        for (int c = 0; c < 4; c++) dl[c] = c;
        e->wbank = 0;
        e->wreg = (int8_t)x->d;
        w1 |= (uint32_t)x->d << 26;
    }
    for (int c = 0; c < 4; c++)
        if (x->dmask & (1 << c)) wl |= 1 << dl[c];
    e->wlanes = (uint8_t)wl;
    w1 |= (uint32_t)wl << 22;
    int cl = op_class(x->op);
    for (int k = 0; k < 3; k++) {
        uint8_t sel[4] = { 0, 1, 2, 3 };
        if (k >= x->ns) { w0 |= 0xe4u << (8 + 8 * k); continue; }
        const struct opnd *o = &x->s[k];
        int nl = 4;
        if (cl == CL_LW) {
            uint8_t used[4];
            nl = 0;
            for (int c = 0; c < 4; c++)
                if (x->dmask & (1 << c)) {
                    sel[dl[c]] = (uint8_t)src_lane(o, o->sw[c]);
                    used[nl++] = sel[dl[c]];
                }
            e->reads |= enc_src(&w0, &w1, k, o, sel, 0);
            for (int q = 0; q < nl; q++)
                if (o->kind == O_VREG) e->reads |= 1ull << (4 * S.vr[o->idx].reg + used[q]);
            continue;
        } else if (cl == CL_D3 || cl == CL_D4) {
            nl = cl == CL_D3 ? 3 : 4;
            for (int c = 0; c < nl; c++) sel[c] = (uint8_t)src_lane(o, o->sw[c]);
        } else {
            int l = src_lane(o, o->sw[0]);
            for (int c = 0; c < 4; c++) sel[c] = (uint8_t)l;
            nl = 1;
        }
        e->reads |= enc_src(&w0, &w1, k, o, sel, nl);
    }
    e->w0 = w0;
    e->w1 = w1;
}

static void encode(struct glsl_program *p)
{
    nE = nP = 0;
    for (int i = 0; i < S.nins; i++)
        if (S.ins[i].dk != DK_DEAD)
            encode_one(&S.ins[i], &P[nP++]);
    int cur = -1;
    p->arls = p->nops = 0;
    for (int k = 0; k < nP; k++) {
        struct enc x = P[k];
        S.cur_line = x.line;
        if (x.aver >= 0 && x.aver != cur) {
            const struct opnd *src = &S.arl[x.aver].src;
            int sreg = -1, slane;
            if (src->kind == O_VREG) { sreg = S.vr[src->idx].reg; slane = S.vr[src->idx].lane[src->sw[0] & 3]; }
            else slane = src->sw[0] & 3;
            /* as early as possible: after the last a0 reader and the write of its source */
            int at = nE;
            while (at > 0) {
                struct enc *e = &E[at - 1];
                if (e->aver >= 0 || e->is_arl) break;
                if (sreg >= 0 && e->wbank == 1 && e->wreg == sreg && (e->wlanes & (1 << slane))) break;
                at--;
            }
            struct enc a;
            gles_memset(&a, 0, sizeof(a));
            a.w0 = OP_ARL | 0xe4u << 16 | 0xe4u << 24;
            a.w1 = 1u << 30 | 1u << 26 | 0xfu << 22;
            a.wbank = -1;
            a.aver = -1;
            a.is_arl = 1;
            a.line = x.line;
            uint8_t sel[4] = { (uint8_t)slane, (uint8_t)slane, (uint8_t)slane, (uint8_t)slane };
            a.reads = enc_src(&a.w0, &a.w1, 0, src, sel, 1);
            put_at(&a, at);
            p->arls++;
            /* fill the gap with later independent instructions, then no-ops */
            for (int j = k + 1; j < nP && nE - at < 3 && j < k + 24; j++)
                if (movable(k, j)) {
                    struct enc m = P[j];
                    for (int q = j; q > k; q--) P[q] = P[q - 1];
                    P[k] = m;
                    put(&m);
                    k++;
                }
            while (nE - at < 3) {
                struct enc n;
                gles_memset(&n, 0, sizeof(n));
                n.w0 = 0xe4e4e400u;
                n.w1 = 1u << 30 | 15u << 26;
                n.wbank = -1;
                n.aver = -1;
                n.line = x.line;
                put(&n);
                p->nops++;
            }
            cur = x.aver;
        }
        put(&x);
    }
    if (nE > GLSL_MAX_INS)
        fail_d(S.cur_line, "the program needs %d instructions (128 available)", nE);
    p->ninstr = nE;
    for (int i = 0; i < nE; i++) {
        p->words[2 * i] = E[i].w0;
        p->words[2 * i + 1] = E[i].w1;
    }
}

/* =====================================================================
 * driver
 * ===================================================================== */
static void declare_builtins(void)
{
    struct sym *s;
    S.pos_slot = new_slots(1, T_VEC4, 0);
    s = add_sym(intern_c("gl_Position"), C_OUT, T_VEC4, 0);
    s->ref = (uint16_t)S.pos_slot;
    S.col_slot = new_slots(1, T_VEC4, 0);
    s = add_sym(intern_c("gl_FrontColor"), C_OUT, T_VEC4, 0);
    s->ref = (uint16_t)S.col_slot;
    S.tex_slot = new_slots(2, T_VEC4, 0);
    s = add_sym(intern_c("gl_TexCoord"), C_OUT, T_VEC4, 0);
    s->ref = (uint16_t)S.tex_slot;
    s->alen = 2;
    S.fog_slot = new_slots(1, T_FLOAT, 0);
    s = add_sym(intern_c("gl_FogFactor"), C_OUT, T_FLOAT, 0);
    s->ref = (uint16_t)S.fog_slot;
    add_sym(intern_c("gl_PointSize"), C_NOSUP, T_FLOAT, 0);
    static const struct { const char *n; int v; } kc_[] = {
        { "gl_MaxVertexAttribs", GLSL_MAX_ATTRIBS }, { "gl_MaxVertexUniformVectors", GLSL_MAX_CONST },
        { "gl_MaxVaryingVectors", 3 }, { "gl_MaxVertexTextureImageUnits", 0 },
        { "gl_MaxCombinedTextureImageUnits", 2 }, { "gl_MaxTextureImageUnits", 2 },
        { "gl_MaxFragmentUniformVectors", 0 }, { "gl_MaxDrawBuffers", 1 },
    };
    for (unsigned i = 0; i < sizeof(kc_) / sizeof(kc_[0]); i++) {
        int sl = new_slots(1, T_INT, 0);
        float f = (float)kc_[i].v;
        v_const(&S.slot[sl], T_INT, &f);
        s = add_sym(intern_c(kc_[i].n), C_VAR, T_INT, 0);
        s->ref = (uint16_t)sl;
        s->ro = 1;
    }
}

/* gl_FrontColor built by moves alone (vec4(x, y, z, 1.0) and the like): each move becomes
 * the scaled write of its components to o1 */
static bool fold_colour(const struct opnd *o, float scale)
{
    if (o->kind != O_VREG || o->neg || count_uses(o->idx) != 0)
        return false;
    int v = o->idx;
    for (int l = 0; l < 4; l++)
        if (o->sw[l] != l) return false;
    if (S.vr[v].n != 4) return false;
    int mask = 0;
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk != DK_VREG || x->d != v) continue;
        if (x->op != OP_MOV || x->s[0].kind == O_UREF || x->s[0].kind == O_UREL) return false;
        mask |= x->dmask;
    }
    if (mask != 0xf) return false;
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk != DK_VREG || x->d != v) continue;
        x->dk = DK_OUT;
        x->d = 1;
        struct opnd *s0 = &x->s[0];
        if (s0->kind == O_ZERO)
            continue;
        if (s0->kind == O_LIT) {
            float kv[4];
            int pos[4], nk = 0;
            for (int c = 0; c < 4; c++)
                if (x->dmask & (1 << c)) {
                    kv[nk] = (s0->neg ? -1.0f : 1.0f) * S.litv[s0->idx][s0->sw[c] & 3] * scale;
                    pos[nk++] = c;
                }
            struct opnd l = lit_op(kv, nk), n = l;
            for (int j = 0; j < nk; j++)
                n.sw[pos[j]] = l.sw[j];
            *s0 = n;
            continue;
        }
        x->op = OP_MUL;
        x->ns = 2;
        float sc = scale;
        x->s[1] = lit_op(&sc, 1);
        for (int c = 1; c < 4; c++) x->s[1].sw[c] = x->s[1].sw[0];
    }
    return true;
}

static void emit_outputs(struct glsl_program *p)
{
    S.cur_line = 0;
    if (!S.written[S.pos_slot])
        fail_msg(0, "gl_Position is never written");
    struct val pos = S.slot[S.pos_slot];
    struct opnd po = vop(&pos, 0, 4);
    if (po.kind != O_VREG && !pos.isk) {
        /* keep o0 and the clip distances reading one operand */
    }
    emit(OP_MOV, DK_OUT, 0, 0xf, 1, po, zop, zop);
    /* near and far clip distances as the fixed-function stage writes them: o5.x = z + w,
     * o5.y = w - z (a negative lane removes the primitive, book G-81) */
    struct opnd z = po, w = po, nz;
    for (int l = 0; l < 4; l++) { z.sw[l] = po.sw[2]; w.sw[l] = po.sw[3]; }
    nz = z;
    nz.neg ^= 1;
    emit(OP_ADD, DK_OUT, 5, 1, 2, z, w, zop);
    emit(OP_ADD, DK_OUT, 5, 2, 2, w, nz, zop);
    p->outputs = GLSL_OUT_POSITION;
    /* colour: scaled by 256/255 as the fixed-function stages do, so k/255 stores as k (book
     * ch. 5.8, colour output) */
    const float scale = 256.0f / 255.0f;
    if (S.written[S.col_slot]) {
        struct val c = S.slot[S.col_slot], k, s;
        p->outputs |= GLSL_OUT_COLOR;
        if (!c.isk && !fold_colour(&c.u.c[0], scale)) {
            v_const1(&k, T_FLOAT, scale);
            v_mulc(&s, &c, &k, 0);
            emit(OP_MOV, DK_OUT, 1, 0xf, 1, vop(&s, 0, 4), zop, zop);
        } else if (c.isk) {
            v_const1(&k, T_FLOAT, scale);
            v_mulc(&s, &c, &k, 0);
            emit(OP_MOV, DK_OUT, 1, 0xf, 1, vop(&s, 0, 4), zop, zop);
        }
    } else {
        float one[4] = { 1, 1, 1, 1 };
        emit(OP_MOV, DK_OUT, 1, 0xf, 1, lit_op(one, 4), zop, zop);
    }
    for (int u = 0; u < 2; u++)
        if (S.written[S.tex_slot + u]) {
            struct val t = S.slot[S.tex_slot + u];
            emit(OP_MOV, DK_OUT, 3 + u, 0xf, 1, vop(&t, 0, 4), zop, zop);
            p->outputs |= (uint8_t)(u ? GLSL_OUT_TEX1 : GLSL_OUT_TEX0);
        }
    if (S.written[S.fog_slot]) {
        struct val f = S.slot[S.fog_slot];
        struct opnd o = vop(&f, 0, 1);
        o.sw[3] = o.sw[0];
        emit(OP_MOV, DK_OUT, 2, 8, 1, o, zop, zop);
        p->outputs |= GLSL_OUT_FOG;
    }
}

#ifdef GLSL_HOST
#include <stdlib.h>
static void dump_ir(const char *title)
{
    if (!getenv("GLSL_DEBUG"))
        return;
    static const char *const kn[] = { "zero", "t", "v", "lit", "u", "urel", "c", "crel" };
    fprintf(stderr, "---- %s\n", title);
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        fprintf(stderr, "%3d op%02x %s%d.%x <-", i, x->op, x->dk == DK_OUT ? "o" : "t", x->d, x->dmask);
        for (int k = 0; k < x->ns; k++) {
            const struct opnd *o = &x->s[k];
            fprintf(stderr, " %s%s%d.%d%d%d%d", o->neg ? "-" : "", kn[o->kind], o->idx, o->sw[0], o->sw[1], o->sw[2], o->sw[3]);
        }
        fprintf(stderr, "\n");
    }
}
#else
#define dump_ir(t) ((void)0)
#endif

bool glsl_compile(const char *src, int len, const struct glsl_binding *b, int nb,
                  struct glsl_program *p, char *log, int logsize)
{
    gles_memset(&S, 0, sizeof(S));
    gles_memset(p, 0, sizeof(*p));
#ifdef GLSL_HOST
    char top_;
    stack_top = &top_;
    glsl_stack_max = 0;
#endif
    gles_memset(&zop, 0, sizeof(zop));
    S.log = log;
    S.logsize = logsize;
    if (log && logsize > 0) log[0] = 0;
    if (len < 0) len = slen(src);
    S.src[0].p = src;
    S.src[0].e = src + len;
    S.src[0].mac = -1;
    S.nsrc = 1;
    S.line = 1;
    S.bol = 1;
    S.glob_first = S.glob_last = -1;
    S.pend_par = -2;
    S.func_lv = S.loop_lv = -1;
    if (__builtin_setjmp(S.fail)) {
        if (S.log && S.logsize > 0)
            S.log[S.loglen < S.logsize ? S.loglen : S.logsize - 1] = 0;
        return false;
    }
    lex(&S.tk[0]);
    lex(&S.tk[1]);
    lex(&S.tk[2]);
    p_unit();
    declare_builtins();
    /* globals in order; their initialisers run first */
    for (int d = S.glob_first; d >= 0; d = ND(d).next)
        gen_decl(d, true);
    int main_id = -1;
    for (int i = 0; i < S.nfn; i++)
        if (seqn("main", nm(S.fn[i].name), 4) && S.fn[i].np == 0)
            main_id = i;
    if (main_id < 0 || S.fn[main_id].body < 0)
        fail_msg(S.line, "missing main()");
    if (S.fn[main_id].ret != T_VOID)
        fail_msg(S.fn[main_id].line, "main() must return void");
    S.retslot = new_slots(1, T_FLOAT, 0);
    S.ret_ty = T_VOID;
    S.func_lv = S.nlv;
    S.fn[main_id].active = 1;
    gen_list(ND(S.fn[main_id].body).a);
    emit_outputs(p);
    dump_ir("generated");
    copy_prop();
    cse();
    dce();
    fuse_mad();
    retarget_outputs();
    dce();
    bind_resources(b, nb, p);
    for (int i = 0; i < S.nins; i++) {
        struct ins *x = &S.ins[i];
        if (x->dk == DK_DEAD) continue;
        for (int k = 0; k < x->ns; k++) resolve(&x->s[k]);
    }
    for (int v = 0; v < S.narl; v++) resolve(&S.arl[v].src);
    dump_ir("optimised");
    regalloc();
    encode(p);
    /* tables */
    p->nattr = S.nattr;
    for (int a = 0; a < S.nattr; a++) {
        struct glsl_attrib *o = &p->attr[a];
        const char *s = nm(S.attr[a].name);
        int n = slen(s);
        if (n >= GLSL_NAME) n = GLSL_NAME - 1;
        gles_memcpy(o->name, s, (size_t)n);
        o->name[n] = 0;
        o->type = S.attr[a].ty;
        o->loc = S.attr[a].used ? S.attr[a].loc : -1;
        if (o->loc >= 0) {
            p->inputs |= (uint8_t)(1 << o->loc);
            p->in_comps[o->loc] = (uint8_t)TN(o->type);
        }
    }
    p->nuni = S.nuni;
    for (int u = 0; u < S.nuni; u++) {
        struct glsl_uniform *o = &p->uni[u];
        const char *s = nm(S.uni[u].name);
        int n = slen(s);
        if (n >= GLSL_NAME) n = GLSL_NAME - 1;
        gles_memcpy(o->name, s, (size_t)n);
        o->name[n] = 0;
        o->type = S.uni[u].ty;
        o->regs = S.uni[u].regs;
        o->count = S.uni[u].count;
        o->base = S.uni[u].used ? S.uni[u].base : -1;
    }
    return true;
}
