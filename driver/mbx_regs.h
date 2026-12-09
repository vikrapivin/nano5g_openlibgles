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
/* Register map, windows and event bits of the MBX Lite + VGP Lite core of the S5L8730 (nano 5G),
 * as the driver uses them. Offsets are from MBX_BASE. Registers whose function is not known are
 * named by their offset; the driver writes them with the known working values. */
#ifndef MBX_REGS_H
#define MBX_REGS_H

/* ---- windows ---- */
#define MBX_BASE       0x3b000000u     /* register block, 0x2000 bytes */
#define MBX_FIFO_A     0x3b800000u     /* command window A: the display list, word writes */
#define MBX_FIFO_C     0x3bc00000u     /* command window C: batch markers (0 = next primitive, 1 = end of batch) */

/* ---- control and status ---- */
#define MBX_R_RESET     0x080u   /* core reset: 0x111 asserts, 0 releases */
#define MBX_R_STATUS    0x12cu   /* event status (bits below); bits 23:16 = command FIFO occupancy */
#define MBX_R_EVMASK    0x130u   /* event enable. Bit 15 gates the interrupt line, see MBX_EV_ENABLE */
#define MBX_R_EVACK     0x134u   /* event acknowledge: write the bits to clear */

/* ---- identity (read-only) ---- */
#define MBX_R_ID_F00    0xf00u   /* form 2: bits 31:24 = 1, bits 23:16 = core type (1 or 2) */
#define MBX_R_ID_PART0  0xfe0u   /* form 1: part number low byte */
#define MBX_R_ID_PART1  0xfe4u   /* form 1: part number high nibble (0x910 = type 1, 0x930 = type 2) */
#define MBX_R_ID_CELL0  0xff0u   /* form 1: four component bytes, 0xb105f00d when assembled */
#define MBX_R_ID_CELL1  0xff4u
#define MBX_R_ID_CELL2  0xff8u
#define MBX_R_ID_CELL3  0xffcu

/* ---- GPU MMU: eight 4 MiB directory slots, one control word, a valid range ---- */
#define MBX_R_MMU_DIR   0x1000u  /* + 4 * slot: physical address of a 1024-entry page table */
#define MBX_R_MMU_CTL   0x1020u  /* bit 0 enable, bit 8 flush, bit 24 flush busy */
#define MBX_R_MMU_LO    0x1024u  /* lowest device page address in use (0) */
#define MBX_R_MMU_HI    0x1028u  /* highest device page (in 4 KiB pages) */
#define MBX_MMU_EN      0x1u
#define MBX_MMU_FLUSH   0x100u
#define MBX_MMU_BUSY    0x1000000u
#define MBX_MMU_HI_VAL  (0x2000000u >> 12)

/* ---- parameter memory set-up (the six writes, in this order, then wait for event 0x40) ---- */
#define MBX_R_PARAM_PTABLE 0x824u  /* device address of the parameter page table */
#define MBX_R_PARAM_FIRST  0x828u  /* first parameter page number */
#define MBX_R_PARAM_LAST   0x82cu  /* last parameter page number */
#define MBX_R_PARAM_838    0x838u  /* written 1 */
#define MBX_R_PARAM_BASE   0x83cu  /* device address of the seed page */
#define MBX_R_PARAM_START  0x6d8u  /* write 0x09000000: starts the set-up, raises event 0x40 */
#define MBX_PARAM_START_VAL 0x09000000u

/* ---- new context and geometry (start of a frame) ---- */
#define MBX_R_CTX_810      0x810u  /* written 0 */
#define MBX_R_CTX_NEW      0x81cu  /* write 1: new context, raises event 0x100 */
#define MBX_R_GEO_CTL      0x85cu  /* geometry control; 0x80 after reset, tile counts and 0x400e1 per frame */
#define MBX_R_GEO_CONTEXT  0x840u  /* device address of the context buffer */
#define MBX_R_GEO_LIST     0x844u  /* device address of the tile list */
#define MBX_R_GEO_WIDTH    0x84cu  /* (width, clamped to 2047) << 16 */
#define MBX_R_GEO_HEIGHT   0x850u  /* (height, clamped to 1023) << 16 */
#define MBX_R_GEO_854      0x854u  /* 0x3727c5ac */
#define MBX_R_GEO_858      0x858u  /* 0x3727c5ac */
#define MBX_R_GEO_START    0x800u  /* write 1: geometry accepts commands */
#define MBX_GEO_854_VAL    0x3727c5acu

