; Eye-space normal, material from constants, emission + light-model ambient, first light.
dp3 r1.x, v1, c[NORMAL]
dp3 r1.y, v1, c[NORMAL+1]
dp3 r1.z, v1, c[NORMAL+2]
mov r10, c[MAT_AMB]
mov r11, c[MAT_DIF]
mul r2, r10, c[SCENE]
add r2, r2, c[MAT_EMI]
mov r12, c[LBASE]
