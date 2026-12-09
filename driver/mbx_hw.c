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
/* Hardware services of the MBX driver on the S5L8730, and the defaults of the optional host
 * functions of gles_port.h. Everything here is a register or coprocessor access of this SoC; on a
 * host that is not an ARM (the library's "make check") the functions are stubs. */
#include "mbx_hw.h"
#include "mbx.h"
#include "mbx_regs.h"
#include "gles_port.h"

/* ---- time: timer E counter, 1 count = 1 microsecond once the system start-up has enabled it ---- */
__attribute__((weak)) uint32_t gles_port_usec(void)
{
#ifdef __arm__
    return *(volatile uint32_t *)MBX_TIMER_USEC_REG;
#else
    static uint32_t fake;
    return fake += 50;              /* host check only: time passes between readings */
#endif
}

uint32_t mbx_hw_usec(void)
{
    return gles_port_usec();
}

/* ---- CPU interrupt mask: the I bit (0x80) of the CPSR ---- */
int mbx_hw_irq_save(void)
{
#ifdef __arm__
    unsigned old, tmp;
    __asm__ volatile("mrs %0, cpsr\n\torr %1, %0, #0x80\n\tmsr cpsr_c, %1"
                     : "=&r"(old), "=&r"(tmp) : : "memory", "cc");
    return (int)old;
#else
    return 0;
#endif
}

void mbx_hw_irq_restore(int state)
{
#ifdef __arm__
    unsigned cur;
    __asm__ volatile("mrs %0, cpsr\n\tbic %0, %0, #0x80\n\torr %0, %0, %1\n\tmsr cpsr_c, %0"
                     : "=&r"(cur) : "r"((unsigned)state & 0x80u) : "memory", "cc");
#else
    (void)state;
#endif
}

/* ---- data cache: clean / invalidate by virtual address (CP15 c7), then drain the write buffer ---- */
#define CACHE_LINE 32u

void mbx_hw_cache_clean_invalidate(const void *addr, size_t len)
{
#ifdef __arm__
    uintptr_t p = (uintptr_t)addr & ~(uintptr_t)(CACHE_LINE - 1), end = (uintptr_t)addr + len;
    for (; p < end; p += CACHE_LINE)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(p) : "memory");   /* clean + invalidate D line */
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" : : "r"(0) : "memory");       /* drain write buffer */
#else
    (void)addr; (void)len;
#endif
}

void mbx_hw_cache_invalidate(const void *addr, size_t len)
{
#ifdef __arm__
    uintptr_t a = (uintptr_t)addr, p = a & ~(uintptr_t)(CACHE_LINE - 1), end = a + len;
    for (; p < end; p += CACHE_LINE) {
        /* a line only partly inside the range may hold other data: clean it too */
        bool edge = p < a || p + CACHE_LINE > end;
        if (edge)
            __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(p) : "memory");   /* clean + invalidate */
        else
            __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(p) : "memory");    /* invalidate D line */
    }
#else
    (void)addr; (void)len;
#endif
}

/* ---- event: a flag the handler sets; waiters poll it and give the host a chance to sleep ---- */
static volatile uint32_t ev_pending;

/* optional host functions: by default the wait is a busy poll */
__attribute__((weak)) void gles_port_idle(uint32_t max_us) { (void)max_us; }
__attribute__((weak)) void gles_port_wake(void) {}

void mbx_hw_event_init(void)
{
    ev_pending = 0;
}

void mbx_hw_event_signal(void)
{
    ev_pending = 1;
    gles_port_wake();
}

void mbx_hw_event_wait(uint32_t timeout_us)
{
    uint32_t t0 = mbx_hw_usec();
    while (!ev_pending) {
        uint32_t used = mbx_hw_usec() - t0;
        if (used >= timeout_us)
            break;
        gles_port_idle(timeout_us - used);
    }
    ev_pending = 0;
}

/* ---- interrupt 53 ---- */
void mbx_hw_irq_attach(void)
{
    gles_port_irq_attach();
}

void mbx_hw_irq_detach(void)
{
    gles_port_irq_detach();
}

void gles_gpu_irq(void)
{
    mbx_irq_handler();
}
