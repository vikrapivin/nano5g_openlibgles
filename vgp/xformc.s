; As xform with the colour array (v2, packed bytes read as .zyxw).
dp4 r3.x, v0, c[MVP]
dp4 r3.y, v0, c[MVP+1]
dp4 r3.z, v0, c[MVP+2]
dp4 r3.w, v0, c[MVP+3]
mov o0, r3
mul o1, v2.zyxw, c[MISC].z
dp4 o5.x, r3, c[NEAR]
dp4 o5.y, r3, c[FAR]
