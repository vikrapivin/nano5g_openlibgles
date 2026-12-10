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
/* Extensions of the nano 5G OpenGL ES library.
 *
 * GL_ARB_vertex_program (book ch. 10.15.2),
 * with one program format of our own: GL_PROGRAM_FORMAT_VGP_N5G, a VGP Lite binary.
 *
 *   word 0   magic 'N','5','V','P' (0x5056354e)
 *   word 1   version 1
 *   word 2   N, the instruction count (1..GLES_VP_SLOTS)
 *   word 3   stage mask: bit n = stage n runs (book ch. 5.6.1)
 *   word 4..19   sixteen range words, one per stage (book ch. 5.3): first slot (7:0) and last
 *            slot (15:8) RELATIVE to the program's first instruction, loop count - 1 (19:16),
 *            constant base / 16 (23:20); words of stages not in the mask are ignored
 *   word 20..20+2N-1   the instructions, two words each (gles_vgpasm.h output)
 *
 * GL_PROGRAM_FORMAT_ASCII_ARB takes the same programs as VGP assembly text (the library assembler's
 * syntax, gles_vgpasm.h, "dp4 r3.x, v0, c0"), with ".stage N", ".loop N" and ".cbase N" directives; see gles_vp.c.
 *
 * Program parameters map to the constant registers: program.env[n] is c[n] for n < 96,
 * program.local[n] is c[96 + n] for n < 31 (c127 is used by glClear). Generic vertex attribute
 * n is the input register v[n] (n < 8). When GL_VERTEX_PROGRAM_ARB is enabled and a program is
 * bound, draws run that program in place of the fixed-function stages; the fixed-function
 * programs are themselves programs of this kind, uploaded through the same path. The pixel
 * stage stays the fixed-function texture, alpha-test, blend and depth state. */
#ifndef GLES_GLEXT_H
#define GLES_GLEXT_H
#include "gl.h"

#define GL_ARB_vertex_program 1
#define GL_VERTEX_PROGRAM_ARB              0x8620
#define GL_PROGRAM_FORMAT_ASCII_ARB        0x8875
#define GL_PROGRAM_FORMAT_VGP_N5G          0x4E35   /* this library: the binary above */
#define GL_PROGRAM_ERROR_POSITION_ARB      0x864B
#define GL_CURRENT_VERTEX_ATTRIB_ARB       0x8626
#define GL_PROGRAM_LENGTH_ARB              0x8627
#define GL_PROGRAM_BINDING_ARB             0x8677
#define GL_MAX_VERTEX_ATTRIBS_ARB          0x8869
#define GL_MAX_PROGRAM_ENV_PARAMETERS_ARB  0x88B5
#define GL_MAX_PROGRAM_LOCAL_PARAMETERS_ARB 0x88B4
#define GL_MAX_PROGRAM_INSTRUCTIONS_ARB    0x88A1

#define GLES_VP_MAGIC   0x5056354eu
#define GLES_VP_HEADER  20                /* words before the instructions */
#define GLES_VP_SLOTS   256               /* the most instructions of a user program (gles_vp_placement) */
#define GLES_VP_ENV     96
#define GLES_VP_LOCAL   31

#ifdef __cplusplus
extern "C" {
#endif
void glGenProgramsARB(GLsizei n, GLuint *programs);
void glDeleteProgramsARB(GLsizei n, const GLuint *programs);
void glBindProgramARB(GLenum target, GLuint program);
void glProgramStringARB(GLenum target, GLenum format, GLsizei len, const GLvoid *string);
void glProgramEnvParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glProgramEnvParameter4fvARB(GLenum target, GLuint index, const GLfloat *params);
void glProgramLocalParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glProgramLocalParameter4fvARB(GLenum target, GLuint index, const GLfloat *params);
void glVertexAttrib4fARB(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glVertexAttribPointerARB(GLuint index, GLint size, GLenum type, GLboolean normalized,
                              GLsizei stride, const GLvoid *pointer);
void glEnableVertexAttribArrayARB(GLuint index);
void glDisableVertexAttribArrayARB(GLuint index);
GLboolean glIsProgramARB(GLuint program);
#ifdef __cplusplus
}
#endif
#endif
