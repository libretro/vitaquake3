#version 460
/* Texture modulated by the vertex colour. GL's alpha test is the
 * hardware's own (DkColorState's alphaCompareOp), set per draw. */

layout(binding = 0) uniform sampler2D u_texture;

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_texcoord;

layout(location = 0) out vec4 out_color;

void main()
{
	out_color = texture(u_texture, v_texcoord) * v_color;
}
