#version 450
#extension GL_GOOGLE_include_directive : require
#include "swarm_common.glsl"
// swarm_move.glsl: one step of all particles. Each one has an "ear" (a frequency), a place in the form, and a character: 76% build the form, 18% are
// loose around it, 6% are free dust. The forces: a spring to the form, a flow without sources, the pressure of the gas, the hits of the song, the black
// hole before a drop, the shock wave after it, and the mouse.
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D u_pos;      // place, how bright its sound is + 16 * its colour (0 to 250)
layout(set = 0, binding = 1) uniform sampler2D u_vel;      // speed, light from the sun and the core (packed)
layout(set = 0, binding = 2) uniform sampler2D u_gas;      // the density, the light of the sun, the light of the core, the glow
layout(set = 0, binding = 3) uniform sampler2D u_cover;
layout(std430, set = 0, binding = 4) readonly buffer Sound { float sound[]; };   // 64 levels, 64 peaks, then 160 rows of 64 levels of the past
layout(std430, set = 0, binding = 5) readonly buffer Words { vec4 words[]; };    // points of the name of the song
struct Point { vec4 a, b; };                                                       // place, ear; direction of the push, limb (shapes.h)
layout(std430, set = 0, binding = 6) readonly buffer Old { Point old_points[]; };
layout(std430, set = 0, binding = 7) readonly buffer New { Point new_points[]; };
layout(set = 1, binding = 0, rgba32f) uniform writeonly image2D o_pos;
layout(set = 1, binding = 1, rgba32f) uniform writeonly image2D o_vel;
layout(std430, set = 1, binding = 2) buffer Grid { uint grid[]; };   // particles and glow for each cell
layout(set = 2, binding = 0) uniform Params {
    vec4 size;      // particles on each side (x, y), dt, time
    vec4 form;      // the form before, the form now, the change from 0 to 1, a seed
    vec4 hits;      // bass, kick, beat, level
    vec4 drop;      // the black hole (0 to 1), seconds since the explosion, its force, what builds up + 16 * how it explodes
    vec4 mouse;     // a point on the line of the mouse, its force
    vec4 mouse_way; // the direction of the line, the row of the sound now
    vec4 extra;     // points in words, treble, seconds from this explosion to the next one (-1: put all particles into the form), its punch
    vec4 style[10]; // ShapeStyle of the old shape and of the new one
    vec4 set[5];    // the settings of the user (swarm_gpu.c)
};
const int ROWS = 160;

float shine_more = 0.0;      // light that runs along a shape

float level(float band) { float b = clamp(band, 0.0, 63.0); int i = int(b); return mix(sound[i], sound[min(i + 1, 63)], b - float(i)); }
float past(float band, float age) {    // age 0 to 1
    float b = clamp(band, 0.0, 63.0), r = clamp(age, 0.0, 1.0) * float(ROWS - 2);
    int i = int(b), j = min(i + 1, 63), now = int(mouse_way.w), r0 = (now - int(r) + 2 * ROWS) % ROWS, r1 = (r0 - 1 + ROWS) % ROWS;
    return mix(mix(sound[128 + r0 * 64 + i], sound[128 + r0 * 64 + j], b - float(i)), mix(sound[128 + r1 * 64 + i], sound[128 + r1 * 64 + j], b - float(i)), fract(r));
}
mat2 turn(float a) { float c = cos(a), s = sin(a); return mat2(c, s, -s, c); }
vec3 sphere(float u, float v) { float z = 1.0 - 2.0 * u, r = sqrt(max(1.0 - z * z, 0.0)), a = 2.0 * PI * v; return vec3(r * cos(a), z, r * sin(a)); }

vec3 knot(float s) { float a = s * 2.0 * PI; float r = 1.15 + 0.48 * cos(3.0 * a); return vec3(r * cos(2.0 * a), 0.62 * sin(3.0 * a), r * sin(2.0 * a)); }

