#version 450
#extension GL_GOOGLE_include_directive : require
#include "swarm_common.glsl"
// swarm_gas.glsl: the numbers of the grid become a gas: its density, and the light that comes through it from the sun and from the core.
layout(local_size_x = 8, local_size_y = 8) in;
layout(std430, set = 0, binding = 0) readonly buffer Grid { uint grid[]; };
layout(set = 1, binding = 0, rgba16f) uniform writeonly image2D o_gas;
layout(set = 2, binding = 0) uniform Params { vec4 sun; };   // its direction, the density of one particle

float dens(ivec3 c) {
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(GRID)))) return 0.0;
    return float(grid[cell_index(c) * 2u]) * sun.w;
}

void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    ivec3 c = ivec3(px % GRID, (px.y / GRID) * TILES.x + px.x / GRID);
    if (any(greaterThanEqual(px, TILES * GRID)) || c.z >= GRID) return;
    float d = 0.0, g = 0.0, w = 0.0;
    for (int z = -1; z <= 1; z++) for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) {     // a small blur: no blocks in the forces
        ivec3 q = c + ivec3(x, y, z);
        if (any(lessThan(q, ivec3(0))) || any(greaterThanEqual(q, ivec3(GRID)))) continue;
        float k = float((2 - abs(x)) * (2 - abs(y)) * (2 - abs(z))) / 64.0;
        uint i = cell_index(q) * 2u;
        d += k * float(grid[i]);
        g += k * float(grid[i + 1u]) / 64.0;
    }
    vec3 p = vec3(c) + 0.5;
    float s = 0.0, o = 0.0, jitter = float(hash_u(cell_index(c)) & 255u) / 255.0;
    for (int i = 0; i < 14; i++) s += dens(ivec3(p + sun.xyz * (1.5 + (float(i) + jitter) * 2.0)));
    vec3 to = vec3(float(GRID) * 0.5) - p;
    float far = length(to);
    for (int i = 0; i < 12; i++) o += dens(ivec3(p + to * (float(i) + jitter) / 12.0));
    float core = exp(-o * far / 12.0 * 0.20) / (1.0 + pow(far / 15.0, 2.0));
    imageStore(o_gas, px, vec4(d * sun.w, exp(-s * 2.0 * 0.34), core, g * sun.w));
}
