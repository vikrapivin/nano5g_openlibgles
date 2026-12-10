; GL_LINEAR fog: (end - |z|) / (end - start).
max r9, r0.z, -r0.z
add r5, c[FOG].x, -r9
mul o2.w, r5, c[FOG].y
