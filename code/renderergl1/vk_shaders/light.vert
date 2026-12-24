#version 450
/* Vulkan backend of renderergl1: a dynamic light over surfaces of the world
 * VBO, what ProjectDlightTexture works out for each vertex: where in the
 * light's picture it is, and how bright, less the further above or below.
 * The colour is in whole bytes, as it is there. */

layout(push_constant) uniform vkr_push_constants
{
	mat4 mvp;
	vec4 origin;    /* w 1 / radius */
	vec4 color;     /* 0..255 */
} pc;

layout(location = 0) in vec3 in_position;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* generic.vert drew the surface: the same depth */
invariant gl_Position;

void main()
{
	vec3 dist = pc.origin.xyz - in_position;

	gl_Position = pc.mvp * vec4(in_position, 1.0);
	v_color     = vec4(floor(pc.color.rgb * clamp(2.0 - 2.0 * abs(dist.z) * pc.origin.w, 0.0, 1.0)) / 255.0, 1.0);
	v_texcoord  = dist.xy * pc.origin.w + 0.5;
}
