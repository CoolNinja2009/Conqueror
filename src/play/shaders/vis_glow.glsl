#version 450
// vis_glow.glsl: the glow of the ASCII style of the visualiser (src/play/vis_ascii.c). One pass into a canvas of
// half the size of the window, behind the characters. The levels texture has one texel for each column (or, for
// the layout Ring, for each of 256 angles): in its top row, red is the level and green is the peak; its bottom row
// is the colour of that column. The shape is the shape of the bars, with a soft edge, at 35% of the colour at most.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_levels;
layout(set = 3, binding = 0) uniform Params {
    vec4 grid;   // x0, y0, x1, y1 of the grid (canvas pixels)
    vec4 ring;   // the centre (canvas pixels), the base radius and the bar length (rows)
    vec4 info;   // mode (0 mirror, 1 from the bottom, 2 ring), row height (canvas pixels), strength, texel width
    vec4 size;   // the canvas (pixels)
};

float level_at(float s) {
    float w = info.w;
    float l = texture(u_levels, vec2(s, 0.25)).r * 0.4;
    l += texture(u_levels, vec2(s - 1.5 * w, 0.25)).r * 0.2 + texture(u_levels, vec2(s + 1.5 * w, 0.25)).r * 0.2;
    l += texture(u_levels, vec2(s - 3.0 * w, 0.25)).r * 0.1 + texture(u_levels, vec2(s + 3.0 * w, 0.25)).r * 0.1;
    return l;
}

void main() {
    vec2 p = v_uv * size.xy;
    float lh = max(info.y, 1.0);
    float s, d, unit, edge = 1.0;
    if (info.x > 1.5) {   // the ring: the distance from the base radius, in bar lengths
        vec2 v = (p - ring.xy) / lh;
        d = (length(v) - ring.z) / ring.w;
        s = fract(atan(v.x, -v.y) / 6.28318530718);
        unit = 1.0 / ring.w;
    } else {
        float gw = max(grid.z - grid.x, 1.0), gh = max(grid.w - grid.y, 1.0);
        s = (p.x - grid.x) / gw;
        edge = 1.0 - smoothstep(0.0, 0.03, max(-s, s - 1.0));
        s = clamp(s, 0.0, 1.0);
        if (info.x < 0.5) {   // mirror: from the middle row
            float half_h = gh * 0.5;
            d = abs(p.y - (grid.y + half_h)) / half_h;
            unit = lh / half_h;
        } else {              // from the bottom row
            d = (grid.w - p.y) / gh;
            unit = lh / gh;
        }
    }
    float l = level_at(s);
    vec3 col = texture(u_levels, vec2(s, 0.75)).rgb;
    float soft = 2.0 * unit + 0.04;
    float g = d < 0.0 ? exp(2.0 * d / soft) : d <= l ? 1.0 : exp(-(d - l) / soft);
    g *= smoothstep(0.0, 0.08, l) * (0.55 + 0.45 * l) * edge;
    o_color = vec4(col * g * info.z, 1.0);
}
