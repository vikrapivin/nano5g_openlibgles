; Texture coordinates of unit 0 through the texture matrix: s*col0 + t*col1 + col3.
.stage 12
.first 67
.cbase 0
mul r13, v3.x, c21
mad r13, v3.y, c22, r13
add o3, r13, c23
