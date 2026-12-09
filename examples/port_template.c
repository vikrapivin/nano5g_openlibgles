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
/* The whole port of the library to a host: copy this file into your project and replace the TODOs.
 * What each function must do, when it is called and what breaks if it is wrong is in
 * include/gles_port.h. Two functions are required; the rest of the file is optional. */
#include <stdint.h>
#include "gles_port.h"

/* ---- 1. route interrupt 53 to the library (required) -------------------------------------------
 * Interrupt 53 is input 21 of the second vectored interrupt controller (VIC1, 0x38e01000). Your
 * IRQ exception handler reads the VIC status registers and calls the function registered for the
 * interrupt that is pending. This table stands for whatever your dispatcher uses; TODO: replace it
 * by your own registration call (or, if your handler has a fixed case for interrupt 53, call
 * gles_gpu_irq() there and make these two functions empty). */
static void (*irq_vector[96])(void);

void gles_port_irq_attach(void)
{
    irq_vector[53] = gles_gpu_irq;
}

void gles_port_irq_detach(void)
{
    irq_vector[53] = 0;
}

/* Example of the dispatcher side (yours exists already; it also acknowledges the VIC edge latch):
 *     if (VIC1_IRQSTATUS & (1u << 21)) { irq_vector[53](); VIC1EDGE1 = 1u << 21; }               */
void example_irq_dispatch(uint32_t vic1_irq_status)
{
    if ((vic1_irq_status & (1u << 21)) && irq_vector[53])
        irq_vector[53]();
}

/* ---- 2. optional: sleep while the core renders --------------------------------------------------
 * Without these two functions the library polls its flag in a loop, which is correct but keeps the
 * CPU busy for the milliseconds a frame takes. With threads, define both. TODO: example with a
 * binary semaphore (count 0, maximum 1); the names are your RTOS's.
 *
 *     void gles_port_idle(uint32_t max_us) { sem_take_timeout(&gpu_sem, us_to_ticks_round_up(max_us)); }
 *     void gles_port_wake(void)            { sem_give_from_isr(&gpu_sem); }
 */

/* ---- 3. optional: another time base -------------------------------------------------------------
 * The default reads timer E (0x3c7000b4), which counts microseconds if your start-up code has
 * enabled it. TODO: define this function if it has not, and return any free-running 32-bit
 * microsecond counter.
 *
 *     uint32_t gles_port_usec(void) { return my_timer_microseconds(); }
 */
