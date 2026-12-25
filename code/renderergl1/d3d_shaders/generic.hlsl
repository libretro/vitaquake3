/* Direct3D backends of renderergl1: what the fixed-function GL path does -
 * transform the vertex, pass its colour on, scale its texture coordinates
 * (the world VBO's tcMod scale, 1 otherwise) or have them follow from where
 * it is (Wolfenstein's fog over the world VBO; hwr_tc_plane is 0 otherwise);
 * then the texture modulated by
 * the colour, and GL's alpha test, one pixel shader per kind:
 * ALPHA_TEST 0 none, 1 alpha > 0, 2 alpha < 0.5, 3 alpha >= 0.5.
 * Built into DXBC (Direct3D 11) and DXIL (Direct3D 12) by compile.sh. */

cbuffer hwr_constants : register(b0)
{
	column_major float4x4 hwr_mvp;
	float4                hwr_tc_scale;   /* xy the scale, w added to t */
	float4                hwr_tc_plane;   /* s is as much more as the position gives in it */
	float4                hwr_fog_eye;    /* vs_fog's */
};

Texture2D    hwr_texture : register(t0);
SamplerState hwr_sampler : register(s0);

struct hwr_vs_in
{
	float3 position : POSITION;
	float4 color    : COLOR;
	float2 texcoord : TEXCOORD;
};

struct hwr_vs_out
{
	float4 position : SV_Position;
	float4 color    : COLOR;
	float2 texcoord : TEXCOORD;
};

hwr_vs_out vs_main(hwr_vs_in v)
{
	hwr_vs_out o;

	o.position = mul(hwr_mvp, float4(v.position, 1.0));
	o.color    = v.color;
	o.texcoord = v.texcoord * hwr_tc_scale.xy + float2(dot(hwr_tc_plane, float4(v.position, 1.0)), hwr_tc_scale.w);
	return o;
}

/* A dynamic light over surfaces of the world VBO, what ProjectDlightTexture
 * works out for each vertex: where in the light's picture it is, and how
 * bright, less the further above or below; the colour is in whole bytes, as it
 * is there. Its constants are in the texture coordinates' place: the origin,
 * with 1 / radius, and the colour, 0..255. */
hwr_vs_out vs_light(hwr_vs_in v)
{
	hwr_vs_out o;
	float3 dist = hwr_tc_scale.xyz - v.position;

	o.position = mul(hwr_mvp, float4(v.position, 1.0));
	o.color    = float4(floor(hwr_tc_plane.rgb * saturate(2.0 - 2.0 * abs(dist.z) * hwr_tc_scale.w)) / 255.0, 1.0);
	o.texcoord = dist.xy * hwr_tc_scale.w + 0.5;
	return o;
}

/* A fog volume over surfaces of the world VBO, what RB_CalcFogTexCoords works
 * out for each vertex. The depth in the fog: none above its surface, and from
 * outside only from where the line of sight goes in; no less than 1 of it
 * then, and all of the distance from inside. Its constants: the distance's
 * plane, the depth's, and the eye's own depth, with 1 outside and 0 inside. */
hwr_vs_out vs_fog(hwr_vs_in v)
{
	hwr_vs_out o;
	float depth = dot(hwr_tc_plane, float4(v.position, 1.0));
	float part  = lerp(1.0, depth / max(depth - hwr_fog_eye.x, 1.0), hwr_fog_eye.y) * step(hwr_fog_eye.y, depth);

	o.position = mul(hwr_mvp, float4(v.position, 1.0));
	o.color    = v.color;
	o.texcoord = float2(dot(hwr_tc_scale, float4(v.position, 1.0)), 1.0 / 32.0 + 30.0 / 32.0 * part);
	return o;
}

/* A model where it lies on the GPU (tr_model_gpu.c): what RB_SurfaceMesh and
 * the shader stages work out for each vertex of the others. The same as
 * vk_shaders/model.vert; vs_model_fog, the fog volume over it, has its position
 * from the same sums, so that the depth is the same. */
