#version 450
// timeline.glsl: the shapes of the Git timeline strip (src/ui_timeline.c). A program for bare_draw: one instance for
// each shape, a quad of 6 vertices (two triangles), no vertex data. The output is premultiplied alpha, for
// BARE_BLEND_OVER (the marks) and BARE_BLEND_ADD (the glow and the bright line). timeline_resolve.glsl then makes
// straight alpha for Bare.
//
// Each instance has three vec4 slots (canvas pixels, y down):
//   a = centre x, centre y, width, height
//   b = straight colour r, g, b, alpha
//   c = shape, stroke, extra1, extra2
// Shapes: 0 filled capsule, 1 outline capsule, 2 dot, 3 diamond, 4 ring (outline capsule), 5 line with faded ends
// (extra1 = the fade length; extra2 = flags: 1 dotted, 2 no fade at the left end, 4 no fade at the right end),
// 6 glow (a soft capsule, extra1 = the radius of the glow), 7 bright line (a horizontal light, its peak in the middle),
// 8 column (a box with square corners that fades to 25% at its top: the area chart of the large view).
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params { vec4 res; };   // canvas width, height (pixels), -, -

#ifdef BARE_VERTEX
layout(location = 0) in vec4 i_a;
layout(location = 1) in vec4 i_b;
layout(location = 2) in vec4 i_c;
layout(location = 0) out vec2 v_p;      // the pixel, from the centre of the shape
layout(location = 1) out vec2 v_half;   // the half size of the shape
layout(location = 2) out vec4 v_col;
layout(location = 3) out vec4 v_shape;

void main() {
    const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(-1, 1), vec2(-1, 1), vec2(1, -1), vec2(1, 1));
    vec2 half_size = i_a.zw * 0.5;
    float pad = 1.5 + (i_c.x > 5.5 && i_c.x < 6.5 ? i_c.z : 0.0);
    vec2 q = corners[gl_VertexIndex];
    v_p = q * (half_size + pad);
    v_half = half_size;
    v_col = i_b;
    v_shape = i_c;
    vec2 p = i_a.xy + v_p;
    gl_Position = vec4(p.x / res.x * 2.0 - 1.0, 1.0 - p.y / res.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_p;
layout(location = 1) in vec2 v_half;
layout(location = 2) in vec4 v_col;
layout(location = 3) in vec4 v_shape;
layout(location = 0) out vec4 o_color;

// The signed distance to a box with round corners (radius r), centred at the origin.
float round_box(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float cover(float d) { return clamp(0.5 - d, 0.0, 1.0); }

void main() {
    int shape = int(v_shape.x + 0.5);
    vec2 p = v_p, h = max(v_half, vec2(0.25));
    float r = min(h.x, h.y);
    float a = 0.0;
    if (shape == 0) {
        a = cover(round_box(p, h, r));
    } else if (shape == 1 || shape == 4) {
        float s = max(v_shape.y, 0.75);
        a = cover(abs(round_box(p, h, r) + s * 0.5) - s * 0.5);
    } else if (shape == 2) {
        a = cover(length(p) - h.x);
    } else if (shape == 3) {
        a = cover((abs(p.x) / h.x + abs(p.y) / h.y - 1.0) * min(h.x, h.y) * 0.7071);
    } else if (shape == 5) {
        int f = int(v_shape.w + 0.5);   // 1: dotted; 2: no fade at the left end; 4: no fade at the right end
        bool left = p.x < 0.0;
        bool fades = v_shape.z > 0.0 && !(left && (f & 2) != 0) && !(!left && (f & 4) != 0);
        float fade = fades ? clamp((h.x - abs(p.x)) / v_shape.z, 0.0, 1.0) : 1.0;
        a = cover(abs(p.y) - h.y) * cover(abs(p.x) - h.x) * fade * fade;
        if ((f & 1) != 0 && mod(p.x + h.x, 5.0) > 1.5) a = 0.0;
    } else if (shape == 6) {
        float d = max(round_box(p, h, r), 0.0);
        float g = d / max(v_shape.z, 1.0);
        a = exp(-g * g * 3.0) * (d > 0.0 ? 1.0 : 0.6);
    } else if (shape == 7) {
        float x = p.x / max(h.x, 1.0);
        a = exp(-x * x * 4.0) * cover(abs(p.y) - h.y);
    } else if (shape == 8) {
        float t = clamp((p.y + h.y) / (2.0 * h.y), 0.0, 1.0);   // 0 at the top, 1 at the bottom
        a = cover(abs(p.x) - h.x) * cover(abs(p.y) - h.y) * (0.25 + 0.75 * t);
    }
    a *= v_col.a;
    o_color = vec4(v_col.rgb * a, a);
}
#endif
