#version 450
// vis_particles.glsl: the particles of the Particles style of the visualiser (src/play/vis_particles.c). A program for
// bare_draw: one instance for each particle, a quad of 4 vertices (a strip), no vertex data and no instance data.
//
// The position of each particle comes from a hash of gl_InstanceIndex. The CPU gives one number, travel, that grows
// with the speed of the music: z = far - mod(seed * depth + travel * (0.6 + 0.8 * seed2), depth). Thus each particle
// moves to the camera, and starts again at the far end, with no state for each particle. The camera is at the origin
// and looks along +z.
layout(set = BARE_PARAMS_SET, binding = 0) uniform Params {
    vec4 view;     // the canvas (pixels), the focal length (pixels), the time (seconds)
    vec4 motion;   // travel, near, far, the stretch of fast particles
    vec4 shake;    // the camera offset (pixels), the roll (radians), the brightness
    vec4 col1;     // the primary colour (rgb), the size scale
    vec4 col2;     // the secondary colour (rgb), -
};

#ifdef BARE_VERTEX
layout(location = 0) out vec2 v_local;
layout(location = 1) out vec3 v_color;

uint hash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float rnd(uint id, uint k) { return float(hash(id * 7u + k * 0x9e3779b9u + 1u) >> 8) / 16777216.0; }

void main() {
    uint id = uint(gl_InstanceIndex);
    float s0 = rnd(id, 0u), s1 = rnd(id, 1u), s2 = rnd(id, 2u), s3 = rnd(id, 3u), s4 = rnd(id, 4u), s5 = rnd(id, 5u);
    float near = motion.y, far = motion.z, depth = far - near;
    float z = far - mod(s2 * depth + motion.x * (0.6 + 0.8 * s3), depth);
    float ang = s0 * 6.2831853;
    float rad = 0.45 + 8.5 * sqrt(s1);
    vec3 p = vec3(cos(ang) * rad, sin(ang) * rad, z);
    float t = view.w;   // a small drift
    p.x += 0.10 * sin(t * (0.30 + 0.40 * s4) + s0 * 40.0);
    p.y += 0.10 * cos(t * (0.25 + 0.35 * s5) + s1 * 40.0);

    float f = view.z;
    vec2 c = view.xy * 0.5;
    vec2 sp = c + vec2(p.x, -p.y) * f / p.z;
    float size = (0.018 + 0.030 * s4 * s4) * f / p.z * col1.w;
    float energy = 1.0;
    float small = 1.1 * view.y / 1080.0;
    if (size < small) {   // a far particle: keep its light, not its size
        energy = (size * size) / (small * small);
        size = small;
    }
    size = min(size, 0.03 * view.y);
    float fade = smoothstep(far, far - 4.0, z) * smoothstep(near, near + 1.5, z);

    vec2 dir = sp - c;
    float dl = length(dir);
    dir = dl > 0.001 ? dir / dl : vec2(1.0, 0.0);
    vec2 side = vec2(-dir.y, dir.x);
    float stretch = 1.0 + motion.w * min(dl / (0.5 * view.y), 1.5);
    const vec2 corners[4] = vec2[](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
    vec2 q = corners[gl_VertexIndex];
    vec2 pos = sp + (dir * q.x * stretch + side * q.y) * size - c;
    float cr = cos(shake.z), sr = sin(shake.z);
    pos = vec2(pos.x * cr - pos.y * sr, pos.x * sr + pos.y * cr) + c + shake.xy;

    vec3 base = mix(col1.rgb, col2.rgb, smoothstep(0.55, 0.95, s5));
    base = mix(base, vec3(1.0), 0.25 + 0.35 * s3);
    v_color = base * (0.45 + 0.9 * s3) * fade * energy * shake.w / stretch;
    v_local = q;
    gl_Position = vec4(pos.x / view.x * 2.0 - 1.0, 1.0 - pos.y / view.y * 2.0, 0.0, 1.0);
}
#else
layout(location = 0) in vec2 v_local;
layout(location = 1) in vec3 v_color;
layout(location = 0) out vec4 o_color;

void main() {
    float d = dot(v_local, v_local);
    float a = max(exp(-d * 3.5) - 0.03, 0.0);
    o_color = vec4(v_color * a, 0.0);   // added to the scene; the alpha of the scene does not change
}
#endif
