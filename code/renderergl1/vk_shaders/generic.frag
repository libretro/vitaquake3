#version 450
/* Texture modulated by the vertex colour, then GL's alpha test, chosen per
 * pipeline: 0 none, 1 alpha > 0, 2 alpha < 0.5, 3 alpha >= 0.5. */

layout(constant_id = 0) const int alpha_test = 0;

layout(set = 0, binding = 0) uniform texture2D u_texture;
layout(set = 1, binding = 0) uniform sampler u_sampler;

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_texcoord;

layout(location = 0) out vec4 out_color;

void main()
{
	vec4 c = texture(sampler2D(u_texture, u_sampler), v_texcoord) * v_color;

	if (alpha_test == 1 && c.a <= 0.0)
		discard;
	if (alpha_test == 2 && c.a >= 0.5)
		discard;
	if (alpha_test == 3 && c.a < 0.5)
		discard;
	out_color = c;
}
