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
/* Memory helpers (gles_util.h). Byte loops written so the compiler cannot turn them into calls
 * of memset/memcpy/memmove (which the library does not have): the attribute below and the
 * -fno-tree-loop-distribute-patterns of the Makefile. */
#include "gles_util.h"
#include <stdint.h>

typedef uint32_t __attribute__((may_alias)) u32a;
#define NOPAT __attribute__((optimize("no-tree-loop-distribute-patterns")))

NOPAT void *gles_memset(void *d, int c, size_t n)
{
    unsigned char *p = d;
    while (n && ((uintptr_t)p & 3)) {
        *p++ = (unsigned char)c;
        n--;
    }
    uint32_t w = (unsigned char)c * 0x01010101u;
    for (; n >= 4; n -= 4, p += 4)
        *(u32a *)(void *)p = w;
    while (n--)
        *p++ = (unsigned char)c;
    return d;
}

NOPAT void *gles_memcpy(void *d, const void *s, size_t n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    if (!(((uintptr_t)p | (uintptr_t)q) & 3)) {
        for (; n >= 4; n -= 4, p += 4, q += 4)
            *(u32a *)(void *)p = *(const u32a *)(const void *)q;
    }
    while (n--)
        *p++ = *q++;
    return d;
}

NOPAT void *gles_memmove(void *d, const void *s, size_t n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    if (p <= q || p >= q + n)
        return gles_memcpy(d, s, n);
    while (n--)
        p[n] = q[n];
    return d;
}

/* The compiler turns copies and zeroing of structures into calls of memcpy and memset (and
 * memmove) whatever the source says. Weak definitions keep the library self-contained: a host
 * that has its own versions overrides them at link time. */
void *memcpy(void *d, const void *s, size_t n) __attribute__((weak, alias("gles_memcpy")));
void *memset(void *d, int c, size_t n) __attribute__((weak, alias("gles_memset")));
void *memmove(void *d, const void *s, size_t n) __attribute__((weak, alias("gles_memmove")));
