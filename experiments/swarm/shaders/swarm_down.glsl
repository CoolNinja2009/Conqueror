#version 450
// swarm_down.glsl: half the size, with 13 reads, so one bright pixel does not blink (the filter of the talk of Jorge Jimenez, 2014).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_from;
layout(set = 3, binding = 0) uniform Params { vec4 k; };   // one pixel of the source, 1: limit very bright pixels
vec3 get(float x, float y) { vec3 c = texture(u_from, v_uv + vec2(x, y) * k.xy).rgb; return k.z > 0.5 ? c / (1.0 + 0.08 * max(c.r, max(c.g, c.b))) : c; }
void main() {
    vec3 c = get(0.0, 0.0) * 0.125 + (get(-1.0, -1.0) + get(1.0, -1.0) + get(-1.0, 1.0) + get(1.0, 1.0)) * 0.125;
    c += (get(-2.0, 0.0) + get(2.0, 0.0) + get(0.0, -2.0) + get(0.0, 2.0)) * 0.0625 + (get(-2.0, -2.0) + get(2.0, -2.0) + get(-2.0, 2.0) + get(2.0, 2.0)) * 0.03125;
    o_color = vec4(c, 1.0);
}
