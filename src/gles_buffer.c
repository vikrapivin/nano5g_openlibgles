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
/* Buffer objects (OpenGL ES 1.1 core, used by both program kinds). The data live in one pool
 * of GLES_BUFFER_POOL bytes in CPU memory: the vertex words are built by the CPU at draw time
 * (gles_draw.c), so a buffer object is a copy the application may free, read through its
 * name at every draw. Allocation is first come at the top of the pool; when the pool is full
 * the live buffers are moved down (no pointer into the pool outlives a draw). */
#include "gles_internal.h"

#define C gles_c

struct buffer {
    bool used;
    GLenum usage;
    uint32_t off, size;
};

static struct buffer buf[GLES_MAX_BUFFERS];
static uint8_t pool[GLES_BUFFER_POOL] __attribute__((aligned(4)));
static uint32_t pool_top, session;

static void check_session(void)
{
    if (session == gles_session)
        return;
    session = gles_session;
    gles_memset(buf, 0, sizeof(buf));
    pool_top = 0;
}

static const uint8_t *buffer_data(GLuint name, size_t *size)
{
    if (!name || name >= GLES_MAX_BUFFERS || !buf[name].used)
        return NULL;
    *size = buf[name].size;
    return pool + buf[name].off;
}

static void hook(void)
{
    check_session();
    C.buf_data = buffer_data;
}

static struct buffer *bound(GLenum target)
{
    GLuint n;
    if (target == GL_ARRAY_BUFFER) n = C.array_buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) n = C.element_buffer;
    else { gles_error(GL_INVALID_ENUM); return NULL; }
    if (!n) { gles_error(GL_INVALID_OPERATION); return NULL; }
    return &buf[n];
}

/* the live buffers moved to the bottom of the pool, in pool order */
static void compact(void)
{
    uint32_t top = 0;
    for (;;) {
        int next = -1;
        for (int i = 1; i < GLES_MAX_BUFFERS; i++)
            if (buf[i].used && buf[i].size && buf[i].off >= top && (next < 0 || buf[i].off < buf[next].off))
                next = i;
        if (next < 0)
            break;
        if (buf[next].off != top)
            gles_memmove(pool + top, pool + buf[next].off, buf[next].size);
        buf[next].off = top;
        top += (buf[next].size + 3) & ~3u;
    }
    pool_top = top;
}

void glGenBuffers(GLsizei n, GLuint *buffers)
{
    hook();
    if (n < 0) { gles_error(GL_INVALID_VALUE); return; }
    for (GLsizei k = 0; k < n; k++) {
        GLuint name = 0;
        for (GLuint i = 1; i < GLES_MAX_BUFFERS; i++)
            if (!buf[i].used) { name = i; break; }
        buffers[k] = name;
        if (!name) {
            gles_error(GL_OUT_OF_MEMORY);
            continue;
        }
        gles_memset(&buf[name], 0, sizeof(buf[name]));
        buf[name].used = true;
        buf[name].usage = GL_STATIC_DRAW;
    }
}

void glDeleteBuffers(GLsizei n, const GLuint *buffers)
{
    hook();
    if (n < 0) { gles_error(GL_INVALID_VALUE); return; }
    for (GLsizei k = 0; k < n; k++) {
        GLuint b = buffers[k];
        if (!b || b >= GLES_MAX_BUFFERS || !buf[b].used)
            continue;
        buf[b].used = false;
        buf[b].size = 0;
        /* bindings that name it revert to 0 */
        if (C.array_buffer == b) C.array_buffer = 0;
        if (C.element_buffer == b) C.element_buffer = 0;
        struct gles_array *arrays[] = { &C.vertex, &C.colors, &C.normals, &C.texc[0], &C.texc[1] };
        for (unsigned i = 0; i < sizeof(arrays) / sizeof(arrays[0]); i++)
            if (arrays[i]->buffer == b) { arrays[i]->buffer = 0; arrays[i]->ptr = NULL; }
        for (int i = 0; i < 8; i++)
            if (C.gen[i].buffer == b) { C.gen[i].buffer = 0; C.gen[i].ptr = NULL; }
    }
}

GLboolean glIsBuffer(GLuint b)
{
    hook();
    return b && b < GLES_MAX_BUFFERS && buf[b].used;
}

void glBindBuffer(GLenum target, GLuint b)
{
    hook();
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) { gles_error(GL_INVALID_ENUM); return; }
    if (b >= GLES_MAX_BUFFERS) { gles_error(GL_INVALID_VALUE); return; }
    if (b && !buf[b].used) {
        /* a name not from glGenBuffers becomes a buffer when bound */
        gles_memset(&buf[b], 0, sizeof(buf[b]));
        buf[b].used = true;
        buf[b].usage = GL_STATIC_DRAW;
    }
    if (target == GL_ARRAY_BUFFER) C.array_buffer = b;
    else C.element_buffer = b;
}

void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage)
{
    hook();
    if (usage != GL_STREAM_DRAW && usage != GL_STATIC_DRAW && usage != GL_DYNAMIC_DRAW) { gles_error(GL_INVALID_ENUM); return; }
    if (size < 0) { gles_error(GL_INVALID_VALUE); return; }
    struct buffer *b = bound(target);
    if (!b)
        return;
    uint32_t need = ((uint32_t)size + 3) & ~3u;
    if (b->size != (uint32_t)size) {
        b->size = 0;                            /* the old store is free */
        if (pool_top + need > GLES_BUFFER_POOL)
            compact();
        if (pool_top + need > GLES_BUFFER_POOL) {
            gles_error(GL_OUT_OF_MEMORY);
            return;
        }
        b->off = pool_top;
        b->size = (uint32_t)size;
        pool_top += need;
    }
    b->usage = usage;
    if (data && size)
        gles_memcpy(pool + b->off, data, (size_t)size);
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data)
{
    hook();
    struct buffer *b = bound(target);
    if (!b)
        return;
    if (offset < 0 || size < 0 || (uint32_t)(offset + size) > b->size) { gles_error(GL_INVALID_VALUE); return; }
    if (data && size)
        gles_memcpy(pool + b->off + offset, data, (size_t)size);
}

void glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params)
{
    hook();
    struct buffer *b = bound(target);
    if (!b)
        return;
    if (pname == GL_BUFFER_SIZE) *params = (GLint)b->size;
    else if (pname == GL_BUFFER_USAGE) *params = (GLint)b->usage;
    else gles_error(GL_INVALID_ENUM);
}
