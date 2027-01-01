// swarm_common.glsl: what the shaders of Swarm share: hashes, noise, the grid of the gas and its atlas.
const int GRID = 96;             // cells on one side
const float WORLD = 3.4;         // the grid goes from -WORLD to WORLD
const ivec2 TILES = ivec2(12, 8);
const float PI = 3.14159265;

uint hash_u(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
float rnd(uint id, uint k) { return float(hash_u(id * 747796405u + k * 2891336453u + 1u) >> 8) / 16777216.0; }

vec3 hash3(ivec3 p) {
    uint h = hash_u(uint(p.x) * 73856093u ^ uint(p.y) * 19349663u ^ uint(p.z) * 83492791u);
    return vec3(h & 1023u, h >> 10 & 1023u, h >> 20 & 1023u) / 511.5 - 1.0;
}
// Gradient noise: the gradient in xyz, the value in w.
vec4 noise_d(vec3 x) {
    ivec3 i = ivec3(floor(x));
    vec3 f = fract(x), u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0), du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    vec3 ga = hash3(i), gb = hash3(i + ivec3(1, 0, 0)), gc = hash3(i + ivec3(0, 1, 0)), gd = hash3(i + ivec3(1, 1, 0));
    vec3 ge = hash3(i + ivec3(0, 0, 1)), gf = hash3(i + ivec3(1, 0, 1)), gg = hash3(i + ivec3(0, 1, 1)), gh = hash3(i + ivec3(1, 1, 1));
    float va = dot(ga, f), vb = dot(gb, f - vec3(1, 0, 0)), vc = dot(gc, f - vec3(0, 1, 0)), vd = dot(gd, f - vec3(1, 1, 0));
    float ve = dot(ge, f - vec3(0, 0, 1)), vf = dot(gf, f - vec3(1, 0, 1)), vg = dot(gg, f - vec3(0, 1, 1)), vh = dot(gh, f - vec3(1, 1, 1));
    float v = va + u.x * (vb - va) + u.y * (vc - va) + u.z * (ve - va) + u.x * u.y * (va - vb - vc + vd) + u.y * u.z * (va - vc - ve + vg) +
              u.z * u.x * (va - vb - ve + vf) + (-va + vb + vc - vd + ve - vf - vg + vh) * u.x * u.y * u.z;
    vec3 d = ga + u.x * (gb - ga) + u.y * (gc - ga) + u.z * (ge - ga) + u.x * u.y * (ga - gb - gc + gd) + u.y * u.z * (ga - gc - ge + gg) +
             u.z * u.x * (ga - gb - ge + gf) + (-ga + gb + gc - gd + ge - gf - gg + gh) * u.x * u.y * u.z +
             du * (vec3(vb, vc, ve) - va + u.yzx * vec3(va - vb - vc + vd, va - vc - ve + vg, va - vb - ve + vf) +
                   u.zxy * vec3(va - vb - ve + vf, va - vb - vc + vd, va - vc - ve + vg) + u.yzx * u.zxy * (-va + vb + vc - vd + ve - vf - vg + vh));
    return vec4(d, v);
}
// A flow without sources: the cross product of two gradients. Particles in it never collect in one place.
vec3 curl(vec3 p) { return cross(noise_d(p).xyz, noise_d(p.yzx + vec3(31.7, 11.3, 57.1)).xyz); }

// The atlas of the grid: 96 slices in 12 x 8 tiles. p: world. A place outside reads zero.
vec4 gas_at(sampler2D atlas, vec3 p) {
    vec3 g = (p / WORLD * 0.5 + 0.5) * float(GRID) - 0.5;
    if (any(lessThan(g, vec3(0.0))) || any(greaterThan(g, vec3(float(GRID) - 1.001)))) return vec4(0.0);
    float z = floor(g.z);
    vec2 in_tile = clamp(g.xy, 0.0, float(GRID) - 1.0) + 0.5, size = vec2(TILES * GRID);
    vec2 a = vec2(int(z) % TILES.x, int(z) / TILES.x) * float(GRID), b = vec2(int(z + 1.0) % TILES.x, int(z + 1.0) / TILES.x) * float(GRID);
    return (mix(textureLod(atlas, (a + in_tile) / size, 0.0), textureLod(atlas, (b + in_tile) / size, 0.0), g.z - z)) * (1.0 - smoothstep(0.70, 0.98, length(p) / WORLD));      // the light ends softly, not flat at a side of the grid
}
ivec3 cell_of(vec3 p) { return ivec3(floor((p / WORLD * 0.5 + 0.5) * float(GRID))); }
uint cell_index(ivec3 c) { return uint((c.z * GRID + c.y) * GRID + c.x); }
