#version 460
/* deko3d backend of renderergl1: a model where it lies on the GPU,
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

/* md3XyzNormal_t of the frame and of the one before; a normal is two angles,
 * 0..255 of a turn, in the last two bytes */
layout(location = 0) in vec3 in_newer;
layout(location = 1) in vec4 in_newer_angles;
layout(location = 2) in vec2 in_texcoord;
layout(location = 3) in vec3 in_older;
layout(location = 4) in vec4 in_older_angles;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* every stage and the fog have the same depth */
invariant gl_Position;

vec3 unpack_normal(vec4 angles)
{
	vec2 a = angles.zw * (255.0 / 256.0 * 6.2831853);

	return vec3(cos(a.y) * sin(a.x), sin(a.y) * sin(a.x), cos(a.x));
}

void main()
{
	vec4 position = vec4(in_newer * u.lerps.x + in_older * u.lerps.y, 1.0);

	gl_Position = u.mvp * position;
	vec3 normal = normalize(unpack_normal(in_newer_angles) * u.lerps.z + unpack_normal(in_older_angles) * u.lerps.w);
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
