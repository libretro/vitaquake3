#version 450
/* Vulkan backend of renderergl1: a surface of the world VBO, its texture and
 * its lightmap at once. As generic.vert, with the coordinates of both. */

layout(push_constant) uniform vkr_push_constants
{
	mat4 mvp;
	vec4 tc_scale;     /* the texture's: xy the scale, w added to t */
	vec4 tc_plane;     /* w added to s */
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec4 in_texcoords;     /* xy the texture's, zw the lightmap's */

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;
layout(location = 2) out vec2 v_lightmap;

/* the passes over it (generic.vert, light.vert, fog.vert) find the same depth */
invariant gl_Position;

void main()
{
	gl_Position = pc.mvp * vec4(in_position, 1.0);
	v_color     = in_color;
	v_texcoord  = in_texcoords.xy * pc.tc_scale.xy + vec2(pc.tc_plane.w, pc.tc_scale.w);
	v_lightmap  = in_texcoords.zw;
}
