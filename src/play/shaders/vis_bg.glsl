#version 450
// vis_bg.glsl: the background of the Particles style of the visualiser (src/play/vis_particles.c). One pass into the
// scene canvas (RGBA16F): a dark radial gradient with a little of the two colours of the style.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 3, binding = 0) uniform Params {
    vec4 size;    // the canvas (pixels), the centre (pixels)
    vec4 tint;    // the primary colour (rgb), the strength
    vec4 tint2;   // the secondary colour (rgb), -
};

void main() {
    vec2 p = v_uv * size.xy;
    float r = length(p - size.zw) / max(size.y, 1.0);   // 0 in the centre, about 0.5 at the top edge
    vec3 col = vec3(0.004, 0.005, 0.010);
    col += tint.rgb * tint.w * exp(-r * r * 5.0);
    col += tint2.rgb * tint.w * 0.35 * exp(-r * r * 1.5);
    o_color = vec4(col, 1.0);
}
