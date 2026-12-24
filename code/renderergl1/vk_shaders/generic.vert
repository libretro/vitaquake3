#version 450
/* Vulkan backend of renderergl1: what the fixed-function GL path does with
 * a vertex - transform it, pass its colour on, scale its texture coordinates
 * (the world VBO's tcMod scale, 1 otherwise), or have them follow from where
 * it is (Wolfenstein's fog over the world VBO; tc_plane is 0 otherwise). */

layout(push_constant) uniform vkr_push_constants
{
	mat4 mvp;
	vec4 tc_scale;     /* xy the scale, w added to t */
	vec4 tc_plane;     /* s is as much more as the position gives in it */
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec2 in_texcoord;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* the motion vector pass (mv_entity.vert) finds the same depth */
invariant gl_Position;

void main()
{
	gl_Position = pc.mvp * vec4(in_position, 1.0);
	v_color     = in_color;
	v_texcoord  = in_texcoord * pc.tc_scale.xy + vec2(dot(pc.tc_plane, vec4(in_position, 1.0)), pc.tc_scale.w);
}
