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
/* OpenGL ES 2.0-style vertex shaders for the nano 5G OpenGL ES library.
 *
 * The declarations are written for this library; the function names and enum values are
 * those of the public OpenGL ES 2.0 specification. This header includes GLES/gl.h: the
 * context, the types, the buffer objects and the fixed-function pixel-stage calls are those of
 * the ES 1.1 library, and both kinds of program share one context.
 *
 * VERTEX SHADERS ONLY. The MBX Lite has no fragment processor, so there is no fragment-shader
 * API: glCreateShader takes GL_VERTEX_SHADER alone (anything else sets GL_INVALID_ENUM), and a
 * program links with just a vertex shader. With a program in use (glUseProgram) the vertex
 * stage is that shader, compiled to one VGP Lite program, and the pixel stage is the
 * fixed-function state set by the ES 1.1 calls: glTexEnv, glAlphaFunc, glBlendFunc,
 * glDepthFunc / glDepthMask, glCullFace / glFrontFace, glColorMask, glLogicOp, glShadeModel,
 * GL_FOG, GL_TEXTURE_2D per unit (glActiveTexture) and glPointSize / glLineWidth. glUseProgram(0)
 * returns to fixed-function transform and lighting (or to a bound GL_ARB_vertex_program).
 *
 * ---- Shaders are compiled at build time ----
 *
 * The target GPU is known, so the GLSL compiler runs on the host: tools/glslc turns a shader
 * source file into a GL_SHADER_BINARY_VGP_N5G binary (the VGP program, its constant image,
 * the uniform and attribute tables) that the program loads with glShaderBinary:
 *
 *   glslc -c lit_vs lit.vert > lit_vs.h             (attributes pinned: glslc -c NAME f.vert a_pos=0)
 *
 *   GLuint vs = glCreateShader(GL_VERTEX_SHADER);
 *   glShaderBinary(1, &vs, GL_SHADER_BINARY_VGP_N5G, lit_vs, LIT_VS_LEN);
 *   GLuint prog = glCreateProgram();
 *   glAttachShader(prog, vs);
 *   glLinkProgram(prog);
 *
 * After glShaderBinary, glAttachShader / glLinkProgram / glGetUniformLocation / glUniform* /
 * glGetAttribLocation / glUseProgram and the draws behave as with a shader compiled from
 * source. The attribute locations are fixed in the binary (glslc NAME=LOC, else declaration
 * order): glBindAttribLocation before glLinkProgram must name the same locations or the link
 * fails. A binary that is not valid sets GL_INVALID_VALUE and leaves the shader uncompiled.
 *
 * The GLSL compiler itself is an experimental, optional part of the library (about 91 KB of
 * code, 133 KB of data and 24 KB of stack): it is only built with GLES_GLSL=1. Without it
 * glGetBooleanv(GL_SHADER_COMPILER) is GL_FALSE, glShaderSource keeps nothing and
 * glCompileShader sets GL_INVALID_OPERATION (GL_COMPILE_STATUS false, the info log says
 * "shader compiler not built in (GLES_GLSL)"). The GLSL subset below is what glslc and that
 * option accept.
 *
 * ---- What the vertex shader feeds the pixel stage ----
 *
 *   written variable               VGP output   pixel-stage use
 *   vec4  gl_Position              o0           clip-space position (required); the compiler
 *                                               adds o5.x = z + w and o5.y = w - z, the near
 *                                               and far distances the fixed-function stage
 *                                               writes (a vertex with a negative one removes
 *                                               its primitive)
 *   vec4  gl_FrontColor            o1           primary colour: the texture environment's
 *                                               PRIMARY_COLOR / the pixel colour without
 *                                               texturing; clamped to [0, 1], written times
 *                                               256/255 as the fixed-function stage does so
 *                                               k/255 stores as k. (1, 1, 1, 1) when not written
 *   vec4  gl_TexCoord[0]           o3           (s, t) of the first enabled texture unit
 *   vec4  gl_TexCoord[1]           o4           (s, t) of the second enabled texture unit
 *   float gl_FogFactor             o2.w         fog factor, 1 = no fog; read only with GL_FOG
 *                                               enabled, so write it whenever fog is on
 *
 * gl_TexCoord[n] follow the hardware units, which the library assigns to the enabled GL
 * texture units in order: with only GL_TEXTURE1 enabled, gl_TexCoord[0] feeds it. These are
 * the only outputs. A user "varying" is a compile error (there is no stage to receive it), and
 * so is gl_PointSize: the core takes the point size per primitive (glPointSize), not per vertex.
 * Every output is also readable after it is written.
 *
 * ---- The GLSL ES 1.00 subset (vertex shaders) ----
 *
 *   area            supported                                  not supported (compile error)
 *   types           float, vec2-4, mat2-4; int, ivec2-4 and    structs, samplers (no texture
 *                   bool, bvec2-4 held as floats (int maths    lookups in this vertex stage),
 *                   exact to 2^24, int / int truncates);       arrays of arrays, array
 *                   arrays of any of these                     parameters, array initialisers
 *   qualifiers      attribute (float..vec4), uniform, const,   varying (no consumer), invariant
 *                   in / out / inout / const parameters,       is accepted and has no effect
 *                   precision qualifiers and statements
 *                   (accepted, all highp)
 *   preprocessor    #version 100, #define (object-like),       function-like macros, ## and #
 *                   #undef, #if / #ifdef / #ifndef / #elif /   operators, #extension require
 *                   #else / #endif with defined(), integers,
 *                   && || ! == != < > <= >= + - * /,
 *                   #pragma, #extension (all : disable/warn),
 *                   GL_ES, __VERSION__, __LINE__
 *   operators       + - * / (divide = reciprocal multiply),    % ~ & | ^ << >> (reserved in
 *                   unary - + ! ++ --, = += -= *= /=, < > <=   ES 1.00)
 *                   >= (scalars), == != (any type), && || ^^,
 *                   ?:, comma, swizzles (xyzw rgba stpq) as
 *                   values and as write masks; matrix * vector,
 *                   vector * matrix, matrix * matrix, matrix
 *                   columns m[i] and elements m[i][j]
 *   built-ins       radians degrees sin cos tan pow exp log     asin acos atan refract;
 *                   exp2 log2 sqrt inversesqrt abs sign floor   texture2D and the other lookup,
 *                   ceil fract mod min max clamp mix step       derivative functions
 *                   smoothstep length distance dot cross
 *                   normalize faceforward reflect
 *                   matrixCompMult lessThan lessThanEqual
 *                   greaterThan greaterThanEqual equal notEqual
 *                   any all not; gl_Max* constants
 *   control flow    if / else and ?: on any value (a run-time  do-while; break under a run-time
 *                   condition evaluates both sides and selects condition; return under a run-time
 *                   per variable); for and while loops whose   condition inside a loop; loops
 *                   conditions fold to constants (unrolled, up  whose conditions do not fold
 *                   to 256 iterations), break / continue;
 *                   continue and return under run-time
 *                   conditions (the rest of the body / function
 *                   is selected)
 *   functions       user functions (inlined), overloads,       recursion, redefining built-ins
 *                   prototypes
 *   indexing        constant indices everywhere; run-time      run-time indices into local
 *                   indices into uniform arrays and uniform     arrays, vectors and non-uniform
 *                   matrix columns (address register a0)        matrices
 *
 * Accuracy: sin and cos reduce to [-pi, pi) and use a degree-11 polynomial (error below 1e-6
 * plus the reduction); exp2 / log2 / inversesqrt are the VGP's own (about 18 bits); sqrt is
 * 1 / inversesqrt; pow(x, y) is exp2(y * log2(|x|)). A run-time if evaluates both branches: a
 * value that is infinite or NaN on the side not taken turns the selected result into NaN.
 * Relaxations: an int converts to float implicitly; a float literal may end in f.
 *
 * ---- Resources ----
 *   attributes          8 (input registers v0..v7; glBindAttribLocation, otherwise the free
 *                       locations in declaration order); an attribute declared vecN takes N
 *                       words per vertex (vec3: w reads 1)
 *   uniforms + literals 127 vec4 constant registers (c0..c126): a float, vec or int uses one
 *                       register, a matN N, an array its elements' registers; literal values
 *                       share registers lane by lane
 *   temporaries         14 vec4 registers (r0..r13), packed lane by lane
 *   instructions        128 per program, after unrolling and inlining (placement: gles.h,
 *                       gles_vp_placement)
 * glGetProgramiv(GL_PROGRAM_INSTRUCTIONS_ARB / GL_PROGRAM_PARAMETERS_ARB) report the
 * instruction and constant-register counts of a linked program. Only active uniforms and
 * attributes (those the compiled code reads) get locations; glGetUniformLocation returns -1
 * for the others, and glUniform* on location -1 is ignored. A location names one array element
 * ("u[3]"); glUniform*v with a count writes the elements from there on. */
