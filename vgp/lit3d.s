; Driver 3-D with one directional light: colour = base * (ka + kd * max(N.L, 0)); N in v1 (model space).
dp4 r3.x, v0, c[D3D_MVP]
dp4 r3.y, v0, c[D3D_MVP+1]
dp4 r3.w, v0, c[D3D_MVP+3]
rcp r4, r3.w
mov o0, c[D3D_K]
mul o0.xy, r3, r4
dp3 r6.x, v1, c[D3D_LIGHT]
mov r6.yzw, c[D3D_K]
lit r7, r6
mul r8, r7.y, c[D3D_LIGHT+1]
add r8, r8, c[D3D_LIGHT+2]
mul r9, v2.zyxw, c[D3D_K+1].y
mul o1, r9, r8
