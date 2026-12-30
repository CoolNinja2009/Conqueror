#version 450
// vis_skull.glsl: the skulls behind the Phonk style of the visualiser (src/play/vis_phonk.c). It runs one time for
// each window size, into an RGBA8 canvas, so it can be slow. Each skull is a signed distance field that a ray walks
// through; no picture file is used.
//   Pile: two layers of skulls on a grid with random places, turns and sizes.
//   Face: one large drawn face with a wide grin (no ray). The window centre is in its mouth.
//   The warrior, the eye, the column of light, the clouds and the two eyes are drawings without a ray too.
// Output: r = the light in the first colour, a = 1. For the face, g = a mask of the teeth and b = the light of the eyes.
// For the other drawings, g = white light and b = the light in the second colour.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 3, binding = 0) uniform Params {
    vec4 view;    // the canvas (pixels), the background (the numbers of Back in vis_phonk.c), the seed
    vec4 shape[24];    // the drawing of the face: first point, number of points, width and strength of a line
    vec4 box[24];      // the box around it (least x and y, largest x and y)
    vec4 points[72];   // two points in each
};

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
vec3 hash3(vec2 p) { return vec3(hash(p), hash(p + 17.3), hash(p + 41.9)); }
float vnoise(vec3 p) {
    vec3 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    vec2 o = vec2(0.0, 1.0);
    #define H(q) hash(i.xy + (q).xy + (i.z + (q).z) * 37.7)
    return mix(mix(mix(H(o.xxx), H(o.yxx), f.x), mix(H(o.xyx), H(o.yyx), f.x), f.y),
               mix(mix(H(o.xxy), H(o.yxy), f.x), mix(H(o.xyy), H(o.yyy), f.x), f.y), f.z);
}
float ell(vec3 p, vec3 r) { float a = length(p / r), b = length(p / (r * r)); return a * (a - 1.0) / max(b, 1e-4); }
float rbox(vec3 p, vec3 b, float r) { vec3 q = abs(p) - b + r; return length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0) - r; }
float caps(vec3 p, vec3 a, vec3 b, float r) { vec3 d = b - a, q = p - a; return length(q - d * clamp(dot(q, d) / dot(d, d), 0.0, 1.0)) - r; }
float smin(float a, float b, float k) { float h = max(k - abs(a - b), 0.0) / k; return min(a, b) - h * h * k * 0.25; }
float smax(float a, float b, float k) { return -smin(-a, -b, k); }

// The front is +z, up is +y, the head is about 1 unit in radius.
float skull(vec3 p) {
    p.x = abs(p.x);
    float d = ell(p - vec3(0.0, 0.26, -0.12), vec3(0.74, 0.70, 0.90));
    d = smin(d, rbox(p - vec3(0.0, -0.34, 0.24), vec3(0.36, 0.34, 0.40), 0.22), 0.26);
    d = smin(d, ell(p - vec3(0.47, -0.20, 0.42), vec3(0.20, 0.13, 0.26)), 0.16);           // cheek bone
    d = smin(d, caps(p, vec3(0.10, 0.08, 0.74), vec3(0.46, 0.14, 0.55), 0.075), 0.14);     // brow
    d = smax(d, -ell(p - vec3(0.80, -0.02, 0.28), vec3(0.20, 0.34, 0.34)), 0.16);          // temple
    d = smax(d, -ell(p - vec3(0.285, -0.075, 0.74), vec3(0.205, 0.175, 0.34)), 0.07);      // eye socket
    float nose = max(ell(p - vec3(0.055, -0.36, 0.74), vec3(0.085, 0.16, 0.22)), -0.0);
    d = smax(d, -nose, 0.04);
    d = smax(d, -ell(p - vec3(0.50, -0.46, 0.42), vec3(0.16, 0.20, 0.30)), 0.10);          // below the cheek
    // the lower jaw
    float jaw = rbox(p - vec3(0.0, -0.98, 0.27), vec3(0.31, 0.15, 0.32), 0.13);
    jaw = smin(jaw, caps(p, vec3(0.33, -0.98, 0.20), vec3(0.50, -0.42, -0.02), 0.085), 0.12);
    d = min(d, jaw);
    // two rows of teeth around the front of the mouth
    float ang = atan(p.x, p.z - 0.16);
    float tooth = abs(fract(ang * 3.6 + 0.5) - 0.5);
    float row = smoothstep(0.50, 0.34, tooth) * 0.035;
    float arc = length(vec2(p.x * 1.10, p.z - 0.16)) - 0.41 - row;
    float up = max(arc, abs(p.y + 0.665) - 0.088);
    float lo = max(arc + 0.012, abs(p.y + 0.838) - 0.072);
    d = min(d, max(min(up, lo), 0.10 - p.z));
    return d;
}
float map(vec3 p) { return skull(p) + (vnoise(p * 9.0) - 0.5) * 0.018; }

