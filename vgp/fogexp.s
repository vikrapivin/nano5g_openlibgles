; GL_EXP fog: 2^(-density * log2(e) * |z|).
.stage 14
.first 73
.cbase 0
max r9, r0.z, -r0.z
mul r5, r9, -c27.z
ex2 o2.w, r5
