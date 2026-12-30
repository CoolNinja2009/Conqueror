#version 450
// vis_skull.glsl: the skulls behind the Phonk style of the visualiser (src/play/vis_phonk.c). It runs one time for
// each window size, into an RGBA8 canvas, so it can be slow. Each skull is a signed distance field that a ray walks
// through; no picture file is used.
//   Pile: two layers of skulls on a grid with random places, turns and sizes.
//   Face: one large drawn face with a wide grin (no ray). The window centre is in its mouth.
// Output: r = the light, g = a mask of the teeth, b = the depth (1 near), or for the face the light of the eyes, a = 1.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 3, binding = 0) uniform Params {
    vec4 view;    // the canvas (pixels), the mode (0 pile, 1 face), the seed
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

// The face: a drawing in flat tones with ink lines, of a stone statue that grins too much. Our own drawing.
float line(vec2 p, vec2 a, vec2 b) { vec2 d = b - a, q = p - a; return length(q - d * clamp(dot(q, d) / dot(d, d), 0.0, 1.0)); }
float ink(float d, float w) { return 1.0 - smoothstep(w * 0.55, w, abs(d)); }
float below(float d) { return smoothstep(0.004, -0.004, d); }

vec3 face(vec2 q) {
    float side = q.x < 0.0 ? 0.0 : 1.0, x = abs(q.x), y = q.y;
    vec2 p = vec2(x, y);
    float stone = vnoise(vec3(q * 9.0, 1.0)) * 0.55 + vnoise(vec3(q * 27.0, 2.0)) * 0.28 + vnoise(vec3(q * 80.0, 3.0)) * 0.17;

    // the head: wide at the cheeks, a narrow long chin
    float w = y > -0.08 ? 0.50 - 0.35 * pow(max(y - 0.05, 0.0), 2.0) : 0.50 - 1.45 * pow(-0.08 - y, 1.75);
    float head = x - w;
    float l = 0.10 + 0.10 * smoothstep(0.30, 0.75, stone);                       // the dark stone around it
    l *= 1.0 - 0.7 * ink(x - 0.60 - 0.01 * sin(y * 9.0), 0.006);
    float skin = 0.66 + 0.26 * smoothstep(0.42, 0.62, stone) - 0.42 * smoothstep(-0.15, 0.0, head + 0.05 * stone);
    skin -= 0.18 * smoothstep(0.30, 0.55, y);

    // the brows go up at the outer ends of the lids, so the smile does not reach the eyes
    float bend = 0.330 - 0.55 * pow(x - 0.235, 2.0) * 4.0 - 0.10 * (x - 0.235);
    float lid = max(y - bend, abs(x - 0.255) - 0.205);
    float eyelow = 0.175 + 0.9 * pow(x - 0.265, 2.0);
    float socket = max(lid, eyelow - y);
    skin = mix(skin, 0.24 - 0.10 * step(0.5, fract(q.x * 150.0 + stone * 0.8)) * smoothstep(0.24, 0.31, y), below(socket));
    float eye = max(max(y - (0.262 - 2.3 * pow(x - 0.275, 2.0)), 0.182 + 1.0 * pow(x - 0.265, 2.0) - y), abs(x - 0.27) - 0.18);
    skin *= 1.0 - below(eye);
    skin *= 1.0 - 0.9 * ink(socket, 0.007);
    // folds below the eyes, between the brows and from the nose to the ends of the mouth
    for (int i = 0; i < 3; i++) {
        float k = float(i);
        float f = y - (0.150 - 0.026 * k + 1.1 * pow(x - 0.26, 2.0));
        skin *= 1.0 - (0.75 - 0.18 * k) * ink(f, 0.0065 * smoothstep(0.17 - 0.03 * k, 0.03, abs(x - 0.27 - 0.03 * k)) + 0.0002);
        skin *= 1.0 - 0.7 * ink(line(p, vec2(0.020 + 0.006 * k, 0.215 + 0.040 * k), vec2(0.062, 0.245 + 0.045 * k)), 0.006);
    }
    skin *= 1.0 - 0.8 * ink(y - (0.020 - 0.62 * pow(max(x - 0.06, 0.0), 1.35)), 0.007 * step(0.07, x) * smoothstep(0.42, 0.30, x) + 0.0002);

    // the nose: a flat dark triangle with two holes
    float nose = max(x - 0.075 - 0.30 * (y - 0.045) * step(y, 0.045), y - 0.075 + 0.35 * x);
    nose = max(nose, -0.035 - y + 0.55 * x);
    skin = mix(skin, 0.26, below(nose));
    skin *= 1.0 - below(line(p, vec2(0.030, 0.030), vec2(0.045, 0.002)) - 0.012);
    skin *= 1.0 - 0.8 * ink(nose, 0.006);

    // the mouth: its ends are high on the cheeks
    float top = -0.080 + 0.52 * x * x - 0.10 * smoothstep(0.34, 0.46, x) * (x - 0.34);
    float low = -0.385 + 1.55 * x * x + 1.6 * pow(x, 4.0);
    float mouth = max(y - top, low - y);
    float lip = max(y - top - 0.040 * smoothstep(0.46, 0.15, x), low - 0.032 * smoothstep(0.40, 0.10, x) - y);
    skin = mix(skin, 0.92, 0.6 * below(lip) * (1.0 - below(mouth - 0.008)));
    skin *= 1.0 - 0.85 * ink(lip, 0.006);
    skin *= 1.0 - below(mouth);
    // the chin
    skin *= 1.0 - 0.75 * below(length((p - vec2(0.0, -0.462)) * vec2(0.30, 1.0)) - 0.014 - 0.02 * x);

    // the teeth: long, pointed, closed; smaller and darker to the sides, with black between them and the lips
    float teeth = 0.0, shade = 0.0;
    float u = asin(clamp(x / 0.415, 0.0, 1.0)) / 1.5708 * 8.0;                   // 8 on each side, round the jaw
    if (x < 0.405) {
        float n = floor(u), f = abs(fract(u) - 0.5) * 2.0;                       // f: 0 in the middle of a tooth, 1 at its side
        float tip = 1.0 - 0.26 * f - 0.16 * pow(f, 5.0);
        float meet = -0.226 + 0.86 * x * x + 0.008 * (1.0 - f);
        float tall = 0.090 * (1.0 - 0.050 * n) * (0.94 + 0.10 * hash(vec2(n, side)));
        float up = max(y - meet - tall * tip, meet - y);
        float dn = max(meet - tall * 0.92 * tip - y, y - meet);
        float gap = smoothstep(1.0, 0.94, f);
        teeth = max(below(up), below(dn)) * gap * (1.0 - 0.9 * ink(y - meet, 0.0035));
        teeth *= below(mouth + 0.006);
        shade = (1.0 - 0.80 * smoothstep(3.6, 7.0, u)) * (0.80 + 0.20 * (1.0 - f)) * (0.86 + 0.14 * stone);
    }

    // cracks: from the eyes down to the jaw, and from the top of the head
    float jag = (vnoise(vec3(y * 22.0, side * 7.0, 5.0)) - 0.5) * 0.035;
    float run = x - (0.335 + 0.40 * (0.17 - y) * smoothstep(-0.30, 0.17, y)) - jag;
    float crack = ink(run, 0.0075 * smoothstep(-0.30, -0.05, y)) * step(y, 0.18);
    float top2 = q.x + 0.02 + (vnoise(vec3(y * 17.0, 9.0, 5.0)) - 0.5) * 0.07;
    crack = max(crack, ink(top2, 0.006) * step(0.33, y));
    skin *= 1.0 - crack * (1.0 - below(mouth));
    skin += 0.25 * ink(run - 0.008, 0.004) * step(y, 0.16) * step(-0.25, y) * (1.0 - below(mouth));

    l = mix(l, max(skin, 0.0), below(head));
    l *= 1.0 - 0.9 * ink(head, 0.008);
    l = max(l * (1.0 - teeth), teeth * shade * 0.95);

    // the eyes: small lights in the black
    float e = length(p - vec2(0.262, 0.217));
    float glow = below(e - 0.017) * (1.0 - 0.6 * below(abs(e - 0.007) - 0.002)) + 0.55 * exp(-e * e / 0.0011);
    return vec3(clamp(l + glow, 0.0, 1.0), teeth, clamp(glow, 0.0, 1.0));
}

void main() {
    vec2 q = vec2(v_uv.x - 0.5, 0.5 - v_uv.y) * vec2(view.x / view.y, 1.0);   // y up, -0.5 to 0.5
    q /= clamp(view.x / view.y * 0.95, 0.45, 1.0);           // smaller skulls in a tall window
    vec3 col = vec3(0.0);
    if (view.z > 0.5) {
        o_color = vec4(clamp(face(q), 0.0, 1.0), 1.0);
        return;
    } else {
        for (int layer = 0; layer < 3; layer++) {
            float g = layer == 0 ? 0.20 : layer == 1 ? 0.235 : 0.27;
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
                if (s.w > 0.0) col = vec3(s.x * dim, s.y, s.z);
            }
        }
    }
    o_color = vec4(clamp(col, 0.0, 1.0), 1.0);
}
