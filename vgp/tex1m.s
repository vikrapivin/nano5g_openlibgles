; Texture coordinates of unit 1 through its texture matrix.
mul r13, v4.x, c[TEXM1]
mad r13, v4.y, c[TEXM1+1], r13
add o4, r13, c[TEXM1+2]
