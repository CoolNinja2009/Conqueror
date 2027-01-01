#version 450
// vis_shape.glsl: the shapes of a visualiser of the user (src/play/vis_custom.c), for bare_draw. Each instance is one VisShape of vis_script.h. All
// kinds are in one program, so a frame with thousands of shapes is one draw. The output is premultiplied: with alpha 0 the light is added.
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params {
    vec4 view;    // the canvas (pixels), the pixels of one unit, -
};

#ifdef BARE_VERTEX
layout(location = 0) in vec4 i_a;
layout(location = 1) in vec4 i_b;
layout(location = 2) in vec4 i_c1;
layout(location = 3) in vec4 i_c2;
layout(location = 4) in vec4 i_k;
layout(location = 0) out vec3 v_q;          // the place in the shape (pixels), and the place in the gradient of a quad
layout(location = 1) flat out vec4 v_a;     // in pixels
layout(location = 2) flat out vec4 v_b;
layout(location = 3) flat out vec4 v_c1;
layout(location = 4) flat out vec4 v_c2;
layout(location = 5) flat out vec4 v_k;

vec2 dir(vec2 d) { float l = length(d); return l > 1e-5 ? d / l : vec2(0.0); }

void main() {
    int kind = int(i_k.x + 0.5), i = gl_VertexIndex;
    float u = view.z;
    vec2 corner = vec2((i & 1) == 0 ? -1.0 : 1.0, i < 2 ? -1.0 : 1.0), p;
    v_c1 = i_c1, v_c2 = i_c2, v_k = i_k;
    v_a = i_a * u, v_b = i_b;
    v_q = vec3(0.0);
    if (kind == 6) {                        // the whole canvas
        p = (corner * 0.5 + 0.5) * view.xy;
        v_q.z = corner.y * 0.5 + 0.5;
    } else if (kind == 2) {                 // four corners, in the order 1, 2, 4, 3 of a strip. A smooth edge moves out by 0.75 pixels
        v_b = i_b * u;
        int edges = int(i_k.w + 0.5);
        bool right = (i & 1) == 1, low = i >= 2;
        vec2 c1 = v_a.xy, c2 = v_a.zw, c3 = v_b.xy, c4 = v_b.zw;
        p = low ? (right ? c3 : c4) : (right ? c2 : c1);
        vec2 up = right ? dir(c2 - c3) : dir(c1 - c4), side = low ? dir(c3 - c4) : dir(c2 - c1);
        if (!low && (edges & 1) != 0) p += up * 0.75;
        if (low && (edges & 4) != 0) p -= up * 0.75;
        if (right && (edges & 2) != 0) p += side * 0.75;
        if (!right && (edges & 8) != 0) p -= side * 0.75;
        v_q = vec3(p, low ? 1.0 : 0.0);
    } else {
        vec2 cs = vec2(1.0, 0.0), ext;
        if (kind == 1) ext = vec2(v_a.z + v_a.w + 1.5);
        else {
            v_b.xy = i_b.xy * u;
            ext = v_a.zw + v_b.y * 0.5 + (kind == 5 ? 0.0 : 1.5);
            cs = i_b.zw;
        }
        vec2 q = corner * ext;
        v_q.xy = q;
        p = v_a.xy + vec2(cs.x * q.x - cs.y * q.y, cs.y * q.x + cs.x * q.y);
    }
    gl_Position = vec4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec3 v_q;
layout(location = 1) flat in vec4 v_a;
layout(location = 2) flat in vec4 v_b;
layout(location = 3) flat in vec4 v_c1;
layout(location = 4) flat in vec4 v_c2;
layout(location = 5) flat in vec4 v_k;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_picture;

// The coverage at one edge of a quad. turn: 1 or -1, the direction of the corners.
float edge(vec2 p, vec2 a, vec2 b, float turn) {
    vec2 d = b - a;
    float l = length(d);
    if (l < 1e-4) return 1.0;
    return clamp((d.x * (p.y - a.y) - d.y * (p.x - a.x)) / l * turn + 0.5, 0.0, 1.0);
}

void main() {
    int kind = int(v_k.x + 0.5), way = int(v_k.z + 0.5);
    vec2 q = v_q.xy, h = max(v_a.zw, vec2(1e-3));
    vec2 uv = q / h * 0.5 + 0.5;
    float cover = 1.0, t = v_q.z;
    vec4 pic = vec4(1.0);
    if (kind == 1) {
        float a = atan(q.y, q.x) - v_b.x;
        a = abs(a - 6.2831853 * floor(a / 6.2831853 + 0.5));
        float d = abs(length(q) - v_a.z);
        if (a > v_b.y) {
            vec2 e1 = vec2(cos(v_b.x - v_b.y), sin(v_b.x - v_b.y)) * v_a.z, e2 = vec2(cos(v_b.x + v_b.y), sin(v_b.x + v_b.y)) * v_a.z;
            d = min(length(q - e1), length(q - e2));
        }
        cover = clamp(v_a.w - d + 0.5, 0.0, 1.0);
    } else if (kind == 2) {
        vec2 c1 = v_a.xy, c2 = v_a.zw, c3 = v_b.xy, c4 = v_b.zw, x = c3 - c1, y = c4 - c2;
        float turn = x.x * y.y - x.y * y.x >= 0.0 ? 1.0 : -1.0;
        int edges = int(v_k.w + 0.5);
        if ((edges & 1) != 0) cover *= edge(q, c1, c2, turn);
        if ((edges & 2) != 0) cover *= edge(q, c2, c3, turn);
        if ((edges & 4) != 0) cover *= edge(q, c3, c4, turn);
        if ((edges & 8) != 0) cover *= edge(q, c4, c1, turn);
    } else if (kind == 3) {
        float s = clamp(1.0 - length(q / h), 0.0, 1.0);
        cover = s * s * (3.0 - 2.0 * s) * s;
    } else if (kind == 5) {
        cover = texture(u_picture, uv).a;
    } else if (kind != 6) {
        vec2 e = abs(q) - v_a.zw + v_b.x;
        float d = length(max(e, 0.0)) + min(max(e.x, e.y), 0.0) - v_b.x;
        if (v_b.y > 0.0) d = abs(d) - v_b.y * 0.5;
        cover = clamp(0.5 - d, 0.0, 1.0);
        if (way == 1) t = clamp(uv.x, 0.0, 1.0);
        if (way == 2) t = clamp(uv.y, 0.0, 1.0);
        if (way == 3) t = clamp(length(q / h), 0.0, 1.0);
        if (kind == 4) {                    // the middle of the picture, with the shape of the box
            vec2 s = vec2(textureSize(u_picture, 0));
            float have = s.x / max(s.y, 1.0), want = h.x / h.y;
            vec2 part = have > want ? vec2(want / have, 1.0) : vec2(1.0, have / want);
            pic = vec4(textureLod(u_picture, 0.5 + (uv - 0.5) * part, 0.0).rgb, 1.0);
        }
    }
    vec4 c = way == 0 ? v_c1 : mix(v_c1, v_c2, t);
    float a = c.a * cover;
    o_color = vec4(c.rgb * pic.rgb * a, v_k.y > 0.5 ? 0.0 : a);
}
#endif