/* ---- render (written from the interrupt handler at geometry done) ---- */
#define MBX_R_RND_LIST      0x608u  /* device address of the tile list */
#define MBX_R_RND_PARAM     0x60cu  /* device address of parameter memory (the seed page) */
#define MBX_R_RND_610       0x610u
#define MBX_R_RND_614       0x614u
#define MBX_R_RND_618       0x618u
#define MBX_R_RND_61C       0x61cu
#define MBX_R_RND_COLOUR    0x63cu  /* background colour: the driver writes 0 (black) */
#define MBX_R_RND_644       0x644u
#define MBX_R_RND_648       0x648u
#define MBX_R_RND_64C       0x64cu
#define MBX_R_RND_650       0x650u
#define MBX_R_RND_WIDTH     0x654u  /* (width - 1) << 16 */
#define MBX_R_RND_HEIGHT    0x658u  /* (height - 1) << 16 */
#define MBX_R_RND_FB        0x65cu  /* device address of the frame buffer */
#define MBX_R_RND_STRIDE    0x660u  /* frame buffer stride in words */
#define MBX_R_RND_674       0x674u
#define MBX_R_RND_START     0x680u  /* write 1: start the render */
#define MBX_R_RND_6D0       0x6d0u
#define MBX_R_RND_DEPTH     0x6dcu  /* depth clear value (float bits) | 1 */
#define MBX_R_RND_6EC       0x6ecu  /* written 0 first */
#define MBX_R_RND_TILES     0x860u  /* (tiles down - 1) << 16 | (tiles across - 1) */

/* ---- event bits of MBX_R_STATUS / MBX_R_EVMASK / MBX_R_EVACK ---- */
#define MBX_EV_RENDER_A 0x04u    /* render done, first half (acknowledge with 0xc) */
#define MBX_EV_RENDER_B 0x40u    /* render done, second half; also raised by the parameter set-up */
#define MBX_EV_PARAM    0x40u    /* parameter memory set up */
#define MBX_EV_GEOMETRY 0x10u    /* the end-of-list word was consumed */
#define MBX_EV_CONTEXT  0x100u   /* new context done */
/* The event enables, set once after the reset cycles and kept: events 0x1 0x4 0x10 0x20
 * 0x40 0x100 0x200 0x400 and bit 15. Without bit 15 the interrupt line never rises. */
#define MBX_EV_ENABLE    0x8775u

/* ---- interrupt ---- */
#define MBX_IRQ_NUMBER   53u                      /* interrupt-controller input 53 */
#define MBX_VIC1_BIT     (1u << (53 - 32))        /* = bit 21 of the second vectored interrupt controller */

/* VIC1 registers the driver touches directly (and for the to_vic_* timeout diagnostics) */
#define MBX_VIC1_BASE      0x38e01000u
#define MBX_VIC1_IRQSTATUS (*(volatile uint32_t *)(MBX_VIC1_BASE + 0x00))
#define MBX_VIC1_RAWINTR   (*(volatile uint32_t *)(MBX_VIC1_BASE + 0x08))
#define MBX_VIC1_INTENABLE (*(volatile uint32_t *)(MBX_VIC1_BASE + 0x10))
#define MBX_VIC1_INTENCLEAR (*(volatile uint32_t *)(MBX_VIC1_BASE + 0x14))
#define MBX_VIC1_EDGE0     (*(volatile uint32_t *)(0x38e02000u + 0x04))

/* Clock gates: bits of the clock-gate word 0x3c500068. A set bit gates the block off. The driver
 * opens the three MBX gates (3D, core, bus, in that order) and restores their previous state at shutdown. */
#define MBX_CLKGATE_REG   (*(volatile uint32_t *)0x3c500068u)
#define MBX_GATE_BUS      0x80u  /* MBX bus, bit 7 */
#define MBX_GATE_3D       0x40u  /* MBX 3D, bit 6 */
#define MBX_GATE_CORE     0x20u  /* MBX core, bit 5 */
#define MBX_GATE_BITS     0xe0u

/* The microsecond counter: timer E of the system timer block (0x3c700000 + 0xb4), which counts
 * microseconds once the start-up code has enabled it. A host with another time base overrides
 * gles_port_usec() (gles_port.h). */
#define MBX_TIMER_USEC_REG 0x3c7000b4u

/* CPU view of the arena: the uncached alias. The core reads its parameters, lists and seed words
 * from RAM behind the cache, so the driver writes them through this alias. On this chip the
 * alias of every RAM address is the address + 0x40000000; a host with another mapping redefines
 * the macro (before including mbx.c, e.g. with -D). */
#ifndef MBX_UNCACHED
#define MBX_UNCACHED(p) ((uintptr_t)(p) + 0x40000000u)
#endif

#endif
