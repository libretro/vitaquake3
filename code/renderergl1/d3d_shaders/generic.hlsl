/* Direct3D backends of renderergl1: what the fixed-function GL path does -
 * transform the vertex, pass its colour on, scale its texture coordinates
 * (the world VBO's tcMod scale, 1 otherwise); then the texture modulated by
 * the colour, and GL's alpha test, one pixel shader per kind:
 * ALPHA_TEST 0 none, 1 alpha > 0, 2 alpha < 0.5, 3 alpha >= 0.5.
 * Built into DXBC (Direct3D 11) and DXIL (Direct3D 12) by compile.sh. */

cbuffer hwr_constants : register(b0)
{
	column_major float4x4 hwr_mvp;
	float4                hwr_tc_scale;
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
	o.texcoord = v.texcoord * hwr_tc_scale.xy;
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
