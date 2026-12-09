/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Viktor Krapivin
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
/* EXAMPLE ONLY, not built here: the port of the library to the Rockbox firmware.
 * The host functions of gles_port.h. The
 * library does the timer, cache, interrupt mask and VIC itself; Rockbox supplies the route of
 * interrupt 53 (its dispatcher calls INT_IRQ53) and a place for the render thread to sleep. */
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "gles_port.h"

static struct semaphore ev_sem;

/* the dispatcher (system-s5l8702.c) calls INT_IRQ53 for interrupt 53 */
void INT_IRQ53(void)
{
    gles_gpu_irq();
}

void gles_port_irq_attach(void)
{
    semaphore_init(&ev_sem, 1, 0);          /* binary: at most one release is remembered */
}

void gles_port_irq_detach(void)
{
}

/* sleep on the semaphore, at most max_us (rounded up to ticks) */
void gles_port_idle(uint32_t max_us)
{
    long tick_us = 1000000 / HZ;
    semaphore_wait(&ev_sem, (long)((max_us + tick_us - 1) / tick_us));
}

void gles_port_wake(void)
{
    semaphore_release(&ev_sem);
}
