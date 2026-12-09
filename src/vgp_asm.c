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
/* VGP Lite assembler and disassembler (syntax and encoding: gles_vgpasm.h). Instruction word
 * layout:
 *   w0  [4:0] operation, [7:5] source negate flags (bit 5 + i),
 *       [15:8] source 0 swizzle, [23:16] source 1, [31:24] source 2
 *   w1  [3:0] [7:4] [11:8] source register numbers (low 4 bits), [14:12] constant index / 16,
 *       [15] relative constant, [17:16] [19:18] [21:20] source banks (0 v, 1 c, 2 r),
 *       [25:22] write mask, [29:26] destination number, [30] destination bank (0 o, 1 r) */
#include "gles_vgpasm.h"

static const struct { const char *mn; uint8_t op, nsrc; } ops[] = {
    { "mov", 0x01, 1 }, { "add", 0x02, 2 }, { "mad", 0x03, 3 }, { "mul", 0x04, 2 },
    { "rcp", 0x05, 1 }, { "rsq", 0x06, 1 }, { "dp3", 0x07, 2 }, { "dp4", 0x08, 2 },
    { "min", 0x09, 2 }, { "max", 0x0a, 2 }, { "slt", 0x0b, 2 }, { "sge", 0x0c, 2 },
    { "exp", 0x0d, 1 }, { "log", 0x0e, 1 }, { "lit", 0x0f, 1 }, { "dst", 0x10, 2 },
    { "frc", 0x11, 1 }, { "arl", 0x12, 1 }, { "ex2", 0x13, 1 }, { "lg2", 0x14, 1 },
};
#define NOPS ((int)(sizeof(ops) / sizeof(ops[0])))
#define OP_ARL 0x12

struct src { int bank, index, rel, neg; uint32_t sw; };

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static bool prefix(const char *s, const char *p)
{
    while (*p && *s == *p) { s++; p++; }
    return !*p;
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

static int parse_num(const char **pp)
{
    const char *p = *pp;
    int v = 0, base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    for (;;) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else break;
        v = v * base + d;
        p++;
    }
    *pp = p;
    return v;
}

static int lane(char c)
{
    switch (c) {
    case 'x': return 0;
    case 'y': return 1;
    case 'z': return 2;
    case 'w': return 3;
    }
    return -1;
}

/* swizzle after '.', 1 or 4 letters; identity 0xe4 */
static bool parse_swizzle(const char **pp, uint32_t *sw)
{
    const char *p = *pp;
    *sw = 0xe4;
    if (*p != '.')
        return true;
    p++;
    int l[4], n = 0;
    while (n < 4 && lane(*p) >= 0)
        l[n++] = lane(*p++);
    if (n == 1)
        *sw = (uint32_t)(l[0] * 0x55);
    else if (n == 4)
        *sw = (uint32_t)(l[0] | l[1] << 2 | l[2] << 4 | l[3] << 6);
    else
        return false;
    *pp = p;
    return true;
}

static bool parse_src(const char **pp, struct src *s)
{
    const char *p = skip_ws(*pp);
    s->bank = s->index = s->rel = s->neg = 0;
    s->sw = 0;
    if (*p == '-') {
        s->neg = 1;
        p++;
    }
    if (p[0] == 'c' && p[1] == '[') {
        p += 2;
        if (p[0] != 'a' || p[1] != '0')
            return false;
        p += 2;
        s->bank = 1;
        s->rel = 1;
        if (*p == '+') {
            p++;
            s->index = parse_num(&p);
        }
        if (*p++ != ']')
            return false;
    } else if (*p == 'v' || *p == 'r' || *p == 'c') {
        s->bank = *p == 'v' ? 0 : *p == 'c' ? 1 : 2;
        p++;
        if (*p < '0' || *p > '9')
            return false;
        s->index = parse_num(&p);
    } else {
        return false;
    }
    if ((s->bank == 1 && s->index > 127) || (s->bank != 1 && s->index > 15))
        return false;
    if (!parse_swizzle(&p, &s->sw))
        return false;
    *pp = p;
    return true;
}

