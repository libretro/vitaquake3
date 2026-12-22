#version 450
/* The camera's motion vectors (mv_camera.frag): one triangle over the
 * view, cut to it by the scissor. */

void main()
{
	vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
