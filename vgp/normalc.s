; As normal with GL_COLOR_MATERIAL and a colour array: ambient and diffuse from the vertex.
dp3 r1.x, v1, c[NORMAL]
dp3 r1.y, v1, c[NORMAL+1]
dp3 r1.z, v1, c[NORMAL+2]
mul r11, v2.zyxw, c[MISC].z
mov r10, r11
mul r2, r10, c[SCENE]
add r2, r2, c[MAT_EMI]
mov r12, c[LBASE]
