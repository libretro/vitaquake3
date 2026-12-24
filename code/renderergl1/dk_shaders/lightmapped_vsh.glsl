#version 460
/* deko3d backend of renderergl1: a surface of the world VBO, its texture and
 * its lightmap at once, as vk_shaders/lightmapped.vert. */

layout(std140, binding = 0) uniform dkr_constants
{
	mat4 mvp;
	vec4 tc_scale;     /* the texture's: xy the scale, w added to t */
	vec4 tc_plane;     /* w added to s */
} u;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec4 in_texcoords;     /* xy the texture's, zw the lightmap's */

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;
layout(location = 2) out vec2 v_lightmap;

void main()
{
	gl_Position = u.mvp * vec4(in_position, 1.0);
	v_color     = in_color;
	v_texcoord  = in_texcoords.xy * u.tc_scale.xy + vec2(u.tc_plane.w, u.tc_scale.w);
	v_lightmap  = in_texcoords.zw;
}
