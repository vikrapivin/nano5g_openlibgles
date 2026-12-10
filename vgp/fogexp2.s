; GL_EXP2 fog: 2^(-(density * sqrt(log2(e)) * |z|)^2).
max r9, r0.z, -r0.z
mul r5, r9, c[FOG].w
mul r5, r5, r5
ex2 o2.w, -r5
