; Driver 2-D transform: o0 = v0 * scale + offset (position, pixels), rest as pass2d.
mul r0, v0, c[D2D_XF]
add o0, r0, c[D2D_XF+1]
mul o1, v2.zyxw, c[D2D_K].y
mov o3, v3
mov o4, v4
