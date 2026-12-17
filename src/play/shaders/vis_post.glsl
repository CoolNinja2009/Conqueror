#version 450
// vis_post.glsl: the last pass of the Particles style (src/play/vis_particles.c), into an RGBA8 canvas. The scene plus
// the bloom (half size and quarter size), a tone map with a soft shoulder (values below the shoulder do not change, so
// the cover art keeps its colours), a vignette, and a little grain from Bare's blue noise.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_scene;
layout(set = 2, binding = 1) uniform sampler2D u_bloom1;
layout(set = 2, binding = 2) uniform sampler2D u_bloom2;
layout(set = 2, binding = 3) uniform sampler2D u_blue;
layout(set = 3, binding = 0) uniform Params {
    vec4 k;      // the strength of the half-size bloom, of the quarter-size bloom, the vignette, the grain
    vec4 size;   // the canvas (pixels), the noise shift (x, y)
};

vec3 shoulder(vec3 c) {
    const float s = 0.72;
    vec3 over = max(c - s, 0.0);
    return min(c, vec3(s)) + (1.0 - s) * (1.0 - exp(-over / (1.0 - s)));
}

void main() {
    vec3 c = texture(u_scene, v_uv).rgb;
    c += texture(u_bloom1, v_uv).rgb * k.x + texture(u_bloom2, v_uv).rgb * k.y;
    c = shoulder(max(c, 0.0));
    vec2 a = vec2(size.x / max(size.y, 1.0), 1.0);
    float r = length((v_uv - 0.5) * a) / length(0.5 * a);
    c *= 1.0 - k.z * smoothstep(0.45, 1.05, r);
    float n = texelFetch(u_blue, (ivec2(gl_FragCoord.xy) + ivec2(size.zw)) & 63, 0).r;
    c += (n - 0.5) * k.w;
    o_color = vec4(clamp(c, 0.0, 1.0), 1.0);
}
