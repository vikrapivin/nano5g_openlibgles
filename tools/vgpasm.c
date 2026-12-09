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
/* vgpasm: assembler for the VGP Lite vertex processor of the nano 5G (the OpenGL ES library's
 * built-in vertex programs). A thin main around src/vgp_asm.c, the assembler the library also
 * uses for GL_PROGRAM_FORMAT_ASCII_ARB.
 *
 *   vgpasm [-p prefix] [-c out.c] [-h out.h] [-s out.h] [-b out.bin] [-v] prog.s ...
 *
 * Each prog.s becomes an array <prefix><name> (name = file name without directory and ".s";
 * default prefix "vgp_") of 32-bit words, two per instruction, and the macros
 * <PREFIX>_<NAME>_STAGE, _FIRST, _COUNT and _CBASE (PREFIX = the prefix in upper case without a
 * trailing '_'). -c writes the definitions, -h the extern declarations and the macros, -s a
 * header with static definitions (for a single user), -b the raw little-endian words of the
 * (single) program, -v assembles every instruction again from its disassembly and compares.
 *
 * Source: one instruction per line (syntax in include/gles_vgpasm.h and vgp/README), ';' starts
 * a comment; the comment-only lines become the program's description in the header. The
 * directives .stage N, .loop N and .cbase N are the assembler's; .first N (the slot of the
 * first instruction in the core's program memory) is the tool's. A program is one stage. */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gles_vgpasm.h"

#define MAX_FILES 64
#define MAX_INS 256
#define MAX_LINES 256

struct program {
    const char *path;
    char name[48];
    int stage, first, cbase, nins;
    uint32_t words[2 * MAX_INS];
    char *text[MAX_INS];            /* the source of each instruction */
    char *doc[MAX_LINES];
    int ndoc;
};

static void die(const char *fmt, const char *a, int n, const char *b)
{
    fprintf(stderr, fmt, a, n, b);
    exit(1);
}

static char *dupstr(const char *s)
{
    char *d = malloc(strlen(s) + 1);
    if (!d)
        die("%s%d%s out of memory\n", "", 0, "");
    return strcpy(d, s);
}

static char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s))
        s++;
    for (e = s + strlen(s); e > s && isspace((unsigned char)e[-1]);)
        *--e = 0;
    return s;
}

static void assemble(struct program *p, const char *prefix)
{
    FILE *f = fopen(p->path, "r");
    char line[512], *buf;
    size_t n = 0, cap = 1 << 16;
    const char *base = strrchr(p->path, '/');
    int first = 0, lineno = 0, i;
    struct gles_vgpasm_error err;
    uint32_t mask, range[16];

    if (!f)
        die("%s%d%s: cannot open\n", p->path, 0, "");
    base = base ? base + 1 : p->path;
    snprintf(p->name, sizeof(p->name), "%s%s", prefix, base);
    if (strlen(p->name) > 2 && !strcmp(p->name + strlen(p->name) - 2, ".s"))
        p->name[strlen(p->name) - 2] = 0;
    buf = malloc(cap);
    buf[0] = 0;
    while (fgets(line, sizeof(line), f)) {
        char *l, *cut;
        lineno++;
        line[strcspn(line, "\r\n")] = 0;
        l = trim(line);
        if (*l == ';') {
            l = trim(l + 1);
            if (*l && p->ndoc < MAX_LINES)
                p->doc[p->ndoc++] = dupstr(l);
            l = (char *)"";
        } else if ((cut = strpbrk(l, ";#"))) {
            *cut = 0;
            l = trim(l);
        }
        if (!strncmp(l, ".first", 6)) {
            first = (int)strtol(l + 6, NULL, 0);
            l = (char *)"";
        } else if (*l && *l != '.') {
            if (p->nins >= MAX_INS)
                die("%s:%d: %s\n", p->path, lineno, "too many instructions");
            p->text[p->nins++] = dupstr(l);
        }
        n += (size_t)snprintf(buf + n, cap - n, "%s\n", l);
    }
    fclose(f);
    p->nins = gles_vgpasm_assemble(buf, (int)n, p->words, MAX_INS, &mask, range, &err);
    if (p->nins < 0)
        die("%s:%d: %s\n", p->path, err.line, err.msg);
    if (!mask || (mask & (mask - 1)))
        die("%s:%d: %s\n", p->path, 0, "a program is exactly one stage");
    for (i = 0; !(mask >> i & 1); i++)
        ;
    p->stage = i;
    p->first = first;
    p->cbase = (int)(range[i] >> 20 & 15) * 16;
    free(buf);
}

static void verify(const struct program *p)
{
    int i;
    for (i = 0; i < p->nins; i++) {
        char back[96];
        uint32_t v0, v1;
        if (gles_vgpasm_disasm(p->words[2 * i], p->words[2 * i + 1], back, sizeof(back)) < 0 ||
            gles_vgpasm_line(back, &v0, &v1) || v0 != p->words[2 * i] || v1 != p->words[2 * i + 1])
        {
            fprintf(stderr, "%s: round trip failed: %s\n", p->path, p->text[i]);
            exit(1);
        }
    }
}

