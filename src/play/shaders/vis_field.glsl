#version 450
// vis_field.glsl: the distance to the outline of the Phonk style (src/play/vis_phonk.c). The outline is a closed curve
// around the centre: 96 radii from the top (0) to the bottom (pi), and the other half is its mirror image. The canvas
// holds only the right half and is small, because a distance changes slowly. Four curves at a time: the outline now,
// and three older ones that are a little larger (the echoes). r, g, b, a: the signed distance to each curve (negative
// inside), in units of the base radius.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 3, binding = 0) uniform Params {
    vec4 ext;         // the size of the area in units of the base radius: x from 0 to ext.x, y from -ext.y to ext.y
    vec4 rad[96];     // the radius at angle i * pi / 95 of the four curves
};

void main() {
    vec2 p = vec2(v_uv.x * ext.x, (1.0 - 2.0 * v_uv.y) * ext.y);   // y up
    vec4 best = vec4(1e4);
    vec4 r0 = rad[0];
    vec2 u0 = vec2(0.0, 1.0);
    for (int i = 1; i < 96; i++) {
        float a = float(i) * (3.14159265 / 95.0);
        vec2 u1 = vec2(sin(a), cos(a));
        vec4 r1 = rad[i];
        vec4 ax = u0.x * r0, ay = u0.y * r0;
        vec4 dx = u1.x * r1 - ax, dy = u1.y * r1 - ay;
        vec4 qx = p.x - ax, qy = p.y - ay;
        vec4 k = clamp((qx * dx + qy * dy) / max(dx * dx + dy * dy, vec4(1e-6)), 0.0, 1.0);
        vec4 ex = qx - dx * k, ey = qy - dy * k;
        best = min(best, ex * ex + ey * ey);
        r0 = r1;
        u0 = u1;
    }
    float t = atan(p.x, p.y) * (95.0 / 3.14159265);
    int i = clamp(int(t), 0, 94);
    vec4 edge = mix(rad[i], rad[i + 1], clamp(t - float(i), 0.0, 1.0));
    vec4 s = mix(vec4(1.0), vec4(-1.0), lessThan(vec4(length(p)), edge));
    o_color = sqrt(best) * s;
}
