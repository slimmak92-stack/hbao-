// post_fx.hlsl - the CM Otimizacao panel shaders (filtro.fx, esticar.fx, skybox.fx) as D3D9 post passes.
//   VSMain    : fullscreen quad (half-pixel offset, same as post_sharpen.hlsl)
//   PSGrade   : filtro.fx v3 - saturation / vibrance / contrast / sharpen / clarity / glow / tint / warmth / vignette
//   PSStretch : esticar.fx   - horizontal bicubic (Keys) stretch + crisp mask, resampled from a copy of the frame
//   PSSky     : skybox.fx    - the MTA script drew a sphere at 0.97 * far with depth test; here the same panorama
//                              replaces every pixel whose linear depth is beyond gSkyCam0.w * far (INTZ depth).
// All three read a copy of the finished frame in s0 and write over the real frame.

sampler2D sScene : register(s0);   // copy of the frame
sampler2D sDepth : register(s1);   // INTZ depth (sky pass only, point)
sampler2D sSkyA  : register(s2);   // panorama, current
sampler2D sSkyB  : register(s3);   // panorama, previous (cross-fade)

float4 gTex  : register(c0);       // x = 1/w, y = 1/h, z = w, w = h            (all passes)

// grade (filtro.fx names in brackets)
float4 gG0   : register(c1);       // x = Saturation, y = Contrast, z = Brightness, w = Vibrance
float4 gG1   : register(c2);       // x = Warmth, y = Sharpen, z = Clarity, w = Glow
float4 gG2   : register(c3);       // x = Tint, y = Vignette

// stretch (esticar.fx)
float4 gS0   : register(c1);       // x = Sharp, y = Crisp, z = x0 (left edge of the stretched image, px), w = drawW (px)

// sky
float4 gSkyCam0 : register(c1);    // xyz = camera right * viewWindow.x, w = sky start (fraction of far)
float4 gSkyCam1 : register(c2);    // xyz = camera up    * viewWindow.y, w = cross-fade mix (1 = A only)
float4 gSkyCam2 : register(c3);    // xyz = camera forward,              w = brightness
float4 gSkyProj : register(c4);    // x = near*far, y = far, z = far-near, w = panorama mip bias (log2 texels per pixel)

float4 gRT   : register(c8);       // VS only: 1/width, 1/height of the render target

struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(float2 p : POSITION)
{
	VSOut o;
	o.pos = float4(p.x - gRT.x, p.y + gRT.y, 0, 1);
	o.uv  = p * float2(0.5, -0.5) + 0.5;
	return o;
}

// ---------------------------------------------------------------- filtro.fx v3
float4 PSGrade(float2 uv : TEXCOORD0) : COLOR
{
	float2 TexelSize = gTex.xy;
	float2 o = TexelSize * 1.6;
	float2 w = TexelSize * 4.5;

	float3 c = tex2D(sScene, uv).rgb;

	float3 b = tex2D(sScene, uv + float2(o.x, 0)).rgb
	         + tex2D(sScene, uv - float2(o.x, 0)).rgb
	         + tex2D(sScene, uv + float2(0, o.y)).rgb
	         + tex2D(sScene, uv - float2(0, o.y)).rgb;
	b *= 0.25;

	float3 g = tex2D(sScene, uv + float2( w.x,  w.y)).rgb
	         + tex2D(sScene, uv + float2(-w.x,  w.y)).rgb
	         + tex2D(sScene, uv + float2( w.x, -w.y)).rgb
	         + tex2D(sScene, uv + float2(-w.x, -w.y)).rgb;
	g *= 0.25;

	float Saturation = gG0.x, Contrast = gG0.y, Brightness = gG0.z, Vibrance = gG0.w;
	float Warmth = gG1.x, Sharpen = gG1.y, Clarity = gG1.z, Glow = gG1.w;
	float Tint = gG2.x, Vignette = gG2.y;

	float3 rgb = c + (c - b) * Sharpen + (c - g) * Clarity;
	rgb += (max(b - 0.62, 0.0) + max(g - 0.58, 0.0) * 0.5) * Glow;

	float luma = dot(rgb, float3(0.299, 0.587, 0.114));
	float spread = max(rgb.r, max(rgb.g, rgb.b)) - min(rgb.r, min(rgb.g, rgb.b));
	rgb = lerp(float3(luma, luma, luma), rgb, Saturation + Vibrance * (1.0 - spread));

	rgb = (rgb - 0.5) * Contrast + 0.5 + Brightness;

	float l = saturate(luma);
	rgb += Tint * ((1.0 - l) * float3(-0.020, 0.010, 0.035) + l * float3(0.035, 0.012, -0.030));
	rgb += float3(Warmth, Warmth * 0.35, -Warmth);

	float2 d = uv - 0.5;
	rgb *= 1.0 - Vignette * dot(d, d) * 2.0;

	return float4(saturate(rgb), 1.0);
}

