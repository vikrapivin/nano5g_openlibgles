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
/* The whole porting interface of the library, on the nano 5G (S5L8730).
 *
 * The library does everything that is only hardware of this chip by itself: the GPU registers and
 * command windows, the clock gates, the VIC1 enable bit of interrupt 53, the ARM1176 data cache
 * maintenance, the CPU interrupt mask, the microsecond timer register and the wait for the
 * core's interrupt. The host has to provide only what the library cannot know:
 *
 *   1. the route of interrupt 53 to gles_gpu_irq()      gles_port_irq_attach / _detach  (required)
 *   2. a place to sleep while the core renders           gles_port_idle / gles_port_wake (optional)
 *   3. a time base other than timer E                    gles_port_usec                  (optional)
 *   4. the arena: a block of RAM passed to gles_open()   (a parameter, not a function)
 *   5. the display: RGB565 buffer and update_rect        (struct gles_platform)
 *
 * examples/port_template.c is the complete port: copy it and replace the TODOs.
 *
 * The functions marked required must exist at link time. The optional ones have weak defaults in
 * the library; defining them in the host replaces the default. */
#ifndef GLES_PORT_H
#define GLES_PORT_H
#include <stdint.h>

/* ---- exported by the library, called by the host ---------------------------------------------- */

/* The interrupt handler of the GPU. The host calls it whenever interrupt 53 (second vectored
 * interrupt controller, input 21 = bit 21 of VIC1 IRQ status) is pending: from its IRQ exception
 * handler, in interrupt context, IRQs masked. The handler clears the source in the core. The
 * library does not touch the VIC's edge latch: the host's dispatcher acknowledges it as it does
 * for every interrupt of this chip (write the bit, 1 << 21, to VIC1EDGE1 at 0x38e0200c, before or
 * after the call).
 * Why the host calls it: the CPU has one IRQ vector, owned by the host's interrupt dispatcher;
 * the library cannot install itself without knowing that dispatcher. If gles_gpu_irq() is never
 * called, gles_open() fails with GLES_GPU_E_TIMEOUT after 200 ms (the first wait of the bring-up);
 * mbx_get_stats() then shows irqs = 0 (see docs/GPU-DRIVER.md, timeout diagnostics). */
void gles_gpu_irq(void);

/* ---- required, provided by the host ----------------------------------------------------------- */

/* Called once by gles_open() (thread context, IRQs enabled), just before the library unmasks
 * interrupt 53 at the VIC. Make the host's dispatcher call gles_gpu_irq() for interrupt 53: store
 * the function in the dispatcher's table, or do nothing when the dispatcher already calls it from
 * a fixed entry. Nothing else: the VIC enable bit and the event enable of the core are the
 * library's. If it is wrong the core's interrupt is never handled and every wait times out. */
void gles_port_irq_attach(void);

/* Called by gles_close() after the library has masked interrupt 53 at the VIC: remove the route
 * again (or do nothing). */
void gles_port_irq_detach(void);

/* ---- optional, weak defaults in the library --------------------------------------------------- */

/* Free-running counter in microseconds, 32 bits, wrapping; thread and interrupt context.
 * Default: the timer E counter register 0x3c7000b4, which counts microseconds when the
 * start-up code has enabled the timer block (clock gate on, timer E running at 1 MHz). If your
 * start-up does not, or uses another timer, define this function. A counter that runs at the wrong
 * rate stretches or shrinks every timeout of the driver (reset waits of 500 us, 50 us FIFO waits,
 * 200 ms event waits); one that does not run makes the first wait expire at once. */
uint32_t gles_port_usec(void);

/* The library is waiting for the core: it calls this in a loop until its flag is set or the time
 * is up (thread context). Return after sleeping at most max_us microseconds, or earlier when
 * gles_port_wake() was called. Default: return at once (busy polling). Define it on a system
 * with threads so other threads run during the render (a render takes milliseconds). It must be
 * safe to return early or late: the library re-checks its flag and its clock each time. */
void gles_port_idle(uint32_t max_us);

/* Called from gles_gpu_irq() (interrupt context, must not block) after the library has set its
 * flag: wake the thread sleeping in gles_port_idle(). Default: nothing. A host that defines
 * gles_port_idle() with a real sleep defines this too; without it the sleeper wakes only when
 * max_us has passed (frames get up to max_us slower). */
void gles_port_wake(void);

#endif