mat3 turn(vec3 a) {
    vec3 s = sin(a), c = cos(a);
    return mat3(c.z, s.z, 0.0, -s.z, c.z, 0.0, 0.0, 0.0, 1.0) * mat3(1.0, 0.0, 0.0, 0.0, c.x, s.x, 0.0, -s.x, c.x) *
           mat3(c.y, 0.0, -s.y, 0.0, 1.0, 0.0, s.y, 0.0, c.y);
}

// One skull with its centre at c (q: the pixel, y up). xyz: the light, the teeth, the depth. w: 1 on a hit.
vec4 shade(vec2 q, vec2 c, float size, mat3 m, float seed) {
    vec2 e = (q - c) / size;
    if (dot(e, e) > 1.9) return vec4(0.0);
    mat3 im = transpose(m);
    vec3 ro = im * vec3(e, 2.2), rd = im * vec3(0.0, 0.0, -1.0);
    float t = 0.6, d = 0.0;
    for (int i = 0; i < 70; i++) {
        d = map(ro + rd * t);
        if (d < 0.002 || t > 3.6) break;
        t += d * 0.75;
    }
    if (d > 0.01) return vec4(0.0);
    vec3 p = ro + rd * t;
    vec2 h = vec2(0.006, 0.0);
    vec3 n = normalize(vec3(map(p + h.xyy) - map(p - h.xyy), map(p + h.yxy) - map(p - h.yxy), map(p + h.yyx) - map(p - h.yyx)));
    float ao = 1.0;
    for (int i = 1; i <= 4; i++) { float r = 0.07 * float(i); ao -= (r - map(p + n * r)) * 1.5 / float(i); }
    ao = clamp(ao, 0.0, 1.0);
    vec3 wn = m * n;
    float key = max(dot(wn, normalize(vec3(-0.45, 0.75, 0.55))), 0.0);
    float rim = pow(1.0 - max(wn.z, 0.0), 3.0) * max(dot(wn, normalize(vec3(0.7, 0.3, 0.1))), 0.0);
    float spec = pow(max(dot(reflect(vec3(0.0, 0.0, -1.0), wn), normalize(vec3(-0.35, 0.7, 0.7))), 0.0), 22.0);
    // cracks and stains
    float crack = smoothstep(0.035, 0.0, abs(vnoise(p * 3.1 + seed) - 0.5)) * smoothstep(0.48, 0.62, vnoise(p * 1.7 - seed));
    float stain = 0.62 + 0.55 * vnoise(p * 5.0 + seed * 3.0);
    float l = (0.07 + 0.80 * key + 0.35 * rim) * ao * stain * (1.0 - 0.7 * crack) + 0.35 * spec * ao;
    float teeth = smoothstep(0.02, 0.0, abs(p.y + 0.745) - 0.16) * step(0.30, p.z);
    return vec4(l, teeth, 1.0 - t / 3.6, 1.0);
}

// The face: a stone statue with a helmet, tired lids and a grin that is too large. Our own drawing, in flat tones with
// ink lines. The points are in units of 1/860 of the height, y down, and x is the distance from the middle.
float line(vec2 p, vec2 a, vec2 b) { vec2 d = b - a, q = p - a; return length(q - d * clamp(dot(q, d) / dot(d, d), 0.0, 1.0)); }
vec2 curve(vec2 a, vec2 b, vec2 c, vec2 d, float t) {
    return 0.5 * (2.0 * b + (c - a) * t + (2.0 * a - 5.0 * b + 4.0 * c - d) * t * t + (3.0 * b - a - 3.0 * c + d) * t * t * t);
}
const int SHAPES = 24, CLOSED = 9;
vec2 point(int i) { vec4 v = points[i >> 1]; return (i & 1) == 0 ? v.xy : v.zw; }
float in_(float d) { return smoothstep(0.8, -0.8, d); }

