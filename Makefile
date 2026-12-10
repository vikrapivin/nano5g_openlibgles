# libgles - OpenGL ES 1.1 and ES 2.0-style vertex shaders for the PowerVR MBX Lite
# with VGP Lite
# Copyright (C) 2026 Viktor Krapivin
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

# make CROSS=arm-none-eabi- CFLAGS="-O2 -mcpu=arm1176jzf-s"   ->  build/libgles.a (GL + the GPU driver)
# make driver                                              ->  build/libmbx.a (the GPU driver alone)
# make lib GLES_NO_DRIVER=1                                ->  build/libgles.a without the driver: the host
#                                                              passes its own gles_gpu_ops to gles_open()
# The host tools (vgpasm, glslc) are built with HOSTCC; the library with $(CROSS)gcc.
#
# Shaders are compiled at build time: build/glslc turns a GLSL ES vertex shader into a C header that
# the program loads with glShaderBinary (README.md, "Shaders"). The library's own GLSL compiler
# (about 91 KB of code, 133 KB of data) is experimental and left out; make lib GLES_GLSL=1 builds it in
# (glShaderSource / glCompileShader, GL_SHADER_COMPILER = GL_TRUE).

CROSS   ?=
CC      := $(CROSS)gcc
AR      := $(CROSS)ar
HOSTCC  ?= cc
CFLAGS  ?= -O2
BUILD   ?= build

LIB_SRC := gles_buffer.c gles_context.c gles_draw.c gles_frag.c gles_matrix.c \
           gles_pipe.c gles_shader.c gles_shbin.c gles_tex.c gles_util.c gles_vp.c vgp_asm.c
ifdef GLES_GLSL
LIB_SRC += gles_glsl.c
GL_DEFS += -DGLES_GLSL
endif
LIB_OBJ := $(addprefix $(BUILD)/obj/,$(LIB_SRC:.c=.o))
# the GPU driver (driver/): hardware services, the driver proper, the table for the GL library
DRV_SRC := mbx.c mbx_hw.c mbx_gles.c
DRV_OBJ := $(addprefix $(BUILD)/obj/drv_,$(DRV_SRC:.c=.o))
ifdef GLES_NO_DRIVER
GL_DEFS += -DGLES_NO_DRIVER
GL_OBJ  := $(LIB_OBJ)
else
GL_OBJ  := $(LIB_OBJ) $(DRV_OBJ)
endif

# the program list: every vertex program of the driver and the GL layer, packed into one program set
# (vgp/programs.h; a build may name another list with the same programs)
VGP_LIST ?= vgp/programs.h
VGP_SRC := $(wildcard $(dir $(VGP_LIST))*.s)
VGP_HDR := $(BUILD)/vgp-set.h

# the library calls nothing outside itself: no libc, only <stdint.h>, <stdbool.h>, <stddef.h>
LIB_CFLAGS := $(CFLAGS) -std=gnu99 -Wall -Wextra -ffunction-sections -fdata-sections \
              -fno-tree-loop-distribute-patterns -Iinclude -Isrc -Idriver -I$(BUILD) $(GL_DEFS)


.PHONY: all lib tools driver check check-driver check-shaders clean
all: lib tools
lib: $(BUILD)/libgles.a
tools: $(BUILD)/vgpasm $(BUILD)/glslc

$(BUILD)/vgpasm: tools/vgpasm.c src/vgp_asm.c include/gles_vgpasm.h
	@mkdir -p $(@D)
	$(HOSTCC) -O2 -Wall -Iinclude tools/vgpasm.c src/vgp_asm.c -o $@

$(BUILD)/glslc: tools/glslc.c src/gles_glsl.c src/gles_shbin.c src/gles_util.c src/gles_glsl.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -Wall -DGLSL_HOST -Iinclude -Isrc tools/glslc.c src/gles_glsl.c src/gles_shbin.c src/gles_util.c -o $@

