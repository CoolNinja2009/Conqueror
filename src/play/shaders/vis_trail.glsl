#version 450
// vis_trail.glsl: the last picture of a visualiser of the user (src/play/vis_custom.c), darker, larger, turned and moved. The new shapes go over it.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_last;
layout(set = 3, binding = 0) uniform Params {
    vec4 size;   // the canvas (pixels), the move (pixels)
    vec4 how;    // the light that stays, the zoom, the cosine and the sine of the turn
};

void main() {
    vec2 p = v_uv * size.xy - size.xy * 0.5 - size.zw;
    p = vec2(how.z * p.x + how.w * p.y, how.z * p.y - how.w * p.x) / max(how.y, 0.01);
    vec2 uv = p / size.xy + 0.5;
    vec2 in_side = step(vec2(0.0), uv) * step(uv, vec2(1.0));
    vec3 c = texture(u_last, uv).rgb * how.x * in_side.x * in_side.y;
    o_color = vec4(min(max(c - 0.0004, 0.0), 8.0), 1.0);
}
