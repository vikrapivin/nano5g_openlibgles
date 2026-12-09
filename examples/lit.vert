// per-vertex lighting, two directional lights, texture coordinates
attribute vec3 a_pos;
attribute vec3 a_nrm;
attribute vec2 a_uv;
uniform mat4 u_mvp;
uniform mat4 u_mv;
uniform mat3 u_nmat;
uniform vec3 u_ldir[2];
uniform vec3 u_lcol[2];
uniform vec3 u_ambient;
uniform float u_shine;
void main() {
    vec4 p = vec4(a_pos, 1.0);
    vec3 n = normalize(u_nmat * a_nrm);
    vec3 v = -normalize((u_mv * p).xyz);
    vec3 c = u_ambient;
    float spec = 0.0;
    for (int i = 0; i < 2; i++) {
        float d = max(dot(n, u_ldir[i]), 0.0);
        c += d * u_lcol[i];
        if (d > 0.0)
            spec += pow(max(dot(n, normalize(u_ldir[i] + v)), 0.0), u_shine);
    }
    gl_FrontColor = vec4(min(c + vec3(spec * 0.5), vec3(1.0)), 1.0);
    gl_TexCoord[0] = vec4(a_uv.x * 4.0, a_uv.y * 2.0, 0.0, 1.0);
    gl_Position = u_mvp * p;
}
