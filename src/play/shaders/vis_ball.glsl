#version 450
// vis_ball.glsl: the ball of dots of a visualiser of the user (ball in vis_script.c), for bare_draw. A flat sheet of side x side dots: noise moves the
// dots, and each dot that leaves the ball stays on its edge, so the edge becomes a thick band of light.
//
// The movement of the dots and its numbers are from spicetify-visualizer (src/shaders/ncs-visualizer/particle.ts and NCSVisualizer.tsx):
//   MIT License, Copyright (c) 2026 Konsl. https://github.com/Konsl/spicetify-visualizer
// The noise is from FastNoiseLite: MIT License, Copyright (c) 2020 Jordan Peck and contributors. https://github.com/Auburn/FastNoiseLite
// The full texts are in res/licenses/visualizer-ball.txt.
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params {
    vec4 view;    // the canvas (pixels), the dots of one side, the seed
    vec4 ball;    // the centre (pixels), the radius at the amount 1 (pixels), the radius of one dot (pixels)
    vec4 move;    // the amount (0 to 1), the phase of the noise, 1: add the light, -
    vec4 color;
};

#ifdef BARE_VERTEX
layout(location = 0) out vec2 v_q;

const float LACUNARITY = 1.5, GAIN = 0.5, BOUNDING = 1.0 / 1.75, FULL = 0.9;
const ivec3 PRIMES = ivec3(501125321, 1136930381, 1720413743);
const vec3 GRADIENTS[16] = vec3[16](
    vec3(0, 1, 1), vec3(0, -1, 1), vec3(0, 1, -1), vec3(0, -1, -1), vec3(1, 0, 1), vec3(-1, 0, 1), vec3(1, 0, -1), vec3(-1, 0, -1),
    vec3(1, 1, 0), vec3(-1, 1, 0), vec3(1, -1, 0), vec3(-1, -1, 0), vec3(1, 1, 0), vec3(0, -1, 1), vec3(-1, 1, 0), vec3(0, -1, -1));

float corner(int seed, ivec3 p, vec3 d) {
    int h = (seed ^ p.x ^ p.y ^ p.z) * 0x27d4eb2d;
    h ^= h >> 15;
    int i = h >> 2 & 63;
    return dot(d, GRADIENTS[i < 60 ? i % 12 : i - 48]);
}

float perlin(int seed, vec3 at) {
    vec3 cell = floor(at), d = at - cell, e = d - 1.0, s = d * d * d * (d * (d * 6.0 - 15.0) + 10.0);
    ivec3 a = ivec3(cell) * PRIMES, b = a + PRIMES;
    float y00 = mix(corner(seed, a, d), corner(seed, ivec3(b.x, a.yz), vec3(e.x, d.yz)), s.x);
    float y10 = mix(corner(seed, ivec3(a.x, b.y, a.z), vec3(d.x, e.y, d.z)), corner(seed, ivec3(b.xy, a.z), vec3(e.xy, d.z)), s.x);
    float y01 = mix(corner(seed, ivec3(a.xy, b.z), vec3(d.xy, e.z)), corner(seed, ivec3(b.x, a.y, b.z), vec3(e.x, d.y, e.z)), s.x);
    float y11 = mix(corner(seed, ivec3(a.x, b.yz), vec3(d.x, e.yz)), corner(seed, b, e), s.x);
    return mix(mix(y00, y10, s.y), mix(y01, y11, s.y), s.z) * 0.9649214;
}

void main() {
    int side = int(view.z + 0.5), seed = int(view.w);
    float amount = move.x;
    vec2 uv = (vec2(gl_InstanceIndex % side, gl_InstanceIndex / side) + 0.5) / float(side);
    vec3 at = vec3(uv * 4.0, move.y);
    float n = BOUNDING * (perlin(seed, at) + GAIN * perlin(seed + 1, at * LACUNARITY) + GAIN * GAIN * perlin(seed + 2, at * LACUNARITY * LACUNARITY));
    const float HEIGHT = 0.32 * FULL;
    n *= HEIGHT;
    vec3 p = vec3((uv - 0.5) * FULL + n, (n + 0.5 * HEIGHT) * amount * 0.4);
    float radius = mix(0.75 * FULL, FULL, amount), feather = (amount + 3.0) * (amount + 3.0) * (45.0 / 1568.0);
    float d = max(length(p), 1e-5);
    p /= d;
    d = min(d, radius);
    float near = 1.0 - clamp((d - radius + feather) / feather, 0.0, 1.0);   // the middle of the sheet goes to the edge of the ball
    p *= d * (near * (radius / max(d, 1e-5) - 1.0) + 1.0);

    v_q = vec2((gl_VertexIndex & 1) == 0 ? -1.0 : 1.0, gl_VertexIndex < 2 ? -1.0 : 1.0);
    vec2 px = ball.xy + p.xy * (ball.z / FULL) + v_q * (ball.w + 1.0);
    gl_Position = vec4(px.x / view.x * 2.0 - 1.0, 1.0 - px.y / view.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_q;
layout(location = 0) out vec4 o_color;

void main() {
    float a = color.a * clamp((1.0 - length(v_q)) * (ball.w + 1.0), 0.0, 1.0);
    o_color = vec4(color.rgb * a, move.z > 0.5 ? 0.0 : a);
}
#endif