struct hwr_vs_model_in
{
	/* md3XyzNormal_t of the frame and of the one before; a normal is two
	 * angles, 0..255 of a turn, in the last two bytes */
	float4 newer        : POSITION0;
	float4 newer_angles : NORMAL0;
	float2 texcoord     : TEXCOORD0;
	float4 older        : POSITION1;
	float4 older_angles : NORMAL1;
	/* one set for the draw */
	float4 lerps        : MODEL0;   /* of the newer position and the older one, and of the normals */
	float4 color        : MODEL1;   /* what all have, and the alpha */
	float4 directed     : MODEL2;   /* the light from one side; w 1 for the alpha to be what shines */
	float4 light_dir    : MODEL3;   /* where from; w 1 to mirror what is around */
	float4 eye          : MODEL4;   /* fog: x the eye's own depth, y 1 outside the fog, 0 inside */
	float4 shine        : MODEL5;   /* the light that shines, w 1 for a direction, 0 for a place */
	float4 s_row        : MODEL6;   /* of the coordinates and 1; fog: the distance's plane */
	float4 t_row        : MODEL7;   /* fog: the depth's */
	float4 s_plane      : MODEL8;   /* s is as much more as this gives for the position */
};

float4 hwr_model_position(hwr_vs_model_in v)
{
	return float4(v.newer.xyz * v.lerps.x + v.older.xyz * v.lerps.y, 1.0);
}

float3 hwr_model_normal(float4 angles)
{
	float2 s, c;

	sincos(angles.zw * (255.0 / 256.0 * 6.2831853), s, c);
	return float3(c.y * s.x, s.y * s.x, c.x);
}

hwr_vs_out vs_model(hwr_vs_model_in v)
{
	hwr_vs_out o;
	precise float4 position = hwr_model_position(v);
	precise float4 place    = mul(hwr_mvp, position);
	float3 normal = normalize(hwr_model_normal(v.newer_angles) * v.lerps.z +
		hwr_model_normal(v.older_angles) * v.lerps.w);
	float3 eye    = normalize(v.eye.xyz - position.xyz);
	float3 light  = normalize(v.shine.xyz - position.xyz * (1.0 - v.shine.w));
	float  shine  = max(dot(normal * (2.0 * dot(normal, light)) - light, eye), 0.0);
	float3 mirror = normal * (2.0 * dot(normal, eye)) - eye;
	float3 st     = float3(lerp(v.texcoord, float2(0.5 + 0.5 * mirror.y, 0.5 - 0.5 * mirror.z), v.light_dir.w), 1.0);

	shine *= shine;
	shine *= shine;
	o.position = place;
	o.color    = float4(min(v.color.rgb + v.directed.rgb * max(dot(normal, v.light_dir.xyz), 0.0), 1.0),
		lerp(v.color.a, min(shine, 1.0), v.directed.w));
	o.texcoord = float2(dot(v.s_row.xyz, st) + dot(v.s_plane, position), dot(v.t_row.xyz, st));
	return o;
}

hwr_vs_out vs_model_fog(hwr_vs_model_in v)
{
	hwr_vs_out o;
	precise float4 position = hwr_model_position(v);
	precise float4 place    = mul(hwr_mvp, position);
	float depth = dot(v.t_row, position);
	float part  = lerp(1.0, depth / max(depth - v.eye.x, 1.0), v.eye.y) * step(v.eye.y, depth);

	o.position = place;
	o.color    = v.color;
	o.texcoord = float2(dot(v.s_row, position), 1.0 / 32.0 + 30.0 / 32.0 * part);
	return o;
}

/* A model whose vertexes bones move: hwr_skin_t, and the rest as above */
cbuffer hwr_bones : register(b1)
{
	float4 hwr_bone_rows[3 * 64];
};

struct hwr_vs_bones_in
{
	/* where it is in each of four bones, times what of it is theirs, and that;
	 * its normal in the first; which they are */
	float4 weight0      : WEIGHT0;
	float4 weight1      : WEIGHT1;
	float4 weight2      : WEIGHT2;
	float4 weight3      : WEIGHT3;
	float3 normal       : NORMAL0;
	float2 texcoord     : TEXCOORD0;
	uint4  bones        : BONES0;
	float4 lerps        : MODEL0;   /* x 1 for the normals to go with all four bones */
	float4 color        : MODEL1;
	float4 directed     : MODEL2;
	float4 light_dir    : MODEL3;
	float4 eye          : MODEL4;
	float4 shine        : MODEL5;
	float4 s_row        : MODEL6;
	float4 t_row        : MODEL7;
	float4 s_plane      : MODEL8;
};

float3 hwr_bone(uint index, float4 v)
{
	uint i = index * 3;

	return float3(dot(hwr_bone_rows[i], v), dot(hwr_bone_rows[i + 1], v), dot(hwr_bone_rows[i + 2], v));
}

float4 hwr_bones_position(hwr_vs_bones_in v)
{
	return float4(hwr_bone(v.bones.x, v.weight0) + hwr_bone(v.bones.y, v.weight1) +
		hwr_bone(v.bones.z, v.weight2) + hwr_bone(v.bones.w, v.weight3), 1.0);
}

