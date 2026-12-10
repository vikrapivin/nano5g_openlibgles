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
/* vgpasm: build tool for the VGP Lite vertex programs of the nano 5G. A thin main around
 * src/vgp_asm.c, the assembler the library also uses for GL_PROGRAM_FORMAT_ASCII_ARB.
 *
 *   vgpasm -l LIST -o OUT.h [-p PREFIX] [-v]     a program list -> one program set
 *   vgpasm [-v] [-b OUT.bin] PROG.s              one program (a user program): check, raw words
 *
 * List mode reads the program list (vgp/programs.h: VGP_CONST(NAME, n) and VGP_STEP(NAME, prog,
 * ...) lines, other lines and C comments ignored), assembles vgp/<prog>.s next to the list for
 * every program, gives constant blocks their entries from 0 and steps their stages from 1 in list
 * order, packs the programs into slots from 0 in list order and writes OUT.h: the constant
 * entries <PREFIX>_C_<NAME> (and the block sizes <PREFIX>_C_<NAME>_N), the stages <PREFIX>_STAGE_<STEP>, the handles <PREFIX>_<PROG>,
 * <PREFIX>_SLOTS and <PREFIX>_CONSTS, and the set <prefix>_set (include/vgp_set.h). It fails
 * when the set needs more than 256 slots, 15 stages or 128 constant entries.
 *
 * Program sources: one instruction per line (include/gles_vgpasm.h), ';' starts a comment, the
 * comment-only lines become the program's description. Constants are c<N>, or c[NAME] / c[NAME+k]
 * for a block of the list. The one directive is .cbase N (the stage's constant base, a multiple
 * of 16, default 0); the stage and the slots come from the list. -v assembles every instruction
 * again from its disassembly and compares. */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gles_vgpasm.h"

#define MAX_PROGS 64
#define MAX_CONSTS 64
#define MAX_STEPS 15
#define MAX_INS 256
#define MAX_LINES 64
#define SLOTS 256
#define CONSTS 128

struct cblock {
    char name[32];
    int first, n;
};

struct program {
    char name[32];
    int step, stage, first, nins;
    unsigned cbase;
    uint32_t words[2 * MAX_INS];
    char *text[MAX_INS];            /* the source of each instruction, constants by name */
    char *doc[MAX_LINES];
    int ndoc;
};

static struct cblock consts[MAX_CONSTS];
static int nconsts, nconst_entries;
static char steps[MAX_STEPS][32];
static int nsteps;
static struct program progs[MAX_PROGS];
static int nprogs;

static void die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
#include <stdarg.h>
static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("vgpasm: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static char *dupstr(const char *s)
{
    char *d = malloc(strlen(s) + 1);
    if (!d)
        die("out of memory");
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

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;
    if (!f)
        die("%s: cannot open", path);
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n)
        die("%s: cannot read", path);
    buf[n] = 0;
    fclose(f);
    return buf;
}

