#version 460
/* deko3d backend of renderergl1: a fog volume over a model where it
 * lies on the GPU, as vk_shaders/model.vert. What comes with a draw is in the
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

/* md3XyzNormal_t of the frame and of the one before; a normal is two angles,
 * 0..255 of a turn, in the last two bytes */
layout(location = 0) in vec3 in_newer;
layout(location = 3) in vec3 in_older;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* every stage and the fog have the same depth */
invariant gl_Position;

void main()
{
	vec4 position = vec4(in_newer * u.lerps.x + in_older * u.lerps.y, 1.0);

	gl_Position = u.mvp * position;
	float depth = dot(u.t_row, position);
	float part  = mix(1.0, depth / max(depth - u.eye.x, 1.0), u.eye.y) * step(u.eye.y, depth);

	v_color    = u.color;
	v_texcoord = vec2(dot(u.s_row, position), 1.0 / 32.0 + 30.0 / 32.0 * part);
}