// A point of a shape from the library, moved by its style. The order of the values is the order in ShapeStyle.
vec3 shape(bool now, uint id, float b, float c, out float ear) {
    int o = now ? 5 : 0;
    vec4 s0 = style[o], s1 = style[o + 1], s2 = style[o + 2], s3 = style[o + 3], s4 = style[o + 4];
    float t = size.w, n = max(s3.x, 1.0), loop = clamp(s0.w, 1.0, n);
    uint i = id % uint(n);
    Point q = now ? new_points[i] : old_points[i];
    if (s0.z > 0.0) {                                      // the particles go along the curve
        float block = floor(float(i) / loop) * loop, len = min(loop, n - block), f = fract((float(i) - block + b) / len + t * s0.z / loop * (0.6 + 0.8 * hits.w)) * len;
        uint i0 = uint(block + min(floor(f), len - 1.0)), i1 = uint(block + mod(floor(f) + 1.0, len));
        q = now ? new_points[i0] : old_points[i0];
        Point r = now ? new_points[i1] : old_points[i1];
        if (distance(q.a.xyz, r.a.xyz) < 0.12) q.a = mix(q.a, r.a, fract(f));
    }
    vec3 p = q.a.xyz, w = q.b.xyz;
    float limb = q.b.w, along = limb >= 0.0 ? fract(limb) : 0.0, phase = limb >= 0.0 ? floor(limb) : 0.0;
    ear = clamp(q.a.w, 0.0, 1.0);
    float e = level(ear * 62.0), bass = hits.x, kick = hits.y;
    if (s3.y > 0.0) {                                      // four dimensions: two turns, then the shadow in three
        vec4 f = vec4(p, w.x);
        f.xw = turn(t * 0.50) * f.xw;
        f.yz = turn(t * 0.31) * f.yz;
        f.zw = turn(t * 0.17) * f.zw;
        p = f.xyz * 2.6 / (3.6 - f.w);
        w = normalize(p + 1e-4);
    }
    if (s2.w > 0.0) {                                      // legs
        float g = t * 4.2 + phase * PI * 0.5;
        p.z += sin(g) * along * along * s2.w * 0.55;
        p.y += max(cos(g), 0.0) * along * along * s2.w * 0.30 + abs(sin(t * 4.2)) * 0.03 * s2.w;
    }
    if (s4.y > 0.0 && limb >= 0.0) {                       // arms
        float g = t * 1.7 + phase * 1.9 - along * 3.5;
        p += vec3(sin(g), 0.5 * sin(g * 0.7 + 1.0), cos(g * 0.83)) * along * s4.y * (0.45 + 1.1 * e);
    }
    if (s1.y > 0.0) {                                      // wings
        float x = max(abs(p.x) - 0.12, 0.0), an = (sin(t * 3.3 - x * 0.9) + 0.35 * kick) * s1.y;
        p = vec3(sign(p.x) * (abs(p.x) - x + x * cos(an)), p.y + x * sin(an) - 0.10 * s1.y * cos(t * 3.3), p.z);
    }
    if (s1.z > 0.0) p.x += sin(p.z * 2.3 + t * 3.4) * s1.z * (0.15 + 0.85 * clamp((1.9 - p.z) / 3.8, 0.0, 1.0)) * (0.8 + 0.6 * bass);
    float high = clamp((p.y - s4.x) / 3.7, 0.0, 1.0);
    if (s1.w > 0.0) p.xz += vec2(sin(t * 1.15 + p.y * 0.9), cos(t * 0.87 + p.y * 0.7)) * s1.w * high * high * (0.6 + 0.8 * bass);
    if (s2.y > 0.0) p.y = s4.x + (p.y - s4.x) * mix(1.0, 0.25 + 1.5 * e, min(s2.y, 1.0)) * (1.0 + max(s2.y - 1.0, 0.0) * e);
    if (s4.z != 0.0) {                                     // rain falls, fire goes up
        float top = max(-2.0 * s4.x, 0.5), was = (p.y - s4.x) / top, is = fract(was - s4.z * t * (0.8 + 0.5 * b) / top);
        if (s4.z < 0.0) p.xz *= min(pow(max(1.02 - is, 0.0), 0.7) / pow(max(1.02 - was, 0.05), 0.7), 1.5);
        p.y = s4.x + is * top;
    }
    if (s2.z > 0.0) { float r = length(p.xz); p.xz = turn(-t * s2.z / (0.3 + r * sqrt(r))) * p.xz; }
    if (s2.x != 0.0) p.xz = turn(s2.x * p.y * sin(t * 0.6)) * p.xz;
    p += w * s0.x * e * (0.55 + 0.7 * c);
    if (s3.w != 0.0) p.xy = turn(t * s3.w) * p.xy;
    if (s1.x != 0.0) p.xz = turn(-t * s1.x) * p.xz;
    p *= 1.0 + s4.w * (0.9 * kick + 0.35 * bass);
    vec3 around = sphere(b, rnd(id, 7u)) * pow(rnd(id, 8u), 0.4);
    p += around * (0.005 * min(set[0].y, 1.0) + s0.y * (0.55 + 1.9 * e));
    if (s3.z > 0.0) { float d = fract(ear - t * 0.33); shine_more += s3.z * (0.15 + 0.8 * bass) * exp(-d * 9.0) * 0.7; }
    return p;
}