$(VGP_HDR): $(VGP_LIST) $(VGP_SRC) $(BUILD)/vgpasm
	@mkdir -p $(@D)
	$(BUILD)/vgpasm -l $(VGP_LIST) -o $@

$(BUILD)/obj/%.o: src/%.c $(VGP_HDR) $(wildcard src/*.h) $(wildcard include/*.h include/*/*.h)
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) -c $< -o $@

$(BUILD)/libgles.a: $(GL_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

# The driver (driver/) alone. gles_port.h lists what the host provides.
DRV_CFLAGS := $(CFLAGS) -std=gnu99 -Wall -Wextra -ffunction-sections -fdata-sections \
              -fno-tree-loop-distribute-patterns -Iinclude -Idriver -I$(BUILD)

driver: $(BUILD)/libmbx.a

$(BUILD)/obj/drv_%.o: driver/%.c $(VGP_HDR) $(wildcard driver/*.h include/*.h)
	@mkdir -p $(@D)
	$(CC) $(DRV_CFLAGS) -c $< -o $@

$(BUILD)/libmbx.a: $(DRV_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

# host build of the library, the examples and the port template, linked: a hook the library calls
# and the port does not provide (or names differently) fails here
CHK_CFLAGS := -O1 -std=gnu99 -Wall -Wextra -Iinclude -Idriver -Isrc -I$(BUILD) -fno-tree-loop-distribute-patterns
CHK_SRC := $(addprefix src/,$(LIB_SRC)) $(addprefix driver/,$(DRV_SRC))

check-driver: $(BUILD)/vgpasm $(VGP_HDR)
	@mkdir -p $(BUILD)/chk
	$(HOSTCC) $(CHK_CFLAGS) examples/driver_2d.c examples/port_template.c driver/mbx.c driver/mbx_hw.c \
	    -o $(BUILD)/chk/driver_2d
	$(HOSTCC) $(CHK_CFLAGS) examples/driver_gles.c examples/port_template.c $(CHK_SRC) -o $(BUILD)/chk/driver_gles
	@echo driver check OK

# the shader examples as binaries (build/chk/NAME.h), loaded through glShaderBinary by a host program that
# links the library and runs: without the compiler, and with GLES_GLSL=1 (the library compiled in)
CHK_SHADERS := lit twist lights

$(BUILD)/chk/%.h: examples/%.vert $(BUILD)/glslc
	@mkdir -p $(@D)
	$(BUILD)/glslc -c $*_vs $< > $@

.DELETE_ON_ERROR:

check-shaders: $(CHK_SHADERS:%=$(BUILD)/chk/%.h)
	$(HOSTCC) $(CHK_CFLAGS) -I$(BUILD)/chk -DGLES_NO_DRIVER examples/shader_binary.c $(addprefix src/,$(filter-out gles_glsl.c,$(LIB_SRC))) \
	    -o $(BUILD)/chk/shader_binary
	$(BUILD)/chk/shader_binary
	$(HOSTCC) $(CHK_CFLAGS) -I$(BUILD)/chk -DGLES_NO_DRIVER -DGLES_GLSL examples/shader_binary.c $(addprefix src/,$(filter-out gles_glsl.c,$(LIB_SRC))) \
	    src/gles_glsl.c -o $(BUILD)/chk/shader_binary_glsl
	$(BUILD)/chk/shader_binary_glsl

# every program of the list assembles and fits, reassembling each disassembly gives the same words;
# the example user program as well
check: $(BUILD)/vgpasm $(BUILD)/glslc check-driver check-shaders
	$(BUILD)/vgpasm -v -l $(VGP_LIST)
	$(BUILD)/vgpasm -v vgp/waves.s
	for f in examples/*.vert; do $(BUILD)/glslc $$f > $(BUILD)/check-$$(basename $$f .vert).json || exit 1; done
	@echo check OK

clean:
	rm -rf $(BUILD)
