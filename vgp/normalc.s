; As normal with GL_COLOR_MATERIAL and a colour array: ambient and diffuse from the vertex.
.stage 6
.first 14
.cbase 0
dp3 r1.x, v1, c8
dp3 r1.y, v1, c9
dp3 r1.z, v1, c10
mul r11, v2.zyxw, c18.z
mov r10, r11
mul r2, r10, c17
add r2, r2, c16
mov r12, c29