const char *gles_vgpasm_line(const char *p, uint32_t *w0, uint32_t *w1)
{
    char mn[8];
    int n = 0;
    p = skip_ws(p);
    while (*p && *p != ' ' && *p != '\t' && n < 7)
        mn[n++] = *p++;
    mn[n] = 0;
    int k = -1;
    for (int i = 0; i < NOPS; i++)
        if (same(mn, ops[i].mn)) { k = i; break; }
    if (k < 0)
        return "unknown operation";
    p = skip_ws(p);
    uint32_t dbank, dindex, mask = 0xf;
    if (ops[k].op == OP_ARL) {                      /* arl a0: encoded with destination field r1 */
        if (p[0] != 'a' || p[1] != '0')
            return "arl writes a0";
        p += 2;
        dbank = 1; dindex = 1;
    } else {
        if (*p != 'o' && *p != 'r')
            return "destination must be oN or rN";
        dbank = *p == 'r';
        p++;
        dindex = (uint32_t)parse_num(&p);
        if (dindex > 15)
            return "destination register out of range";
        if (*p == '.') {
            p++;
            mask = 0;
            while (lane(*p) >= 0)
                mask |= 1u << lane(*p++);
        }
    }
    struct src s[3];
    int cidx = -1, crel = 0;
    for (int i = 0; i < ops[k].nsrc; i++) {
        p = skip_ws(p);
        if (*p++ != ',')
            return "',' expected";
        if (!parse_src(&p, &s[i]))
            return "bad source operand";
        if (s[i].bank == 1) {
            if (cidx >= 0 && (cidx != s[i].index || crel != s[i].rel))
                return "one constant per instruction";
            cidx = s[i].index;
            crel = s[i].rel;
        }
    }
    p = skip_ws(p);
    if (*p)
        return "extra text after the operands";
    *w0 = ops[k].op;
    *w1 = mask << 22 | dindex << 26 | dbank << 30;
    for (int i = 0; i < 3; i++) {
        uint32_t sw = i < ops[k].nsrc ? s[i].sw : 0xe4;
        *w0 |= sw << (8 + 8 * i);
        if (i >= ops[k].nsrc)
            continue;
        *w0 |= (uint32_t)s[i].neg << (5 + i);
        *w1 |= (uint32_t)(s[i].index & 15) << (4 * i) | (uint32_t)s[i].bank << (16 + 2 * i);
    }
    if (cidx >= 0)
        *w1 |= (uint32_t)((cidx >> 4) & 7) << 12 | (uint32_t)crel << 15;
    return NULL;
}

int gles_vgpasm_assemble(const char *text, int len, uint32_t *words, int max_ins,
                         uint32_t *stage_mask, uint32_t range[16], struct gles_vgpasm_error *err)
{
    int count = 0, stage = 2, start = 0, lineno = 0;
    uint32_t loop[16] = { 0 }, cbase[16] = { 0 };
    const char *msg;
    *stage_mask = 0;
    for (int i = 0; i < 16; i++)
        range[i] = 0;
    const char *p = text, *end = text + len;
    char line[96];
    while (p < end) {
        int n = 0;
        lineno++;
        while (p < end && *p != '\n' && n < (int)sizeof(line) - 1)
            line[n++] = *p++;
        while (p < end && *p != '\n')
            p++;
        if (p < end)
            p++;
        line[n] = 0;
        for (int i = 0; i < n; i++)
            if (line[i] == ';' || line[i] == '#' || line[i] == '\r') { line[i] = 0; break; }
        const char *l = skip_ws(line);
        if (!*l || (l[0] == '!' && l[1] == '!'))
            continue;
        if (l[0] == '.') {
            const char *v = l;
            while (*v && *v != ' ' && *v != '\t') v++;
            v = skip_ws(v);
            int num = parse_num(&v);
            if (prefix(l, ".stage")) {
                if (num < 0 || num > 15 || (*stage_mask & (1u << num))) { msg = "bad or repeated .stage"; goto fail; }
                if (count > start && !(*stage_mask & (1u << stage))) { msg = "stage without instructions"; goto fail; }
                stage = num;
                start = count;
            } else if (prefix(l, ".loop") && num >= 1 && num <= 16) {
                loop[stage] = (uint32_t)num - 1;
            } else if (prefix(l, ".cbase") && num >= 0 && num < 128 && !(num & 15)) {
                cbase[stage] = (uint32_t)num >> 4;
            } else {
                msg = "bad directive";
                goto fail;
            }
            continue;
        }
        if (count >= max_ins) { msg = "too many instructions"; goto fail; }
        msg = gles_vgpasm_line(l, &words[2 * count], &words[2 * count + 1]);
        if (msg)
            goto fail;
        count++;
        *stage_mask |= 1u << stage;
        range[stage] = (uint32_t)start | (uint32_t)(count - 1) << 8;
    }
    for (int s = 0; s < 16; s++)
        if (*stage_mask & (1u << s))
            range[s] |= loop[s] << 16 | cbase[s] << 20;
    return count;
fail:
    if (err) {
        err->line = lineno;
        err->msg = msg;
    }
    return -1;
}