// The place of a particle in a form. a, b, c: three random values of the particle. ear: 0 to 1.
vec3 place(int which, uint id, float a, float b, float c, out float ear) {
    float t = size.w, bass = hits.x, kick = hits.y;
    ear = c;
    if (which >= 9) return shape(which == int(form.y), id, b, c, ear);
    if (which == 0) {                                      // a star: each latitude hears one frequency. A disc of dust goes around it
        if (c > 0.8) {
            float d = (c - 0.8) * 5.0, gap = floor(d * 4.0) / 4.0;
            float r = 1.75 + 0.95 * (gap + (d - gap) * 0.62);
            ear = 0.35 + 0.65 * d;
            float an = a * 2.0 * PI + t * 0.9 / (r * sqrt(r));
            vec3 p = vec3(r * cos(an), (b - 0.5) * 0.03 + 0.50 * level(ear * 63.0) * noise_d(vec3(cos(an), sin(an), 0.0) * 2.6 + vec3(0.0, 0.0, t * 0.8 + d * 1.5)).w, r * sin(an));
            p.yz = turn(0.38) * p.yz;
            return p;
        }
        vec3 n = sphere(a, b);
        n.xz = turn(t * 0.12) * n.xz;
        ear = abs(n.y);
        float ridge = 1.0 - abs(noise_d(n * 2.6 + vec3(0.0, t * 0.15, form.w)).w) * 2.2;
        float r = 0.92 + 0.10 * ridge + level(ear * 50.0) * (0.25 + 0.55 * ridge * ridge) + 0.12 * kick;
        return n * r * (c < 0.16 ? pow(c / 0.16, 0.5) * 0.9 : 1.0 - 0.05 * c);
    }
    if (which == 1) {                                      // a galaxy: a density wave makes the arms. The middle hears the bass
        float r = a < 0.16 ? 0.42 * pow(a / 0.16, 0.6) : 0.25 - 0.85 * log(1.0 - (a - 0.16) / 0.84 * 0.955);
        ear = clamp(r / 2.8, 0.0, 1.0);
        float an = b * 2.0 * PI + t * 0.55 / (0.35 + r), lane = log(r + 0.06) * 4.6 - t * 0.25;
        float arm = smoothstep(0.15, 0.6, r);
        an -= 0.46 * sin(an * 2.0 - lane) * arm;
        an += 0.10 * noise_d(vec3(r * 5.0, an * 2.0, 3.0)).w * arm;       // clouds in the arms
        float flat_part = exp(-r * 1.6), y = (rnd(id, 12u) - 0.5) * (rnd(id, 13u) + 0.15) * (0.75 * flat_part + 0.10);
        y += sin(an * 2.0 - lane + r * 3.0 - t * 1.6) * level(ear * 60.0) * 0.34;
        vec3 p = vec3(r * cos(an), y + bass * 0.35 * exp(-r * 3.0) * sign(c - 0.5), r * sin(an));
        p.xy = turn(0.22) * p.xy;
        return p;
    }
    if (which == 2) {                                      // an ocean: the last seconds of the song as a land that moves away
        float row = (floor(a * 150.0) + 0.5) / 150.0, x = b * 2.0 - 1.0;
        bool loose = c < 0.35;
        if (loose) row = a;
        ear = pow(abs(x), 0.85);
        float h = past(ear * 63.0, row);
        vec3 p = vec3(x * 3.6, pow(h, 2.4) * (2.1 - 0.9 * row) - 0.95 + 0.07 * sin(x * 6.0 + row * 9.0 - t), 2.9 - row * 6.2);
        if (loose) p.y -= c * 1.3 * (h * h + 0.12);        // the light falls through the water
        return p;
    }
    if (which == 3) {                                      // a knot: a rope of eight strands, and each strand is one part of the sound
        float s = fract(a + t * 0.012), strand = floor(b * 8.0), q = fract(b * 8.0) * 2.0 * PI;
        ear = (strand + 0.5) / 8.0;
        vec3 m = knot(s), d = normalize(knot(s + 0.002) - m), u = normalize(cross(d, vec3(0.13, 1.0, 0.07))), v = cross(d, u);
        float e = level(ear * 58.0), an = strand * PI / 4.0 + s * 44.0 + t * 0.4;
        float R = 0.15 + 0.05 * kick + 0.20 * e + 0.07 * e * sin(s * 150.0 - t * 7.0 + strand), thick = (0.022 + 0.030 * e) * (c < 0.5 ? sqrt(c * 2.0) : 1.0);
        vec3 o = u * cos(an) + v * sin(an), w = cross(d, o);
        return m * 1.08 + o * R + (o * cos(q) + w * sin(q)) * thick;
    }
    if (which == 4) {                                      // a helix: two strands, and the steps between them are the sound
        float s = a * 2.0 - 1.0;
        ear = abs(s);
        float an = s * 7.5 + t * 0.7, e = level(ear * 62.0), R = 0.62 + 0.35 * e + 0.08 * kick;
        vec2 w = vec2(cos(an), sin(an));
        vec3 p;
        if (c < 0.62) {
            float side = c < 0.31 ? 1.0 : -1.0, q = b * 2.0 * PI + s * 90.0;
            p = vec3(s * 2.9, side * w * R) + vec3(0.25 * cos(q), cos(q) * w + sin(q) * vec2(-w.y, w.x)) * (0.05 + 0.13 * e);
        } else {
            float st = (floor(s * 26.0) + 0.5) / 26.0, k = b * 2.0 - 1.0;
            an = st * 7.5 + t * 0.7;
            p = vec3(st * 2.9 + (c - 0.8) * 0.06, vec2(cos(an), sin(an)) * R * k);
            ear = abs(st);
        }
        p.xy = turn(0.32) * p.xy;
        return p;
    }
    if (which == 5) {                                      // a flower: four rows of leaves that open with the bass
        float shell = floor(c * 4.0), leaves = 5.0 + shell, an = b * 2.0 * PI, open = 0.20 + 0.19 * shell + 0.22 * bass + 0.08 * kick;
        float leaf = pow(abs(cos(an * leaves * 0.5 + shell * 0.9 + t * 0.10)), 0.65), r = pow(a, 0.6);
        ear = clamp(r * 0.8 + shell * 0.05, 0.0, 1.0);
        float len = (1.05 + 0.34 * shell) * (0.25 + 0.75 * leaf) * r, up = open * (0.60 + 0.75 * r);
        vec3 p = vec3(cos(an) * sin(up) * len, cos(up) * len - 0.6, sin(an) * sin(up) * len) * 1.5;
        p.y += sin(r * 9.0 - t * 3.0) * level(ear * 60.0) * 0.16 * r;
        if (shell == 0.0 && a < 0.22) { p = sphere(b, a / 0.22) * (0.16 + 0.22 * hits.y); p.y -= 0.35; ear = 0.0; }
        p.yz = turn(0.30) * p.yz;
        return p;
    }
    if (which == 6) {                                      // the being: a bell that swims with the kick, and arms that hang in the sound
        float swim = 0.5 + 0.5 * kick, lift = 0.55 + 0.22 * sin(t * 0.7) + 0.20 * bass;
        if (c < 0.52) {
            float u = pow(a, 0.75), th = u * (1.62 + 0.25 * (1.0 - swim)), an = b * 2.0 * PI;
            ear = u;
            float rib = 0.05 * cos(an * 16.0) * u, R = 1.28 - 0.26 * swim * u + rib + 0.16 * level(ear * 50.0) * u;
            float skin = c < 0.12 ? 0.55 + c * 2.0 : 1.0;
            return vec3(R * sin(th) * cos(an) * skin, (0.95 + 0.20 * swim) * cos(th) * skin + lift, R * sin(th) * sin(an) * skin);
        }
        float arms = 22.0, k = floor(b * arms), inner = mod(k, 3.0) == 0.0 ? 0.35 : 1.0, an = k / arms * 2.0 * PI, len = 1.7 + 0.9 * fract(k * 0.618);
        ear = a;
        float e = level(a * 60.0), w = (0.07 + 0.30 * e) * a, ph = a * 7.0 - t * 2.4 + k * 1.7;
        float R = (1.02 - 0.25 * swim) * inner * (1.0 - 0.35 * a), thick = (1.0 - a) * 0.05 + 0.012, q = fract(b * arms) * 2.0 * PI;
        return vec3(R * cos(an) + sin(ph) * w + cos(q) * thick, lift - 0.05 - a * len, R * sin(an) + cos(ph * 0.83) * w + sin(q) * thick);
    }
    if (which == 7) {                                      // the cover of the song: bright parts stand out
        vec2 uv = vec2(float(id % uint(size.x)) + rnd(id, 9u), float(id / uint(size.x)) + rnd(id, 10u)) / size.xy;
        vec3 col = textureLod(u_cover, uv, 0.0).rgb;
        float l = dot(col, vec3(0.3, 0.59, 0.11));
        ear = clamp(length(uv - 0.5) * 1.3, 0.0, 1.0);
        float e = level(ear * 60.0), d = length(uv - 0.5);
        return vec3((uv.x - 0.5) * 3.3, (0.5 - uv.y) * 3.3, (l - 0.4) * (0.35 + 0.9 * e) + 0.14 * kick * cos(d * 16.0 - t * 5.0));
    }
    if (which == 8) {                                      // the name of the song
        int n = int(extra.x);
        if (n > 0 && c < 0.95) {
            vec4 w = words[min(int(a * float(n)), n - 1)];
            ear = clamp(w.x / 5.0 + 0.5, 0.0, 1.0);
            return vec3(w.xy + (vec2(b, rnd(id, 7u)) - 0.5) * w.z, (rnd(id, 8u) - 0.5) * 0.14) * vec3(1.0, 1.0, 1.0 + 2.0 * level(ear * 60.0));
        }
        return sphere(a, b) * vec3(3.6, 1.9, 1.6) * pow(rnd(id, 7u), 0.6);
    }
    return sphere(a, b);
}

