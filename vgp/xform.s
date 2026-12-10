; Position to clip space, near/far distances, the current colour (no colour array).
dp4 r3.x, v0, c[MVP]
dp4 r3.y, v0, c[MVP+1]
dp4 r3.z, v0, c[MVP+2]
dp4 r3.w, v0, c[MVP+3]
mov o0, r3
mov o1, c[COLOR]
dp4 o5.x, r3, c[NEAR]
dp4 o5.y, r3, c[FAR]
