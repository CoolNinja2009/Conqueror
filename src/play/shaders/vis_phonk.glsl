#version 450
// vis_phonk.glsl: the picture of the Phonk style (src/play/vis_phonk.c), one pass into an RGBA16F canvas. From back to
// front: the background (skulls or the cover), the sparks, the glow and the echoes of the outline, the black shape,
// the liquid and the letters in it, the timer, the bright outline, and the smoke. The unit of all lengths is the base
// radius of the shape, and the camera (zoom, turn, shift) moves all of it.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_field;
layout(set = 2, binding = 1) uniform sampler2D u_back;
layout(set = 2, binding = 2) uniform sampler2D u_cover;
layout(set = 2, binding = 3) uniform sampler2D u_emblem;
layout(set = 2, binding = 4) uniform sampler2D u_glyphs;
layout(set = 3, binding = 0) uniform Params {
    vec4 view;     // the canvas (pixels), the base radius (pixels), time (s)
    vec4 cam;      // zoom, turn, shift (units)
    vec4 env;      // the punch of the kick, the light of the room, the travel of the sparks, the size of one pixel (units)
    vec4 glow;     // the colour of the glow (rgb), its strength
    vec4 core;     // the colour of the bright parts (rgb), the half width of the outline (units)
    vec4 back;     // the colour of the background (rgb), its kind (the numbers of Back in vis_phonk.c)
    vec4 mix1;     // the smoke, the liquid, the echoes, the width of an echo
    vec4 mix2;     // the sparks, the text ring, the picture in the disc (Disc in vis_phonk.c), the ring inside
    vec4 centre;   // 0 none, 1 letters, 2 cover; the tilt of the letters around y and around x; its size
    vec4 crop;     // the middle square of the cover (u, v, width, height)
    vec4 field;    // the area of the field canvas (units), the size of the background, the turn of the text ring
    vec4 timer;    // the number of characters, the size, y, the number of characters of the text ring
    vec4 extra;    // the dust, the throwing stars, 1 for dark letters (dim in vis_phonk.c)
    vec4 back2;    // the second colour of the background
    vec4 face;     // the part of the width and of the height of the picture that shows (when back2.w is 1), its zoom and how far it goes up, or its size in units of the disc and the height of the disc in it (when back2.w is 2)
    vec4 caption;  // the number of characters of the title, the size, y
    vec4 digits[2];
    vec4 title[6];
    vec4 ring[16]; // the characters of the text ring, four in each vec4
};

const float PI = 3.14159265;

float hash(vec2 p) { vec3 q = fract(vec3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), f.x), mix(hash(i + vec2(0.0, 1.0)), hash(i + 1.0), f.x), f.y);
}
mat2 rot(float a) { float s = sin(a), c = cos(a); return mat2(c, s, -s, c); }

// The distance to a character (index in the glyph canvas: 8 columns, 5 rows), g from 0 to 1 in its cell. In units of
// the cell height; negative inside.
// A star with four blades in the form of an S, as distance; s is its radius. A dark groove divides each blade, and one half
// is shorter. The centre is a small square.
float blades(vec2 p, float s) {
    p /= s;
    float r = length(p), a = atan(p.y, p.x) + 1.25 * r - 0.95 * r * r * r;
    a = (fract(a / (2.0 * PI) * 4.0) - 0.5) / 4.0 * 2.0 * PI;
    vec2 q = r * vec2(cos(a), sin(a));                       // along the blade, and across it
    float w = 0.175 * pow(max(1.0 - q.x, 0.0), 0.55);
    float far = max(abs(q.y - 0.035) - w, q.x - 1.0);
    far = max(far, min(q.y - 0.0, 1.0) > 0.0 ? -1.0 : q.x - 0.74);
    far = max(far, 0.042 - abs(q.y + 0.040 * sin(q.x * 4.0)));
    far = max(far, 0.20 - r);
    return min(far, max(abs(p.x + p.y), abs(p.x - p.y)) * 0.7071 - 0.135) * s * 0.7;
}

// A leaf: the space between two circles, from -l to l on the x axis, w wide.
float leaf(vec2 p, float l, float w) {
    float k = (l * l - w * w) / (2.0 * w);
    return length(vec2(p.x, abs(p.y) + k)) - (k + w);
}