#ifndef GLES2_GL2_H
#define GLES2_GL2_H
#include "../GLES/gl.h"

#define GL_ES_VERSION_2_0                 1

/* shaders and programs */
#define GL_VERTEX_SHADER                  0x8B31
#define GL_SHADER_TYPE                    0x8B4F
#define GL_DELETE_STATUS                  0x8B80
#define GL_COMPILE_STATUS                 0x8B81
#define GL_LINK_STATUS                    0x8B82
#define GL_VALIDATE_STATUS                0x8B83
#define GL_INFO_LOG_LENGTH                0x8B84
#define GL_ATTACHED_SHADERS               0x8B85
#define GL_ACTIVE_UNIFORMS                0x8B86
#define GL_ACTIVE_UNIFORM_MAX_LENGTH      0x8B87
#define GL_SHADER_SOURCE_LENGTH           0x8B88
#define GL_ACTIVE_ATTRIBUTES              0x8B89
#define GL_ACTIVE_ATTRIBUTE_MAX_LENGTH    0x8B8A
#define GL_SHADING_LANGUAGE_VERSION       0x8B8C
#define GL_CURRENT_PROGRAM                0x8B8D
#define GL_SHADER_COMPILER                0x8DFA
#define GL_SHADER_BINARY_FORMATS          0x8DF8
#define GL_NUM_SHADER_BINARY_FORMATS      0x8DF9
#define GL_SHADER_BINARY_VGP_N5G          0x4E36   /* this library: a compiled vertex shader (gles_shbin.c) */
#define GL_PROGRAM_INSTRUCTIONS_ARB       0x88A0   /* glGetProgramiv: instructions of the program */
#define GL_PROGRAM_PARAMETERS_ARB         0x88A8   /* glGetProgramiv: constant registers used */

