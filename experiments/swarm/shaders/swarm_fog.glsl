#version 450
#extension GL_GOOGLE_include_directive : require
#include "swarm_common.glsl"
// swarm_fog.glsl: a walk through the gas for each pixel: soft clouds between the particles, with the same shadows.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_gas;
layout(set = 2, binding = 1) uniform sampler2D u_blue;
layout(set = 3, binding = 0) uniform Params {
    vec4 right, up, back;
    vec4 view;             // the aspect, 1 / tan of half the field of view, the frame, the strength
    vec4 c0, c1, c2;       // w: -, the sun, the core
};
void main() {
    vec2 q = (v_uv * 2.0 - 1.0) * vec2(view.x, -1.0);
    vec3 o = vec3(right.w, up.w, back.w), d = normalize(right.xyz * q.x + up.xyz * q.y - back.xyz * view.y);
    vec3 a = (-WORLD - o) / d, b = (WORLD - o) / d, lo = min(a, b), hi = max(a, b);
    float t0 = max(max(lo.x, lo.y), max(lo.z, 0.1)), t1 = min(hi.x, min(hi.y, hi.z));
    o_color = vec4(0.0, 0.0, 0.0, 1.0);
    if (t1 <= t0) return;
    const int N = 56;
    float h = (t1 - t0) / float(N), clear = 1.0;
    float j = fract(texelFetch(u_blue, ivec2(gl_FragCoord.xy) & 63, 0).r + view.z * 0.61803399);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < N; i++) {
        vec4 g = gas_at(u_gas, o + d * (t0 + (float(i) + j) * h));
        if (g.x < 0.002) continue;
        float f = g.x / (1.0 + 0.25 * g.x);
        sum += clear * h * f * (mix(c0.rgb, c2.rgb, 0.25) * g.y * c1.w + c1.rgb * g.z * c2.w * 2.0 + mix(c1.rgb, c2.rgb, 0.5) * g.w / max(g.x, 0.05) * 0.8);
        clear *= exp(-f * h * 0.35);
    }
    o_color = vec4(sum * view.w, 1.0);
}
