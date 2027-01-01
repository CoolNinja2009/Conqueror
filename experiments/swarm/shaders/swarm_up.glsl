#version 450
// swarm_up.glsl: a soft step back to twice the size, added to what is there.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_from;
layout(set = 3, binding = 0) uniform Params { vec4 k; };   // one pixel of the source, the strength
void main() {
    vec3 c = vec3(0.0);
    for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) c += texture(u_from, v_uv + vec2(x, y) * k.xy).rgb * float((2 - abs(x)) * (2 - abs(y))) / 16.0;
    o_color = vec4(c * k.z, 1.0);
}