// A laurel wreath that is open above, with a small crown in it and a bow below, as distance. Its radius is 0.15.
float wreath(vec2 p) {
    p.x = abs(p.x);
    float a = atan(p.x, -p.y), step_ = 0.40, e = 1.0;        // 0 below, to both sides
    for (int i = 0; i < 2; i++) {
        float n = clamp(floor(a / step_ + (i == 0 ? 0.0 : 0.5)), 0.0, 6.0), at = (n + (i == 0 ? 0.5 : 0.0)) * step_;
        float away = i == 0 ? 0.152 : 0.118;
        vec2 c = away * vec2(sin(at), -cos(at));
        float turn = at + (i == 0 ? -0.45 : 0.45);
        vec2 q = p - c;
        q = vec2(q.x * cos(turn) + q.y * sin(turn), q.y * cos(turn) - q.x * sin(turn));
        e = min(e, leaf(q, 0.036, 0.0125));
    }
    vec2 q = p - vec2(0.0, -0.045);                          // the crown: three leaves
    e = min(e, leaf(q.yx, 0.050, 0.014));
    q = p - vec2(0.040, -0.058);
    e = min(e, leaf(vec2(q.x * 0.55 + q.y * 0.83, q.y * 0.55 - q.x * 0.83), 0.044, 0.012));
    q = p - vec2(0.024, -0.215);                             // the bow
    return min(e, leaf(vec2(q.x * 0.35 - q.y * 0.94, q.y * 0.35 + q.x * 0.94), 0.042, 0.012));
}

float glyph(float idx, vec2 g) {
    if (idx < 0.0 || g.x < 0.0 || g.x > 1.0 || g.y < 0.0 || g.y > 1.0) return 1.0;
    vec2 cell = vec2(mod(idx, 8.0), floor(idx / 8.0));
    return (0.5 - textureLod(u_glyphs, (cell + clamp(g, 0.02, 0.98)) / vec2(8.0, 5.0), 0.0).r) * 0.5;
}

// Silk: a band between two levels of a noise that a slower noise bends. x: the body, y: the bright edges.
vec2 silk(vec2 p, float t, float lo, float hi, float soft) {
    vec2 w = vec2(noise(p * 0.55 + vec2(0.0, t * 0.23)), noise(p * 0.55 + vec2(7.3, -t * 0.19)));
    vec2 q = p * 0.42 + (w - 0.5) * 2.3;
    q += 0.35 * vec2(noise(q * 1.7 + t * 0.31), noise(q * 1.7 + 11.0 - t * 0.27));
    float n = noise(q + vec2(t * 0.11, 3.0));
    float body = smoothstep(lo - soft, lo + soft, n) * (1.0 - smoothstep(hi - soft, hi + soft, n));
    float edge = exp(-pow((n - lo) / soft, 2.0)) + exp(-pow((n - hi) / soft, 2.0));
    return vec2(body, edge);
}

