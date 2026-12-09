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
/* The MBX driver as the core of the OpenGL ES library: the operations table gles_open() takes. */
#ifndef MBX_GLES_H
#define MBX_GLES_H
#include "gles_platform.h"

/* Table of the driver's operations (driver/mbx.c) in the form of struct gles_platform.gpu:
 *     struct gles_platform plat = {0};
 *     plat.gpu = *mbx_gles_ops();
 * The table is constant and lives as long as the program. */
const struct gles_gpu_ops *mbx_gles_ops(void);

#endif