static FILE *open_out(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(1);
    }
    return f;
}

static void macro_prefix(const char *prefix, char *out, size_t size)
{
    size_t i, n = strlen(prefix);
    if (n && prefix[n - 1] == '_')
        n--;
    for (i = 0; i < n && i + 1 < size; i++)
        out[i] = (char)toupper((unsigned char)prefix[i]);
    out[i] = 0;
}

/* the macros and the description of one program; the array name is name */
static void write_head(FILE *f, const struct program *p, const char *prefix)
{
    char up[48], mp[32];
    int i;
    macro_prefix(prefix, mp, sizeof(mp));
    for (i = 0; p->name[i + strlen(prefix)]; i++)
        up[i] = (char)toupper((unsigned char)p->name[i + strlen(prefix)]);
    up[i] = 0;
    fprintf(f, "\n/* %s: stage %d, slots %d..%d, constant base 0x%x\n", p->name + strlen(prefix), p->stage,
            p->first, p->first + p->nins - 1, p->cbase);
    for (i = 0; i < p->ndoc; i++)
        fprintf(f, " * %s\n", p->doc[i]);
    fprintf(f, " */\n#define %s_%s_STAGE %d\n#define %s_%s_FIRST %d\n#define %s_%s_COUNT %d\n"
               "#define %s_%s_CBASE 0x%x\n",
            mp, up, p->stage, mp, up, p->first, mp, up, p->nins, mp, up, p->cbase);
}

static void write_defs(FILE *f, const struct program *p, const char *storage)
{
    int i;
    fprintf(f, "%sconst uint32_t %s[] = {\n", storage, p->name);
    for (i = 0; i < p->nins; i++)
        fprintf(f, "    0x%08lx, 0x%08lx,  /* %s */\n", (unsigned long)p->words[2 * i],
                (unsigned long)p->words[2 * i + 1], p->text[i]);
    fprintf(f, "};\n");
}

static void usage(void)
{
    fprintf(stderr, "usage: vgpasm [-p prefix] [-c out.c] [-h out.h] [-s out.h] [-b out.bin] [-v] prog.s ...\n");
    exit(1);
}

#define BANNER "/* Generated by tools/vgpasm. Do not edit: change the .s sources. */\n"

int main(int argc, char **argv)
{
    static struct program progs[MAX_FILES];
    const char *prefix = "vgp_", *cout = NULL, *hout = NULL, *sout = NULL, *bout = NULL;
    int i, k, nprogs = 0, vflag = 0;
    FILE *f;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) prefix = argv[++i];
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) cout = argv[++i];
        else if (!strcmp(argv[i], "-h") && i + 1 < argc) hout = argv[++i];
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) sout = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) bout = argv[++i];
        else if (!strcmp(argv[i], "-v")) vflag = 1;
        else if (argv[i][0] == '-' || nprogs == MAX_FILES) usage();
        else progs[nprogs++].path = argv[i];
    }
    if (!nprogs || (!cout && !hout && !sout && !bout && !vflag) || (bout && nprogs != 1))
        usage();
    for (i = 0; i < nprogs; i++) {
        assemble(&progs[i], prefix);
        if (vflag)
            verify(&progs[i]);
    }
    if (cout) {
        f = open_out(cout);
        fputs(BANNER "\n#include <stdint.h>\n", f);
        for (i = 0; i < nprogs; i++) {
            write_head(f, &progs[i], prefix);
            write_defs(f, &progs[i], "");
        }
        fclose(f);
    }
    if (hout) {
        f = open_out(hout);
        fputs(BANNER "\n#ifndef VGPASM_GENERATED_H\n#define VGPASM_GENERATED_H\n\n#include <stdint.h>\n", f);
        for (i = 0; i < nprogs; i++) {
            write_head(f, &progs[i], prefix);
            fprintf(f, "extern const uint32_t %s[%d];\n", progs[i].name, 2 * progs[i].nins);
        }
        fputs("\n#endif\n", f);
        fclose(f);
    }
    if (sout) {
        f = open_out(sout);
        fputs(BANNER "\n#ifndef VGPASM_GENERATED_H\n#define VGPASM_GENERATED_H\n\n#include <stdint.h>\n", f);
        for (i = 0; i < nprogs; i++) {
            write_head(f, &progs[i], prefix);
            write_defs(f, &progs[i], "static ");
        }
        fputs("\n#endif\n", f);
        fclose(f);
    }
    if (bout) {
        f = fopen(bout, "wb");
        if (!f) {
            perror(bout);
            return 1;
        }
        for (k = 0; k < 2 * progs[0].nins; k++) {
            uint32_t w = progs[0].words[k];
            fputc((int)(w & 0xff), f);
            fputc((int)(w >> 8 & 0xff), f);
            fputc((int)(w >> 16 & 0xff), f);
            fputc((int)(w >> 24 & 0xff), f);
        }
        fclose(f);
    }
    return 0;
}
