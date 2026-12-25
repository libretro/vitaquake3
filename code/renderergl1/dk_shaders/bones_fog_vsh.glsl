#version 460
/* deko3d backend of renderergl1: a fog volume over a model whose
 * vertexes bones move, as vk_shaders/model.vert. What comes with a draw is in the
 * constants. */

layout(std140, binding = 0) uniform dkr_constants
{
	mat4 mvp;
	vec4 unused[3];
	vec4 lerps;
	vec4 color;
	vec4 directed;
	vec4 light_dir;
	vec4 eye;
	vec4 shine;
	vec4 s_row;
	vec4 t_row;
	vec4 s_plane;
} u;

/* hwr_skin_t: where it is in each of four bones, times what of it is theirs, and
 * that; and which they are */
layout(location = 0) in vec4 in_weights[4];
layout(location = 6) in uvec4 in_bones;

/* three rows for each */
layout(std140, binding = 1) uniform dkr_bones
{
	vec4 row[3 * 64];
} b;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* every stage and the fog have the same depth */
invariant gl_Position;

vec3 bone(uint index, vec4 v)
{
	uint i = index * 3;

	return vec3(dot(b.row[i], v), dot(b.row[i + 1], v), dot(b.row[i + 2], v));
}

void main()
{
	vec4 position = vec4(bone(in_bones.x, in_weights[0]) + bone(in_bones.y, in_weights[1]) +
		bone(in_bones.z, in_weights[2]) + bone(in_bones.w, in_weights[3]), 1.0);

	gl_Position = u.mvp * position;
	float depth = dot(u.t_row, position);
	float part  = mix(1.0, depth / max(depth - u.eye.x, 1.0), u.eye.y) * step(u.eye.y, depth);

	v_color    = u.color;
	v_texcoord = vec2(dot(u.s_row, position), 1.0 / 32.0 + 30.0 / 32.0 * part);
}
