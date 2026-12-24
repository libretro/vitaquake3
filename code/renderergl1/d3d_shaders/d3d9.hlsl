/* The Direct3D 9 backend of renderergl1 (tr_d3d9.c): what generic.hlsl does
 * for the other Direct3D ones, in shader model 2. GL's alpha test is
 * Direct3D 9's own render state, so one pixel shader serves.
 * vs_main reads the colour per vertex; vs_const takes one colour for the
 * whole draw (d9_color), as a world surface drawn with a constant colour
 * has. Direct3D 9 samples pixels at their corners: d9_pixel moves the
 * picture by half a pixel, so it lands where it does in GL.
 * The colour stream is D3DCOLOR, which reads GL's RGBA bytes as BGRA.
 * Built into shader model 2 bytecode by compile.sh. */

column_major float4x4 d9_mvp : register(c0);
float4 d9_tc_scale : register(c4);      /* xy the scale, w added to t */
float4 d9_pixel    : register(c5);      /* xy: -1/width, 1/height of the viewport */
float4 d9_color    : register(c6);
float4 d9_tc_plane : register(c7);      /* s is as much more as the position gives in it */

sampler2D d9_texture : register(s0);

struct d9_vs_out
{
	float4 position : POSITION;
	float4 color    : TEXCOORD1;
	float2 texcoord : TEXCOORD0;
};

d9_vs_out d9_place(float3 position, float2 texcoord)
{
	d9_vs_out o;

	o.position     = mul(d9_mvp, float4(position, 1.0));
	o.position.xy += d9_pixel.xy * o.position.w;
	o.texcoord     = texcoord * d9_tc_scale.xy + float2(dot(d9_tc_plane, float4(position, 1.0)), d9_tc_scale.w);
	o.color        = d9_color;
	return o;
}

d9_vs_out vs_main(float3 position : POSITION, float4 color : COLOR0, float2 texcoord : TEXCOORD0)
{
	d9_vs_out o = d9_place(position, texcoord);

	o.color = color.zyxw;
	return o;
}

d9_vs_out vs_const(float3 position : POSITION, float2 texcoord : TEXCOORD0)
{
	return d9_place(position, texcoord);
}

/* a dynamic light over the world VBO, as generic.hlsl's vs_light */
d9_vs_out vs_light(float3 position : POSITION)
{
	d9_vs_out o = d9_place(position, float2(0.0, 0.0));
	float3 dist = d9_tc_scale.xyz - position;

	o.color    = float4(floor(d9_tc_plane.rgb * saturate(2.0 - 2.0 * abs(dist.z) * d9_tc_scale.w)) / 255.0, 1.0);
	o.texcoord = dist.xy * d9_tc_scale.w + 0.5;
	return o;
}

/* a fog volume over the world VBO, as generic.hlsl's vs_fog */
float4 d9_fog_eye  : register(c8);

d9_vs_out vs_fog(float3 position : POSITION)
{
	d9_vs_out o = d9_place(position, float2(0.0, 0.0));
	float depth = dot(d9_tc_plane, float4(position, 1.0));
	float part  = lerp(1.0, depth / max(depth - d9_fog_eye.x, 1.0), d9_fog_eye.y) * step(d9_fog_eye.y, depth);

	o.texcoord = float2(dot(d9_tc_scale, float4(position, 1.0)), 1.0 / 32.0 + 30.0 / 32.0 * part);
	return o;
}

float4 ps_main(float4 color : TEXCOORD1, float2 texcoord : TEXCOORD0) : COLOR0
{
	return tex2D(d9_texture, texcoord) * color;
}

/* a surface of the world VBO, its texture and its lightmap at once, as
 * generic.hlsl's; the lightmap's alpha is 1, so the alpha test is the
 * texture's */
sampler2D d9_lightmap : register(s1);

struct d9_vs_lightmapped_out
{
	float4 position : POSITION;
	float4 color    : TEXCOORD1;
	float2 texcoord : TEXCOORD0;
	float2 lightmap : TEXCOORD2;
};

d9_vs_lightmapped_out vs_lightmapped_const(float3 position : POSITION, float4 texcoords : TEXCOORD0)
{
	d9_vs_out p = d9_place(position, texcoords.xy);
	d9_vs_lightmapped_out o;

	o.position = p.position;
	o.color    = p.color;
	o.texcoord = p.texcoord;
	o.lightmap = texcoords.zw;
	return o;
}

d9_vs_lightmapped_out vs_lightmapped(float3 position : POSITION, float4 color : COLOR0, float4 texcoords : TEXCOORD0)
{
	d9_vs_lightmapped_out o = vs_lightmapped_const(position, texcoords);

	o.color = color.zyxw;
	return o;
}

float4 ps_lightmapped(float4 color : TEXCOORD1, float2 texcoord : TEXCOORD0, float2 lightmap : TEXCOORD2) : COLOR0
{
	return tex2D(d9_texture, texcoord) * color * tex2D(d9_lightmap, lightmap);
}
