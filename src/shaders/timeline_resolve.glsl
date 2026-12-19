#version 450
// timeline_resolve.glsl: a pass of the Git timeline strip (src/ui_timeline.c). The shapes are drawn with
// premultiplied alpha, and Bare shows a canvas as straight alpha. This pass divides the colour by the alpha, so that
// the edges of the marks are not dark.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_shapes;

void main() {
    vec4 c = texture(u_shapes, v_uv);
    o_color = c.a > 0.0005 ? vec4(min(c.rgb / c.a, vec3(1.0)), min(c.a, 1.0)) : vec4(0.0);
}
