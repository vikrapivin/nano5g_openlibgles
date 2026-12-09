; Position to clip space, near/far distances, the current colour (no colour array).
.stage 2
.first 2
.cbase 0
dp4 r3.x, v0, c0
dp4 r3.y, v0, c1
dp4 r3.z, v0, c2
dp4 r3.w, v0, c3
mov o0, r3
mov o1, c11
dp4 o5.x, r3, c12
dp4 o5.y, r3, c13
