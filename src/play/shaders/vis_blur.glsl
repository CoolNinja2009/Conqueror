#version 450
// vis_blur.glsl: one direction of a separable Gaussian blur, for the bloom of the Particles style
// (src/play/vis_particles.c). Nine taps of the Gaussian in five bilinear reads. The target can be smaller than the
// source (the step from half size to quarter size).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_src;
layout(set = 3, binding = 0) uniform Params {
    vec4 dir;   // the step of one texel of the source in u and v (one of them 0), -, -
};

void main() {
    vec2 d1 = dir.xy * 1.3846154, d2 = dir.xy * 3.2307692;
    vec3 c = texture(u_src, v_uv).rgb * 0.2270270;
    c += (texture(u_src, v_uv + d1).rgb + texture(u_src, v_uv - d1).rgb) * 0.3162162;
    c += (texture(u_src, v_uv + d2).rgb + texture(u_src, v_uv - d2).rgb) * 0.0702703;
    o_color = vec4(c, 1.0);
}
