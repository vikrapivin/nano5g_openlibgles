# GPU driver and porting guide

libgles is one library: the OpenGL ES layer and the driver for the PowerVR MBX Lite core with its
VGP Lite vertex processor (nano 5G, S5L8730). Copy the folder in, add the `.c` files to the build,
write the port file (about 20 lines, `examples/port_template.c`), call `gles_open()`. `gles_open()`
brings the GPU up by itself.

## 1. What the host provides

The library does everything that is only hardware of this chip: the GPU registers and command
windows, the clock gates, the VIC1 enable bit of interrupt 53, the ARM1176 data-cache maintenance,
the CPU interrupt mask, the microsecond timer register, and the wait for the core's interrupt.
The host provides what the library cannot know. All of it is declared in `include/gles_port.h`.

| What | How | Why it cannot be inside the library |
|------|-----|--------------------------------------|
| Route interrupt 53 to `gles_gpu_irq()` | `gles_port_irq_attach()` and `gles_port_irq_detach()`, **required** (link error when missing) | The CPU has one IRQ vector, and the host's interrupt dispatcher owns it. The library does not know the dispatcher's table or its registration call. |
| Sleep while the core renders | `gles_port_idle(max_us)` (blocking wait) and `gles_port_wake()` (called from the interrupt handler), optional | Only the host's scheduler can run other threads. Without them the library busy-polls its flag, which is correct but uses the CPU for the milliseconds a frame takes. |
| A microsecond time base | `gles_port_usec()`, optional | The default reads timer E (`0x3c7000b4`), which counts microseconds only after the system start-up has enabled it. A host that set the timers up differently supplies its own counter. |
| The arena | the `mem`/`size` arguments of `gles_open()` | The library cannot allocate. See section 3. |
| The display | `fb`, `width`, `height`, `stride`, `update_rect` of `struct gles_platform` | The panel is not part of the GPU. |
| A big stack for the on-device GLSL compiler (built only with `GLES_GLSL=1`; shaders are normally compiled at build time by `glslc` and loaded with `glShaderBinary`) | `run_on_stack` of `struct gles_platform`, optional | Only the host can create a stack. Without it the compiler runs on the caller's stack (about 24 KiB). |

The route of interrupt 53 is a function call and not a register-install function (the
alternative `gles_port_irq_register(handler)`) because the host's dispatcher already knows how to
call a function: the least work is to export `gles_gpu_irq()` and let the host call it from where
it calls its other handlers. The two `attach`/`detach` functions only make the host think about
that step, and are empty when the dispatcher has a fixed entry for interrupt 53.

Also required, and not functions:

- The arena is ordinary RAM, mapped 1:1 (virtual address = physical address), and also reachable
  at its **uncached alias**, which on this chip is the address + `0x40000000`. A host with another
  mapping compiles `mbx.c` with `-DMBX_UNCACHED(p)=...` (see `driver/mbx_regs.h`).
- The host's dispatcher acknowledges the VIC1 edge latch of interrupt 53 (see above).
- The IRQ is enabled at the CPU (the I bit of the CPSR is clear) when `gles_open()` runs.
- The timer and the clock gate of the system timer block have been enabled by the start-up code
  (only when the default `gles_port_usec()` is used).
- The C library or runtime provides `memcpy`, `memset`, `memcmp`, and the compiler runtime
  (`libgcc`) provides the integer division and the 64-bit division helpers, as for any freestanding
  program.

### The port file

`examples/port_template.c` is the complete port. Its two required functions:

```c
#include "gles_port.h"

void gles_port_irq_attach(void) { irq_vector[53] = gles_gpu_irq; }   /* your dispatcher's registration */
void gles_port_irq_detach(void) { irq_vector[53] = 0; }
```

and the dispatcher side, which exists already: when bit 21 of the VIC1 IRQ status
(`0x38e01000`) is pending, call `gles_gpu_irq()`, and acknowledge the edge latch the way the
dispatcher does for every interrupt of this chip (write `1 << 21` to VIC1EDGE1, `0x38e0200c`). The
library does not acknowledge the VIC itself.

