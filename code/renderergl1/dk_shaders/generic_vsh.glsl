#version 460
/* deko3d backend of renderergl1: what the fixed-function GL path does with
 * a vertex - transform it, pass its colour on, scale its texture coordinates
 * (the world VBO's tcMod scale, 1 otherwise). */

layout(std140, binding = 0) uniform dkr_constants
{
	mat4 mvp;
	vec4 tc_scale;
} u;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec2 in_texcoord;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

void main()
{
	gl_Position = u.mvp * vec4(in_position, 1.0);
	v_color     = in_color;
	v_texcoord  = in_texcoord * u.tc_scale.xy;
}
