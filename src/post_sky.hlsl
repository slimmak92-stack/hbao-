// post_sky.hlsl - sky panorama (skybox.fx of the CM Otimizacao resource) as a depth-masked post pass.
// The MTA script drew a sphere at 0.97 * far with depth test; here every pixel whose linear depth is beyond
// gCam0.w * far is replaced by the panorama. Scene copy in s0, INTZ depth in s1, panoramas in s2 / s3.
//   VSMain : fullscreen quad (same as post_sharpen.hlsl)
//   PSSky  : sky replacement

sampler2D sScene : register(s0);
sampler2D sDepth : register(s1);
sampler2D sSkyA  : register(s2);   // current panorama
sampler2D sSkyB  : register(s3);   // previous panorama (cross-fade)

float4 gCam0 : register(c0);       // xyz = camera right * viewWindow.x, w = sky start (fraction of far)
float4 gCam1 : register(c1);       // xyz = camera up    * viewWindow.y, w = cross-fade mix (1 = current only)
float4 gCam2 : register(c2);       // xyz = camera forward,              w = brightness
float4 gProj : register(c3);       // x = near*far, y = far, z = far-near, w = panorama mip level
float4 gRT   : register(c8);       // VS only: 1/width, 1/height

struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(float2 p : POSITION)
{
	VSOut o;
	o.pos = float4(p.x - gRT.x, p.y + gRT.y, 0, 1);
	o.uv  = p * float2(0.5, -0.5) + 0.5;
	return o;
}

// Sphere mapping as in the MTA mesh: v = angle from +Z / pi (top = zenith), u = atan2(y, x) / 2pi
float4 PSSky(float2 uv : TEXCOORD0) : COLOR
{
	float3 scene = tex2Dlod(sScene, float4(uv, 0, 0)).rgb;

	float d   = tex2Dlod(sDepth, float4(uv, 0, 0)).r;
	float lin = gProj.x / (gProj.y - d * gProj.z);          // same linearisation as ssao.hlsl
	if (lin < gCam0.w * gProj.y)
		return float4(scene, 1.0);

	float2 n = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	float3 dir = normalize(gCam2.xyz + n.x * gCam0.xyz + n.y * gCam1.xyz);

	float u = frac(atan2(dir.y, dir.x) / 6.28318530718);
	float v = acos(clamp(dir.z, -1.0, 1.0)) / 3.14159265359;

	float3 a = tex2Dlod(sSkyA, float4(u, v, 0, gProj.w)).rgb;
	float3 b = tex2Dlod(sSkyB, float4(u, v, 0, gProj.w)).rgb;
	return float4(saturate(lerp(b, a, gCam1.w) * gCam2.w), 1.0);
}
