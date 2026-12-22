#version 450
/* An entity's motion vectors (mv_entity.frag): placed as the colour pass
 * placed it (generic.vert, the same matrix and the same invariant
 * position), so the depth test against the depth that pass left finds the
 * same surface; and where it was last frame. */

layout(push_constant) uniform vkr_entity_constants
{
	mat4 mvp;
	mat4 prev_mvp;
} pc;

layout(location = 0) in vec3 in_position;

layout(location = 0) out vec4 v_now;
layout(location = 1) out vec4 v_then;

invariant gl_Position;

void main()
{
	gl_Position = pc.mvp * vec4(in_position, 1.0);
	v_now       = gl_Position;
	v_then      = pc.prev_mvp * vec4(in_position, 1.0);
}
