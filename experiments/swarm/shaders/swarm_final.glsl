#version 450
// swarm_final.glsl: the sky, the particles, the clouds and the glow in one picture, with a film curve, a little colour error at the edges and grain.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_scene;
layout(set = 2, binding = 1) uniform sampler2D u_glow;
layout(set = 2, binding = 2) uniform sampler2D u_fog;
layout(set = 2, binding = 3) uniform sampler2D u_blue;
layout(set = 2, binding = 4) uniform sampler2D u_mean;   // the smallest step of the glow: the light of large parts of the picture
layout(set = 3, binding = 0) uniform Params {
    vec4 k;       // the picture (pixels), the glow, the exposure
    vec4 sky;     // the colour of the sky, the colour error
    vec4 wave;    // the place and the radius of the shock wave in the picture, its force
    vec4 noise;   // the shift of the grain, how even the light is, the fog
    vec4 tone;    // contrast, strength of the colours, grain, dark corners
};
vec3 film(vec3 c) {                     // a curve that keeps the colours of bright light (after the fit of ACES by Stephen Hill)
    const mat3 a = mat3(0.59719, 0.07600, 0.02840, 0.35458, 0.90834, 0.13383, 0.04823, 0.01566, 0.83777);
    const mat3 b = mat3(1.60475, -0.10208, -0.00327, -0.53108, 1.10813, -0.07276, -0.07367, -0.00605, 1.07602);
    c = a * c;
    c = (c * (c + 0.0245786) - 0.000090537) / (c * (0.983729 * c + 0.4329510) + 0.238081);
    return clamp(b * c, 0.0, 1.0);
}
vec3 light(vec2 uv) { return texture(u_scene, uv).rgb + texture(u_fog, uv).rgb * noise.w; }
void main() {
    vec2 asp = vec2(k.x / k.y, 1.0), uv = v_uv, d = (uv - wave.xy) * asp;
    float l = length(d), ring = (l - wave.z) * 9.0;
    uv -= d / max(l, 1e-4) / asp * ring * exp(-ring * ring) * wave.w * 0.045;      // the air bends at the shock wave
    vec2 off = (uv - 0.5) * sky.w * dot(uv - 0.5, uv - 0.5);
    vec3 c = vec3(light(uv + off).r, light(uv).g, light(uv - off).b);
    c = mix(c, texture(u_glow, uv).rgb, k.z);
    float r = length((v_uv - 0.5) * asp);
    c += sky.rgb * (1.0 - smoothstep(0.0, 1.1, r));
    float mean = 0.0;
    for (int y = 0; y < 3; y++) for (int x = 0; x < 5; x++) {
        vec3 g = texture(u_mean, (vec2(x, y) + 0.5) / vec2(5.0, 3.0)).rgb;
        mean += max(g.r, max(g.g, g.b)) / 15.0;
    }
    c *= pow(0.11 / (mean + 0.035), 0.62 * noise.z);                                          // as an eye: a bright picture is less bright
    c = max(mix(vec3(dot(c, vec3(0.25, 0.6, 0.15))), c, 1.30 * tone.y), 0.0);
    c = film(c * k.w * max(1.0 - 0.45 * tone.w * smoothstep(0.35, 1.1, r), 0.0));
    c = pow(c, vec3(tone.x / 2.2));
    c += (texelFetch(u_blue, (ivec2(gl_FragCoord.xy) + ivec2(noise.xy)) & 63, 0).rgb - 0.5) * 0.016 * tone.z;
    o_color = vec4(clamp(c, 0.0, 1.0), 1.0);
}
