#version 460
/* deko3d backend of renderergl1: a dynamic light over surfaces of the world
 * VBO, as vk_shaders/light.vert. */

layout(std140, binding = 0) uniform dkr_constants
{
	mat4 mvp;
	vec4 origin;    /* w 1 / radius */
	vec4 color;     /* 0..255 */
} u;

layout(location = 0) in vec3 in_position;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

void main()
{
	vec3 dist = u.origin.xyz - in_position;

	gl_Position = u.mvp * vec4(in_position, 1.0);
	v_color     = vec4(floor(u.color.rgb * clamp(2.0 - 2.0 * abs(dist.z) * u.origin.w, 0.0, 1.0)) / 255.0, 1.0);
	v_texcoord  = dist.xy * u.origin.w + 0.5;
}
