; Driver 3-D: o0 = (x/w, y/w, 0.5, 1) of MVP * v0, o1 = colour * 256/255.
dp4 r3.x, v0, c[D3D_MVP]
dp4 r3.y, v0, c[D3D_MVP+1]
dp4 r3.w, v0, c[D3D_MVP+3]
rcp r4, r3.w
mov o0, c[D3D_K]
mul o0.xy, r3, r4
mul o1, v2.zyxw, c[D3D_K+1].y