hwr_vs_out vs_bones(hwr_vs_bones_in v)
{
	hwr_vs_out o;
	precise float4 position = hwr_bones_position(v);
	precise float4 place    = mul(hwr_mvp, position);
	/* the first bone's, or with lerps.x 1 all of them's */
	float4 facing = float4(v.normal, 0.0);
	float3 normal = hwr_bone(v.bones.x, facing) * lerp(1.0, v.weight0.w, v.lerps.x) +
		(hwr_bone(v.bones.y, facing) * v.weight1.w + hwr_bone(v.bones.z, facing) * v.weight2.w +
		hwr_bone(v.bones.w, facing) * v.weight3.w) * v.lerps.x;
	float3 eye    = normalize(v.eye.xyz - position.xyz);
	float3 light  = normalize(v.shine.xyz - position.xyz * (1.0 - v.shine.w));
	float  shine  = max(dot(normal * (2.0 * dot(normal, light)) - light, eye), 0.0);
	float3 mirror = normal * (2.0 * dot(normal, eye)) - eye;
	float3 st     = float3(lerp(v.texcoord, float2(0.5 + 0.5 * mirror.y, 0.5 - 0.5 * mirror.z), v.light_dir.w), 1.0);

	shine *= shine;
	shine *= shine;
	o.position = place;
	o.color    = float4(min(v.color.rgb + v.directed.rgb * max(dot(normal, v.light_dir.xyz), 0.0), 1.0),
		lerp(v.color.a, min(shine, 1.0), v.directed.w));
	o.texcoord = float2(dot(v.s_row.xyz, st) + dot(v.s_plane, position), dot(v.t_row.xyz, st));
	return o;
}

hwr_vs_out vs_bones_fog(hwr_vs_bones_in v)
{
	hwr_vs_out o;
	precise float4 position = hwr_bones_position(v);
	precise float4 place    = mul(hwr_mvp, position);
	float depth = dot(v.t_row, position);
	float part  = lerp(1.0, depth / max(depth - v.eye.x, 1.0), v.eye.y) * step(v.eye.y, depth);

	o.position = place;
	o.color    = v.color;
	o.texcoord = float2(dot(v.s_row, position), 1.0 / 32.0 + 30.0 / 32.0 * part);
	return o;
}

float4 ps_main(hwr_vs_out v) : SV_Target
{
	float4 c = hwr_texture.Sample(hwr_sampler, v.texcoord) * v.color;

#if ALPHA_TEST == 1
	if (c.a <= 0.0)
		discard;
#elif ALPHA_TEST == 2
	if (c.a >= 0.5)
		discard;
#elif ALPHA_TEST == 3
	if (c.a < 0.5)
		discard;
#endif
	return c;
}

/* A surface of the world VBO, its texture and its lightmap at once: what two
 * passes, the second multiplied by what the first left, come to. The alpha
 * test is the texture's. */
Texture2D    hwr_lightmap         : register(t1);
SamplerState hwr_lightmap_sampler : register(s1);

struct hwr_vs_lightmapped_in
{
	float3 position  : POSITION;
	float4 color     : COLOR;
	float4 texcoords : TEXCOORD;    /* xy the texture's, zw the lightmap's */
};

struct hwr_vs_lightmapped_out
{
	float4 position : SV_Position;
	float4 color    : COLOR;
	float2 texcoord : TEXCOORD0;
	float2 lightmap : TEXCOORD1;
};

hwr_vs_lightmapped_out vs_lightmapped(hwr_vs_lightmapped_in v)
{
	hwr_vs_lightmapped_out o;

	o.position = mul(hwr_mvp, float4(v.position, 1.0));
	o.color    = v.color;
	o.texcoord = v.texcoords.xy * hwr_tc_scale.xy + float2(hwr_tc_plane.w, hwr_tc_scale.w);
	o.lightmap = v.texcoords.zw;
	return o;
}

float4 ps_lightmapped(hwr_vs_lightmapped_out v) : SV_Target
{
	float4 c = hwr_texture.Sample(hwr_sampler, v.texcoord) * v.color;
	float4 l = hwr_lightmap.Sample(hwr_lightmap_sampler, v.lightmap);

#if ALPHA_TEST == 1
	if (c.a <= 0.0)
		discard;
#elif ALPHA_TEST == 2
	if (c.a >= 0.5)
		discard;
#elif ALPHA_TEST == 3
	if (c.a < 0.5)
		discard;
#endif
	return c * l;
}
