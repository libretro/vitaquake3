/* Direct3D 12's motion vector pass, for a frontend's temporal upscaler
 * (tr_upscaler.c): each pixel's vector from where it is to where it was, in
 * halves of normalized device coordinates (y up, as D3D's are).
 * vs_camera / ps_camera: what does not move - one triangle over the view,
 * the depth the frame left taken from this frame's clip space to last
 * frame's through mv_reproject.
 * vs_entity / ps_entity: an entity, placed as generic.hlsl's vs_main
 * places it (the same matrix, the same expression), so the depth test
 * against that depth finds the same surface; and where it was.
 * vs_model and vs_bones: a model where it lies on the GPU, placed as vs_model
 * and vs_bones of generic.hlsl do it, and as it stood last frame. */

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

#ifdef MV_MODELS
/* (only for them: the compiler has the others declare the last buffer too) */
struct mv_model_in
{
	float4 newer      : POSITION0;
	float4 older      : POSITION1;
	float4 newer_then : POSITION2;
	float4 older_then : POSITION3;
	float4 lerps      : MODEL0;     /* how much of each */
};

mv_entity_out vs_model(mv_model_in v)
{
	mv_entity_out o;
	precise float4 position = float4(v.newer.xyz * v.lerps.x + v.older.xyz * v.lerps.y, 1.0);
	precise float4 place    = mul(mv_a, position);

	o.position = place;
	o.now      = place;
	o.then     = mul(mv_b, float4(v.newer_then.xyz * v.lerps.z + v.older_then.xyz * v.lerps.w, 1.0));
	return o;
}

cbuffer mv_bones : register(b1)
{
	float4 mv_rows[3 * 64];
};

cbuffer mv_bones_then : register(b2)
{
	float4 mv_rows_then[3 * 64];
};

struct mv_bones_in
{
	float4 weight0 : WEIGHT0;
	float4 weight1 : WEIGHT1;
	float4 weight2 : WEIGHT2;
	float4 weight3 : WEIGHT3;
	uint4  bones   : BONES0;
};

float3 mv_bone(uint index, float4 v)
{
	uint i = index * 3;

	return float3(dot(mv_rows[i], v), dot(mv_rows[i + 1], v), dot(mv_rows[i + 2], v));
}

float3 mv_bone_then(uint index, float4 v)
{
	uint i = index * 3;

	return float3(dot(mv_rows_then[i], v), dot(mv_rows_then[i + 1], v), dot(mv_rows_then[i + 2], v));
}

mv_entity_out vs_bones(mv_bones_in v)
{
	mv_entity_out o;
	precise float4 position = float4(mv_bone(v.bones.x, v.weight0) + mv_bone(v.bones.y, v.weight1) +
		mv_bone(v.bones.z, v.weight2) + mv_bone(v.bones.w, v.weight3), 1.0);
	precise float4 place    = mul(mv_a, position);

	o.position = place;
	o.now      = place;
	o.then     = mul(mv_b, float4(mv_bone_then(v.bones.x, v.weight0) + mv_bone_then(v.bones.y, v.weight1) +
		mv_bone_then(v.bones.z, v.weight2) + mv_bone_then(v.bones.w, v.weight3), 1.0));
	return o;
}
#endif

float2 ps_entity(mv_entity_out v) : SV_Target
{
	return (v.then.xy / v.then.w - v.now.xy / v.now.w) * 0.5;
}