vec3 face(vec2 q) {
    // 131 units of the drawing are one radius of the disc, and the disc is on the nose
    bool wide = view.x > view.y;
    float unit = 0.152 * min(view.x / view.y, 1.0) * (wide ? 1.0 : 1.4), k0 = 131.0 / unit;
    vec2 p = vec2(abs(q.x) * k0, 468.0 - (wide ? 0.42 : 0.04) * 131.0 - q.y * k0);
    float side = q.x < 0.0 ? 0.0 : 1.0;
    vec2 g = q * k0;
    p += (vec2(vnoise(vec3(g * 0.030, 1.0 + side)), vnoise(vec3(g * 0.030, 4.0 + side))) - 0.5) * 5.0;    // no perfect mirror
    float x = p.x, y = p.y;

    // all the shapes and lines of the drawing (FACE_SHAPES in vis_phonk.c): a distance for a shape, the ink for a line
    float D[SHAPES], lines = 0.0;
    float jag = (vnoise(vec3(y * 0.10, side * 7.0, 5.0)) - 0.5) * 12.0;
    for (int i = 0; i < SHAPES; i++) {
        bool closed = i < CLOSED;
        vec2 o = i == SHAPES - 1 ? p + vec2(jag, 0.0) : p;
        vec2 far = max(max(box[i].xy - o, o - box[i].zw), 0.0);
        D[i] = closed ? 60.0 : 0.0;
        if (max(far.x, far.y) > (closed ? 60.0 : 16.0)) continue;
        int first = int(shape[i].x), n = int(shape[i].y);
        float d = 1e6, s = 1.0, m = 0.0;
        vec2 a = point(first);
        for (int k = 0; k < (closed ? n : n - 1) * 4; k++) {
            int j = k / 4;
            float t = float(k - j * 4 + 1) / 4.0;
            vec2 b = closed ? curve(point(first + (j + n - 1) % n), point(first + j), point(first + (j + 1) % n), point(first + (j + 2) % n), t)
                            : curve(point(first + max(j - 1, 0)), point(first + j), point(first + j + 1), point(first + min(j + 2, n - 1)), t);
            float e = line(o, a, b);
            d = min(d, e);
            if ((a.y > o.y) != (b.y > o.y) && o.x < (b.x - a.x) * (o.y - a.y) / (b.y - a.y) + a.x) s = -s;
            m = max(m, in_(e - shape[i].z * (0.25 + 0.75 * sin(3.14159 * (float(j) + t) / float(n - 1)))));
            a = b;
        }
        D[i] = closed ? s * d : m * shape[i].w;
        if (!closed && i < SHAPES - 2) lines = 1.0 - (1.0 - lines) * (1.0 - D[i]);
    }
    float stone = vnoise(vec3(g * 0.018, 1.0)) * 0.45 + vnoise(vec3(g * 0.055, 2.0)) * 0.32 + vnoise(vec3(g * 0.17, 3.0)) * 0.23;
    float grain = smoothstep(0.50, 0.66, stone);

    float head = D[0], socket = D[1], nose = D[3], lip = D[4], mouth = D[5], rim = D[7], top = D[8];
    // behind the head: the cloth of the hood, with a deep shadow next to the face and below the chin
    float fold = vnoise(vec3((x + 0.35 * y) * 0.030, y * 0.004, 11.0 + side));
    float l = 0.44 + 0.34 * smoothstep(0.30, 0.55, fold) + 0.06 * grain;
    l *= smoothstep(6.0, 34.0, head + 10.0 * fold);
    l *= 1.0 - smoothstep(250.0, 170.0, x) * smoothstep(700.0, 860.0, y);
    l *= 1.0 - 0.6 * smoothstep(400.0, 760.0, x);

    // the head
    float skin = 0.64 + 0.14 * grain - 0.05 * stone;
    skin *= 1.0 - 0.22 * smoothstep(-20.0, -2.0, head + 8.0 * stone) * smoothstep(860.0, 700.0, y);
    skin *= 1.0 - 0.35 * smoothstep(0.55, 0.75, vnoise(vec3((x - 0.5 * y) * 0.035, (y + 0.5 * x) * 0.010, 3.0 + side))) * smoothstep(330.0, 420.0, y) * smoothstep(560.0, 480.0, y);
    // the hollows of the eyes are black, with a thin light brow above them
    skin = mix(skin, 0.13 + 0.12 * smoothstep(0.55, 0.8, stone) * smoothstep(60.0, 230.0, x), in_(socket));
    skin *= 1.0 - in_(D[2]);
    skin *= 1.0 - lines;
    // the nose
    skin = mix(skin, 0.27, in_(nose));
    skin *= 1.0 - D[22];
    // the mouth and the chin
    skin += 0.10 * in_(abs(lip - 7.0) - 3.0) * smoothstep(640.0, 700.0, y);
    skin = mix(skin, 0.10, in_(lip));
    skin *= 1.0 - in_(mouth);
    skin = mix(skin, 0.30, 0.6 * in_(D[6]));

    // the teeth: one row of points that follows the smile
    float teeth = 0.0, shade = 0.0;
    const float B[11] = float[](0.0, 21.0, 42.0, 62.0, 81.0, 99.0, 115.0, 129.0, 141.0, 151.0, 158.0);
    for (int i = 0; i < 10; i++) {
        if (x < B[i] || x >= B[i + 1]) continue;
        float n = float(i), wide = B[i + 1] - B[i], f = abs((x - B[i]) / wide - 0.5) * 2.0, c = (B[i] + B[i + 1]) * 0.5;
        float up = 611.0 - 0.00190 * c * c + 4.0 * f * f, low = 688.0 - 0.00170 * c * c - 15.0 * pow(f, 1.6) - 6.0 * hash(vec2(n, side));
        teeth = in_(max(up - y, y - low)) * smoothstep(0.2, 1.6, (1.0 - f) * wide * 0.5);
        shade = (0.86 + 0.14 * smoothstep(low, up, y)) * (0.92 + 0.08 * stone) * (i > 7 ? 0.55 : 1.0);
    }
    teeth *= in_(mouth + 1.0);
    skin *= 1.0 - D[23];

    skin *= smoothstep(2.0, 16.0, rim);
    l = mix(l, max(skin, 0.0), in_(head));
    // the hood: a point that falls between the eyes, and black below its edge
    l = mix(l, mix(0.08, 0.46 + 0.07 * smoothstep(0.35, 0.65, fold) + 0.06 * grain, in_(top)), in_(rim));
    l *= 1.0 - 0.62 * smoothstep(330.0, 640.0, x);                              // the sides of a wide window stay dark
    l += 0.16 * in_(abs(top + 3.0) - 1.6) * step(y, 420.0);
    if (y < 180.0) l *= 1.0 - lines;
    l = max(l * (1.0 - teeth), teeth * shade);

    // the eyes: a small ring of light in the black
    float e = length(p - vec2(132, 315));
    float glow = in_(e - 11.0) * (1.0 - 0.45 * in_(abs(e - 5.0) - 1.6)) + 0.35 * exp(-e * e / 300.0);
    return vec3(clamp(l + glow, 0.0, 1.0), teeth, clamp(glow, 0.0, 1.0));
}

