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
/* Matrix stacks (column-major, as GL). The products the vertex programs need are formed at
 * draw time in gles_draw.c. */
#include "gles_internal.h"

#define C gles_c

void gles_mat_identity(GLfloat *m)
{
    gles_memset(m, 0, 16 * sizeof(GLfloat));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

void gles_mat_mul(GLfloat *out, const GLfloat *a, const GLfloat *b)
{
    GLfloat r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++)
            r[c * 4 + row] = a[row] * b[c * 4] + a[4 + row] * b[c * 4 + 1] +
                             a[8 + row] * b[c * 4 + 2] + a[12 + row] * b[c * 4 + 3];
    gles_memcpy(out, r, sizeof(r));
}

void gles_xform_point(const GLfloat *m, const GLfloat *in, GLfloat *out)
{
    GLfloat r[4];
    for (int row = 0; row < 4; row++)
        r[row] = m[row] * in[0] + m[4 + row] * in[1] + m[8 + row] * in[2] + m[12 + row] * in[3];
    gles_memcpy(out, r, sizeof(r));
}

void gles_xform_dir(const GLfloat *m, const GLfloat *in, GLfloat *out)
{
    GLfloat r[3];
    for (int row = 0; row < 3; row++)
        r[row] = m[row] * in[0] + m[4 + row] * in[1] + m[8 + row] * in[2];
    gles_memcpy(out, r, sizeof(r));
}

GLfloat *gles_cur_matrix(void)
{
    switch (C.matrix_mode) {
    case GL_PROJECTION: return C.proj[C.proj_top];
    case GL_TEXTURE: return C.texm[C.active_unit][C.tex_top[C.active_unit]];
    default: return C.mv[C.mv_top];
    }
}

static void changed(void)
{
    C.dirty |= C.matrix_mode == GL_TEXTURE ? (D_TEXMAT | D_STAGES) : D_MATRIX;
}

void glMatrixMode(GLenum mode)
{
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE) {
        gles_error(GL_INVALID_ENUM);
        return;
    }
    C.matrix_mode = mode;
}

void glLoadIdentity(void)
{
    gles_mat_identity(gles_cur_matrix());
    changed();
}

void glLoadMatrixf(const GLfloat *m)
{
    gles_memcpy(gles_cur_matrix(), m, 16 * sizeof(GLfloat));
    changed();
}

void glLoadMatrixx(const GLfixed *m)
{
    GLfloat f[16];
    for (int i = 0; i < 16; i++)
        f[i] = gles_x2f(m[i]);
    glLoadMatrixf(f);
}

void glMultMatrixf(const GLfloat *m)
{
    GLfloat *cur = gles_cur_matrix();
    gles_mat_mul(cur, cur, m);
    changed();
}

void glMultMatrixx(const GLfixed *m)
{
    GLfloat f[16];
    for (int i = 0; i < 16; i++)
        f[i] = gles_x2f(m[i]);
    glMultMatrixf(f);
}

void glPushMatrix(void)
{
    int *top, max;
    GLfloat (*st)[16];
    if (C.matrix_mode == GL_PROJECTION) { top = &C.proj_top; max = GLES_STACK_P; st = C.proj; }
    else if (C.matrix_mode == GL_TEXTURE) { top = &C.tex_top[C.active_unit]; max = GLES_STACK_T; st = C.texm[C.active_unit]; }
    else { top = &C.mv_top; max = GLES_STACK_MV; st = C.mv; }
    if (*top + 1 >= max) {
        gles_error(GL_STACK_OVERFLOW);
        return;
    }
    gles_memcpy(st[*top + 1], st[*top], 16 * sizeof(GLfloat));
    (*top)++;
}

void glPopMatrix(void)
{
    int *top = C.matrix_mode == GL_PROJECTION ? &C.proj_top :
               C.matrix_mode == GL_TEXTURE ? &C.tex_top[C.active_unit] : &C.mv_top;
    if (*top == 0) {
        gles_error(GL_STACK_UNDERFLOW);
        return;
    }
    (*top)--;
    changed();
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    GLfloat m[16];
    gles_mat_identity(m);
    m[12] = x; m[13] = y; m[14] = z;
    glMultMatrixf(m);
}
void glTranslatex(GLfixed x, GLfixed y, GLfixed z) { glTranslatef(gles_x2f(x), gles_x2f(y), gles_x2f(z)); }

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    GLfloat m[16];
    gles_mat_identity(m);
    m[0] = x; m[5] = y; m[10] = z;
    glMultMatrixf(m);
}
void glScalex(GLfixed x, GLfixed y, GLfixed z) { glScalef(gles_x2f(x), gles_x2f(y), gles_x2f(z)); }

void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    GLfloat len = gles_sqrt(x * x + y * y + z * z);
    if (len == 0.0f)
        return;
    x /= len; y /= len; z /= len;
    GLfloat a = angle * (3.14159265f / 180.0f);
    GLfloat c = gles_cos(a), s = gles_sin(a), t = 1.0f - c;
    GLfloat m[16] = {
        x * x * t + c,     y * x * t + z * s, x * z * t - y * s, 0,
        x * y * t - z * s, y * y * t + c,     y * z * t + x * s, 0,
        x * z * t + y * s, y * z * t - x * s, z * z * t + c,     0,
        0, 0, 0, 1 };
    glMultMatrixf(m);
}
void glRotatex(GLfixed a, GLfixed x, GLfixed y, GLfixed z)
{
    glRotatef(gles_x2f(a), gles_x2f(x), gles_x2f(y), gles_x2f(z));
}

void glFrustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f)
{
    if (n <= 0 || f <= 0 || l == r || b == t || n == f) {
        gles_error(GL_INVALID_VALUE);
        return;
    }
    GLfloat m[16] = {
        2 * n / (r - l), 0, 0, 0,
        0, 2 * n / (t - b), 0, 0,
        (r + l) / (r - l), (t + b) / (t - b), -(f + n) / (f - n), -1,
        0, 0, -2 * f * n / (f - n), 0 };
    glMultMatrixf(m);
}
void glFrustumx(GLfixed l, GLfixed r, GLfixed b, GLfixed t, GLfixed n, GLfixed f)
{
    glFrustumf(gles_x2f(l), gles_x2f(r), gles_x2f(b), gles_x2f(t), gles_x2f(n), gles_x2f(f));
}

void glOrthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f)
{
    if (l == r || b == t || n == f) {
        gles_error(GL_INVALID_VALUE);
        return;
    }
    GLfloat m[16] = {
        2 / (r - l), 0, 0, 0,
        0, 2 / (t - b), 0, 0,
        0, 0, -2 / (f - n), 0,
        -(r + l) / (r - l), -(t + b) / (t - b), -(f + n) / (f - n), 1 };
    glMultMatrixf(m);
}
void glOrthox(GLfixed l, GLfixed r, GLfixed b, GLfixed t, GLfixed n, GLfixed f)
{
    glOrthof(gles_x2f(l), gles_x2f(r), gles_x2f(b), gles_x2f(t), gles_x2f(n), gles_x2f(f));
}
