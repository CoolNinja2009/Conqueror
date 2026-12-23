#version 450
// storage.glsl: the shapes of the storage graph (src/ui_storage_draw.c). A program for bare_draw: one instance for each
// shape, a quad of 6 vertices, no vertex data. The output is premultiplied alpha. timeline_resolve.glsl then makes straight
// alpha for Bare.
//
// Each instance has four vec4 slots (canvas pixels, y down):
//   a = the place, b = straight colour r, g, b, alpha, c = shape, size, extra1, extra2, d = extra
// Shapes:
//   0 area: a = x0, y0, x1, y1 (the top edge), d = the bottom edge at x0 and x1, the part of the alpha at the bottom of the
//     plot and at its top (res.z = the height of the plot)
//   1 line: a = x0, y0, x1, y1, c = 1, width, the length of the path before x0, the period of the dashes (0: solid)
//   2 dot: a = centre, radius    3 ring: the same, c.y = stroke
//   4 box: a = centre x, centre y, width, height, c.y = corner radius, c.z = stroke (0: filled)
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params { vec4 res; };   // canvas width, height, plot height, -

#ifdef BARE_VERTEX
layout(location = 0) in vec4 i_a;
layout(location = 1) in vec4 i_b;
layout(location = 2) in vec4 i_c;
layout(location = 3) in vec4 i_d;
layout(location = 0) out vec2 v_p;
layout(location = 1) flat out vec4 v_a;
layout(location = 2) flat out vec4 v_col;
layout(location = 3) flat out vec4 v_c;
layout(location = 4) flat out vec4 v_d;

void main() {
    const vec2 corners[6] = vec2[](vec2(0, 0), vec2(1, 0), vec2(0, 1), vec2(0, 1), vec2(1, 0), vec2(1, 1));
    vec2 q = corners[gl_VertexIndex];
    vec2 p;
    int shape = int(i_c.x + 0.5);
    if (shape == 0) {          // no margin at the sides: the areas beside each other share no pixel
        p = vec2(mix(i_a.x, i_a.z, q.x), mix(min(i_a.y, i_a.w) - 1.5, max(i_d.x, i_d.y) + 1.5, q.y));
    } else if (shape == 1) {
        vec2 u = i_a.zw - i_a.xy;
        float len = max(length(u), 0.0001);
        u /= len;
        float r = i_c.y * 0.5 + 1.0;
        p = i_a.xy + u * mix(-r, len + r, q.x) + vec2(-u.y, u.x) * mix(-r, r, q.y);
    } else if (shape == 4) {
        p = i_a.xy + (q * 2.0 - 1.0) * (i_a.zw * 0.5 + 1.0);
    } else {
        p = i_a.xy + (q * 2.0 - 1.0) * (i_a.z + i_c.y + 1.0);
    }
    v_p = p;
    v_a = i_a;
    v_col = i_b;
    v_c = i_c;
    v_d = i_d;
    gl_Position = vec4(p.x / res.x * 2.0 - 1.0, 1.0 - p.y / res.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_p;
layout(location = 1) flat in vec4 v_a;
layout(location = 2) flat in vec4 v_col;
layout(location = 3) flat in vec4 v_c;
layout(location = 4) flat in vec4 v_d;
layout(location = 0) out vec4 o_color;

float cover(float d) { return clamp(0.5 - d, 0.0, 1.0); }

void main() {
    int shape = int(v_c.x + 0.5);
    float a = 0.0;
    if (shape == 0) {
        float w = max(v_a.z - v_a.x, 0.0001), t = clamp((v_p.x - v_a.x) / w, 0.0, 1.0);
        float top = mix(v_a.y, v_a.w, t), low = mix(v_d.x, v_d.y, t);
        float st = (v_a.w - v_a.y) / w, sl = (v_d.y - v_d.x) / w;
        a = cover((top - v_p.y) / sqrt(1.0 + st * st)) * cover((v_p.y - low) / sqrt(1.0 + sl * sl));
        a *= mix(v_d.z, v_d.w, clamp(1.0 - v_p.y / max(res.z, 1.0), 0.0, 1.0));
    } else if (shape == 1) {
        vec2 u = v_a.zw - v_a.xy, p = v_p - v_a.xy;
        float len = max(length(u), 0.0001), along = clamp(dot(p, u) / len, 0.0, len);
        a = cover(length(p - u / len * along) - v_c.y * 0.5);     // round ends: the joints have no gap
        if (v_c.w > 0.0) {
            float m = mod(v_c.z + along, v_c.w), on = v_c.w * 0.58;
            a *= clamp(min(m, on - m) + 0.5, 0.0, 1.0);
        }
    } else if (shape == 2) {
        a = cover(length(v_p - v_a.xy) - v_a.z);
    } else if (shape == 3) {
        a = cover(abs(length(v_p - v_a.xy) - v_a.z) - v_c.y * 0.5);
    } else {
        float r = min(v_c.y, min(v_a.z, v_a.w) * 0.5);
        vec2 q = abs(v_p - v_a.xy) - v_a.zw * 0.5 + r;
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
        a = v_c.z > 0.0 ? cover(abs(d + v_c.z * 0.5) - v_c.z * 0.5) : cover(d);
    }
    a *= v_col.a;
    o_color = vec4(v_col.rgb * a, a);
}
#endif
