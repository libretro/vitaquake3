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

/* a model where it lies on the GPU, as generic.hlsl's vs_model; what comes with
 * a draw is in constants. The positions are whole numbers here, and D3DCOLOR
 * has the bytes 4 to 7 of a vertex as z, y, x and w. */
float4 d9_model[9] : register(c9);

float3 d9_model_normal(float4 angles)
{
	float2 s, c;

	sincos(angles.x * (255.0 / 256.0 * 6.2831853) - 3.14159265, s.x, c.x);
	sincos(angles.w * (255.0 / 256.0 * 6.2831853) - 3.14159265, s.y, c.y);
	return float3(c.y * s.x, s.y * s.x, -c.x);
}

float4 d9_model_position(float4 newer, float4 older)
{
	return float4(newer.xyz * d9_model[0].x + older.xyz * d9_model[0].y, 1.0);
}

d9_vs_out d9_model_place(float4 position)
{
	d9_vs_out o;

	o.position     = mul(d9_mvp, position);
	o.position.xy += d9_pixel.xy * o.position.w;
	o.color        = d9_model[1];
	o.texcoord     = 0.0;
	return o;
}

/* the light, the shine and the coordinates, the same for both kinds */
d9_vs_out d9_model_shade(float4 position, float3 normal, float2 texcoord)
{
	d9_vs_out o     = d9_model_place(position);
	float3 eye    = normalize(d9_model[4].xyz - position.xyz);
	float3 light  = normalize(d9_model[5].xyz - position.xyz * (1.0 - d9_model[5].w));
	float  shine  = max(dot(normal * (2.0 * dot(normal, light)) - light, eye), 0.0);
	float3 mirror = normal * (2.0 * dot(normal, eye)) - eye;
	float3 st     = float3(lerp(texcoord, float2(0.5 + 0.5 * mirror.y, 0.5 - 0.5 * mirror.z), d9_model[3].w), 1.0);

	shine *= shine;
	shine *= shine;
	o.color    = float4(min(d9_model[1].rgb + d9_model[2].rgb * max(dot(normal, d9_model[3].xyz), 0.0), 1.0),
		lerp(d9_model[1].a, min(shine, 1.0), d9_model[2].w));
	o.texcoord = float2(dot(d9_model[6].xyz, st) + dot(d9_model[8], position), dot(d9_model[7].xyz, st));
	return o;
}

d9_vs_out vs_model(float4 newer : POSITION0, float4 newer_angles : COLOR0, float2 texcoord : TEXCOORD0,
	float4 older : POSITION1, float4 older_angles : COLOR1)
{
	float4 position = d9_model_position(newer, older);
	float3 normal = normalize(d9_model_normal(newer_angles) * d9_model[0].z +
		d9_model_normal(older_angles) * d9_model[0].w);

	return d9_model_shade(position, normal, texcoord);
}

/* the fog volume over it */
d9_vs_out d9_model_fog(float4 position)
{
	d9_vs_out o     = d9_model_place(position);
	float depth = dot(d9_model[7], position);
	float part  = lerp(1.0, depth / max(depth - d9_model[4].x, 1.0), d9_model[4].y) * step(d9_model[4].y, depth);

	o.texcoord = float2(dot(d9_model[6], position), 1.0 / 32.0 + 30.0 / 32.0 * part);
	return o;
}

d9_vs_out vs_model_fog(float4 newer : POSITION0, float4 older : POSITION1)
{
	return d9_model_fog(d9_model_position(newer, older));
}

/* one whose vertexes bones move, as generic.hlsl's vs_bones; which they are is
 * a D3DCOLOR too */
float4 d9_bones[192] : register(c18);

float3 d9_bone(float index, float4 v)
{
	int i = index * 765.0 + 0.5;

	return float3(dot(d9_bones[i], v), dot(d9_bones[i + 1], v), dot(d9_bones[i + 2], v));
}

float4 d9_bones_position(float4 weight0, float4 weight1, float4 weight2, float4 weight3, float4 bones)
{
	return float4(d9_bone(bones.z, weight0) + d9_bone(bones.y, weight1) + d9_bone(bones.x, weight2) +
		d9_bone(bones.w, weight3), 1.0);
}

d9_vs_out vs_bones(float4 weight0 : POSITION0, float4 weight1 : TEXCOORD1, float4 weight2 : TEXCOORD2,
	float4 weight3 : TEXCOORD3, float3 normal : NORMAL0, float2 texcoord : TEXCOORD0, float4 bones : COLOR0)
{
	/* the first bone's, or with d9_model[0].x 1 all of them's */
	float4 facing = float4(normal, 0.0);
	float3 turned = d9_bone(bones.z, facing) * lerp(1.0, weight0.w, d9_model[0].x) +
		(d9_bone(bones.y, facing) * weight1.w + d9_bone(bones.x, facing) * weight2.w +
		d9_bone(bones.w, facing) * weight3.w) * d9_model[0].x;

	return d9_model_shade(d9_bones_position(weight0, weight1, weight2, weight3, bones), turned, texcoord);
}

d9_vs_out vs_bones_fog(float4 weight0 : POSITION0, float4 weight1 : TEXCOORD1, float4 weight2 : TEXCOORD2,
	float4 weight3 : TEXCOORD3, float4 bones : COLOR0)
{
	return d9_model_fog(d9_bones_position(weight0, weight1, weight2, weight3, bones));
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