float fbm(vec2 p, float z) {
    float a = 0.5, v = 0.0;
    for (int i = 0; i < 5; i++) { v += a * vnoise(vec3(p, z + float(i) * 3.1)); p = p * 2.03 + 11.7; a *= 0.5; }
    return v;
}
float ellipse(vec2 p, vec2 r) { float a = length(p / r), b = length(p / (r * r)); return a * (a - 1.0) / max(b, 1e-4); }

// A king in burned clothes in front of a bright haze: a round shell of a head with a small face low in it, a thin neck,
// ragged shoulders, the arms away from the body and a long coat. q is in units of the disc, with the disc at 0.
const int BODY = 58;
const vec2 BODY_AT[BODY] = vec2[](
    vec2(-0.07, 2.30), vec2(-0.11, 2.02), vec2(-0.32, 1.95), vec2(-0.55, 1.72), vec2(-0.72, 1.86), vec2(-0.95, 1.81),
    vec2(-1.10, 1.66), vec2(-1.14, 1.40), vec2(-1.10, 1.20), vec2(-1.22, 1.00), vec2(-1.25, 0.80), vec2(-1.17, 0.62),
    vec2(-1.45, 0.45), vec2(-1.75, 0.24), vec2(-1.95, 0.32), vec2(-2.05, 0.12), vec2(-2.24, 0.04), vec2(-2.30, -0.18),
    vec2(-2.08, -0.22), vec2(-2.05, -0.46), vec2(-1.78, -0.44), vec2(-1.60, -0.18), vec2(-1.32, -0.04), vec2(-1.02, 0.12),
    vec2(-0.90, -0.40), vec2(-0.80, -1.00), vec2(-0.74, -1.40), vec2(-0.56, -2.80), vec2(-0.50, -5.00),
    vec2(1.02, -5.00), vec2(1.06, -2.80), vec2(1.14, -1.30), vec2(1.10, -0.90), vec2(1.04, -0.30), vec2(0.95, 0.40),
    vec2(0.94, 0.90), vec2(1.00, 1.12), vec2(1.20, 0.72), vec2(1.28, 0.40), vec2(1.36, 0.20), vec2(1.52, 0.28),
    vec2(1.72, 0.08), vec2(1.80, -0.20), vec2(1.95, -0.34), vec2(2.05, -0.16), vec2(2.22, -0.32), vec2(2.36, -0.10),
    vec2(2.20, 0.10), vec2(2.00, 0.35), vec2(1.85, 0.52), vec2(1.74, 0.76), vec2(1.50, 0.92), vec2(1.41, 1.12),
    vec2(1.30, 1.50), vec2(1.29, 1.72), vec2(1.12, 1.90), vec2(0.70, 1.99), vec2(0.23, 1.97));