/* limits */
#define GL_MAX_VERTEX_ATTRIBS             0x8869
#define GL_MAX_VERTEX_UNIFORM_VECTORS     0x8DFB
#define GL_MAX_VARYING_VECTORS            0x8DFC
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D
#define GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS 0x8B4C
#define GL_MAX_TEXTURE_IMAGE_UNITS        0x8872
#define GL_MAX_FRAGMENT_UNIFORM_VECTORS   0x8DFD

/* uniform and attribute types */
#define GL_INT                            0x1404
#define GL_FLOAT_VEC2                     0x8B50
#define GL_FLOAT_VEC3                     0x8B51
#define GL_FLOAT_VEC4                     0x8B52
#define GL_INT_VEC2                       0x8B53
#define GL_INT_VEC3                       0x8B54
#define GL_INT_VEC4                       0x8B55
#define GL_BOOL                           0x8B56
#define GL_BOOL_VEC2                      0x8B57
#define GL_BOOL_VEC3                      0x8B58
#define GL_BOOL_VEC4                      0x8B59
#define GL_FLOAT_MAT2                     0x8B5A
#define GL_FLOAT_MAT3                     0x8B5B
#define GL_FLOAT_MAT4                     0x8B5C

/* vertex attributes */
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED    0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE       0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE     0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE       0x8625
#define GL_CURRENT_VERTEX_ATTRIB          0x8626
#define GL_VERTEX_ATTRIB_ARRAY_POINTER    0x8645
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED 0x886A
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889F

/* shader precision */
#define GL_LOW_FLOAT                      0x8DF0
#define GL_MEDIUM_FLOAT                   0x8DF1
#define GL_HIGH_FLOAT                     0x8DF2
#define GL_LOW_INT                        0x8DF3
#define GL_MEDIUM_INT                     0x8DF4
#define GL_HIGH_INT                       0x8DF5

