; One directional light per pass (loop count = directional lights).
.stage 8
.first 25
.cbase 0
arl a0, r12
add r12, r12, c18.y
mov r6.w, c18.x
dp3 r6.x, r1, c[a0+0]
dp3 r6.y, r1, c[a0+1]
lit r6, r6
mad r2, r10, c[a0+2], r2
mul r5, r11, c[a0+3]
mad r2, r6.y, r5, r2
mad r2, r6.z, c[a0+4], r2
