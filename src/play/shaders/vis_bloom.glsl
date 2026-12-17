#version 450
// vis_bloom.glsl: the bright pass of the bloom of the Particles style (src/play/vis_particles.c). It reads the scene
// with four bilinear taps (a box of 4 by 4 pixels) into a canvas of half the size, and keeps only the light above a
// threshold, with a soft knee.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_scene;
layout(set = 3, binding = 0) uniform Params {
    vec4 info;   // one texel of the scene (u, v), the threshold, the knee
};

void main() {
    vec2 t = info.xy;
    vec3 c = texture(u_scene, v_uv + vec2(-t.x, -t.y)).rgb + texture(u_scene, v_uv + vec2(t.x, -t.y)).rgb +
             texture(u_scene, v_uv + vec2(-t.x, t.y)).rgb + texture(u_scene, v_uv + vec2(t.x, t.y)).rgb;
    c *= 0.25;
    float b = max(c.r, max(c.g, c.b));
    float knee = max(info.w, 1e-4);
    float soft = clamp(b - info.z + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    float k = max(soft, b - info.z) / max(b, 1e-4);
    o_color = vec4(c * k, 1.0);
}