#ifdef __cplusplus
extern "C" {
#endif
/* shader objects (GL_VERTEX_SHADER only) */
GLuint glCreateShader(GLenum type);
void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length);
void glCompileShader(GLuint shader);        /* GL_INVALID_OPERATION unless built with GLES_GLSL=1 */
void glShaderBinary(GLsizei n, const GLuint *shaders, GLenum binaryformat, const GLvoid *binary, GLsizei length);
void glGetShaderiv(GLuint shader, GLenum pname, GLint *params);
void glGetShaderInfoLog(GLuint shader, GLsizei bufsize, GLsizei *length, GLchar *infolog);
void glGetShaderSource(GLuint shader, GLsizei bufsize, GLsizei *length, GLchar *source);
void glGetShaderPrecisionFormat(GLenum shadertype, GLenum precisiontype, GLint *range, GLint *precision);
void glDeleteShader(GLuint shader);
GLboolean glIsShader(GLuint shader);
void glReleaseShaderCompiler(void);

/* program objects */
GLuint glCreateProgram(void);
void glAttachShader(GLuint program, GLuint shader);
void glDetachShader(GLuint program, GLuint shader);
void glGetAttachedShaders(GLuint program, GLsizei maxcount, GLsizei *count, GLuint *shaders);
void glLinkProgram(GLuint program);
void glValidateProgram(GLuint program);
void glUseProgram(GLuint program);
void glGetProgramiv(GLuint program, GLenum pname, GLint *params);
void glGetProgramInfoLog(GLuint program, GLsizei bufsize, GLsizei *length, GLchar *infolog);
void glDeleteProgram(GLuint program);
GLboolean glIsProgram(GLuint program);

/* attributes */
void glBindAttribLocation(GLuint program, GLuint index, const GLchar *name);
GLint glGetAttribLocation(GLuint program, const GLchar *name);
void glGetActiveAttrib(GLuint program, GLuint index, GLsizei bufsize, GLsizei *length, GLint *size,
                       GLenum *type, GLchar *name);
void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
                           const GLvoid *ptr);
void glEnableVertexAttribArray(GLuint index);
void glDisableVertexAttribArray(GLuint index);
void glVertexAttrib1f(GLuint index, GLfloat x);
void glVertexAttrib2f(GLuint index, GLfloat x, GLfloat y);
void glVertexAttrib3f(GLuint index, GLfloat x, GLfloat y, GLfloat z);
void glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glVertexAttrib1fv(GLuint index, const GLfloat *v);
void glVertexAttrib2fv(GLuint index, const GLfloat *v);
void glVertexAttrib3fv(GLuint index, const GLfloat *v);
void glVertexAttrib4fv(GLuint index, const GLfloat *v);
void glGetVertexAttribfv(GLuint index, GLenum pname, GLfloat *params);
void glGetVertexAttribiv(GLuint index, GLenum pname, GLint *params);

/* uniforms */
GLint glGetUniformLocation(GLuint program, const GLchar *name);
void glGetActiveUniform(GLuint program, GLuint index, GLsizei bufsize, GLsizei *length, GLint *size,
                        GLenum *type, GLchar *name);
void glGetUniformfv(GLuint program, GLint location, GLfloat *params);
void glGetUniformiv(GLuint program, GLint location, GLint *params);
void glUniform1f(GLint location, GLfloat x);
void glUniform2f(GLint location, GLfloat x, GLfloat y);
void glUniform3f(GLint location, GLfloat x, GLfloat y, GLfloat z);
void glUniform4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glUniform1i(GLint location, GLint x);
void glUniform2i(GLint location, GLint x, GLint y);
void glUniform3i(GLint location, GLint x, GLint y, GLint z);
void glUniform4i(GLint location, GLint x, GLint y, GLint z, GLint w);
void glUniform1fv(GLint location, GLsizei count, const GLfloat *v);
void glUniform2fv(GLint location, GLsizei count, const GLfloat *v);
void glUniform3fv(GLint location, GLsizei count, const GLfloat *v);
void glUniform4fv(GLint location, GLsizei count, const GLfloat *v);
void glUniform1iv(GLint location, GLsizei count, const GLint *v);
void glUniform2iv(GLint location, GLsizei count, const GLint *v);
void glUniform3iv(GLint location, GLsizei count, const GLint *v);
void glUniform4iv(GLint location, GLsizei count, const GLint *v);
void glUniformMatrix2fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
void glUniformMatrix3fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
void glUniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
#ifdef __cplusplus
}
#endif
#endif