void main() {
    float t = view.w, punch = env.x, px = env.w;
    vec2 s = (v_uv - 0.5) * view.xy / view.z;
    s.y = -s.y;                                              // y up
    vec2 p = rot(cam.y) * (s - cam.zw) / cam.x;              // the picture without the camera
    float r = length(p), ang = atan(p.x, p.y);
    vec3 col = vec3(0.0);

    // 1. the background: it moves less than the shape
    vec2 bp = mix(s, p, 0.75) / field.z;                     // -0.5 to 0.5 in y
    vec2 asp = vec2(view.y / view.x, 1.0);
    vec2 buv = vec2(bp.x * asp.x + 0.5, 0.5 - bp.y);
    float room = env.y;
    if (back2.w > 1.5) {
        // The picture of the user behind the disc, in units of the disc: only its light stays. A red light has its own colour.
        bool wide = view.x > view.y;
        vec2 q = (bp * field.z + vec2(0.0, wide ? 0.105 : 0.01)) / (wide ? 0.80 : 0.87);
        vec3 k = texture(u_back, 1.0 - abs(1.0 - mod(vec2(0.5 + q.x / face.x, face.z - q.y / face.y), 2.0))).rgb;
        bool figure = abs(back.w - 4.0) < 0.5;
        float l = figure ? k.g * smoothstep(0.02, 0.24, k.g) : k.g, eye = max(k.r - k.g, 0.0);
        col = (back.rgb * l + back2.rgb * eye * 0.75) * (figure ? room : 0.34 + 0.72 * room);   // the skulls stay visible in a quiet part
    } else if (back.w > 3.5) {
        if (back.w < 4.5) buv = (buv - 0.5) / 1.14 + 0.5;    // the picture of the king is larger than the window
        vec3 k = texture(u_back, buv).rgb;
        col = back.rgb * (k.r * k.r * 1.25 + k.r * 0.25) * room;
        if (back.w < 8.5) col += (core.rgb * k.g * 1.2 + back2.rgb * (k.b * k.b * 1.25 + k.b * 0.25)) * (0.25 + 0.85 * room);
    } else if (back.w < 0.5) {
        vec3 k = texture(u_back, buv).rgb;
        col = back.rgb * (k.r * k.r * 1.2 + k.r * 0.22) * room;
    } else if (back.w < 1.5) {
        vec2 cuv = vec2(bp.x, -bp.y) / max(1.0, view.x / view.y) + 0.5;
        vec3 k = texture(u_cover, crop.xy + clamp(cuv, 0.0, 1.0) * crop.zw).rgb;
        float l = dot(k, vec3(0.3, 0.6, 0.1));
        k = max(mix(vec3(l), k, 1.45), 0.0);                 // stronger colours
        col = k * k * (0.35 + 1.1 * l) * room * 1.5;
    } else if (back.w < 2.5 && back2.w > 0.5) {
        // The picture of the user: only its light stays, and the look gives the colour. Pale parts (teeth) and red lights
        // (eyes) get their own colour. The picture stays in the window when the disc is below the middle.
        vec2 q = vec2(bp.x * asp.x, -bp.y - (view.x > view.y ? 0.42 : 0.04) * 0.75 / field.z) * 0.93 * face.xy / face.z;
        q.y += face.w;
        float side = max(abs(q.x) - 0.5, 0.0);
        // a picture that is narrower than the window goes to black before its edge, so no mirror image shows
        float rim = 0.93 * face.x / face.z > 1.0 ? 1.0 - smoothstep(0.33, 0.49, abs(q.x)) : exp(-side * side * 60.0);
        q = 1.0 - abs(1.0 - mod(q + 0.5, 2.0));
        vec3 k = texture(u_back, q).rgb;
        float hi = max(k.r, max(k.g, k.b)), lo = min(k.r, min(k.g, k.b));
        float l = pow(hi, 2.0) * 1.22 * rim;
        float teeth = smoothstep(0.36, 0.60, lo / max(hi, 0.01)) * smoothstep(0.45, 0.75, hi);
        float eye = smoothstep(0.12, 0.45, k.r - max(k.g, k.b));
        vec3 tone = back.rgb;
        tone.g += 0.50 * tone.b * l;
        float high = max(back.r, max(back.g, back.b));
        vec3 pale = back.rgb * 0.85 + mix(vec3(0.15, 0.16, 0.22), vec3(0.15, -0.08, 0.10), smoothstep(0.35, 1.0, room)) * high;
        float near = room + (1.0 - min(room, 1.0)) * 0.76 * exp(-dot(s - vec2(0.0, -0.3), s - vec2(0.0, -0.3)) / 4.0);
        col = mix(tone, pale, teeth) * l * (1.0 - eye) * near * 1.28;
        col += (vec3(1.0, 0.05, 0.05) + 0.12 * back.rgb) * eye * hi * rim * (0.9 + 1.6 * room);   // red eyes stay red in each colour
    } else if (back.w < 2.5) {
        vec3 k = texture(u_back, buv).rgb;
        float l = smoothstep(0.20, 0.66, k.r) * (0.80 + 0.30 * k.r);     // black ink, flat colour
        vec3 tone = back.rgb;
        tone.g += 0.50 * tone.b * k.r * (1.0 - k.g);         // a blue is too dark without some cyan in the light
        float high = max(back.r, max(back.g, back.b));       // the teeth: pale in a quiet part, more violet on a kick
        vec3 pale = back.rgb * 0.85 + mix(vec3(0.15, 0.16, 0.22), vec3(0.15, -0.08, 0.32), smoothstep(0.35, 1.0, room)) * high;
        float near = room + (1.0 - min(room, 1.0)) * 0.76 * exp(-dot(s - vec2(0.0, -0.3), s - vec2(0.0, -0.3)) / 4.0);   // in a quiet part only the middle has light
        col = mix(tone, pale, k.g) * l * near * 1.28;
        col += (back.rgb * 0.75 + 0.25) * k.b * k.b * (0.5 + 1.3 * room);                            // the eyes
    }
    col *= 1.0 - (back2.w > 0.5 || (back.w > 1.5 && back.w < 2.5) ? 0.0 : 0.55) * smoothstep(1.2, 4.2, length(s * vec2(view.y / view.x * 1.2, 1.0)));

    vec4 d4 = texture(u_field, vec2(abs(p.x) / field.x, 0.5 - 0.5 * p.y / field.y));
    float d = min(min(d4.x, d4.y), min(d4.z, d4.w));
    // Four windows of the sound, from the shortest to the longest, painted over each other: light, black, light, black.
    // On a hit the short windows are larger, so the light shows. On a held note only a thin line stays.
    vec4 in4 = smoothstep(vec4(px), vec4(-px), d4);
    float paint = in4.x * (1.0 - in4.y);
    paint = mix(paint, 1.0, in4.z) * (1.0 - in4.w);

    // 2. the sparks: they fly from the centre, and a kick makes them longer
    if (mix2.x > 0.0) {
        float light = 0.0;
        for (int i = 0; i < 3; i++) {
            float fi = float(i), n = 26.0 + 17.0 * fi;
            float a = abs(ang) / (2.0 * PI) * n, z = log(max(r, 0.05)) * (3.2 + fi) - env.z * (0.8 + 0.35 * fi);
            vec2 id = vec2(mod(floor(a), n), floor(z));
            vec2 h = vec2(hash(id + fi * 31.0), hash(id.yx + 57.0 + fi * 13.0));
            if (h.x > 0.42) continue;
            vec2 q = vec2(fract(a) - 0.25 - 0.5 * h.y, fract(z) - 0.5);
            q.x *= 2.0 * PI * r / n;
            q.y *= r / (3.2 + fi);
            q = rot((h.y - 0.5) * 1.3) * q;                  // the left is a mirror of the right
            float len = 0.012 + 0.075 * h.y * (0.35 + punch), wid = 0.007 + 0.010 * h.x;
            float e = length(vec2(q.x, max(abs(q.y) - len, 0.0)));
            light += smoothstep(wid, wid * 0.25, e) * (0.45 + 1.4 * h.y) * smoothstep(0.8, 1.6, r);
        }
        col += mix(glow.rgb, core.rgb, 0.55) * light * mix2.x * (0.35 + 0.65 * room);
    }

    // dust: small lights that rise slowly
    if (extra.x > 0.0) {
        float light = 0.0;
        for (int i = 0; i < 2; i++) {
            float g = 0.36 + 0.26 * float(i);
            vec2 u = (mix(s, p, 0.6) + vec2(0.12 * sin(t * 0.4 + float(i)), -t * (0.09 + 0.07 * float(i)))) / g + float(i) * 7.7;
            vec2 id = floor(u), h = vec2(hash(id), hash(id + 91.0));
            float size = (0.012 + 0.030 * h.y * h.y) / g;
            float e = length(fract(u) - 0.2 - 0.6 * h);
            light += (smoothstep(size, size * 0.3, e) + 0.20 * exp(-e / size * 0.9)) * step(0.35, h.x) * (0.5 + 0.5 * sin(t * (1.0 + 2.0 * h.y) + h.x * 40.0));
        }
        col += mix(glow.rgb, core.rgb, 0.5) * light * extra.x * (0.35 + 0.65 * room);
    }

    // throwing stars that turn at the two sides
    if (extra.y > 0.0) {
        vec2 q = vec2(abs(p.x) - 1.28, p.y + 1.93);
        float e = blades(rot(t * 0.9 + 5.0 * punch) * q, 0.47);
        col = mix(col, core.rgb * 0.95, smoothstep(px, -px, e) * extra.y);
        col += glow.rgb * (exp(-max(e, 0.0) * 26.0) * 0.35 * smoothstep(0.60, 0.40, length(q)) + 0.22 * exp(-dot(q, q) * 9.0)) * (0.4 + punch) * extra.y;
    }

    // 3. the glow behind the shape, and the echoes
    float outd = max(d, 0.0);
    col += glow.rgb * glow.w * (0.55 * exp(-outd * mix(7.0, 11.0, extra.z)) + 0.30 * exp(-outd * 2.2) * (1.0 - 0.85 * extra.z)) * (0.30 + 0.95 * punch);

    // 4. the black shape
    float inside = smoothstep(px, -px, d);
    col *= 1.0 - inside;

    vec2 lens = vec2(0.0);
    if (inside > 0.0) {
        vec3 in_c = vec3(0.0);
        // 5. the liquid: bright pools with an outline that run in the shape and bend the letters
        float deep = smoothstep(0.0, 0.16, -d);
        if (mix1.y > 0.0) {
            vec2 q = p * (0.95 + 0.10 * punch) + vec2(sin(t * 0.7), cos(t * 0.9)) * 0.35;
            vec2 w = vec2(noise(q * 1.3 + vec2(0.0, t * 0.9)), noise(q * 1.3 + vec2(5.2, -t * 0.8))) - 0.5;
            float n = noise(q * 1.55 + w * 1.9 + vec2(t * 0.35, -t * 0.42));
            float lim = 0.66 - 0.03 * punch;
            float pool = smoothstep(lim, lim + 0.035, n), rim = exp(-pow((n - lim - 0.012) / 0.028, 2.0));
            float hole = smoothstep(lim + 0.045, lim + 0.085, n) * (1.0 - smoothstep(lim + 0.15, lim + 0.20, n));
            float edge = smoothstep(0.30, 0.02, -d);         // more of it near the edge of the shape
            float keep = clamp(0.45 + edge, 0.0, 1.0) * smoothstep(0.0, 0.03, -d) * smoothstep(1.25, 0.95, r);
            in_c += (glow.rgb * pool * (1.0 - 0.92 * hole) * 0.95 + core.rgb * rim * 1.15 +
                     core.rgb * smoothstep(lim + 0.15, lim + 0.22, n) * 0.55) * keep * mix1.y;
            lens = w * pool * 0.55 * mix1.y;
        }
        // 6. the picture in the disc: arcs, claws, medals, thorns or a swirl
        float disc = mix2.z, sector = ang / (2.0 * PI);
        if (disc > 0.5) {
            float e = 1.0, fill = 0.0;
            float shine = pow(0.5 + 0.5 * sin(ang * 3.0 + t * 0.9 + r * 9.0), 5.0);
            if (disc < 1.5) {
                float seg = abs(fract(sector * 6.0 + t * 0.05) - 0.5);
                e = max(abs(r - 0.80 + 0.03 * sin(ang * 6.0)) - 0.066, (0.115 - seg) * 0.8);
                fill = 0.25 + shine * 1.5;
            } else if (disc < 2.5) {
                float a = sector * 6.0 + t * 0.06, id = floor(a);
                vec2 q = vec2((fract(a) - 0.5) * 2.0 * PI * 0.80 / 6.0, r - 0.86) * 1.35;
                // two blades from one point, as a flame that turns: each is the space between two circles
                float big = max(length(q - vec2(-0.02, -0.20)) - 0.36, 0.33 - length(q - vec2(-0.09, -0.245)));
                float small = max(length(q - vec2(-0.03, -0.24)) - 0.29, 0.25 - length(q - vec2(-0.09, -0.27)));
                big = max(big, -q.x - 0.20); small = max(small, -q.x - 0.12);
                e = min(big, small);
                fill = 0.30 + 0.9 * shine;
            } else if (disc < 3.5) {
                float a = sector * 9.0 + t * 0.05;
                vec2 q = vec2((fract(a) - 0.5) * 2.0 * PI * 0.78 / 9.0, r - 0.78);
                e = wreath(q);
                fill = 0.85;
            } else if (disc < 4.5) {
                float a = abs(fract(sector * 8.0 + 0.5) - 0.5) / 8.0 * 2.0 * PI * r;
                e = min(abs(r - 0.90) - 0.018, max(a - 0.075 * smoothstep(0.62, 0.90, r), max(r - 0.90, 0.62 - r)));
                fill = 1.0;
            } else if (disc > 5.5) {
                // three thin rings and small thorns, dark, with lights that run round
                float a = abs(fract(sector * 7.0 + 0.5) - 0.5) / 7.0 * 2.0 * PI * r;
                float thorn = max(a - 0.055 * smoothstep(0.70, 0.93, r), max(r - 0.93, 0.70 - r));
                float rings = min(abs(r - 0.995), min(abs(r - 0.955), abs(r - 0.93))) - 0.004;
                float run = pow(0.5 + 0.5 * cos(ang - t * 1.1), 14.0) + pow(0.5 + 0.5 * cos(ang + t * 0.8 + 2.4), 20.0);
                e = 1.0;
                in_c += glow.rgb * (0.85 + 0.2 * punch) * smoothstep(px * 1.8, 0.0, rings) + glow.rgb * 0.10 * exp(-abs(r - 0.96) * 22.0);
                in_c += glow.rgb * 0.45 * smoothstep(px * 1.6, 0.0, abs(thorn));
                in_c += core.rgb * run * (smoothstep(px, -px, thorn) + smoothstep(px, -px, max(abs(r - 0.965) - 0.030, 0.0) - 0.004));
            } else {
                float a = fract(sector * 3.0 - r * 2.2 + t * 0.10), b = fract(sector * 5.0 + r * 1.4 - t * 0.07);
                e = max(min(abs(a - 0.5) - 0.13, abs(b - 0.5) - 0.07) * 0.35, abs(r - 0.80) - 0.15);
                fill = 0.35 + 1.1 * shine;
            }
            in_c += (mix(glow.rgb * 0.5, core.rgb, clamp(fill, 0.0, 1.0)) * fill * smoothstep(px, -px, e) +
                     core.rgb * 0.35 * smoothstep(px * 1.5, 0.0, abs(e)) + glow.rgb * 0.30 * exp(-max(e, 0.0) * 20.0)) * (0.65 + 0.5 * punch);
        }
        if (mix2.w > 0.0) {
            in_c += (glow.rgb * 0.55 * exp(-abs(r - 0.86) * 30.0) + core.rgb * 0.35 * exp(-pow((r - 0.86) * 60.0, 2.0))) * mix2.w;
            in_c += glow.rgb * mix2.w * 0.16 * smoothstep(0.2, 0.9, r) * step(r, 0.88);
        }
        // 7. the text around the disc
        if (mix2.y > 0.0 && timer.w > 0.0 && r > 0.55 && r < 1.02) {
            float n = timer.w, a = fract(ang / (2.0 * PI) + field.w) * n;
            int i = clamp(int(a), 0, int(n) - 1);
            float w = 2.0 * PI * 0.79 / n, h = 0.215;
            vec2 g = vec2((fract(a) - 0.5) * w / (h * 0.75) + 0.5, 0.5 - (r - 0.79) / h);
            float gd = glyph(ring[i >> 2][i & 3], g) * h;
            in_c += core.rgb * smoothstep(px, -px, gd) * 0.95 * mix2.y;
        }
        // 8. the letters or the cover
        if (centre.x > 0.5) {
            vec2 q = p + lens;
            vec2 c = cos(centre.yz), sn = sin(centre.yz);
            float per = 1.0 + 0.35 * (q.x * sn.x + q.y * sn.y);   // a turn in depth
            q = q * per / max(abs(c), vec2(0.18)) / (centre.w * (1.0 + 0.32 * extra.z));
            if (centre.x < 1.5) {
                vec2 uv = vec2(q.x, -q.y) * 0.5 + 0.5;
                if (uv.x > 0.0 && uv.x < 1.0 && uv.y > 0.0 && uv.y < 1.0) {
                    float ed = (0.5 - textureLod(u_emblem, uv, 0.0).r) * centre.w;
                    float body = smoothstep(px, -px, ed), line = exp(-pow(ed / 0.014, 2.0));
                    float shine = 0.5 + 0.5 * sin((q.x + q.y * 0.6) * 3.4 + t * 1.6 + centre.y * 5.0);
                    float fill = mix(0.10, 1.0, smoothstep(0.35, 0.75, shine));
                    float spot = exp(-dot(q - vec2(0.55 * sin(t * 1.3), 0.45 * cos(t * 0.9)), q - vec2(0.55 * sin(t * 1.3), 0.45 * cos(t * 0.9))) * 14.0);
                    fill = mix(fill, 0.03 + 1.2 * spot, extra.z);
                    in_c = mix(in_c, core.rgb * fill * (0.75 + 0.5 * punch), body * 0.92);
                    in_c += (mix(glow.rgb, core.rgb, 0.4) * line * 0.95 + glow.rgb * 0.22 * exp(-max(ed, 0.0) * 14.0)) * mix(1.0, 0.22 + 0.9 * spot, extra.z);
                }
            } else {
                float cr = length(q);
                vec3 k = texture(u_cover, crop.xy + clamp(vec2(q.x, -q.y) * 0.5 + 0.5, 0.0, 1.0) * crop.zw).rgb;
                float a = smoothstep(1.0, 0.985, cr);
                in_c = mix(in_c, k * k * 1.05, a) + core.rgb * exp(-pow((cr - 1.0) / 0.018, 2.0)) * 0.6;
            }
        }
        col += in_c * inside * mix(1.0, deep, 0.35);
    }

    // 9. the outline
    float w0 = core.w * mix(0.35 + 0.45 * punch, 0.10 + 0.55 * punch, extra.z);
    float line = max(smoothstep(w0 + px, max(w0 - px, 0.0), abs(d)), paint * smoothstep(0.995, 1.03, r));
    vec3 ink = core.rgb * (0.75 + 0.75 * punch);
    if (extra.z > 0.5) ink = mix(mix(glow.rgb, core.rgb, 0.35), core.rgb, smoothstep(-0.9, 0.9, p.y)) * 1.05;   // yellow at the ears, green below
    col = mix(col, ink, line);
    col += glow.rgb * exp(-abs(d) / max(core.w * 2.2, 0.05)) * 0.55 * min(glow.w, 1.0) * (0.3 + punch) * (1.0 - line);

    // 10. the timer
    if (timer.x > 0.0) {
        float h = timer.y, w = h * 0.70, n = timer.x;
        vec2 q = vec2(p.x / w + n * 0.5, 0.5 - (p.y - timer.z) / h);
        if (q.x > 0.0 && q.x < n && q.y > -0.5 && q.y < 1.5) {
            int i = int(q.x);
            float gd = glyph(digits[i >> 2][i & 3], vec2((fract(q.x) - 0.5) * 0.93 + 0.5, q.y)) * h;
            col = mix(col, core.rgb * (0.75 + 0.6 * punch), smoothstep(px, -px, gd));
            col += glow.rgb * 0.35 * exp(-max(gd, 0.0) * 26.0);
        }
    }

    if (caption.x > 0.0) {
        float h = caption.y, w = h * 0.70, n = caption.x;
        vec2 q = vec2(p.x / w + n * 0.5, 0.5 - (p.y - caption.z) / h);
        if (q.x > 0.0 && q.x < n && q.y > -0.5 && q.y < 1.5) {
            int i = int(q.x);
            float gd = glyph(title[i >> 2][i & 3], vec2((fract(q.x) - 0.5) * 0.93 + 0.5, q.y)) * h;
            col = mix(col, core.rgb * (0.75 + 0.6 * punch), smoothstep(px, -px, gd));
            col += glow.rgb * 0.35 * exp(-max(gd, 0.0) * 26.0);
        }
    }

    // 11. the smoke, in front of all
    if (mix1.x > 0.0) {
        vec2 q = p * vec2(0.60, 0.85);
        vec2 k = silk(q + vec2(0.0, 2.0), t, 0.58, 0.74, 0.030);
        float gate = smoothstep(0.25, 0.75, noise(vec2(t * 0.35, 1.0) + q * 0.18) + 0.18 * punch);
        float body = k.x * 0.62 * gate, edge = k.y * 0.55 * gate;
        float shade = 0.55 + 0.45 * noise(q * 1.4 - t * 0.4);
        vec3 c = glow.rgb * (body * shade * 0.55 + edge * 0.60);
        col = mix(col, vec3(0.0), body * 0.55 * mix1.x) + c * mix1.x * (0.28 + 0.72 * room);
    }
    o_color = vec4(max(col, 0.0), 1.0);
}
