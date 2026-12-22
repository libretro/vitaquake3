#version 450
/* The vector from where a pixel of an entity is to where it was, in halves
 * of normalized device coordinates (mv_camera.frag's units). */

layout(location = 0) in vec4 v_now;
layout(location = 1) in vec4 v_then;

layout(location = 0) out vec2 out_motion;

void main()
{
	out_motion = (v_then.xy / v_then.w - v_now.xy / v_now.w) * 0.5;
}
