#version 450
/* The motion vectors of what does not move, for a frontend's temporal
 * upscaler (tr_upscaler.c): each pixel of the view, at the depth the frame
 * left there, taken through reproject from this frame's clip space to last
 * frame's. The vector, from where it is to where it was, in halves of
 * normalized device coordinates; the far plane (the sky) goes with the
 * camera's turn. */

layout(push_constant) uniform vkr_camera_constants
{
	mat4 reproject;
	vec4 viewport;      /* x, y, w, h in pixels, as the view was drawn */
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_depth;

layout(location = 0) out vec2 out_motion;

void main()
{
	vec2 ndc = (gl_FragCoord.xy - pc.viewport.xy) / pc.viewport.zw * 2.0 - 1.0;
	float z  = texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r;
	vec4 h   = pc.reproject * vec4(ndc, z, 1.0);

	out_motion = h.w > 0.0 ? (h.xy / h.w - ndc) * 0.5 : vec2(0.0);
}
