#version 460
/* generic_fsh.glsl with the lightmap, as vk_shaders/lightmapped.frag; the
 * lightmap's alpha is 1, so the hardware's alpha test is the texture's. */

layout(binding = 0) uniform sampler2D u_texture;
layout(binding = 1) uniform sampler2D u_lightmap;

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_texcoord;
layout(location = 2) in vec2 v_lightmap;

layout(location = 0) out vec4 out_color;

void main()
{
	out_color = texture(u_texture, v_texcoord) * v_color * texture(u_lightmap, v_lightmap);
}