/* ---- disassembler ---- */
struct out { char *s; int n, size; bool bad; };

static void put(struct out *o, char c)
{
    if (o->n + 1 < o->size)
        o->s[o->n] = c;
    else
        o->bad = true;
    o->n++;
}

static void puts_(struct out *o, const char *s) { while (*s) put(o, *s++); }

static void putnum(struct out *o, int v, bool hex)
{
    char t[12];
    int n = 0;
    unsigned base = hex ? 16 : 10;
    unsigned u = (unsigned)v;
    do { t[n++] = "0123456789abcdef"[u % base]; u /= base; } while (u);
    if (hex)
        puts_(o, "0x");
    while (n)
        put(o, t[--n]);
}

static void put_swizzle(struct out *o, uint32_t sw)
{
    static const char l[4] = { 'x', 'y', 'z', 'w' };
    if (sw == 0xe4)
        return;
    put(o, '.');
    if (sw == (sw & 3) * 0x55) {
        put(o, l[sw & 3]);
        return;
    }
    for (int i = 0; i < 4; i++)
        put(o, l[(sw >> (2 * i)) & 3]);
}

int gles_vgpasm_disasm(uint32_t w0, uint32_t w1, char *out, int size)
{
    struct out o = { out, 0, size, false };
    int k = -1;
    for (int i = 0; i < NOPS; i++)
        if (ops[i].op == (w0 & 0x1f)) { k = i; break; }
    if (k < 0 || (w0 & 0xe0 & ~(uint32_t)(((1u << ops[k].nsrc) - 1) << 5)))
        return -1;
    puts_(&o, ops[k].mn);
    put(&o, ' ');
    if (ops[k].op == OP_ARL) {
        puts_(&o, "a0");
    } else {
        put(&o, (w1 >> 30) & 1 ? 'r' : 'o');
        putnum(&o, (int)((w1 >> 26) & 15), false);
        uint32_t mask = (w1 >> 22) & 15;
        if (mask != 0xf) {
            put(&o, '.');
            for (int i = 0; i < 4; i++)
                if (mask & (1u << i))
                    put(&o, "xyzw"[i]);
        }
    }
    for (int i = 0; i < ops[k].nsrc; i++) {
        uint32_t bank = (w1 >> (16 + 2 * i)) & 3, idx = (w1 >> (4 * i)) & 15;
        puts_(&o, ", ");
        if ((w0 >> (5 + i)) & 1)
            put(&o, '-');
        if (bank == 1) {
            idx |= ((w1 >> 12) & 7) << 4;
            if ((w1 >> 15) & 1) {
                puts_(&o, "c[a0");
                if (idx) {
                    put(&o, '+');
                    putnum(&o, (int)idx, true);
                }
                put(&o, ']');
            } else {
                put(&o, 'c');
                putnum(&o, (int)idx, false);
            }
        } else if (bank <= 2) {
            put(&o, bank == 0 ? 'v' : 'r');
            putnum(&o, (int)idx, false);
        } else {
            return -1;
        }
        put_swizzle(&o, (w0 >> (8 + 8 * i)) & 0xff);
    }
    if (o.bad)
        return -1;
    out[o.n] = 0;
    return o.n;
}
