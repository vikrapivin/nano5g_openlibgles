; Example user program (GL_ARB_vertex_program path, slots relative to the program): a grid of
; (x, z) points displaced in y by two travelling waves, coloured by height. Inputs: v0 =
; (x, 0, z), env c0..c3 = MVP rows, c4 = (k1, k2, amplitude, 0.5), c5 = phase (t1, t2, 0, 0),
; c6 = colour low, c7 = colour high - low, c8 = (1/6, 1/120, 1/5040, 0.5), c9 = (2pi,
; 1/(2pi), pi, 1/362880). Sine by range reduction (frc) to [-pi, pi) and its odd series to x^9;
; c4.w = 1/(4 amplitude) maps the height to 0..1 for the colour.
.stage 4
.first 0
.cbase 0
mul r1, v0.x, c4.x
mad r1.x, v0.z, c4.y, r1.x
add r1.x, r1.x, c5.x
mul r1.y, v0.x, c4.y
mad r1.y, v0.z, c4.x, r1.y
add r1.y, r1.y, c5.y
mul r2, r1, c9.y
add r2, r2, c8.w
frc r2, r2
mul r2, r2, c9.x
add r2, r2, -c9.z
mul r3, r2, r2
mul r4, r3, r2
mad r5, -r4, c8.x, r2
mul r4, r4, r3
mad r5, r4, c8.y, r5
mul r4, r4, r3
mad r5, -r4, c8.z, r5
mul r4, r4, r3
mad r5, r4, c9.w, r5
add r6.x, r5.x, r5.y
mul r6.x, r6.x, c4.z
mov r7, v0
add r7.y, r7.y, r6.x
dp4 o0.x, r7, c0
dp4 o0.y, r7, c1
dp4 o0.z, r7, c2
dp4 o0.w, r7, c3
mul r6.x, r6.x, c4.w
add r6.x, r6.x, c8.w
mul r8, r6.x, c7
add o1, r8, c6
