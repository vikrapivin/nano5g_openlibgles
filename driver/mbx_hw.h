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
/* Services the driver gets from the SoC itself (implemented in mbx_hw.c): the timer, the CPU
 * interrupt mask, the data cache, and the event the interrupt handler sets. The only things that
 * come from the host are the functions of include/gles_port.h. */
#ifndef MBX_HW_H
#define MBX_HW_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* free-running microsecond counter, 32 bits wrapping; thread and interrupt context */
uint32_t mbx_hw_usec(void);

/* mask IRQ at the CPU and return the previous state; restore it. They nest. */
int  mbx_hw_irq_save(void);
void mbx_hw_irq_restore(int state);

/* data cache maintenance for a byte range (ARM1176JZF-S, 32-byte lines).
 * clean_invalidate: write dirty lines back, then drop them (once, at init).
 * invalidate: drop the lines without writing back (after every render, on the frame buffer). */
void mbx_hw_cache_clean_invalidate(const void *addr, size_t len);
void mbx_hw_cache_invalidate(const void *addr, size_t len);

/* the event: init clears it; signal sets it (interrupt context); wait returns when it was set
 * (and clears it) or when timeout_us has passed. The driver re-checks its own state after each
 * return, so an early or a stale return is harmless. */
void mbx_hw_event_init(void);
void mbx_hw_event_signal(void);
void mbx_hw_event_wait(uint32_t timeout_us);

/* tell the host to route interrupt 53 to mbx_irq_handler() (gles_port_irq_attach), and to drop
 * the route (gles_port_irq_detach) */
void mbx_hw_irq_attach(void);
void mbx_hw_irq_detach(void);

#endif
