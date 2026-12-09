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
/* The few memory and string helpers the library needs, so it calls nothing outside itself. */
#ifndef GLES_UTIL_H
#define GLES_UTIL_H
#include <stddef.h>

void *gles_memset(void *d, int c, size_t n);
void *gles_memcpy(void *d, const void *s, size_t n);
void *gles_memmove(void *d, const void *s, size_t n);

static inline int gles_memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

static inline int gles_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static inline int gles_strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b)
            return (unsigned char)*a - (unsigned char)*b;
        if (!*a)
            return 0;
    }
    return 0;
}

static inline size_t gles_strlcpy(char *d, const char *s, size_t size)
{
    size_t n = 0;
    while (s[n]) {
        if (n + 1 < size)
            d[n] = s[n];
        n++;
    }
    if (size)
        d[n < size ? n : size - 1] = 0;
    return n;
}
#endif