vec2 rot2(vec2 p, float a) { return vec2(p.x * cos(a) + p.y * sin(a), p.y * cos(a) - p.x * sin(a)); }

float body_at(vec2 p) {
    float d = dot(p - BODY_AT[0], p - BODY_AT[0]), side = 1.0;
    for (int i = 0, j = BODY - 1; i < BODY; j = i, i++) {
        vec2 a = BODY_AT[i], e = BODY_AT[j] - a, w = p - a;
        vec2 b = w - e * clamp(dot(w, e) / dot(e, e), 0.0, 1.0);
        d = min(d, dot(b, b));
        bvec3 c = bvec3(p.y >= a.y, p.y < BODY_AT[j].y, e.x * w.y > e.y * w.x);
        if (all(c) || all(not(c))) side = -side;
    }
    return side * sqrt(d);
}

vec3 warrior(vec2 q) {
    float big = fbm(q * 2.3, 1.0) - 0.5, small = fbm(q * 8.0, 4.0) - 0.5;
    float hands = smoothstep(1.35, 2.0, abs(q.x)), low = smoothstep(-0.8, -2.6, q.y);
    float calm = 1.0 - 0.85 * smoothstep(0.42, 0.12, abs(q.x - 0.06)) * step(1.5, q.y);          // the neck is smooth
    float hairs = vnoise(vec3(atan(q.x, q.y - 0.6) * 34.0, length(q - vec2(0.0, 0.6)) * 3.0, 6.0));   // torn threads that stand off
    float torn = (small * mix(0.13, 0.24, hands) + (0.30 - hairs) * 0.16 * (1.0 - low)) * calm * (1.0 - 0.45 * low);
    float body = body_at(q + vec2(small, big) * 0.07 * (1.0 + hands) * calm) + torn;
    // the head: a round shell with thin strands on it, which stand up
    vec2 h = q - vec2(0.05, 3.07);
    float strand = vnoise(vec3((h.x - h.y * h.x * 0.35) * 38.0, h.y * 2.0, 2.0));
    float head = ellipse(h, vec2(0.47, 0.44)) - 0.12 * strand * strand * smoothstep(-0.05, 0.42, h.y) - 0.05 * strand * smoothstep(0.25, 0.45, abs(h.x));
    float jaw = max(abs(q.x - 0.05) - mix(0.085, 0.36, smoothstep(2.36, 2.80, q.y)), max(q.y - 3.0, 1.9 - q.y));
    head = min(head, jaw);
    float d = min(body, head);
    float in_body = smoothstep(0.085, -0.085, body), in_head = smoothstep(0.07, -0.08, head) * (1.0 - in_body);

    // the haze: clouds that are brighter near the figure, with streaks away from it
    float ang = atan(q.x, q.y - 1.0), r = length(q - vec2(0.0, 1.0));
    float air = 0.55 * fbm(q * 0.75 + 3.0, 7.0) + 0.30 * fbm(q * 2.1 + 5.0, 9.0) + 0.15 * vnoise(vec3(ang * 14.0, r * 1.1, 3.0));
    float light = 0.22 + 0.80 * smoothstep(0.18, 0.85, air);
    // the light behind it: strong on the shoulders beside the neck, then along the arms
    vec2 n = vec2(abs(q.x - 0.05), q.y);
    float neck = exp(-pow(max(n.y - 2.05 + 0.35 * n.x, 0.0) / 0.30, 2.0)) * smoothstep(1.55, 0.5, n.x) * smoothstep(1.4, 1.8, n.y);
    float arms = exp(-pow((n.x - 1.62 + 0.35 * (n.y - 0.7)) / 0.42, 2.0)) * exp(-pow((n.y - 0.75) / 0.62, 2.0)) * step(0.0, n.x - 1.05);
    float rim = exp(-max(d, 0.0) * 4.5);
    light += rim * (0.95 * neck + 0.62 * arms + 0.10) * (0.72 + 0.7 * air);
    light += 0.30 * exp(-abs(head) * 22.0) * smoothstep(0.25, 0.42, abs(h.x)) * smoothstep(3.45, 3.0, q.y);

    // the figure: the body is black, the head is in the haze, and the coat goes into it below
    float dark = mix(0.045 + 0.10 * smoothstep(1.55, 2.05, q.y), light * 0.60, low * 0.85);
    dark += 0.05 * max(small + 0.1, 0.0);
    light = mix(light, dark, in_body);
    light = mix(light, 0.27 + 0.30 * smoothstep(2.75, 2.45, q.y), in_head * 0.92);

    // embers and torn bits, which fly away from the edge
    vec2 away = normalize(q - vec2(0.0, 0.9));
    float white = 0.0;
    for (int i = 0; i < 2; i++) {
        vec2 u = q * (5.5 + 4.0 * float(i)) + float(i) * 9.0, id = floor(u);
        vec3 k = hash3(id);
        vec2 e = fract(u) - 0.25 - 0.5 * k.xy;
        float along = dot(e, away), over = dot(e, vec2(-away.y, away.x));
        float bit = smoothstep(1.0, 0.3, length(vec2(along / (0.10 + 0.13 * k.y), over / 0.05)));
        float near = exp(-pow(max(body, 0.0) / 0.42, 2.0)) * smoothstep(-0.30, 0.0, body);
        if (k.z > 0.62) white += bit * near * (0.35 + 0.4 * k.x) * smoothstep(-1.2, 0.2, q.y);
        else if (k.z < 0.16) light *= 1.0 - 0.7 * bit * near;
    }

    // the eyes: two slanted lights, and their glow on the face
    vec2 y = vec2(abs(q.x - 0.05), q.y - 2.60);
    vec2 e = rot2(y - vec2(0.165, 0.0), 0.36);
    float eye = 1.1 * exp(-dot(e / vec2(0.075, 0.026), e / vec2(0.075, 0.026)));
    vec2 g = vec2(y.x / 0.36, (y.y - 0.08 - 0.25 * y.x) / 0.13);
    eye += 0.62 * exp(-dot(g, g)) * (0.75 + 0.5 * strand);
    return vec3(light, white, eye);
}

