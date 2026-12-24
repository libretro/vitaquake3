#version 450
/* Vulkan backend of renderergl1: a fog volume over surfaces of the world VBO,
 * what RB_CalcFogTexCoords works out for each vertex. */

layout(push_constant) uniform vkr_push_constants
{
	mat4 mvp;
	vec4 fog_distance;
	vec4 fog_depth;
	vec4 fog_eye;      /* x the eye's own depth, y 1 outside the fog, 0 inside */
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* generic.vert drew the surface: the same depth */
invariant gl_Position;

void main()
{
	/* the depth in the fog: none above its surface, and from outside only
	 * from where the line of sight goes in; no less than 1 of it then, and
	 * all of the distance from inside (fog_eye.y is 1 outside, 0 inside) */
	float depth = dot(pc.fog_depth, vec4(in_position, 1.0));
	float part  = mix(1.0, depth / max(depth - pc.fog_eye.x, 1.0), pc.fog_eye.y) * step(pc.fog_eye.y, depth);

	gl_Position = pc.mvp * vec4(in_position, 1.0);
	v_color     = in_color;
	v_texcoord  = vec2(dot(pc.fog_distance, vec4(in_position, 1.0)), 1.0 / 32.0 + 30.0 / 32.0 * part);
}
