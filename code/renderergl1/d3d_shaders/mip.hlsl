/* Direct3D 12 backend of renderergl1: one mip level from the one above,
 * bilinear at each texel's centre - the 2x2 box glGenerateMipmap and
 * Vulkan's linear blit make. Built into DXIL (and DXBC for the test
 * build) by compile.sh. */

Texture2D<float4>          hwr_mip_src     : register(t0);
RWTexture2D<unorm float4>  hwr_mip_dst     : register(u0);
SamplerState               hwr_mip_sampler : register(s0);

cbuffer hwr_mip_constants : register(b0)
{
	float2 hwr_mip_texel;	/* 1 / the level's size */
};

[numthreads(8, 8, 1)]
void cs_main(uint3 id : SV_DispatchThreadID)
{
	uint w, h;

	hwr_mip_dst.GetDimensions(w, h);
	if (id.x >= w || id.y >= h)
		return;
	hwr_mip_dst[id.xy] = hwr_mip_src.SampleLevel(hwr_mip_sampler, (float2(id.xy) + 0.5) * hwr_mip_texel, 0);
}
