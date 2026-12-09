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
/* Shader binaries ("make check"): glslc's headers (build/chk/NAME.h) loaded through glShaderBinary
 * on the host, no GPU. Checks the GL_SHADER_BINARY_VGP_N5G binary, the entry points with and
 * without the on-device compiler (GLES_GLSL) and that corrupted binaries are refused. The
 * program is linked against the library built with GLES_NO_DRIVER; it never draws. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "GLES2/gl2.h"
#include "gles_glsl.h"
#include "lit.h"
#include "twist.h"
#include "lights.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define NOERR() CHECK(glGetError() == GL_NO_ERROR)

static GLuint load(const uint8_t *bin, int len, GLuint *vs)
{
    *vs = glCreateShader(GL_VERTEX_SHADER);
    glShaderBinary(1, vs, GL_SHADER_BINARY_VGP_N5G, bin, len);
    GLuint p = glCreateProgram();
    glAttachShader(p, *vs);
    return p;
}

static void roundtrip(const uint8_t *bin, int len)
{
    struct glsl_program a, b;
    uint8_t again[GLSL_SHBIN_MAX];
    CHECK(glsl_shbin_decode(bin, len, &a));
    CHECK(glsl_shbin_size(&a) == len);
    CHECK(glsl_shbin_encode(&a, again) == len && !memcmp(again, bin, (size_t)len));
    /* every shortened, extended or damaged copy is refused */
    uint8_t bad[GLSL_SHBIN_MAX + 8];
    CHECK(!glsl_shbin_decode(bin, len - 1, &b));
    CHECK(!glsl_shbin_decode(bin, 0, &b));
    memcpy(bad, bin, (size_t)len);
    memset(bad + len, 0, 8);
    CHECK(!glsl_shbin_decode(bad, len + 4, &b));
    for (int i = 0; i < len; i++) {
        memcpy(bad, bin, (size_t)len);
        bad[i] ^= 0x10;
        CHECK(!glsl_shbin_decode(bad, len, &b));
    }
}

int main(void)
{
    GLboolean comp = 2;
    GLint nfmt = 0, fmt = 0, v = 0;
    glGetBooleanv(GL_SHADER_COMPILER, &comp);
#ifdef GLES_GLSL
    CHECK(comp == GL_TRUE);
#else
    CHECK(comp == GL_FALSE);
#endif
    glGetIntegerv(GL_NUM_SHADER_BINARY_FORMATS, &nfmt);
    glGetIntegerv(GL_SHADER_BINARY_FORMATS, &fmt);
    CHECK(nfmt == 1 && fmt == GL_SHADER_BINARY_VGP_N5G);
    NOERR();

    roundtrip(LIT_VS_LEN ? lit_vs : 0, LIT_VS_LEN);
    roundtrip(twist_vs, TWIST_VS_LEN);
    roundtrip(lights_vs, LIGHTS_VS_LEN);

    /* the three shaders load, link and expose their tables */
    GLuint vs, p = load(lit_vs, LIT_VS_LEN, &vs);
    NOERR();
    glGetShaderiv(vs, GL_COMPILE_STATUS, &v);
    CHECK(v == GL_TRUE);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &v);
    CHECK(v == GL_TRUE);
    glUseProgram(p);
    GLint mvp = glGetUniformLocation(p, "u_mvp"), amb = glGetUniformLocation(p, "u_ambient");
    GLint l1 = glGetUniformLocation(p, "u_ldir[1]");
    CHECK(mvp >= 0 && amb >= 0 && l1 >= 0 && glGetUniformLocation(p, "u_nothing") == -1);
    CHECK(glGetAttribLocation(p, "a_pos") >= 0 && glGetAttribLocation(p, "a_nrm") >= 0);
    glUniform3f(amb, 0.25f, 0.5f, 0.75f);
    GLfloat f[3] = { 0 };
    glGetUniformfv(p, amb, f);
    CHECK(f[0] == 0.25f && f[1] == 0.5f && f[2] == 0.75f);
    GLfloat m[16] = { 0 };
    for (int i = 0; i < 16; i++) m[i] = (GLfloat)i;
    glUniformMatrix4fv(mvp, 1, GL_FALSE, m);
    GLfloat m2[16] = { 0 };
    glGetUniformfv(p, mvp, m2);
    CHECK(!memcmp(m, m2, sizeof(m)));
    glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &v);
    CHECK(v > 0);
    glGetProgramiv(p, GL_PROGRAM_INSTRUCTIONS_ARB, &v);
    CHECK(v > 0 && v <= 128);
    NOERR();

    /* the attribute locations are those of the binary: another binding fails the link, the same one links */
    GLuint p2 = glCreateProgram();
    glAttachShader(p2, vs);
    glBindAttribLocation(p2, 5, "a_pos");
    glLinkProgram(p2);
    glGetProgramiv(p2, GL_LINK_STATUS, &v);
    CHECK(v == GL_FALSE);
    glBindAttribLocation(p2, (GLuint)glGetAttribLocation(p, "a_pos"), "a_pos");
    glLinkProgram(p2);
    glGetProgramiv(p2, GL_LINK_STATUS, &v);
    CHECK(v == GL_TRUE);
    glUseProgram(0);
    glDeleteProgram(p2);
    glDeleteProgram(p);
    glDeleteShader(vs);
    NOERR();

    /* twist: arrays of matrices, several shaders from one call */
    GLuint vs2[2], pt;
    vs2[0] = glCreateShader(GL_VERTEX_SHADER);
    vs2[1] = glCreateShader(GL_VERTEX_SHADER);
    glShaderBinary(2, vs2, GL_SHADER_BINARY_VGP_N5G, twist_vs, TWIST_VS_LEN);
    pt = glCreateProgram();
    glAttachShader(pt, vs2[1]);
    glLinkProgram(pt);
    glGetProgramiv(pt, GL_LINK_STATUS, &v);
    CHECK(v == GL_TRUE);
    glUseProgram(pt);
    CHECK(glGetUniformLocation(pt, "u_bone[4]") >= 0 && glGetUniformLocation(pt, "u_bone[5]") == -1);
    glUseProgram(0);
    NOERR();

    /* a bad binary: GL_INVALID_VALUE, the shader stays uncompiled, then a good one replaces it */
    uint8_t bad[LIGHTS_VS_LEN];
    memcpy(bad, lights_vs, sizeof(bad));
    bad[LIGHTS_VS_LEN / 2] ^= 1;
    GLuint vb = glCreateShader(GL_VERTEX_SHADER);
    glShaderBinary(1, &vb, GL_SHADER_BINARY_VGP_N5G, lights_vs, LIGHTS_VS_LEN);
    glShaderBinary(1, &vb, GL_SHADER_BINARY_VGP_N5G, bad, sizeof(bad));
    CHECK(glGetError() == GL_INVALID_VALUE);
    glGetShaderiv(vb, GL_COMPILE_STATUS, &v);
    CHECK(v == GL_FALSE);
    glShaderBinary(1, &vb, GL_SHADER_BINARY_VGP_N5G, lights_vs, LIGHTS_VS_LEN - 4);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glShaderBinary(1, &vb, 0x1234, lights_vs, LIGHTS_VS_LEN);
    CHECK(glGetError() == GL_INVALID_ENUM);
    glShaderBinary(1, &vb, GL_SHADER_BINARY_VGP_N5G, lights_vs, -1);
    CHECK(glGetError() == GL_INVALID_VALUE);
    GLuint none = 99;
    glShaderBinary(1, &none, GL_SHADER_BINARY_VGP_N5G, lights_vs, LIGHTS_VS_LEN);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glShaderBinary(1, &vb, GL_SHADER_BINARY_VGP_N5G, lights_vs, LIGHTS_VS_LEN);
    glGetShaderiv(vb, GL_COMPILE_STATUS, &v);
    CHECK(v == GL_TRUE);
    NOERR();

    /* a fragment shader is refused */
    CHECK(glCreateShader(0x8B30) == 0 && glGetError() == GL_INVALID_ENUM);

    /* glCompileShader */
    GLuint vc = glCreateShader(GL_VERTEX_SHADER);
    static const char *const src = "attribute vec4 a;\nuniform mat4 m;\nvoid main() { gl_Position = m * a; }\n";
    glShaderSource(vc, 1, &src, 0);
    glCompileShader(vc);
    glGetShaderiv(vc, GL_COMPILE_STATUS, &v);
