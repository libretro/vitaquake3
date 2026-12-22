/* Direct3D 12's motion vector pass, for a frontend's temporal upscaler
 * (tr_upscaler.c): each pixel's vector from where it is to where it was, in
 * halves of normalized device coordinates (y up, as D3D's are).
 * vs_camera / ps_camera: what does not move - one triangle over the view,
 * the depth the frame left taken from this frame's clip space to last
 * frame's through mv_reproject.
 * vs_entity / ps_entity: an entity, placed as generic.hlsl's vs_main
 * places it (the same matrix, the same expression), so the depth test
 * against that depth finds the same surface; and where it was. */

cbuffer mv_constants : register(b0)
{
	column_major float4x4 mv_a;      /* camera: reproject; entity: mvp */
	column_major float4x4 mv_b;      /* camera: x y w h of the view in [0]; entity: last frame's mvp */
};

Texture2D<float> mv_depth : register(t0);

float4 vs_camera(uint id : SV_VertexID) : SV_Position
{
	float2 p = float2((id << 1) & 2, id & 2);
	return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float2 ps_camera(float4 pos : SV_Position) : SV_Target
{
	float4 view = mv_b[0];
	float2 ndc  = (pos.xy - view.xy) / view.zw * 2.0 - 1.0;
	float  z    = mv_depth.Load(int3(pos.xy, 0));
	float4 h;

	ndc.y = -ndc.y;
	h = mul(mv_a, float4(ndc, z, 1.0));
	return h.w > 0.0 ? (h.xy / h.w - ndc) * 0.5 : float2(0.0, 0.0);
}

struct mv_entity_out
{
	float4 position : SV_Position;
	float4 now      : TEXCOORD0;
	float4 then     : TEXCOORD1;
};

mv_entity_out vs_entity(float3 position : POSITION)
{
	mv_entity_out o;

	o.position = mul(mv_a, float4(position, 1.0));
	o.now      = o.position;
	o.then     = mul(mv_b, float4(position, 1.0));
	return o;
}

float2 ps_entity(mv_entity_out v) : SV_Target
{
	return (v.then.xy / v.then.w - v.now.xy / v.now.w) * 0.5;
}
