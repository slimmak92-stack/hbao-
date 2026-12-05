// fx.hlsl - bloom + depth haze for GTA SA (ps_3_0).
//   VSMain    : fullscreen quad (D3D9 half-pixel offset)
//   PSBright  : half-res scene -> quarter-res bright parts (4 taps, threshold per tap so single hot pixels do not flicker)
//   PSBlur    : 5-tap separable gaussian (9-tap quality through bilinear taps), run horizontal then vertical
//   PSBloom   : blurred glow -> added onto the frame with a SCREEN blend (never clips, never washes out)
//   PSHaze    : INTZ depth -> haze colour with alpha = amount, alpha-blended over the frame

sampler2D sTex : register(s0);

float4 gA  : register(c0);   // bright: xy = source texel, z = threshold | blur: xy = step in uv | haze: x = n*f, y = f, z = f-n, w = strength
float4 gB  : register(c1);   // bloom: rgb = intensity * tint | haze: x = start, y = 1/(end-start), z = sky amount
float4 gC  : register(c2);   // haze: rgb = colour
float4 gRT : register(c8);   // VS only: 1/width, 1/height of the current render target

struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(float2 p : POSITION)
{
	VSOut o;
	o.pos = float4(p.x - gRT.x, p.y + gRT.y, 0, 1);
	o.uv  = p * float2(0.5, -0.5) + 0.5;
	return o;
}

float3 BrightPart(float3 c)
{
	float l = max(c.r, max(c.g, c.b));
	float w = saturate((l - gA.z) / max(min(0.25, 1.0 - gA.z), 0.02));
	w = w * w * (3.0 - 2.0 * w);
	return c * w;
}

float4 PSBright(float2 uv : TEXCOORD0) : COLOR
{
	float2 o = gA.xy;
	float3 s = BrightPart(tex2Dlod(sTex, float4(uv + float2(-o.x, -o.y), 0, 0)).rgb)
	         + BrightPart(tex2Dlod(sTex, float4(uv + float2( o.x, -o.y), 0, 0)).rgb)
	         + BrightPart(tex2Dlod(sTex, float4(uv + float2(-o.x,  o.y), 0, 0)).rgb)
	         + BrightPart(tex2Dlod(sTex, float4(uv + float2( o.x,  o.y), 0, 0)).rgb);
	return float4(s * 0.25, 1);
}

float4 PSBlur(float2 uv : TEXCOORD0) : COLOR
{
	float2 d = gA.xy;
	float3 s = tex2Dlod(sTex, float4(uv, 0, 0)).rgb * 0.2270270270;
	s += (tex2Dlod(sTex, float4(uv + d * 1.3846153846, 0, 0)).rgb + tex2Dlod(sTex, float4(uv - d * 1.3846153846, 0, 0)).rgb) * 0.3162162162;
	s += (tex2Dlod(sTex, float4(uv + d * 3.2307692308, 0, 0)).rgb + tex2Dlod(sTex, float4(uv - d * 3.2307692308, 0, 0)).rgb) * 0.0702702703;
	return float4(s, 1);
}

float4 PSBloom(float2 uv : TEXCOORD0) : COLOR
{
	float3 g = tex2Dlod(sTex, float4(uv, 0, 0)).rgb;      // bilinear upsample of the quarter-res glow
	return float4(saturate(g * gB.rgb), 1);
}

float4 PSHaze(float2 uv : TEXCOORD0) : COLOR
{
	float d = tex2Dlod(sTex, float4(uv, 0, 0)).r;          // INTZ depth, point
	float z = gA.x / (gA.y - d * gA.z);                    // linear view depth
	float t = saturate((z - gB.x) * gB.y);
	t = t * t * (3.0 - 2.0 * t);                           // smooth ramp start -> end
	float a = (d >= 0.9999) ? gB.z : t;                    // sky: its own (usually lower) amount
	return float4(gC.rgb, saturate(a * gA.w));
}
