; Texture coordinates of unit 0 through the texture matrix: s*col0 + t*col1 + col3.
mul r13, v3.x, c[TEXM0]
mad r13, v3.y, c[TEXM0+1], r13
add o3, r13, c[TEXM0+2]
