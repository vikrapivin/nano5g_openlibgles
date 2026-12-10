; Driver 2-D pass-through: o0 = v0 (position, pixels), o1 = colour * 256/255, texture coordinates.
mov o0, v0
mul o1, v2.zyxw, c[D2D_K].y
mov o3, v3
mov o4, v4
