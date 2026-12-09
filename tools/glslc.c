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
/* glslc: host build of the library's GLSL vertex-shader compiler (src/gles_glsl.c).
 *
 *   glslc SHADER.vert [name=loc ...]
 *       prints the compiled program as JSON (instruction words, constant image, uniform and
 *       attribute tables) on stdout.
 *   glslc -c NAME SHADER.vert [name=loc ...] [-c NAME2 SHADER2.vert ...]
 *       prints a C header with the GL_SHADER_BINARY_VGP_N5G binary of each shader (what
 *       glShaderBinary loads) as "static const uint8_t NAME[]" and "#define NAME_LEN" (NAME in
 *       upper case); name=loc pins an attribute to an input register.
 *
 * The info log goes to stderr with exit status 1 when a shader does not compile. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "gles_glsl.h"

static struct glsl_program prog;
extern size_t glsl_stack_max;
static char logbuf[4096];
static uint8_t bin[GLSL_SHBIN_MAX];

struct job {
    const char *name, *file;
    struct glsl_binding b[8];
    int nb;
};

static int compile_file(struct job *j)
{
    FILE *f = fopen(j->file, "rb");
    if (!f) {
        perror(j->file);
        return 2;
    }
    static char src[65536];
    size_t n = fread(src, 1, sizeof(src) - 1, f);
    fclose(f);
    src[n] = 0;
    if (!glsl_compile(src, (int)n, j->b, j->nb, &prog, logbuf, sizeof(logbuf))) {
        fputs(logbuf, stderr);
        return 1;
    }
    return 0;
}

static void print_json(void)
{
    printf("{\"ninstr\": %d, \"arls\": %d, \"nops\": %d, \"nconst\": %d, \"inputs\": %d, \"outputs\": %d, \"stack\": %zu,\n",
           prog.ninstr, prog.arls, prog.nops, prog.nconst, prog.inputs, prog.outputs, glsl_stack_max);
    printf(" \"words\": [");
    for (int i = 0; i < prog.ninstr; i++)
        printf("%s[%u, %u]", i ? ", " : "", prog.words[2 * i], prog.words[2 * i + 1]);
    printf("],\n \"konst\": [");
    for (int i = 0; i < prog.nconst; i++)
        printf("%s[%.9g, %.9g, %.9g, %.9g]", i ? ", " : "", prog.konst[i][0], prog.konst[i][1],
               prog.konst[i][2], prog.konst[i][3]);
    printf("],\n \"uniforms\": [");
    for (int i = 0; i < prog.nuni; i++)
        printf("%s{\"name\": \"%s\", \"type\": %d, \"regs\": %d, \"count\": %d, \"base\": %d}", i ? ", " : "",
               prog.uni[i].name, prog.uni[i].type, prog.uni[i].regs, prog.uni[i].count, prog.uni[i].base);
    printf("],\n \"attribs\": [");
    for (int i = 0; i < prog.nattr; i++)
        printf("%s{\"name\": \"%s\", \"type\": %d, \"loc\": %d}", i ? ", " : "", prog.attr[i].name,
               prog.attr[i].type, prog.attr[i].loc);
    printf("]}\n");
}

static void print_header(const struct job *j)
{
    int n = glsl_shbin_encode(&prog, bin);
    printf("/* %s: GL_SHADER_BINARY_VGP_N5G, %d instructions, %d constants (glslc) */\n", j->file, prog.ninstr,
           prog.nconst);
    printf("#define ");
    for (const char *c = j->name; *c; c++)
        putchar(toupper((unsigned char)*c));
    printf("_LEN %d\nstatic const uint8_t %s[%d] = {", n, j->name, n);
    for (int i = 0; i < n; i++)
        printf("%s0x%02x,", i % 12 ? " " : "\n    ", bin[i]);
    printf("\n};\n");
}

int main(int argc, char **argv)
{
    static struct job jobs[32];
    int nj = 0;
    bool header = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c")) {
            if (i + 2 >= argc || nj >= 32) {
                fprintf(stderr, "usage: %s -c NAME SHADER [name=loc ...]\n", argv[0]);
                return 2;
            }
            header = true;
            jobs[nj].name = argv[i + 1];
            jobs[nj].file = argv[i + 2];
            nj++;
            i += 2;
        } else if (strchr(argv[i], '=') && nj) {
            struct job *j = &jobs[nj - 1];
            if (j->nb < 8) {
                char *eq = strchr(argv[i], '=');
                *eq = 0;
                j->b[j->nb].name = argv[i];
                j->b[j->nb].loc = atoi(eq + 1);
                j->nb++;
            }
        } else if (!header && !nj) {
            jobs[nj++].file = argv[i];
        } else {
            fprintf(stderr, "%s: unexpected argument '%s'\n", argv[0], argv[i]);
            return 2;
        }
    }
    if (!nj) {
        fprintf(stderr, "usage: %s SHADER [name=loc ...]\n       %s -c NAME SHADER [name=loc ...] [-c NAME SHADER ...]\n",
                argv[0], argv[0]);
        return 2;
    }
    if (header)
        printf("/* generated by glslc; do not edit */\n#include <stdint.h>\n\n");
    for (int i = 0; i < nj; i++) {
        int r = compile_file(&jobs[i]);
        if (r)
            return r;
        if (header)
            print_header(&jobs[i]);
        else
            print_json();
    }
    return 0;
}