With threads, add the two optional functions (a binary semaphore of count 0, maximum 1):

```c
void gles_port_idle(uint32_t max_us) { sem_take_timeout(&gpu_sem, us_to_ticks_round_up(max_us)); }
void gles_port_wake(void)            { sem_give_from_isr(&gpu_sem); }
```

`gles_port_idle()` may return early or late (the library re-checks its flag and its clock each
time). `gles_port_wake()` runs in interrupt context and must not block.

## 2. Adding it to a project

Files:

| Path | Contents |
|------|----------|
| `include/gles_port.h` | The host interface (section 1) |
| `include/gles.h`, `gles_platform.h`, `GLES/`, `GLES2/`, `gles_vgpasm.h` | OpenGL ES API and platform structure |
| `src/*.c` | The OpenGL ES library |
| `driver/mbx.c`, `mbx.h` | The GPU driver and its public interface |
| `driver/mbx_hw.c`, `mbx_hw.h` | Hardware services: timer, IRQ mask, cache, event; weak defaults of the optional host functions |
| `driver/mbx_regs.h` | Register addresses, event bits, clock-gate and VIC bits |
| `driver/mbx_kernels.h`, `mbx_kernels.s` | The VGP programs of the driver as words, and their source |
| `driver/mbx_gles.c`, `mbx_gles.h` | The driver as the library's `struct gles_gpu_ops` |
| `build/gles-vgp.h` | Generated by `make` (the library's own VGP programs) |
| `examples/port_template.c` | The port |
| `examples/driver_2d.c`, `driver_gles.c` | Complete examples |

Steps:

1. Copy the folder into your tree.
2. Compile `src/*.c` and `driver/*.c` (the generated `build/gles-vgp.h` comes from `make`: run
   `make build/gles-vgp.h`). Flags: `-std=gnu99 -O2 -mcpu=arm1176jzf-s`, ARM state (the interrupt
   mask is a `mrs`/`msr` pair), include paths `include`, `src`, `driver` and the build directory,
   and `-fno-tree-loop-distribute-patterns` (the library has no `memset` of its own).
3. Copy `examples/port_template.c`, replace its TODOs, add it to the build.
4. Make your IRQ dispatcher call `gles_gpu_irq()` for interrupt 53 (this is what `gles_port_irq_attach()` arranges).
5. Give `gles_open()` an arena and a display (section 6).

`make CROSS=arm-none-eabi- CFLAGS="-O2 -mcpu=arm1176jzf-s" lib` builds `build/libgles.a` with
everything. `make driver` builds `build/libmbx.a`, the driver alone.

### Driver and GL built separately

A system with the driver in one binary and the OpenGL ES layer in another (a firmware and
its loadable programs) builds the two parts separately:

- the driver part: `make driver` (`mbx.c`, `mbx_hw.c`, `mbx_gles.c`, the port file), linked into the
  firmware;
- the GL part: `make lib GLES_NO_DRIVER=1`. `gles_open()` then requires `plat.gpu` (and `plat.usec`)
  to be filled by the host from the driver's table: `plat.gpu = *mbx_gles_ops();` from
  `driver/mbx_gles.h`, or the host's own functions with the same signatures.

By default (no `GLES_NO_DRIVER`) `gles_open()` fills `plat.gpu` and `plat.usec` itself when they are
empty, so the host does not mention the driver at all.

### Checking the port

`make check` compiles the library, the driver, the two examples and the port template for the build
machine and links them. A hook the library calls that the port does not provide, or provides under a
different name, is a link error. Optional hooks that are misspelled are not: they silently keep the
default, so look at the weak definitions in `driver/mbx_hw.c`.

## 3. Memory, cache and limits

**Arena.** `gles_open(plat, mem, size)` takes a block of RAM. `size` must be at least
`mbx_arena_size(width, height)` (about 1.5 MiB for 240x376); memory beyond that, up to 1.5 MiB,
becomes texture memory. The driver aligns `mem` to 4 KiB itself; the size includes the slack.

Layout inside the arena (device address = offset from the aligned start):

| Offset | Contents |
|--------|----------|
| `0x01000` | Parameter memory: a 26-word seed page, then 128 pages (`0x81000` bytes) |
| `0x86000` | Parameter page table, 16 KiB |
| `0x8e000` | Context buffer |
| `0x9a000`, `0x9e000` | Two tile lists |
| `0xa2000` | Frame buffer 0, 32 bits per pixel, then frame buffer 1; each is `stride * height` rounded up to 4 KiB |
| after the frame buffers | Texture memory, if the arena is larger than `mbx_arena_size()` |
| last page of the GPU area | "Sink" page: every device page the arena does not use maps here |
| after the GPU area | GPU page table (4 KiB, 1024 entries), then CPU-only buffers: the display list (32768 words) and 2048 batch markers |

**Cache rules.**

- Everything the core reads (parameter memory, tile lists, context, page table, seed words) is
  written by the CPU through the uncached alias, so no cache cleaning is needed for it. The
  display list is CPU memory: the CPU copies it word by word into the command window.
- At `gles_open()` the arena is cleaned and invalidated (`mbx_hw_cache_clean_invalidate`), then zeroed
  through the alias. No dirty line of an earlier user can later overwrite what the core writes.
- After every render the driver invalidates the frame buffer that was rendered, so the CPU reads
  what the core wrote. Read a frame (`mbx_frame()`, `mbx_present()`, `gles_frame_pixels()`) between that
  `wait` and the next frame that renders into the same buffer, and never write the frame
  buffer through a cached pointer.
- Texture memory is given as an uncached CPU pointer (`mbx_get_texmem()`): write textures through it.
  A texture written through a cached pointer must be cleaned by the host before the render.

**Constraints.**

- Render size: width at most 1024, height at most 1024; the tile plan needs a
  tile grid of at most 128 by 128 (8x16-pixel tiles), a context buffer and tile list of at most 16 KiB each,
  and a frame buffer of at most 1 MiB. The nano 5G panel (240x376) is well inside. The width times the height
  must be even.
- Device space is one page table of 1024 pages (4 MiB): arena plus texture memory must fit.
- One frame holds at most 32768 words and 2048 batch markers (primitives); `MBX_E_MEM` otherwise.
  A rectangle costs 24 words, a flat triangle in its own batch about 20.
- One frame in flight: `mbx_begin_frame()` waits for the previous render.
- The driver is not reentrant: one caller at a time.

## 4. Bring-up: what `gles_open()` does

`gles_open()` checks its arguments, fills `plat.gpu`/`plat.usec` with the driver's, and calls
`mbx_init()`, then starts its own frame pipeline. `mbx_init()` performs these steps, in this order.
`MB` is `0x3b000000`; register names are in `driver/mbx_regs.h`.

1. **Reset the driver state.** If a previous session is open, `mbx_shutdown()`. The state structure
   is cleared (the program epoch is kept and incremented) and `mbx_hw_event_init()` clears the event flag.
2. **Check the arena.** Smaller than `mbx_arena_size()` or no memory: `MBX_E_MEM`. `make_plan()`
   computes the tile grid (`tx = ceil(w/8)`, `ty = ceil(h/16)`, grouped into macro-tiles of 4, 8 or 16),
   the sizes of the context buffer and tile list, and the stride; an unsupported size gives `MBX_E_MEM`.
3. **Lay out the arena** (section 3) and compute the GPU area size; the page table, display list and
   markers follow it.
4. **Clean the cache, clear the arena**: `mbx_hw_cache_clean_invalidate(base, gpu_bytes + 0x1000)`, then
   zero `gpu_bytes` through the uncached alias.
5. **Open the clock gates** (`gates_on`): remember the previous state of bits 7:5 of the clock-gate word
   `0x3c500068`, then clear (open) bit 6 (MBX 3D), bit 5 (MBX core), bit 7 (MBX bus), in that order. A
   set bit gates the block off.
6. **Event enables off**: `MB+0x130 = 0`.
7. **Interrupt route**: `gles_port_irq_attach()`, then `VIC1INTENABLE (0x38e01010) = 1 << 21`
   (interrupt 53). The route is made before the unmask, so no interrupt arrives unrouted.
8. **Identity** (`read_identity`): form 1, four component bytes at `MB+0xff0..0xffc` spell
   `0xb105f00d` and the part number at `0xfe0/0xfe4` is `0x910` (core type 1) or `0x930` (type 2); form 2,
   `MB+0xf00` bits 31:24 = 1 and bits 23:16 = core type 1 or 2. The nano 5G reports form 2, type 2.
   Anything else: shutdown, `MBX_E_NODEV`.
9. **Core reset** (`core_reset`, inside `hw_setup`): the event enable is set to 0, then 16 times: `MB+0x80 = 0x111`,
   wait 500 us, `MB+0x80 = 0`, wait 500 us, `MB+0x134 = 0xffff` (acknowledge all events). Then
   `MB+0x85c = 0x80`.
10. **Event enable `0x8775`** (`MB+0x130`). The bits are events 0x1, 0x4, 0x10, 0x20, 0x40, 0x100,
    0x200, 0x400 and bit 15. **Bit 15 gates the interrupt line**: with it clear the core never raises
    interrupt 53, the status register still shows the events, and every wait times out. This value is
    written once, after the reset cycles, and then stays; the interrupt handler takes it away for
    the time it runs and puts it back.
11. **GPU MMU** (`gpu_mmu`). A 1024-entry page table (4 KiB pages, 4 MiB of device space) is written
    through the alias: entry `i` is the physical address of arena page `i` when `i` is inside the GPU area,
    otherwise the sink page. All eight directory slots `MB+0x1000 + 4*i` hold the physical address of that
    table. Then `MB+0x1020`: clear bit 0, set bit 0 (enable), `MB+0x1024 = 0`, `MB+0x1028 = 0x2000`
    (valid range end, in pages), set bit 8 (flush), and wait up to 1 ms for bit 24 (busy) to clear.
12. **Parameter memory** (`param_setup`). The seed page is written to `0x1000` (26 words: the first
    scene words, scale factors of the tile plan, frame-buffer format and address); the page table
    (16 KiB) is zeroed; both tile lists are written. Then: `MB+0x134 = 0x40`, arm the event, write
    `MB+0x824 = 0x86000` (page table), `0x828 = 2`, `0x82c = 129` (first and last parameter page),
    `0x838 = 1`, `0x83c = 0x1000` (seed page), `0x6d8 = 0x09000000` (start), and wait for event
    0x40 (200 ms). A timeout is `MBX_E_TIMEOUT`.
13. **Alive**, then **self test**:
    - `test2d`: a clear and two rectangles are rendered with the transform program and every
      pixel is compared; `testxf` checks a scaled and offset rectangle's bounding box. If either fails, the core is
      set up again and the pass-through program is tested (`xf2d = 0`); if that fails too:
      `MBX_E_SELFTEST`.
    - 3-D: the flat program renders a quad; `calibrate3d` measures its edges and fits the viewport
      offset and gain (up to three passes); `test_multi` renders two triangles in one batch (if it fails,
      one batch per primitive is tried: `batch3d = 0`; if that fails, `d3 = 0`); `test_lit` renders a
      lit triangle front and back.
14. **Finish**: failure counter and statistics are cleared, `selftest_us` is recorded.

`mbx_shutdown()` (also on every failure above): waits for a pending render, `MB+0x130 = 0`,
`VIC1INTENCLEAR (0x38e01014) = 1 << 21`, `gles_port_irq_detach()`, one reset pulse (`0x111`, 500 us, `0`,
500 us, acknowledge `0xffff`), MMU off, clock gates back to the state of step 5.

## 5. A frame, and the interrupt

`mbx_begin_frame(fb)` (fb = 0 or 1):

1. If a render is pending, wait for it.
2. Zero the context buffer, write the tile list and the seed page for `fb`.
3. `MB+0x134 = 0x174`, arm events (context, geometry, both render halves), `MB+0x810 = 0`,
   `MB+0x81c = 1` (new context), wait for event 0x100 (200 ms).
4. Geometry registers: `MB+0x85c`, `0x840` (context), `0x844` (tile list), `0x84c`, `0x850`
   (size), `0x854 = 0x858 = 0x3727c5ac`, then `0x800 = 1`.

The draw calls only append words to the display list in RAM.

`mbx_end_frame()` streams the list into command window A (`0x3b800000`, one write per word), with the
batch markers into window C (`0x3bc00000`), then the end word `0xf0000000`. Before each burst of up
to 93 words it reads the FIFO occupancy (`MB+0x12c` bits 23:16) and waits at most 50 us for room; after
eight waits in a row that expired it stops checking for the rest of the session. It returns at once.

**The interrupt** (`mbx_irq_handler()`, which `gles_gpu_irq()` calls):

1. `en = MB+0x130; MB+0x130 = 0` (this drops the interrupt line).
2. `st = MB+0x12c & en & 0x7ff`. Each event is acknowledged in `MB+0x134`: geometry (0x10) with 0x10,
   render A (0x4) with 0xc, the others with their own bits.
3. The events are added to the set the waiting thread watches; the render time is taken.
4. At geometry done, the handler starts the render (`kick_render`): `MB+0x134 = 0x4c`, then the render
   registers `0x6ec`, `0x608`, `0x610..0x61c`, `0x63c`, `0x644..0x674`, `0x6d0`, `0x6dc` (depth clear | 1),
   `0x860`, `0x60c`, and `0x680 = 1`.
5. If the awaited events are complete, the flag is set and `gles_port_wake()` is called.
6. `MB+0x130 = en`.

`mbx_wait()` waits for geometry done and both render events (300 ms). On success the frame buffer
is invalidated in the CPU cache. On a timeout the driver resets the core (steps 9 to 12 again),
counts it, and returns `MBX_E_TIMEOUT`; the frame is lost. After three failures in a row the
driver is no longer alive: `mbx_begin_frame()` returns `MBX_E_NODEV`.

### Timeouts, and what they tell

`mbx_get_stats()` has, in addition to counters (`frames`,
`timeouts`, `resets`, `fifo_stalls`, `words`, `prims`, `geom_us`, `render_us`, `wait_us`,
`convert_us`, `selftest_us`, `irqs`), the registers sampled when the last wait expired:

| Field | Meaning |
|-------|---------|
| `to_want` | Events awaited: 0x40 parameter memory, 0x100 context, 0x54 render. 0: no wait has expired |
| `to_seen` | Events the handler saw by then |
| `to_status` | `MB+0x12c` |
| `to_enable` | `MB+0x130`. It should read `0x8775`; without bit 15 (`0x8000`) the line is gated |
| `to_vic_raw` | VIC1 raw inputs: bit 21 (`0x200000`) = the core's line is asserted |
| `to_vic_irq` | VIC1 IRQ status: bit 21 = the line reaches the IRQ output (enabled) |
| `to_vic_en` | VIC1 enables: bit 21 must be set |
| `to_vic_edge0` | VIC1 edge word 0 |

Reading them:

- `to_status` has the awaited bits but `to_seen` does not, and `irqs = 0`: the core finished and the
  interrupt was not handled.
  - `to_enable` without `0x8000`: the event enable is wrong.
  - `to_vic_raw` bit 21 clear: the line is not asserted, so the enable value is wrong.
  - `to_vic_raw` bit 21 set but `to_vic_irq` bit 21 clear: the interrupt is not enabled at the VIC.
  - both set, `irqs = 0`: the CPU does not take the interrupt: IRQs masked, or the dispatcher never calls
    `gles_gpu_irq()` (the port's step 1).
- `to_status` lacks the awaited bits: the core did not finish: a bad list, clocks off, or the core was
  not reset.
- `timeouts` grows but `resets` equals it and frames still come: sporadic; `fifo_stalls` growing alone is
  harmless (the FIFO throttle is a safety, not a requirement).

## 6. Using it

### Through OpenGL ES

```c
struct gles_platform plat = {0};
plat.fb = screen565;  plat.width = 240;  plat.height = 376;  plat.stride = 240;
plat.update_rect = my_update_rect;          /* send a rectangle of screen565 to the panel */
if (gles_open(&plat, arena, sizeof(arena)))  /* arena: 4 KiB aligned, >= gpu arena size */
    return;
for (;;) {
    gles_begin_frame();
    /* GL calls */
    gles_swap();
}
gles_close();
```

`examples/driver_gles.c` is the complete program (a turning triangle). `plat.gpu` and `plat.usec` stay
empty. See `include/gles.h` for the pipeline.

### The driver directly (`driver/mbx.h`)

The frame cycle is `mbx_begin_frame(fb)` -> draw calls -> `mbx_end_frame()` -> `mbx_wait()` -> read the
frame (`mbx_present(fb, rgb565)` or `mbx_frame(fb)`).

**2-D.** Coordinates are pixels, colours `0xAARRGGBB`. `mbx_set_view2d(sx16, sy16, ox, oy)` sets
the frame-wide transform `screen = v * s / 65536 + o` (before the first draw of the frame);
`mbx_clear(argb)` and `mbx_fill_rect(x, y, w, h, argb)` draw. `examples/driver_2d.c` is the complete program:

```c
mbx_init(arena, sizeof(arena), W, H);
mbx_begin_frame(0);
mbx_clear(0xff102030);
mbx_fill_rect(20, 20, 100, 60, 0xffcc3333);
mbx_end_frame();
mbx_wait();
mbx_present(0, screen);        /* A:B:G:R words -> RGB565, tightly packed rows */
mbx_shutdown();
```

**3-D, ready-made programs.** `mbx_draw_tris()` and `mbx_draw_strip()` take vertices
(`struct mbx_vertex`: position and normal as IEEE float bits, colour `0xAARRGGBB`), a program
(`MBX_PROG_FLAT`: position and colour; `MBX_PROG_LIT`: plus a normal and one directional light) and a
`struct mbx_consts` (matrix rows, light, `kd`, `ka`, as float bits; `mbx_f(v, frac)` makes float bits
from an integer). One 3-D program and one set of constants per frame. The 2-D and the 3-D calls
re-upload their program when mixed; the self test does not exercise that, so use one kind per frame.

**3-D, low level** (what the OpenGL ES library uses): `mbx_vp_program()` (instruction words),
`mbx_vp_ranges()`, `mbx_vp_consts()` (vec4 constants), `mbx_send_state()` (a state packet: a mask of blocks,
`MBX_SB_*`; bits 6 and 8 are refused), `mbx_prim()` (a primitive header `MBX_HDR_*`, returns where to write
the vertex words), `mbx_viewport()`, `mbx_clip_word()`. Two primitives need a state packet between them
unless the core passed the batch test (`caps->batch3d`); `mbx_prim()` repeats state word 0 itself when needed.

**Double buffering.** `fb` selects one of two 32-bit frame buffers. While the core renders frame N
into buffer `N & 1` (after `mbx_end_frame()`), the CPU converts the previous buffer: call
`mbx_present(prev, dst)` between `mbx_end_frame()` and `mbx_wait()`. `mbx_begin_frame()` of the next frame
waits for the render itself.

**Errors.** Every call returns 0 or `MBX_E_NODEV` (-1: no core, bad identity, driver gave up),
`MBX_E_MEM` (-2: arena too small or the frame is full), `MBX_E_TIMEOUT` (-3: a wait expired and the core
was reset), `MBX_E_SELFTEST` (-4), `MBX_E_STATE` (-5: wrong call order), `MBX_E_UNSUPPORTED` (-6: 3-D
failed its self test). After `MBX_E_TIMEOUT` draw the next frame or fall back to the CPU; `mbx_alive()`
is false once the driver has given up.
