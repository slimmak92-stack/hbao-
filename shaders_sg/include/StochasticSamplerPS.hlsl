// Stochastic texture sampling (triangle grid, after Heitz/Deliot), as used by SkyGfx, made stable for ps_2_a.

// Random offset per grid vertex. The old sin()*43758 hash turned tiny float errors in the vertex id into a
// totally different offset on the two sides of a triangle edge (hard squares). This one is linear, so a tiny
// error stays tiny, and frac() wrapping is harmless because the texture repeats.
float2 hash2D2D(float2 s)
{
	s = floor(s + 0.5);
	return frac(float2(dot(s, float2(0.7548777, 0.5698403)),
	                   dot(s, float2(0.4301597, 0.8191725))));
}

//stochastic sampling
float4 tex2DStochastic(sampler2D tex, float2 UV)
{
	// uv in triangular grid space, scaled by about 2*sqrt(3)
	float2 skewUV = mul(float2x2(1.0, 0.0, -0.57735027, 1.15470054), UV * 3.464);

	float2 vxID = floor(skewUV);
	float3 barry = float3(frac(skewUV), 0);
	barry.z = 1.0 - barry.x - barry.y;

	// xyz = verts 0..2, row 3 = blend weights
	float4x3 BW_vx = (barry.z > 0) ?
		float4x3(float3(vxID, 0), float3(vxID + float2(0, 1), 0), float3(vxID + float2(1, 0), 0), barry.zyx) :
		float4x3(float3(vxID + float2(1, 1), 0), float3(vxID + float2(1, 0), 0), float3(vxID + float2(0, 1), 0),
		         float3(-barry.z, 1.0 - barry.y, 1.0 - barry.x));

	// steeper weights: less washed-out mixing in the middle, still continuous
	float3 w = BW_vx[3] * BW_vx[3];
	w *= w;
	w /= (w.x + w.y + w.z);

	float2 dx = ddx(UV);
	float2 dy = ddy(UV);

	return tex2D(tex, UV + hash2D2D(BW_vx[0].xy), dx, dy) * w.x +
	       tex2D(tex, UV + hash2D2D(BW_vx[1].xy), dx, dy) * w.y +
	       tex2D(tex, UV + hash2D2D(BW_vx[2].xy), dx, dy) * w.z;
}