// ---------------------------------------------------------------- esticar.fx
// In MTA the shader ran on a quad covering [x0, x0 + drawW] with uv 0..1 across it. Here the quad is the whole
// screen, so the source u is rebuilt from the screen pixel: u = (screenX - x0) / drawW.
float4 PSStretch(float2 uvs : TEXCOORD0) : COLOR
{
	float2 TexelSize = gTex.xy;
	float Sharp = gS0.x;
	float Crisp = gS0.y;

	float2 uv = float2((uvs.x * gTex.z - gS0.z) / gS0.w, uvs.y);

	float px   = uv.x / TexelSize.x - 0.5;
	float base = floor(px);
	float f    = px - base;

	float4 d  = float4(1.0 + f, f, 1.0 - f, 2.0 - f);
	float4 d2 = d * d;
	float4 d3 = d2 * d;
	float4 inner = (Sharp + 2.0) * d3 - (Sharp + 3.0) * d2 + 1.0;
	float4 outer = Sharp * d3 - 5.0 * Sharp * d2 + 8.0 * Sharp * d - 4.0 * Sharp;
	float4 w = float4(outer.x, inner.y, inner.z, outer.w);

	float x0 = (base - 0.5) * TexelSize.x;

	float3 c = tex2D(sScene, float2(x0,                     uv.y)).rgb * w.x
	         + tex2D(sScene, float2(x0 + TexelSize.x,       uv.y)).rgb * w.y
	         + tex2D(sScene, float2(x0 + 2.0 * TexelSize.x, uv.y)).rgb * w.z
	         + tex2D(sScene, float2(x0 + 3.0 * TexelSize.x, uv.y)).rgb * w.w;

	float3 s1 = tex2D(sScene, float2(x0 + TexelSize.x,       uv.y)).rgb;
	float3 s2 = tex2D(sScene, float2(x0 + 2.0 * TexelSize.x, uv.y)).rgb;
	float3 lo = (s1 + s2) * 0.5;
	c = c + Crisp * (c - lo);
	c = clamp(c, min(s1, s2), max(s1, s2));

	return float4(saturate(c), 1.0);
}

// ---------------------------------------------------------------- skybox.fx
// Sphere mapping copied from the MTA mesh: theta = angle from +Z (v = theta / pi), phi = atan2(y, x) (u = phi / 2pi),
// panorama top = zenith, middle = horizon.
float4 PSSky(float2 uv : TEXCOORD0) : COLOR
{
	float3 scene = tex2Dlod(sScene, float4(uv, 0, 0)).rgb;

	float d   = tex2Dlod(sDepth, float4(uv, 0, 0)).r;
	float lin = gSkyProj.x / (gSkyProj.y - d * gSkyProj.z);        // z = n*f / (f - d*(f-n)), same as ssao.hlsl
	if (lin < gSkyCam0.w * gSkyProj.y)
		return float4(scene, 1.0);

	float2 n = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	float3 dir = normalize(gSkyCam2.xyz + n.x * gSkyCam0.xyz + n.y * gSkyCam1.xyz);

	float u = frac(atan2(dir.y, dir.x) / 6.28318530718);
	float v = acos(clamp(dir.z, -1.0, 1.0)) / 3.14159265359;
	float lod = max(gSkyProj.w, 0.0);

	float3 a = tex2Dlod(sSkyA, float4(u, v, 0, lod)).rgb;
	float3 b = tex2Dlod(sSkyB, float4(u, v, 0, lod)).rgb;
	return float4(saturate(lerp(b, a, gSkyCam1.w) * gSkyCam2.w), 1.0);
}