// One large eye with an iris, lashes and strands of hair in front of it.
vec3 one_eye(vec2 q) {
    vec2 c = (q - vec2(0.0, 0.265)) / 1.45;
    float up = 0.115 - 0.95 * c.x * c.x - 0.7 * pow(abs(c.x), 3.0), lo = -0.085 + 0.80 * c.x * c.x;
    float open = max(c.y - up, lo - c.y);
    float in_ = smoothstep(0.004, -0.004, open);
    float r = length(c), a = atan(c.y, c.x);
    float skin = 0.30 + 0.62 * fbm(q * 3.4, 2.0) - 0.16 * smoothstep(0.0, 0.5, abs(q.x));
    skin *= 1.0 - 0.75 * exp(-pow((c.y - up - 0.055) / 0.012, 2.0)) * smoothstep(0.42, 0.20, abs(c.x));      // the fold of the lid
    float lash = abs(fract((c.x + (c.y - up) * c.x * 2.2) * 26.0) - 0.5);
    skin *= 1.0 - smoothstep(0.30, 0.12, lash) * smoothstep(0.085, 0.0, c.y - up) * step(0.0, c.y - up) * smoothstep(0.40, 0.3, abs(c.x));
    float rays = vnoise(vec3(a * 14.0, r * 9.0, 1.0)) * 0.6 + vnoise(vec3(a * 40.0, r * 20.0, 4.0)) * 0.4;
    float iris = smoothstep(0.108, 0.100, r) * smoothstep(0.034, 0.042, r);
    float ball = 0.42 * smoothstep(0.34, 0.05, abs(c.x)) * smoothstep(0.02, -0.05, c.y - up);
    float light = mix(skin, ball * (1.0 - smoothstep(0.116, 0.106, r)), in_);
    float second = in_ * iris * (0.35 + 1.1 * rays) * (0.55 + 0.45 * smoothstep(0.06, -0.08, c.y));
    float white = in_ * (smoothstep(0.018, 0.010, length(c - vec2(-0.035, 0.040))) + 0.6 * smoothstep(0.009, 0.004, length(c - vec2(0.038, -0.030))));
    light *= 1.0 - 0.9 * exp(-pow(open / 0.008, 2.0));
    for (int i = 0; i < 13; i++) {                                                               // the hair
        float f = float(i), h = hash(vec2(f, 3.0)), x = -0.62 + f * 0.105 + 0.05 * h;
        float y = 0.60 - q.y, bend = x + (h - 0.5) * 0.55 * y + 0.10 * sin(y * 4.0 + f);
        float w = 0.016 * (1.0 - y / (0.42 + 0.35 * h));
        float s2 = smoothstep(w, w * 0.4, abs(q.x - bend)) * step(0.0, w);
        light = mix(light, 0.14 + 0.80 * smoothstep(0.5, 1.0, abs(q.x - bend + w * 0.4) / max(w, 1e-4)), s2);
        second *= 1.0 - s2; white *= 1.0 - s2;
    }
    return vec3(light * (0.6 + 0.4 * smoothstep(-0.7, 0.2, q.y)), white, second);
}

