; VGP Lite vertex programs of the MBX driver (mbx.c). Syntax: include/gles_vgpasm.h.
; The words are in mbx_kernels.h.
; Constants are written relative to the kernel's constant base (range word bits 23:20).
; Input registers follow the attribute layout word: v0 position, v1 normal, v2 packed colour
; (read .zyxw), v3/v4 texture coordinates.
;
; One constant per instruction; scalar ops read lane w; no a0 use; r14/r15 unused.

; .kernel pass2d stage=11 first=101 cbase=0x50
; The 2-D pass-through stage as device-tested: o0 = v0, o1 = colour * c4.y, texture coordinates.
; c4 = (7, 256/255, 7, 7).
mov o0, v0
mul o1, v2.zyxw, c4.y
mov o3, v3
mov o4, v4

; .kernel sprite2d stage=11 first=101 cbase=0x50
; 2-D transform: o0 = v0 * c0 + c1 (position, pixels), rest as pass2d.
; c0 = (sx, sy, 1, 1), c1 = (ox, oy, 0, 0), c4 = (7, 256/255, 7, 7).
mul r0, v0, c0
add o0, r0, c1
mul o1, v2.zyxw, c4.y
mov o3, v3
mov o4, v4

; .kernel flat3d stage=2 first=0 cbase=0
; 3-D transform and perspective divide: o0 = (x/w, y/w, 0.5, 1) of MVP * v0, o1 = colour * c5.y.
; c0..c3 = MVP rows, c4 = (0, 0, 0.5, 1), c5 = (-, 256/255, -, -).
dp4 r3.x, v0, c0
dp4 r3.y, v0, c1
dp4 r3.w, v0, c3
rcp r4, r3.w
mov o0, c4
mul o0.xy, r3, r4
mul o1, v2.zyxw, c5.y

; .kernel lit3d stage=2 first=0 cbase=0
; flat3d with one directional light: colour = base * (c8 + c7 * max(N.L, 0)); N in v1 (model space).
; c6 = light direction (towards the light), c7 = (kd, kd, kd, 0), c8 = (ka, ka, ka, 1).
dp4 r3.x, v0, c0
dp4 r3.y, v0, c1
dp4 r3.w, v0, c3
rcp r4, r3.w
mov o0, c4
mul o0.xy, r3, r4
dp3 r6.x, v1, c6
mov r6.yzw, c4
lit r7, r6
mul r8, r7.y, c7
add r8, r8, c8
mul r9, v2.zyxw, c5.y
mul o1, r9, r8
