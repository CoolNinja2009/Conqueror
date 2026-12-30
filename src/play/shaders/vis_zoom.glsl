#version 450
// vis_zoom.glsl: the zoom blur of the Phonk style (src/play/vis_phonk.c). It reads the picture along the line to the
// centre, more at the edge of the window than in the middle. A blue noise moves the start of each line, so few reads
// give no steps.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_src;
layout(set = 2, binding = 1) uniform sampler2D u_blue;
layout(set = 3, binding = 0) uniform Params {
    vec4 info;   // the strength, the free area in the middle (0 to 1), the centre (u, v)
    vec4 size;   // the canvas (pixels), the shift of the noise
    vec4 move;   // the move of the camera in this frame (u, v): the picture smears along it
};

void main() {
    vec2 to = info.zw - v_uv;
    float r = length(to * vec2(size.x / size.y, 1.0)) * 2.0;
    float k = info.x * smoothstep(info.y * 0.3, info.y + 0.7, r);
    if (k < 0.002 && dot(move.xy, move.xy) < 1e-6) { o_color = vec4(texture(u_src, v_uv).rgb, 1.0); return; }
    float n = texelFetch(u_blue, (ivec2(gl_FragCoord.xy) + ivec2(size.zw)) & 63, 0).r;
    vec3 c = vec3(0.0);
    float ws = 0.0;
    for (int i = 0; i < 14; i++) {
        float f = (float(i) + n) / 14.0, w = 1.0 - 0.6 * f;
        c += texture(u_src, v_uv + to * k * f + move.xy * (f - 0.5)).rgb * w;
        ws += w;
    }
    o_color = vec4(c / ws, 1.0);
}