// A column of light with the grain of paper.
vec3 haze(vec2 q) {
    float n = fbm(q * vec2(2.4, 1.3), 3.0), grain = hash(floor(q * 900.0));
    float l = 0.78 * exp(-pow(q.x / 0.30, 2.0)) * exp(-pow((q.y - 0.12) / 0.42, 2.0)) + 0.10;
    l += 0.35 * exp(-pow(length((q - vec2(0.0, 0.02)) * vec2(0.8, 1.2)) / 0.34, 2.0));
    return vec3(l * (0.55 + 0.75 * n) * (0.86 + 0.28 * grain), 0.0, 0.0);
}

// Clouds of two colours, and stars.
vec3 nebula(vec2 q) {
    vec2 w = vec2(fbm(q * 2.1, 1.0), fbm(q * 2.1 + 5.0, 2.0)) - 0.5;
    float n = fbm(q * 2.6 + w * 2.6, 4.0), m = fbm(q * 5.0 + w * 3.4, 8.0);
    float body = smoothstep(0.30, 0.72, n) * (0.35 + 1.1 * m) + 0.10;
    float side = smoothstep(-0.20, 0.20, q.y + 0.5 * q.x + 0.9 * w.x);
    float stars = 0.0;
    for (int i = 0; i < 2; i++) {
        float g = 34.0 + 40.0 * float(i);
        vec2 u = q * g; vec3 h = hash3(floor(u) + float(i) * 9.0);
        stars += smoothstep(0.13 * h.z + 0.03, 0.0, length(fract(u) - 0.2 - 0.6 * h.xy)) * step(0.80, h.z) * h.z;
    }
    return vec3(body * side, clamp(stars, 0.0, 1.0), body * (1.0 - side));
}

