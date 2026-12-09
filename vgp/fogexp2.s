; GL_EXP2 fog: 2^(-(density * sqrt(log2(e)) * |z|)^2).
.stage 14
.first 73
.cbase 0
max r9, r0.z, -r0.z
mul r5, r9, c27.w
mul r5, r5, r5
ex2 o2.w, -r5