void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, ivec2(size.xy)))) return;
    uint id = uint(px.y) * uint(size.x) + uint(px.x);
    vec4 P = texelFetch(u_pos, px, 0), V = texelFetch(u_vel, px, 0);
    vec3 p = P.xyz, v = V.xyz;
    float dt = size.z, t = size.w, a = rnd(id, 1u), b = rnd(id, 2u), c = rnd(id, 3u), who = rnd(id, 4u), own = rnd(id, 5u);

    // The form. Each particle goes at its own time, so the old form flows into the new one.
    float ear0, ear1, tone0 = c, tone1 = c, m = clamp(form.z * 1.7 - own * 0.7, 0.0, 1.0);
    m = m * m * (3.0 - 2.0 * m);
    vec3 want = place(int(form.y), id, a, b, c, ear1);
    float ear = ear1;
    if (form.y > 8.5) tone1 = ear1 * 0.85 + 0.15 * own;     // a shape has the colours of its parts
    if (m < 1.0) {
        vec3 old = place(int(form.x), id, a, b, c, ear0);
        want = mix(old, want, m);
        if (form.x > 8.5) tone0 = ear0 * 0.85 + 0.15 * own;
        ear = mix(ear0, ear1, m);
    }
    float flow = 4.0 * m * (1.0 - m);                      // 1 in the middle of a change
    want = want * set[0].x + sphere(b, rnd(id, 7u)) * pow(rnd(id, 8u), 0.4) * max(set[0].y - 1.0, 0.0) * 0.005;
    ear = clamp(ear, 0.0, 1.0);
    float e = level(ear * 63.0), hot = mod(P.w, 16.0);

    // Before a drop all particles build something up. 0: a black hole, a thin disc that turns faster and faster.
    float hole = drop.x;
    int build = int(drop.w) & 15, burst = int(drop.w) >> 4;
    vec3 orbit = vec3(0.0), inward = vec3(0.0);       // the speed on the disc, and the pull that keeps a particle on it
    if (hole > 0.0) {
        float fall = smoothstep(0.93, 1.0, hole), r = (0.56 + 1.05 * pow(own, 1.4)) * mix(1.5, 1.0, hole) * (1.0 - 0.8 * fall), an = b * 2.0 * PI + t * 5.5 / (own + 0.45);
        vec3 disc = vec3(r * cos(an), (c - 0.5) * 0.03 * r, r * sin(an));
        if (build != 0) {
            float near = 1.0 - 0.75 * fall, h2 = hole * hole;
            vec3 thin = (vec3(a, b, c) - 0.5) * 0.035;
            if (build == 1) {                              // a string that the sound plays, and it gets tighter
                float x = a * 2.0 - 1.0, f = level(abs(x) * 50.0), calmer = 1.0 - 0.85 * smoothstep(0.75, 0.97, hole), ends = cos(x * PI * 0.5);
                float y = (sin(x * 9.0 + t * 9.0) * 0.20 + sin(x * 23.0 - t * 14.0) * 0.10 + sin(x * 47.0 + t * 21.0) * 0.05) * (0.3 + 2.0 * f) * calmer * ends;
                float line = floor(own * 5.0) - 2.0;
                vec3 side = normalize(vec3(mouse.z, 0.0, -mouse.x) + vec3(1e-4, 0.0, 0.0));      // across the picture
                disc = side * x * 3.3 * near + vec3(0.0, y * (1.0 + 0.35 * line), 0.0) + side.zyx * vec3(-1.0, 1.0, 1.0) * y * 0.6 * line + thin;
            } else if (build == 2) {                       // a crystal: everything stops in a cube of cubes
                vec3 g = floor(vec3(a, b, fract(own * 77.0)) * 5.0), at = vec3(g - 2.0);
                float l = min(c * 1.25, 1.0), side = fract(own * 991.0) * 3.0;
                if (side < 1.0) at.x = (c * 4.0 - 2.0); else if (side < 2.0) at.y = (c * 4.0 - 2.0); else at.z = (c * 4.0 - 2.0);
                disc = at * mix(0.75, 0.52, h2) * near + thin * 0.5 + (vec3(rnd(id, 14u), rnd(id, 15u), rnd(id, 16u)) - 0.5) * 0.05 * h2 * hits.x;
                disc.xz = turn(0.5 * hole) * disc.xz;
            } else if (build == 3) {                       // a storm
                float y = a * 2.0 - 1.0, R = (0.10 + 1.25 * pow(a, 1.8)) * mix(1.25, 0.75, h2) * (own < 0.7 ? 1.0 : 0.4 + own), q = b * 2.0 * PI + 3.0 * y, w = 3.2 / (0.35 + R);
                q += t * w;
                disc = vec3(R * cos(q) + 0.25 * sin(y * 2.5 + t * 2.0), y * 1.75 * near, R * sin(q));
                orbit = vec3(-sin(q), 0.0, cos(q)) * R * w, inward = -vec3(cos(q), 0.0, sin(q)) * R * w * w;
            } else if (build == 4) {                       // a shell that gets smaller and harder
                vec3 d = sphere(a, b);
                float f = level(abs(d.y) * 50.0);
                disc = d * (mix(2.5, 0.42, h2) + 0.35 * f * (1.0 - hole) + 0.05 * noise_d(d * 5.0 + t).w) * near;
            } else if (build == 5) {                       // a tunnel to the camera
                vec3 z = normalize(mouse.xyz), x = normalize(cross(vec3(0.0, 1.0, 0.0), z) + vec3(1e-4, 0.0, 0.0)), y = cross(z, x);
                float s = fract(floor(a * 16.0) / 16.0 + t * (0.12 + 0.25 * hole)), q = b * 2.0 * PI + s * 2.5 + t * 0.4, f = level(fract(b * 4.0) * 50.0);
                if (own > 0.72) { s = a; q = floor(b * 24.0) / 24.0 * 2.0 * PI + s * 2.5 + t * 0.4; }
                float R = (mix(1.5, 0.85, hole) + 0.5 * f) * near;
                disc = (x * cos(q) + y * sin(q)) * R + z * (s * 6.4 - 3.4) + thin;
            } else if (build == 6) {                       // two balls that go around each other and come together
                float side = own < 0.5 ? -1.0 : 1.0, q = t * (1.2 + 1.4 * hole), D = mix(1.75, 0.50, h2 * h2) * (1.0 - fall);
                vec3 d = sphere(a, b);
                disc = d * (0.50 + 0.10 * level(abs(d.y) * 40.0)) * (c < 0.25 ? c * 4.0 : 1.0) + side * D * vec3(cos(q), 0.25 * sin(q * 0.7), sin(q));
                if (who > 0.86) { float s = a * 2.0 - 1.0; disc = vec3(cos(q), 0.25 * sin(q * 0.7), sin(q)) * s * D + thin * (1.0 + 6.0 * hits.x); }   // a band between them
            } else {                                       // a wall, flat and still, with the sound in it
                vec3 z = normalize(vec3(mouse.x, mouse.y * 0.5, mouse.z)), x = normalize(cross(vec3(0.0, 1.0, 0.0), z) + vec3(1e-4, 0.0, 0.0)), y = cross(z, x);
                vec2 g = vec2(a, b) * 2.0 - 1.0;
                if (own < 0.5) g.x = (floor(g.x * 20.0) + 0.5) / 20.0; else g.y = (floor(g.y * 11.0) + 0.5) / 11.0;
                float d = length(g * vec2(1.0, 0.6)), f = level(d * 45.0);
                disc = (x * g.x * 2.9 + y * g.y * 1.6) * mix(1.0, 0.8, fall) + z * (f * 0.9 * cos(d * 14.0 - t * 6.0) * (1.0 - 0.8 * smoothstep(0.7, 0.97, hole)) - 1.2 * fall) + thin * 0.4;
            }
        } else if (who > 0.9) disc = vec3((a - 0.5) * 0.06, sign(b - 0.5) * (0.1 + 2.4 * c * hole), (own - 0.5) * 0.06);   // two thin rays
        else {
            float w = 5.5 / (own + 0.45);
            orbit = vec3(-disc.z, 0.0, disc.x) * w, inward = -vec3(disc.x, 0.0, disc.z) * w * w;
            orbit.xy = turn(0.35) * orbit.xy, inward.xy = turn(0.35) * inward.xy;
        }
        if (build == 0) disc.xy = turn(0.35) * disc.xy;
        want = mix(want, disc, hole * hole * (3.0 - 2.0 * hole));
    }

    if (extra.z < 0.0) { p = want; v = vec3(0.0); }
    bool dust = who > 1.0 - set[2].y, form_part = !dust && who < 1.0 - set[2].y - set[2].x;
    float k = form_part ? 30.0 : dust ? 0.5 : 5.0, damp = form_part ? 7.5 : dust ? 1.1 : 2.8;
    float drawn = float(form.y > 8.5);                     // a shape of the library has fine lines: a stronger spring, less flow
    k *= 1.0 + 1.9 * drawn, damp *= 1.0 + 0.7 * drawn;
    k *= (1.0 - 0.80 * flow) * set[0].w, damp *= set[1].x;
    k = mix(k, 42.0, hole);
    damp = mix(damp, max(damp, 2.0), hole);
    float punch = extra.w, since = drop.y, room = max(extra.z, 0.2), tight = 1.0 - smoothstep(0.45, 1.9, room);   // tight: the next explosion comes soon, so all goes faster
    float back = set[4].y, calm = mix(1.0, smoothstep(min(0.15, room * 0.16), max(min(mix(0.7, 1.75, punch) * back, room * 0.62 * max(back, 1.0)), 0.05), since), smoothstep(0.0, 0.12, drop.z) * mix(0.72, 1.0, min(punch, 1.0)));   // after an explosion the springs come back slowly
    k *= mix(0.03, 1.0 + 1.3 * tight, calm);
    damp *= mix(0.35, 1.0 + 0.5 * tight, calm);

    float held = hole * hole * (3.0 - 2.0 * hole);
    vec3 acc = (want - p) * k + (orbit * damp + inward) * held;
    float swirl = set[1].y * (form_part ? 0.7 - 0.35 * drawn : dust ? 2.4 : 2.0) * (0.35 + 1.5 * hits.w + 0.8 * e) + 7.0 * flow + set[4].z * mix(2.0, 5.5, punch) * (1.0 - calm);
    acc += curl(p * 1.15 + vec3(0.0, t * 0.10, form.w)) * swirl * (1.0 - 0.8 * hole);
    acc += curl(p * 3.3 - vec3(t * 0.21, 0.0, 0.0)) * swirl * 0.35 * (1.0 - hole);

    // The gas: particles push each other out of full places. The light comes from the same grid.
    float h = WORLD * 2.0 / float(GRID);
    vec4 here = gas_at(u_gas, p);
    vec3 up = vec3(gas_at(u_gas, p + vec3(h, 0, 0)).x - gas_at(u_gas, p - vec3(h, 0, 0)).x, gas_at(u_gas, p + vec3(0, h, 0)).x - gas_at(u_gas, p - vec3(0, h, 0)).x,
                   gas_at(u_gas, p + vec3(0, 0, h)).x - gas_at(u_gas, p - vec3(0, 0, h)).x);
    vec3 push = -up * (form_part ? 0.35 - 0.17 * drawn : 1.2);
    acc += push / max(1.0, length(push) / 9.0) * set[1].z;

    // The song: the particle jumps when its own frequency plays. A kick goes through the whole swarm as a wave.
    float l = length(p) + 1e-4;
    vec3 out_way = p / l;
    acc += out_way * e * e * (form_part ? 2.0 : 6.0) * (own - 0.25) * set[1].w;
    acc += out_way * hits.y * (form_part ? 2.5 : 7.0) * own * exp(-l * 0.5) * set[1].w;
    acc += (vec3(set[3].y, -set[3].x, 0.0) * 2.5 + vec3(p.z, 0.0, -p.x) * set[3].z * 2.5) * (1.0 - hole);      // wind, gravity, whirl

    // The explosion: a shell of pressure that moves out. Only a very hard drop goes all the way out, and fast; a light one is a small, slow burst.
    float wave = since * mix(2.2, 5.8, punch) * (1.0 + 0.7 * tight) * set[4].x, shell = exp(-pow((l - wave) * 2.2, 2.0)) * exp(-since * mix(2.6, 1.3, min(punch, 1.0)));
    vec3 blow = out_way;
    if (burst == 1) blow = normalize(p * vec3(1.0, 0.10, 1.0) + 1e-4) * 1.25;                                   // a ring
    else if (burst == 2) blow = normalize(vec3(p.x * 0.55, abs(p.y) + 0.9 * l, p.z * 0.55) + 1e-4) * 1.1;       // a fountain
    else if (burst == 3) blow = out_way * 0.75 + normalize(vec3(-p.z, 0.0, p.x) + 1e-4) * 0.95;                 // a spiral
    else if (burst == 4) blow = normalize(vec3(p.x * (1.0 + 1.1 * l / (abs(p.x) + 0.25 * l + 0.05)), p.y * 0.7, p.z * 0.7) + 1e-4) * 1.1;   // to two sides
    acc += (blow + 0.35 * curl(p * 2.0 + form.w)) * shell * smoothstep(0.0, 0.5, drop.z) * mix(16.0, 100.0, punch * punch) * (1.0 + 0.8 * tight) * set[3].w * (0.35 + own);

    if (mouse.w != 0.0) {
        vec3 to = mouse.xyz + mouse_way.xyz * dot(p - mouse.xyz, mouse_way.xyz) - p;
        float d2 = dot(to, to);
        acc += (to * 70.0 + cross(to, mouse_way.xyz) * 60.0) * mouse.w * exp(-d2 * 1.3 / (set[4].w * set[4].w));
    }
    if (l > 4.6) acc -= out_way * (l - 4.6) * 12.0;

    v += acc * dt;
    v *= exp(-damp * dt);
    float sp = length(v);
    float most = 14.0 * max(1.0, max(set[3].w, set[4].x));
    if (sp > most) v *= most / sp;
    p += v * dt;

    float shine = (e * e * (0.6 + 1.4 * own) + shine_more) * set[2].z;
    if (own > 0.985) shine += 3.5 * extra.y * step(0.55, fract(own * 9173.0 + floor(t * 11.0) * 0.618));    // sparks of the treble
    hot = mix(hot, shine, 1.0 - exp(-dt * (shine > hot ? 26.0 : 5.0)));
    if (extra.z < 0.0) hot = 0.0;
    if (any(isnan(p)) || any(isnan(v))) { p = want; v = vec3(0.0); hot = 0.0; }

    imageStore(o_pos, px, vec4(p, min(hot, 15.9) + 16.0 * floor(clamp(mix(tone0, tone1, m), 0.0, 1.0) * 250.0)));
    imageStore(o_vel, px, vec4(v, uintBitsToFloat(packHalf2x16(max(vec2(here.y, here.z), 0.002)))));
    ivec3 cell = cell_of(p);
    if (all(greaterThanEqual(cell, ivec3(0))) && all(lessThan(cell, ivec3(GRID)))) {
        uint i = cell_index(cell) * 2u;
        atomicAdd(grid[i], 1u);
        atomicAdd(grid[i + 1u], uint(clamp(hot, 0.0, 8.0) * 64.0));
    }
}