// Two eyes and a hint of a face in the dark.
vec3 stare(vec2 q) {
    vec2 p = vec2(abs(q.x) - 0.135, q.y - 0.265);
    float slope = 0.26 * p.x;
    float up = 0.036 - 2.3 * p.x * p.x + slope, lo = -0.026 + 1.9 * p.x * p.x + slope;
    float open = max(p.y - up, lo - p.y), in_ = smoothstep(0.004, -0.004, open);
    float r = length(p - vec2(0.0, 0.004));
    float glow = 0.75 * exp(-max(open, 0.0) * 26.0) + 0.20 * exp(-max(open, 0.0) * 7.0);
    float iris = in_ * (0.55 + 0.9 * smoothstep(0.034, 0.012, r)), white = in_ * smoothstep(0.022, 0.006, r);
    float n = fbm(q * 4.0, 6.0);
    float face = ellipse(q - vec2(0.0, 0.16), vec2(0.34, 0.44));
    float l = 0.10 * n + 0.30 * exp(-abs(face) * 14.0) * (0.4 + n) * smoothstep(-0.3, 0.4, q.y);
    l += 0.45 * exp(-pow((p.y - up - 0.050 + 0.10 * abs(p.x)) / 0.010, 2.0)) * smoothstep(0.14, 0.04, abs(p.x));          // the brows
    l += 0.22 * exp(-pow((q.x - 0.012) / 0.010, 2.0)) * smoothstep(0.24, 0.16, q.y) * smoothstep(0.06, 0.12, q.y);
    return vec3(l, white, max(iris, glow));
}

void main() {
    vec2 q = vec2(v_uv.x - 0.5, 0.5 - v_uv.y) * vec2(view.x / view.y, 1.0);   // y up, -0.5 to 0.5
    int kind = int(view.z + 0.5);
    if (kind != 2) q /= clamp(view.x / view.y * 0.95, 0.45, 1.0);   // smaller skulls in a tall window
    vec3 col = vec3(0.0);
    if (kind == 4) {   // in units of the disc (unit in vis_phonk.c). It covers 1.14 of the window, so a shake shows no edge
        bool wide = view.x > view.y;
        q = vec2(v_uv.x - 0.5, 0.5 - v_uv.y) * view.xy / (0.152 * min(view.x, view.y) * (wide ? 1.0 : 1.40)) * 1.14;
        q = (q + vec2(0.0, wide ? 0.105 : 0.01)) / (wide ? 0.92 : 0.87);
    } else if (kind == 5 || kind == 8 || kind == 10) q /= mix(1.45, 1.12, smoothstep(0.7, 1.3, view.x / view.y));   // above the ears
    if (kind >= 4 && kind <= 8) {
        vec3 k = kind == 4 ? warrior(q) : kind == 5 ? one_eye(q) : kind == 6 ? haze(q) : kind == 7 ? nebula(q) : stare(q);
        o_color = vec4(clamp(k, 0.0, 1.0), 1.0);
        return;
    }
    if (kind == 10) {
        // one large skull behind the disc
        vec4 s = shade(q, vec2(0.0, 0.20), 0.46, turn(vec3(-0.10, 0.10, 0.03)), 2.0);
        o_color = vec4(clamp(s.x * 0.95, 0.0, 1.0), 0.0, 0.0, 1.0);
        return;
    }
    if (kind == 2) {
        o_color = vec4(clamp(face(q), 0.0, 1.0), 1.0);
        return;
    } else {
        for (int layer = 0; layer < 3; layer++) {
            float g = (layer == 0 ? 0.20 : layer == 1 ? 0.235 : 0.27) * (kind == 9 ? 1.9 : 1.0);
            float dim = layer == 0 ? 0.30 : layer == 1 ? 0.62 : 1.0;
            vec2 u = q / g + float(layer) * vec2(0.37, 0.61) + view.w;
            vec2 id0 = floor(u);
            for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                vec2 id = id0 + vec2(float(i), float(j));
                vec3 h = hash3(id + float(layer) * 19.0);
                if (h.z < (layer == 2 ? 0.52 : 0.12)) continue;
                vec2 c = (id + 0.5 + (h.xy - 0.5) * 0.7 - float(layer) * vec2(0.37, 0.61) - view.w) * g;
                vec3 a = vec3((h.y - 0.5) * 0.7, (h.x - 0.5) * 1.7, (hash(id + 5.0) - 0.5) * 0.9);
                vec4 s = shade(q, c, g * (0.50 + 0.12 * h.x), turn(a), h.z * 20.0);
                if (s.w > 0.0) col = vec3(s.x * dim, 0.0, 0.0);
            }
        }
    }
    o_color = vec4(clamp(col, 0.0, 1.0), 1.0);
}