static int ident(const char *s, int n)
{
    if (n <= 0 || n >= 32 || !(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return 0;
    for (int i = 0; i < n; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_'))
            return 0;
    return 1;
}

static const struct cblock *find_const(const char *name, int n)
{
    for (int i = 0; i < nconsts; i++)
        if ((int)strlen(consts[i].name) == n && !strncmp(consts[i].name, name, (size_t)n))
            return &consts[i];
    return NULL;
}

/* ---- the list ---- */
static void parse_list(const char *path)
{
    char *text = read_file(path), *p, *line, *lsave, *asave;
    /* C comments out (newlines kept for the line numbers) */
    for (p = text; *p; p++)
        if (p[0] == '/' && p[1] == '*') {
            char *e = strstr(p + 2, "*/");
            if (!e)
                die("%s: unterminated comment", path);
            for (; p < e + 2; p++)
                if (*p != '\n')
                    *p = ' ';
            p--;
        }
    for (line = strtok_r(text, "\n", &lsave); line; line = strtok_r(NULL, "\n", &lsave)) {
        char *l = trim(line), *a, *e, *args[1 + 8];
        int nargs = 0, is_const;
        if (!strncmp(l, "VGP_CONST(", 10))
            is_const = 1;
        else if (!strncmp(l, "VGP_STEP(", 9))
            is_const = 0;
        else
            continue;
        a = strchr(l, '(') + 1;
        e = strrchr(l, ')');
        if (!e || trim(e + 1)[0])
            die("%s: '%s': expected NAME(...)", path, l);
        *e = 0;
        for (char *t = strtok_r(a, ",", &asave); t; t = strtok_r(NULL, ",", &asave)) {
            if (nargs == 9)
                die("%s: '%s': too many programs on one step", path, l);
            args[nargs++] = trim(t);
        }
        if (nargs < 2 || !ident(args[0], (int)strlen(args[0])))
            die("%s: '%s': expected a name and at least one value", path, l);
        if (is_const) {
            char *end;
            long n = strtol(args[1], &end, 0);
            if (nargs != 2 || *end || n < 1)
                die("%s: VGP_CONST(%s): the size must be a number >= 1", path, args[0]);
            if (find_const(args[0], (int)strlen(args[0])))
                die("%s: constant block %s declared twice", path, args[0]);
            if (nconsts == MAX_CONSTS)
                die("%s: too many constant blocks", path);
            snprintf(consts[nconsts].name, sizeof(consts[0].name), "%s", args[0]);
            consts[nconsts].first = nconst_entries;
            consts[nconsts].n = (int)n;
            nconst_entries += (int)n;
            nconsts++;
            if (nconst_entries > CONSTS)
                die("%s: the constant blocks need %d entries up to %s; the VGP Lite has %d",
                    path, nconst_entries, args[0], CONSTS);
        } else {
            for (int i = 0; i < nsteps; i++)
                if (!strcmp(steps[i], args[0]))
                    die("%s: step %s declared twice", path, args[0]);
            if (nsteps == MAX_STEPS)
                die("%s: step %s would be stage %d; the VGP Lite has stages 1..%d", path, args[0],
                    nsteps + 1, MAX_STEPS);
            snprintf(steps[nsteps], sizeof(steps[0]), "%s", args[0]);
            for (int i = 1; i < nargs; i++) {
                if (!ident(args[i], (int)strlen(args[i])))
                    die("%s: step %s: '%s' is not a program name", path, args[0], args[i]);
                for (int k = 0; k < nprogs; k++)
                    if (!strcmp(progs[k].name, args[i]))
                        die("%s: program %s listed twice", path, args[i]);
                if (nprogs == MAX_PROGS)
                    die("%s: too many programs", path);
                snprintf(progs[nprogs].name, sizeof(progs[0].name), "%s", args[i]);
                progs[nprogs].step = nsteps;
                progs[nprogs].stage = nsteps + 1;
                nprogs++;
            }
            nsteps++;
        }
    }
    free(text);
}

/* c[NAME] and c[NAME+k] -> c<entry>; c[a0+N] stays */
static void subst_consts(const char *path, int lineno, const char *in, char *out, size_t size)
{
    size_t o = 0;
    while (*in) {
        if (in[0] == 'c' && in[1] == '[' && (isupper((unsigned char)in[2]) || in[2] == '_')) {
            const char *n = in + 2, *e = n;
            long k = 0;
            while (isalnum((unsigned char)*e) || *e == '_')
                e++;
            const struct cblock *b = find_const(n, (int)(e - n));
            if (!b)
                die("%s:%d: unknown constant block '%.*s'", path, lineno, (int)(e - n), n);
            if (*e == '+') {
                char *end;
                k = strtol(e + 1, &end, 0);
                e = end;
            }
            if (*e != ']')
                die("%s:%d: expected c[NAME] or c[NAME+k]", path, lineno);
            if (k < 0 || k >= b->n)
                die("%s:%d: c[%s+%ld]: the block has %d entries", path, lineno, b->name, k, b->n);
            o += (size_t)snprintf(out + o, size - o, "c%d", b->first + (int)k);
            in = e + 1;
        } else if (o + 1 < size) {
            out[o++] = *in++;
        } else {
            in++;
        }
        if (o >= size)
            die("%s:%d: line too long", path, lineno);
    }
    out[o] = 0;
}

/* one program file; list programs take no .stage / .loop, and run in one stage */
static void assemble(struct program *p, const char *path, int listed)
{
    char *text = read_file(path), *buf, *line, *save;
    size_t n = 0, cap = strlen(text) * 2 + 64;
    int lineno = 0;
    struct gles_vgpasm_error err;
    uint32_t mask, range[16];

    buf = malloc(cap);
    buf[0] = 0;
    for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *l, *cut, sub[256];
        lineno++;
        line[strcspn(line, "\r")] = 0;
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
        if (listed && (!strncmp(l, ".stage", 6) || !strncmp(l, ".loop", 5) || !strncmp(l, ".first", 6)))
            die("%s:%d: %s: the stage and the slots come from the list, the passes from the draw",
                path, lineno, l);
        if (*l && *l != '.') {
            if (p->nins >= MAX_INS)
                die("%s:%d: too many instructions", path, lineno);
            p->text[p->nins++] = dupstr(l);
        }
        subst_consts(path, lineno, l, sub, sizeof(sub));
        n += (size_t)snprintf(buf + n, cap - n, "%s\n", sub);
    }
    p->nins = gles_vgpasm_assemble(buf, (int)n, p->words, MAX_INS, &mask, range, &err);
    if (p->nins < 0)
        die("%s:%d: %s", path, err.line, err.msg);
    if (!p->nins)
        die("%s: no instructions", path);
    if (listed) {
        if (mask != 1u << 2)
            die("%s: a listed program is one stage", path);
        p->cbase = (range[2] >> 20 & 15) * 16;
    }
    free(buf);
    free(text);
}

static void verify(const struct program *p, const char *path)
{
    for (int i = 0; i < p->nins; i++) {
        char back[96];
        uint32_t v0, v1;
        if (gles_vgpasm_disasm(p->words[2 * i], p->words[2 * i + 1], back, sizeof(back)) < 0 ||
            gles_vgpasm_line(back, &v0, &v1) || v0 != p->words[2 * i] || v1 != p->words[2 * i + 1])
            die("%s: round trip failed: %s", path, p->text[i]);
    }
}

static FILE *open_out(const char *path, const char *mode)
{
    FILE *f = fopen(path, mode);
    if (!f) {
        perror(path);
        exit(1);
    }
    return f;
}

static void upper(const char *s, char *out, size_t size)
{
    size_t i;
    for (i = 0; s[i] && i + 1 < size; i++)
        out[i] = (char)toupper((unsigned char)s[i]);
    out[i] = 0;
}

static void lower(const char *s, char *out, size_t size)
{
    size_t i;
    for (i = 0; s[i] && i + 1 < size; i++)
        out[i] = (char)tolower((unsigned char)s[i]);
    out[i] = 0;
}

static void write_set(const char *path, const char *list, const char *prefix)
{
    char P[32], p[32], up[32];
    FILE *f = open_out(path, "w");
    int slots = 0;
    upper(prefix, P, sizeof(P));
    lower(prefix, p, sizeof(p));
    for (int i = 0; i < nprogs; i++)
        slots += progs[i].nins;
    fprintf(f, "/* Generated by tools/vgpasm from %s. Do not edit: change the list and the .s sources. */\n"
               "#ifndef %s_PROGRAM_SET_H\n#define %s_PROGRAM_SET_H\n\n#include <stdint.h>\n#include \"vgp_set.h\"\n\n", list, P, P);
    fprintf(f, "/* constant entries: one block per VGP_CONST, in list order */\n");
    for (int i = 0; i < nconsts; i++)
        fprintf(f, "#define %s_C_%s %d\n#define %s_C_%s_N %d\n", P, consts[i].name, consts[i].first,
                P, consts[i].name, consts[i].n);
    fprintf(f, "#define %s_CONSTS %d    /* entries used */\n\n/* stages: one per VGP_STEP, from 1 in list order */\n",
            P, nconst_entries);
    for (int i = 0; i < nsteps; i++)
        fprintf(f, "#define %s_STAGE_%s %d\n", P, steps[i], i + 1);
    fprintf(f, "\n#define %s_SLOTS %d    /* slots used from 0; the rest is free */\n\n/* handles */\nenum {\n", P, slots);
    for (int i = 0; i < nprogs; i++) {
        upper(progs[i].name, up, sizeof(up));
        fprintf(f, "    %s_%s,\n", P, up);
    }
    fprintf(f, "    %s_PROGRAMS\n};\n\n/* the words, slot 0 first */\nstatic const uint32_t %s_words[] = {\n", P, p);
    for (int i = 0; i < nprogs; i++) {
        const struct program *q = &progs[i];
        fprintf(f, "    /* %s: stage %d (%s), slots %d..%d, constant base %u */\n", q->name, q->stage, steps[q->step],
                q->first, q->first + q->nins - 1, q->cbase);
        for (int k = 0; k < q->ndoc; k++)
            fprintf(f, "    /*   %s */\n", q->doc[k]);
        for (int k = 0; k < q->nins; k++)
            fprintf(f, "    0x%08lx, 0x%08lx,  /* %s */\n", (unsigned long)q->words[2 * k],
                    (unsigned long)q->words[2 * k + 1], q->text[k]);
    }
    fprintf(f, "};\n\nstatic const struct vgp_prog %s_progs[%s_PROGRAMS] = {\n", p, P);
    for (int i = 0; i < nprogs; i++) {
        const struct program *q = &progs[i];
        upper(q->name, up, sizeof(up));
        fprintf(f, "    [%s_%s] = { %d, %d, %d, 0x%08lxu },\n", P, up, q->stage, q->first, q->nins,
                (unsigned long)((uint32_t)q->first | (uint32_t)(q->first + q->nins - 1) << 8 | (q->cbase >> 4) << 20));
    }
    fprintf(f, "};\n\nstatic const struct vgp_set %s_set = { %s_words, %s_SLOTS, %s_PROGRAMS, %s_progs };\n\n#endif\n",
            p, p, P, P, p);
    fclose(f);
}

static void usage(void)
{
    fprintf(stderr, "usage: vgpasm -l LIST -o OUT.h [-p PREFIX] [-v]\n"
                    "       vgpasm [-v] [-b OUT.bin] PROG.s\n");
    exit(1);
}

int main(int argc, char **argv)
{
    const char *list = NULL, *out = NULL, *prefix = "vgp", *bout = NULL, *prog = NULL;
    int vflag = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-l") && i + 1 < argc) list = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) prefix = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) bout = argv[++i];
        else if (!strcmp(argv[i], "-v")) vflag = 1;
        else if (argv[i][0] == '-' || prog) usage();
        else prog = argv[i];
    }
    if (list) {
        char dir[512], path[600];
        const char *slash = strrchr(list, '/');
        int slots = 0;
        if (prog || bout || (!out && !vflag) || !ident(prefix, (int)strlen(prefix)))
            usage();
        snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - list) : 1, slash ? list : ".");
        parse_list(list);
        if (!nprogs)
            die("%s: no VGP_STEP", list);
        for (int i = 0; i < nprogs; i++) {
            snprintf(path, sizeof(path), "%.511s/%.31s.s", dir, progs[i].name);
            assemble(&progs[i], path, 1);
            if (vflag)
                verify(&progs[i], path);
            progs[i].first = slots;
            slots += progs[i].nins;
            if (slots > SLOTS)
                die("%s: the programs need %d slots up to %s; the VGP Lite has %d", list, slots, progs[i].name, SLOTS);
        }
        if (out)
            write_set(out, list, prefix);
        return 0;
    }
    if (!prog || out || (!bout && !vflag))
        usage();
    assemble(&progs[0], prog, 0);
    if (vflag)
        verify(&progs[0], prog);
    if (bout) {
        FILE *f = open_out(bout, "wb");
        for (int k = 0; k < 2 * progs[0].nins; k++) {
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
