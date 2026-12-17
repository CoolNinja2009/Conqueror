#version 450
// vis_ring.glsl: the ring of the Particles style of the visualiser (src/play/vis_particles.c). A program for
// bare_draw, with no vertex data. The params hold 128 values around the circle: value i is at the angle i / 128 of a
// turn, 0 at the top, clockwise. The two halves are mirror images (vis_layout_ring), so the shape is closed and
// smooth at the top and at the bottom.
//   Style 0, Line: a triangle strip of 257 pairs of vertices, from the base radius to the base radius plus the value.
//                  The strip goes 1.5 pixels past the outer edge, and the edge fades over one screen pixel.
//                  A Catmull-Rom curve goes through the values. The outer edge is bright.
//   Style 1, Bars: 128 instances, each a quad of 4 vertices.
//   Style 2, Dots: 128 instances, each a disc at the end of its bar.
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params {
    vec4 view;    // the canvas (pixels), the centre (pixels)
    vec4 shape;   // the base radius, the amplitude, the style, the minimum length (all pixels except the style)
    vec4 colour;  // rgb, alpha
    vec4 misc;    // the roll (radians), the brightness of the edge, -, -
    vec4 vals[32];
};

#ifdef BARE_VERTEX
layout(location = 0) out vec2 v_q;      // Line: (0, the distance to the outer edge). Bars, Dots: the local pixels
layout(location = 1) out vec2 v_half;   // Bars: the half width and the length. Dots: the radius

float val(int i) {
    i = ((i % 128) + 128) % 128;
    return vals[i >> 2][i & 3];
}

float curve(float u) {
    int i = int(floor(u));
    float t = u - float(i);
    float p0 = val(i - 1), p1 = val(i), p2 = val(i + 1), p3 = val(i + 2);
    float r = 0.5 * (2.0 * p1 + (p2 - p0) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t * t +
                     (3.0 * p1 - p0 - 3.0 * p2 + p3) * t * t * t);
    return max(r, 0.0);
}

vec2 radial(float ang) { return vec2(sin(ang), -cos(ang)); }   // 0 at the top, clockwise (pixels, y down)

void main() {
    const float TAU = 6.2831853;
    int style = int(shape.z + 0.5);
    float base = shape.x, amp = shape.y, least = shape.w;
    vec2 p;
    if (style == 0) {
        int k = gl_VertexIndex >> 1;
        bool outer = (gl_VertexIndex & 1) == 1;
        float u = float(k) * 0.5;
        float len = max(amp * curve(u), least);
        float ang = u / 128.0 * TAU + misc.x;
        vec2 rd = radial(ang);
        // The outer edge in pixels a quarter of a value before and after this point gives the slope of the edge. The
        // strip goes past the edge by 1.5 pixels at a right angle to the edge (more along the radius where the edge
        // is steep), so the fragment shader can fade the edge on both sides.
        const float D = 0.25;
        vec2 e0 = radial(ang - D / 128.0 * TAU) * (base + max(amp * curve(u - D), least));
        vec2 e1 = radial(ang + D / 128.0 * TAU) * (base + max(amp * curve(u + D), least));
        vec2 t = e1 - e0;
        float tl = length(t);
        float c = tl > 1e-4 ? abs(dot(vec2(t.y, -t.x) / tl, rd)) : 1.0;   // the cosine between edge normal and radius
        float fringe = 1.5 / max(c, 0.2);
        p = view.zw + rd * (outer ? base + len + fringe : base);
        v_q = vec2(0.0, outer ? -fringe : len);   // along the radius: inside the outer edge (+), past it (-)
        v_half = vec2(0.0);
    } else {
        int i = gl_InstanceIndex;
        float ang = float(i) / 128.0 * TAU + misc.x;
        vec2 rd = radial(ang), td = vec2(-rd.y, rd.x);
        float spacing = TAU * base / 128.0;
        float len = max(amp * val(i), least);
        const vec2 corners[4] = vec2[](vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
        vec2 q = corners[gl_VertexIndex];
        if (style == 1) {
            float hw = 0.36 * spacing;
            vec2 l = vec2(q.x * (hw + 1.0), q.y * (len + 1.0));
            p = view.zw + rd * (base + l.y) + td * l.x;
            v_q = l;
            v_half = vec2(hw, len);
        } else {
            float r = max(0.45 * spacing, 1.5);
            vec2 l = vec2(q.x, q.y * 2.0 - 1.0) * (r + 1.0);
            p = view.zw + rd * (base + len + l.y) + td * l.x;
            v_q = l;
            v_half = vec2(r, 0.0);
        }
    }
    gl_Position = vec4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_q;
layout(location = 1) in vec2 v_half;
layout(location = 0) out vec4 o_color;

void main() {
    int style = int(shape.z + 0.5);
    float cover, edge;
    if (style == 0) {
        // The distance to the outer edge in screen pixels (the radial distance over its screen gradient), so the edge
        // fades over one pixel at any slope. The disc hides the inner edge.
        float g = length(vec2(dFdx(v_q.y), dFdy(v_q.y)));
        float d = v_q.y / max(g, 1e-4);
        cover = clamp(d + 0.5, 0.0, 1.0);
        edge = exp(-max(d, 0.0) / 2.5);
    } else if (style == 1) {
        cover = clamp(v_half.x - abs(v_q.x) + 0.5, 0.0, 1.0) * clamp(v_half.y - v_q.y + 0.5, 0.0, 1.0);
        edge = exp(-max(v_half.y - v_q.y, 0.0) / 2.5);
    } else {
        float d = length(v_q);
        cover = clamp(v_half.x - d + 0.5, 0.0, 1.0);
        edge = 1.0 - d / max(v_half.x, 1.0);
    }
    o_color = vec4(colour.rgb * (1.0 + misc.y * edge), colour.a * cover);
}
#endif
