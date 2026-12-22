// fx.hlsl - contrast (from SkyGfx contrastPS) and bloom (from SkyGfx radiosity bright pass + blur).
//   VSMain     : fullscreen quad
//   PSContrast : scene copy -> backbuffer, rgb*mult + add
//   PSBright   : scene copy -> quarter-res target, keeps only bright pixels
//   PSBlur     : 9-tap gaussian, direction in gP.xy (1/w,0 or 0,1/h)
//   PSAdd      : blurred bloom, drawn additively over the backbuffer

sampler2D sTex : register(s0);
float4 gP  : register(c0);   // PSBlur: xy = texel step.  PSBright: x = threshold, y = intensity.
float4 gC  : register(c1);   // PSContrast: x = mult, y = add.  PSAdd: x = strength
float4 gRT : register(c8);   // VS only: 1/width, 1/height (D3D9 half-pixel offset)

struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(float2 p : POSITION)
{
	VSOut o;
	o.pos = float4(p.x - gRT.x, p.y + gRT.y, 0, 1);
	o.uv  = p * float2(0.5, -0.5) + 0.5;
	return o;
}

float4 PSContrast(float2 uv : TEXCOORD0) : COLOR
{
	float3 c = tex2D(sTex, uv).rgb;
	return float4(saturate(c * gC.x + gC.y), 1);
}

float4 PSBright(float2 uv : TEXCOORD0) : COLOR
{
	float3 c = tex2D(sTex, uv).rgb;
	float l = max(c.r, max(c.g, c.b));
	float k = saturate((l - gP.x) / max(1.0 - gP.x, 1e-3));
	return float4(c * k * gP.y, 1);
}

float4 PSBlur(float2 uv : TEXCOORD0) : COLOR
{
	static const float w[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
	float3 c = tex2D(sTex, uv).rgb * w[0];
	for(int i = 1; i < 5; i++){
		float2 o = gP.xy * i;
		c += tex2D(sTex, uv + o).rgb * w[i];
		c += tex2D(sTex, uv - o).rgb * w[i];
	}
	return float4(c, 1);
}

float4 PSAdd(float2 uv : TEXCOORD0) : COLOR
{
	return float4(tex2D(sTex, uv).rgb * gC.x, 1);
}

// 10 samples along one direction (SkyGfx blurPS). gP.xy = total span in uv. gC.x = how much replaces the frame.
float4 PSSoft(float2 uv : TEXCOORD0) : COLOR
{
	float3 c = 0;
	for(int i = 0; i < 10; i++)
		c += tex2D(sTex, uv + gP.xy * (i / 9.0 - 0.5)).rgb;
	return float4(c / 10.0, gC.x);
}

// PS2 colour filter blur: a shifted copy blended on top. gP.xy = shift in uv, gC.x = opacity.
float4 PSGhost(float2 uv : TEXCOORD0) : COLOR
{
	return float4(tex2D(sTex, uv + gP.xy).rgb, gC.x);
}

// SkyGfx PS2 colour filter: frame * col1 * 2, plus a shifted copy * col2 * 2 added with col2's alpha.
// gP = blur offsets in uv: x = left, y = right, z = top, w = bottom.  gC = col1,  register c2 = col2.
float4 gCol2 : register(c2);
float4 PSPs2(float2 uv : TEXCOORD0) : COLOR
{
	float2 off = float2(lerp(gP.x, gP.y, uv.x), lerp(gP.z, gP.w, uv.y));
	float3 base  = saturate(tex2D(sTex, uv).rgb       * gC.rgb    * 2.0);
	float3 ghost = saturate(tex2D(sTex, uv + off).rgb * gCol2.rgb * 2.0);
	return float4(saturate(base + ghost * gCol2.a), 1);
}
