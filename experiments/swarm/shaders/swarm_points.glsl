#version 450
#extension GL_GOOGLE_include_directive : require
#include "swarm_common.glsl"
// swarm_points.glsl: each particle is a soft line along its movement. What is not in focus is a large, weak disc with the same light.
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params {
    vec4 right, up, back;  // the camera; w: its place
    vec4 view;             // the picture (pixels), 1 / tan of half the field of view, particles on one side
    vec4 lens;             // the focus distance, the opening, the time of the shutter, the light of one particle
    vec4 c0, c1, c2, c3;   // the colours from bass to treble; w: the share of the cover, the sun, the core, the glow
    vec4 misc;             // the size of a particle, the black hole, the longest line (share of the height), -
};
#ifdef BARE_VERTEX
layout(set = 0, binding = 0) uniform sampler2D u_pos;
layout(set = 0, binding = 1) uniform sampler2D u_vel;
layout(set = 0, binding = 2) uniform sampler2D u_cover;
layout(location = 0) out vec2 v_q;
layout(location = 1) flat out vec4 v_light;   // and the radius
layout(location = 2) flat out float v_len;

vec3 palette(float t) {
    t = clamp(t, 0.0, 1.0) * 3.0;
    return t < 1.0 ? mix(c0.rgb, c1.rgb, smoothstep(0.0, 1.0, t)) : t < 2.0 ? mix(c1.rgb, c2.rgb, smoothstep(1.0, 2.0, t)) : mix(c2.rgb, c3.rgb, smoothstep(2.0, 3.0, t));
}
vec3 eye(vec3 p) { p -= vec3(right.w, up.w, back.w); return vec3(dot(p, right.xyz), dot(p, up.xyz), -dot(p, back.xyz)); }

void main() {
    int side = int(view.w + 0.5), id = gl_InstanceIndex;
    ivec2 px = ivec2(id % side, id / side);
    vec4 P = texelFetch(u_pos, px, 0), V = texelFetch(u_vel, px, 0);
    vec3 e = eye(P.xyz), e0 = eye(P.xyz - V.xyz * lens.z);
    gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
    v_q = vec2(0.0); v_light = vec4(0.0); v_len = 0.0;
    if (e.z < 0.15 || e0.z < 0.05) return;
    float warm = 1.0;
    if (misc.y > 0.02) {                         // the black hole bends the light: what is behind it shows around it, and a second picture shows below
        vec3 o = eye(vec3(0.0));
        float size = 0.42 * misc.y * (1.0 - smoothstep(0.93, 1.0, misc.y)), behind = e.z - o.z;
        vec2 b = e.xy / e.z * o.z - o.xy, b0 = e0.xy / e0.z * o.z - o.xy;
        float l = max(length(b), 1e-4), l0 = max(length(b0), 1e-4);
        if (behind > 0.0) {
            float ring = 4.0 * size * behind * 1.3, to = 0.5 * (l + sqrt(l * l + ring)), to0 = 0.5 * (l0 + sqrt(l0 * l0 + ring));
            if (rnd(uint(id), 21u) < 0.22) to = 0.5 * (l - sqrt(l * l + ring)), to0 = 0.5 * (l0 - sqrt(l0 * l0 + ring));
            if (abs(to) < size) return;
            b *= to / l, b0 *= to0 / l0;
            e.xy = (b + o.xy) / o.z * e.z, e0.xy = (b0 + o.xy) / o.z * e0.z;
        } else if (length(P.xyz) < size) return;
        float toward = dot(V.xyz, normalize(vec3(right.w, up.w, back.w) - P.xyz));
        warm = mix(1.0, pow(clamp(1.0 + 0.16 * toward, 0.25, 2.2), 3.0), misc.y);      // the side that comes nearer is brighter
    }
    float k = view.z * view.y * 0.5;
    vec2 at = vec2(e.x, -e.y) / e.z * k + view.xy * 0.5, was = vec2(e0.x, -e0.y) / e0.z * k + view.xy * 0.5;
    uint uid = uint(id);
    float own = rnd(uid, 5u), ear = floor(P.w / 16.0) / 250.0;
    float r0 = misc.x * (0.6 + 0.9 * own * own) * k / e.z, soft = abs(e.z - lens.x) / e.z * lens.y * k / lens.x;
    soft = min(soft, view.y * 0.016);
    float r = sqrt(max(r0 * r0, 0.45) + soft * soft), len = min(length(at - was), view.y * misc.z);
    float gain = r0 * r0 / (r * (r + len * 0.64));
    if (r > 5.0) {                               // large discs cost much: fewer of them, each with more light
        float keep = min(70.0 / (r * r), 1.0);
        if (rnd(uid, 11u) > keep) return;
        gain /= keep;
    }
    vec2 light = unpackHalf2x16(floatBitsToUint(V.w));
    float speed = length(V.xyz), hot = mod(P.w, 16.0);
    vec3 tint = palette(ear * 0.72 + 0.10 * own + 0.10 * min(speed, 3.0) + 0.16 * min(hot, 1.5));
    if (c0.w > 0.0) tint = mix(tint, textureLod(u_cover, (vec2(px) + 0.5) / vec2(side), 0.0).rgb * 1.5, c0.w);
    vec3 col = tint * (0.045 + 1.25 * light.x * c1.w) + mix(tint, c1.rgb, 0.35) * light.y * c2.w;
    col += mix(tint, vec3(1.0), 0.12 * min(hot, 1.0)) * hot * c3.w;
    col = mix(col, mix(tint, vec3(1.0, 0.86, 0.70), 0.35) * (0.02 + 0.16 * exp(-3.4 * max(length(P.xyz) - 0.55, 0.0))), misc.y) * warm;
    col *= smoothstep(0.3, 1.4, e.z);            // nothing stops right in front of the lens
    v_light = vec4(col * gain * lens.w, r);
    v_len = len;
    vec2 way = len > 0.01 ? (at - was) / max(length(at - was), 1e-4) : vec2(1.0, 0.0);
    vec2 corner = vec2((gl_VertexIndex & 1) == 0 ? -1.0 : 1.0, gl_VertexIndex < 2 ? -1.0 : 1.0);
    v_q = corner * vec2(len * 0.5 + r + 1.0, r + 1.0);
    vec2 s = at - way * len * 0.5 + way * v_q.x + vec2(-way.y, way.x) * v_q.y;
    gl_Position = vec4(s.x / view.x * 2.0 - 1.0, 1.0 - s.y / view.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_q;
layout(location = 1) flat in vec4 v_light;
layout(location = 2) flat in float v_len;
layout(location = 0) out vec4 o_color;
void main() {
    float r = v_light.w, d = length(vec2(max(abs(v_q.x) - v_len * 0.5, 0.0), v_q.y)) / r;
    float point = exp(-d * d * 2.2) * 1.45, disc = clamp((1.0 - d) * r + 0.5, 0.0, 1.0) * (0.75 + 0.45 * smoothstep(0.5, 1.0, d));
    o_color = vec4(v_light.rgb * mix(point, disc, smoothstep(2.0, 4.5, r)), 0.0);
}
#endif
