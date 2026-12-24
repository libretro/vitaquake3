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
