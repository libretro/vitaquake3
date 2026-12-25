#version 450
/* Vulkan backend of renderergl1: a model where it lies on the GPU
 * (tr_model_gpu.c) - what RB_SurfaceMesh and the shader stages work out for
 * each vertex of the others. Compiled with FOG defined, the fog volume over
 * it, as fog.vert; with BONES defined, a model whose vertexes bones move. */

layout(push_constant) uniform vkr_push_constants
{
	mat4 mvp;
} pc;

#ifdef BONES
/* hwr_skin_t: where it is in each of four bones, times what of it is theirs, and
 * that; and which they are */
layout(location = 0) in vec4 in_weights[4];
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec2 in_texcoord;
layout(location = 6) in uvec4 in_bones;

/* three rows for each */
layout(set = 2, binding = 0) uniform vkr_bones
{
	vec4 row[3 * 64];
} b;

#define VECTORS 7
#else
/* md3XyzNormal_t of the frame and of the one before; a normal is two angles,
 * 0..255 of a turn, in the last two bytes */
layout(location = 0) in vec3 in_newer;
layout(location = 1) in vec4 in_newer_angles;
layout(location = 2) in vec2 in_texcoord;
layout(location = 3) in vec3 in_older;
layout(location = 4) in vec4 in_older_angles;

#define VECTORS 5
#endif

/* one set for the draw */
layout(location = VECTORS + 0) in vec4 m_lerp;       /* of the newer position and the older one, and of the normals */
layout(location = VECTORS + 1) in vec4 m_color;      /* what all have, and the alpha */
layout(location = VECTORS + 2) in vec4 m_directed;   /* the light from one side; w 1 for the alpha to be what shines */
layout(location = VECTORS + 3) in vec4 m_light_dir;  /* where from; w 1 to mirror what is around */
layout(location = VECTORS + 4) in vec4 m_eye;        /* FOG: x the eye's own depth, y 1 outside the fog, 0 inside */
layout(location = VECTORS + 5) in vec4 m_shine;     /* the light that shines, w 1 for a direction, 0 for a place */
layout(location = VECTORS + 6) in vec4 m_s;         /* of the coordinates and 1; FOG: the distance's plane */
layout(location = VECTORS + 7) in vec4 m_t;         /* FOG: the depth's */
layout(location = VECTORS + 8) in vec4 m_plane;     /* s is as much more as this gives for the position */

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_texcoord;

/* every stage and the fog have the same depth */
invariant gl_Position;

#ifdef BONES
vec3 bone(uint index, vec4 v)
{
	uint i = index * 3;

	return vec3(dot(b.row[i], v), dot(b.row[i + 1], v), dot(b.row[i + 2], v));
}
#endif

vec3 unpack_normal(vec4 angles)
{
	vec2 a = angles.zw * (255.0 / 256.0 * 6.2831853);

	return vec3(cos(a.y) * sin(a.x), sin(a.y) * sin(a.x), cos(a.x));
}

void main()
{
#ifdef BONES
	vec4 position = vec4(bone(in_bones.x, in_weights[0]) + bone(in_bones.y, in_weights[1]) +
		bone(in_bones.z, in_weights[2]) + bone(in_bones.w, in_weights[3]), 1.0);
#else
	vec4 position = vec4(in_newer * m_lerp.x + in_older * m_lerp.y, 1.0);
#endif

	gl_Position = pc.mvp * position;
#ifdef FOG
	float depth = dot(m_t, position);
	float part  = mix(1.0, depth / max(depth - m_eye.x, 1.0), m_eye.y) * step(m_eye.y, depth);

	v_color    = m_color;
	v_texcoord = vec2(dot(m_s, position), 1.0 / 32.0 + 30.0 / 32.0 * part);
#else
#ifdef BONES
	/* the first bone's, or with m_lerp.x 1 all of them's */
	vec4 facing = vec4(in_normal, 0.0);
	vec3 normal = bone(in_bones.x, facing) * mix(1.0, in_weights[0].w, m_lerp.x) +
		(bone(in_bones.y, facing) * in_weights[1].w + bone(in_bones.z, facing) * in_weights[2].w +
		bone(in_bones.w, facing) * in_weights[3].w) * m_lerp.x;
#else
	vec3 normal = normalize(unpack_normal(in_newer_angles) * m_lerp.z + unpack_normal(in_older_angles) * m_lerp.w);
#endif
	vec3 eye    = normalize(m_eye.xyz - position.xyz);
	vec3 light  = normalize(m_shine.xyz - position.xyz * (1.0 - m_shine.w));
	float shine = max(dot(normal * (2.0 * dot(normal, light)) - light, eye), 0.0);
	vec3 mirror = normal * (2.0 * dot(normal, eye)) - eye;
	vec3 st     = vec3(mix(in_texcoord, vec2(0.5 + 0.5 * mirror.y, 0.5 - 0.5 * mirror.z), m_light_dir.w), 1.0);

	shine     *= shine;
	shine     *= shine;
	v_color    = vec4(min(m_color.rgb + m_directed.rgb * max(dot(normal, m_light_dir.xyz), 0.0), 1.0),
		mix(m_color.a, min(shine, 1.0), m_directed.w));
	v_texcoord = vec2(dot(m_s.xyz, st) + dot(m_plane, position), dot(m_t.xyz, st));
#endif
}