#ifdef GLES_GLSL
    CHECK(v == GL_TRUE);
    NOERR();
    GLuint pc = glCreateProgram();
    glAttachShader(pc, vc);
    glLinkProgram(pc);
    glGetProgramiv(pc, GL_LINK_STATUS, &v);
    CHECK(v == GL_TRUE);
    /* source and binary give the same program */
    FILE *fp = fopen("examples/lit.vert", "rb");
    static char text[16384];
    size_t n = fp ? fread(text, 1, sizeof(text) - 1, fp) : 0;
    if (fp) fclose(fp);
    text[n] = 0;
    const char *ts = text;
    GLuint vl = glCreateShader(GL_VERTEX_SHADER), pl = glCreateProgram(), vlb, plb = load(lit_vs, LIT_VS_LEN, &vlb);
    glShaderSource(vl, 1, &ts, 0);
    glCompileShader(vl);
    glAttachShader(pl, vl);
    glLinkProgram(pl);
    glLinkProgram(plb);
    GLint a, b;
    glGetProgramiv(pl, GL_PROGRAM_INSTRUCTIONS_ARB, &a);
    glGetProgramiv(plb, GL_PROGRAM_INSTRUCTIONS_ARB, &b);
    CHECK(n && a == b);
    glGetProgramiv(pl, GL_PROGRAM_PARAMETERS_ARB, &a);
    glGetProgramiv(plb, GL_PROGRAM_PARAMETERS_ARB, &b);
    CHECK(a == b);
    glUseProgram(pl);
    GLint ls = glGetUniformLocation(pl, "u_ldir[1]");
    glUseProgram(plb);
    CHECK(ls == glGetUniformLocation(plb, "u_ldir[1]"));
    glUseProgram(0);
    NOERR();
#else
    CHECK(v == GL_FALSE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    char log[128] = "";
    glGetShaderInfoLog(vc, sizeof(log), 0, log);
    CHECK(strstr(log, "shader compiler not built in (GLES_GLSL)"));
    GLuint pc = glCreateProgram();
    glAttachShader(pc, vc);
    glLinkProgram(pc);
    glGetProgramiv(pc, GL_LINK_STATUS, &v);
    CHECK(v == GL_FALSE);
    glReleaseShaderCompiler();
#endif
    NOERR();
    printf(failures ? "shader binary check FAILED\n" : "shader binary check OK (GLES_GLSL %s)\n",
#ifdef GLES_GLSL
           "on"
#else
           "off"
#endif
    );
    return failures ? 1 : 0;
}
