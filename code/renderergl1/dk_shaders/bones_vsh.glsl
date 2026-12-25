#version 460
/* deko3d backend of renderergl1: a model whose vertexes bones move,
 * as vk_shaders/model.vert. What comes with a draw is in the constants. */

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
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec2 in_texcoord;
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
	/* the first bone's, or with lerps.x 1 all of them's */
	vec4 facing = vec4(in_normal, 0.0);
	vec3 normal = bone(in_bones.x, facing) * mix(1.0, in_weights[0].w, u.lerps.x) +
		(bone(in_bones.y, facing) * in_weights[1].w + bone(in_bones.z, facing) * in_weights[2].w +
		bone(in_bones.w, facing) * in_weights[3].w) * u.lerps.x;
	vec3 eye    = normalize(u.eye.xyz - position.xyz);
	vec3 light  = normalize(u.shine.xyz - position.xyz * (1.0 - u.shine.w));
	float shine = max(dot(normal * (2.0 * dot(normal, light)) - light, eye), 0.0);
	vec3 mirror = normal * (2.0 * dot(normal, eye)) - eye;
	vec3 st     = vec3(mix(in_texcoord, vec2(0.5 + 0.5 * mirror.y, 0.5 - 0.5 * mirror.z), u.light_dir.w), 1.0);

	shine     *= shine;
	shine     *= shine;
	v_color    = vec4(min(u.color.rgb + u.directed.rgb * max(dot(normal, u.light_dir.xyz), 0.0), 1.0),
		mix(u.color.a, min(shine, 1.0), u.directed.w));
	v_texcoord = vec2(dot(u.s_row.xyz, st) + dot(u.s_plane, position), dot(u.t_row.xyz, st));
}
