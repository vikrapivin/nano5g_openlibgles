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
/* The whole library: gles_open() brings the GPU up itself, then a triangle that turns. Links
 * against examples/port_template.c ("make check"); on the device the host replaces the TODO parts
 * of both files. */
#include <stdint.h>
#include "gles.h"
#include "GLES/gl.h"

#define W 240
#define H 376

static uint8_t arena[2 * 1024 * 1024] __attribute__((aligned(4096)));
static uint16_t screen[W * H];                      /* the RGB565 display buffer the library writes */

/* TODO: send rows y..y+h-1 (columns x..x+w-1) of screen to the panel */
static void update_rect(int x, int y, int w, int h)
{
    (void)x; (void)y; (void)w; (void)h;
}

static const GLfloat tri[] = {
     0.0f,  0.7f, 0.0f,
    -0.6f, -0.5f, 0.0f,
     0.6f, -0.5f, 0.0f,
};

int example_gles(int frames)
{
    struct gles_platform plat = {0};
                                                    /* plat.gpu and plat.usec left empty: the library uses its own */
    plat.fb = screen;
    plat.width = W;
    plat.height = H;
    plat.stride = W;
    plat.update_rect = update_rect;

    int rc = gles_open(&plat, arena, sizeof(arena));
    if (rc)
        return rc;

    for (int i = 0; i < frames; i++) {
        gles_begin_frame();
        glClearColor(0.05f, 0.08f, 0.15f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glRotatef((GLfloat)i * 2.0f, 0.0f, 0.0f, 1.0f);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, tri);
        glColor4f(1.0f, 0.6f, 0.1f, 1.0f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gles_swap();                                /* renders this frame, shows the previous one */
    }
    gles_close();
    return 0;
}

#ifndef EXAMPLE_NO_MAIN
int main(void)
{
    return example_gles(1) ? 1 : 0;
}
#endif
