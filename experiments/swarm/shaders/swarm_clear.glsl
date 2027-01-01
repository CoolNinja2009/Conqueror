#version 450
#extension GL_GOOGLE_include_directive : require
#include "swarm_common.glsl"
// swarm_clear.glsl: an empty grid for the next step.
layout(local_size_x = 256) in;
layout(std430, set = 1, binding = 0) writeonly buffer Grid { uint grid[]; };
void main() { grid[gl_GlobalInvocationID.x] = 0u; }
