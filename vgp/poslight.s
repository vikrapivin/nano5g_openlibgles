; One positional or spot light per pass (loop count = those lights), after the directional ones.
.stage 9
.first 35
.cbase 0
arl a0, r12
add r12, r12, c18.y
mov r6.w, c18.x
add r4, c[a0+0], -r0
dp3 r5, r4, r4
rsq r7, r5
mul r4, r4, r7
dst r8, r5, r7
dp3 r8, r8, c[a0+6]
rcp r8, r8
dp3 r9.y, -r4, c[a0+5]
sge r9.z, r9.y, c[a0+5].w
mov r9.x, c18.w
mov r9.w, c[a0+6].w
lit r13, r9
mul r9.z, r13.z, r9.z
max r9.z, r9.z, c[a0+1].x
mul r8, r8, r9.z
dp3 r6.x, r1, r4
add r5, r4, c19
dp3 r7, r5, r5
rsq r7, r7
mul r5, r5, r7
dp3 r6.y, r1, r5
lit r6, r6
mul r5, r11, c[a0+3]
mul r5, r5, r6.y
mad r5, r10, c[a0+2], r5
mad r5, r6.z, c[a0+4], r5
mad r2, r5, r8, r2
