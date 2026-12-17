#version 450
// vis_disc.glsl: the centre disc of the Particles style of the visualiser (src/play/vis_particles.c). A program for
// bare_draw: one quad of 4 vertices (a strip), no vertex data. The disc shows the cover art cut to a circle, or a
// plain gradient of the two colours of the style, with a soft edge and a thin rim.
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params {
    vec4 view;    // the canvas (pixels), the centre (pixels)
    vec4 disc;    // the radius (pixels), the rim (pixels), 1: a cover picture, the roll (radians)
    vec4 col1;    // the primary colour (rgb), the brightness of the rim
    vec4 col2;    // the secondary colour (rgb), -
    vec4 crop;    // the square of the cover picture to show: u0, v0, du, dv
};

#ifdef BARE_VERTEX
layout(location = 0) out vec2 v_q;   // pixels from the centre, without the roll

void main() {
    const vec2 corners[4] = vec2[](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
    vec2 q = corners[gl_VertexIndex] * (disc.x + 2.0);
    float c = cos(disc.w), s = sin(disc.w);
    vec2 p = view.zw + vec2(q.x * c - q.y * s, q.x * s + q.y * c);
    v_q = q;
    gl_Position = vec4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_q;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_cover;

void main() {
    float r = disc.x, d = length(v_q);
    float cover = clamp(r - d + 0.5, 0.0, 1.0);
    vec2 n = v_q / max(r, 1.0);   // -1 to 1 across the disc
    vec3 col;
    if (disc.z > 0.5) {
        col = texture(u_cover, crop.xy + (n * 0.5 + 0.5) * crop.zw).rgb;
    } else {
        float g = clamp(0.5 + 0.5 * (n.y - n.x) * 0.7071, 0.0, 1.0);
        col = mix(col1.rgb * 0.85, col2.rgb * 0.55, g);
        col *= 0.75 + 0.25 * (1.0 - dot(n, n));
    }
    float rim = disc.y;
    float w = smoothstep(r - 2.5 * rim, r - rim, d);   // the rim: the outer edge of the disc
    col = mix(col, vec3(1.0) * (1.0 + col1.w), w * 0.85);
    o_color = vec4(col, cover);
}
#endif
