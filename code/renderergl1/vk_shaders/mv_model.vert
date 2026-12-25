#version 450
/* The motion vectors of a model where it lies on the GPU (mv_entity.frag):
 * placed by the sums that model.vert places it by, so that it is at the depth
 * which the colour pass left; and where it was last frame, as it stood then.
 * With BONES defined, one whose vertexes bones move. */

layout(push_constant) uniform vkr_entity_constants
{
	mat4 mvp;
	mat4 prev_mvp;
} pc;

#ifdef BONES
/* hwr_skin_t, and three rows for each bone, this frame's and the last's */
layout(location = 0) in vec4 in_weights[4];
layout(location = 4) in uvec4 in_bones;

layout(set = 0, binding = 0) uniform vkr_bones
{
	vec4 row[3 * 64];
} b;

layout(set = 1, binding = 0) uniform vkr_bones_then
{
	vec4 row[3 * 64];
} t;
#else
/* two frames of the model now, two then, and how much of each */
layout(location = 0) in vec3 in_newer;
layout(location = 1) in vec3 in_older;
layout(location = 2) in vec3 in_newer_then;
layout(location = 3) in vec3 in_older_then;
layout(location = 4) in vec4 m_lerps;
#endif

layout(location = 0) out vec4 v_now;
layout(location = 1) out vec4 v_then;

invariant gl_Position;

#ifdef BONES
vec3 bone(uint index, vec4 v)
{
	uint i = index * 3;

	return vec3(dot(b.row[i], v), dot(b.row[i + 1], v), dot(b.row[i + 2], v));
}

vec3 bone_then(uint index, vec4 v)
{
	uint i = index * 3;

	return vec3(dot(t.row[i], v), dot(t.row[i + 1], v), dot(t.row[i + 2], v));
}
#endif

void main()
{
#ifdef BONES
	vec4 position = vec4(bone(in_bones.x, in_weights[0]) + bone(in_bones.y, in_weights[1]) +
		bone(in_bones.z, in_weights[2]) + bone(in_bones.w, in_weights[3]), 1.0);
	vec4 before   = vec4(bone_then(in_bones.x, in_weights[0]) + bone_then(in_bones.y, in_weights[1]) +
		bone_then(in_bones.z, in_weights[2]) + bone_then(in_bones.w, in_weights[3]), 1.0);
#else
	vec4 position = vec4(in_newer * m_lerps.x + in_older * m_lerps.y, 1.0);
	vec4 before   = vec4(in_newer_then * m_lerps.z + in_older_then * m_lerps.w, 1.0);
#endif

	gl_Position = pc.mvp * position;
	v_now       = gl_Position;
	v_then      = pc.prev_mvp * before;
}
