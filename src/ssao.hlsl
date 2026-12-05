// ssao.hlsl - port of NVIDIA HBAO+ 3.1 (GFSDK_SSAO) to D3D9 / ps_3_0, for GTA SA (depth only).
//
// What is taken 1:1 from NVIDIA's shaders (CoarseAO_PS / Blur_Common / ReinterleaveAO_PS / RandomTexture):
//   * AO per sample   = saturate(N.V - bias) * falloff(|V|^2 / R^2), SUMMED (no max-horizon)
//   * 8 directions x 4 steps, step = (radiusPx/4)/(steps+1) in quarter-res units, samples on a
//     4-pixel lattice (the deinterleaved-slice lattice), random start jitter inside the first step
//   * the 1st step feeds the small-scale AO, steps 2..4 the large-scale AO
//   * 4x4 random rotation/jitter table (the SDK's own Mersenne-Twister numbers), sRand
//   * cross-bilateral blur with depth-slope compensation, pow(AO, power) AFTER the blur
// D3D9 has no texture arrays / geometry shaders, so instead of 16 deinterleaved slices every pixel
// samples the same lattice directly. Quality 0/1 run at half resolution, quality 2 at full resolution.
//
//   VSMain  : fullscreen quad
//   PSAO    : AO (+ linear depth packed in G, view normal xy in BA), at AO resolution
//   PSBlur  : cross-bilateral blur, 5 taps, run twice (horizontal, vertical)
//   PSComp  : depth/normal-aware upsample, pow(power), AO floor, dither, MULTIPLIED onto the backbuffer
//
// Stored AO in sAO.R is the RAW visibility (1 = open, 0 = fully occluded). The AO floor is applied only
// in PSComp, after pow(power), so the final value can never drop below AO_FLOOR.

sampler2D sDepth : register(s0);   // INTZ depth texture (point)
sampler2D sAO    : register(s1);   // AO target: R = ao, G = linear depth, BA = view normal xy (point)
sampler2D sRand  : register(s2);   // 4x4 jitter table: R = rotation fraction r1, G = start jitter r2 (point, wrap)

float4 gProj : register(c0);   // x = near*far, y = far, z = far-near, w = radius (world units)
float4 gView : register(c1);   // x = viewWindow.x (tan half fov x), y = viewWindow.y, z = 1/fullW, w = 1/fullH
float4 gCfg  : register(c2);   // x = normal-match exponent, y = blur sharpness, z = max radius (full-res px), w = fade distance
float4 gCfg2 : register(c3);   // x = power, y = 1/aoW, z = 1/aoH, w = AO texel size in full-res px (1 or 2)
float4 gDir  : register(c4);   // blur step in uv units (one AO texel along X or Y)
float4 gCfg3 : register(c5);   // x = small-scale amount, y = large-scale amount, z = -1/R^2, w = NDotV bias
float4 gRT   : register(c8);   // VS only: 1/width, 1/height of the current render target

#ifndef NDIR
#define NDIR 8
#endif
#ifndef NSTEP
#define NSTEP 4
#endif

// ---- Look tuning (overcast) ---------------------------------------------------------------
// Final AO never goes darker than this (1 = no AO, 0 = black). Applied AFTER pow(power).
#ifndef AO_FLOOR
#define AO_FLOOR 0.15
#endif
// Width of the distance fade as a fraction of fadeDistance: AO fades out over the last
// FADE_BAND * fadeDistance (0.35 = narrow, 0.55 = wide and soft).
#ifndef FADE_BAND
#define FADE_BAND 0.55
#endif
// Depth tolerance of the upsample, relative to depth (was 0.0004). Bigger = softer, still no sky bleed.
#ifndef COMP_DEPTH_REL
#define COMP_DEPTH_REL 0.0009
#endif

struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(float2 p : POSITION)
{
	VSOut o;
	o.pos = float4(p.x - gRT.x, p.y + gRT.y, 0, 1);      // D3D9 half-pixel offset
	o.uv  = p * float2(0.5, -0.5) + 0.5;
	return o;
}

float LinZ(float2 uv)
{
	float d = tex2Dlod(sDepth, float4(uv, 0, 0)).r;
	return gProj.x / (gProj.y - d * gProj.z);             // z = n*f / (f - d*(f-n))
}

float3 ViewPos(float2 uv, float z)
{
	return float3((uv.x * 2 - 1) * gView.x * z,
	              (1 - uv.y * 2) * gView.y * z,
	              z);
}

// Depth is point sampled, so every position MUST be snapped to a full-res pixel centre before it is
// paired with a depth value (otherwise position and depth disagree by up to half a pixel).
// Only needed once per pixel: the march below moves in whole 4 px steps from a pixel centre, so its
// sample positions are already pixel centres.
float2 SnapUV(float2 uv)
{
	return (floor(uv / gView.zw) + 0.5) * gView.zw;
}

// view normal packed as xy (z = -sqrt(1-x^2-y^2), it always faces the camera)
float3 DecodeN(float2 xy)
{
	return float3(xy, -sqrt(saturate(1.0 - dot(xy, xy))));
}

// How much two surfaces count as the same surface. The blur and the upsample use it next to depth,
// because the ground beside a leg is at almost the SAME depth as the leg but faces another way:
// without it the leg's AO leaks into the ground (light fringe) and the foot shadow onto the leg.
float NormalWeight(float3 A, float3 B)
{
	// exponent (gCfg.x, "normalPower" in the ini): high = strict (cleanest silhouettes, but low-poly models
	// like peds break into hard facets); low = smooth (peds smooth, a faint fringe can return at silhouettes)
	return pow(saturate(dot(A, B)), gCfg.x) + 0.002;
}

// ---- NVIDIA ReconstructNormal_Common.hlsl ----
float3 MinDiff(float3 P, float3 Pr, float3 Pl)
{
	float3 V1 = Pr - P;
	float3 V2 = P - Pl;
	return (dot(V1, V1) < dot(V2, V2)) ? V1 : V2;
}

// View-space normal from depth (cross of the smaller difference on each axis), facing the camera.
// uv must be a full-res pixel centre. Used by PSAO and PSComp so both see the same normal.
float3 ReconstructNormal(float2 uv, float3 P)
{
	float2 tx = float2(gView.z, 0);
	float2 ty = float2(0, gView.w);
	float3 Pr = ViewPos(uv + tx, LinZ(uv + tx));
	float3 Pl = ViewPos(uv - tx, LinZ(uv - tx));
	float3 Pd = ViewPos(uv + ty, LinZ(uv + ty));
	float3 Pu = ViewPos(uv - ty, LinZ(uv - ty));
	float3 N  = normalize(cross(MinDiff(P, Pr, Pl), MinDiff(P, Pd, Pu)) + 1e-8);
	return (dot(N, P) > 0) ? -N : N;
}

// ---- GTAO (Jimenez 2016) helpers ----
float FastAcos(float x)
{
	float ax = abs(clamp(x, -1.0, 1.0));
	float res = -0.156583 * ax + 1.5707963;
	res *= sqrt(1.0 - ax);
	return (x >= 0.0) ? res : (3.14159265 - res);
}

float IntegrateArc(float h1, float h2, float n)
{
	float cosN = cos(n);
	float sinN = sin(n);
	return 0.25 * (-cos(2.0 * h1 - n) + cosN + 2.0 * h1 * sinN)
	     + 0.25 * (-cos(2.0 * h2 - n) + cosN + 2.0 * h2 * sinN);
}

// ---- NVIDIA CoarseAO_PS.hlsl: ComputeAO ----
float ComputeAO(float3 P, float3 N, float3 S)
{
	float3 V = S - P;
	float VdotV = dot(V, V);
	float NdotV = dot(N, V) * rsqrt(max(VdotV, 1e-6));
	// Smoothstep falloff instead of NVIDIA's linear saturate(1 - |V|^2/R^2): the tail goes to 0 gently,
	// far samples at the edge of the radius add almost nothing (no hard AO rim, no dark blobs).
	float f = saturate(VdotV * gCfg3.z + 1.0);
	f = f * f * (3.0 - 2.0 * f);
	return saturate(NdotV - gCfg3.w) * f;                                // cosine term * smooth falloff
}

// One lattice tap. Taps that fall outside the screen contribute nothing: clamped addressing would
// otherwise repeat the edge depth and fake occluders along the screen border.
float TapAO(float3 P, float3 N, float2 suv)
{
	float3 S = ViewPos(suv, LinZ(suv));
	float2 o = abs(suv - 0.5);
	float inside = (max(o.x, o.y) < 0.5) ? 1.0 : 0.0;
	return ComputeAO(P, N, S) * inside;
}

// ------------------------------------------------------------------------------------
float4 PSAO(float2 uv : TEXCOORD0) : COLOR
{
	// representative full-res pixel of this AO texel (exact pixel centre)
	float scale = gCfg2.w;
	uv = SnapUV(uv - (scale - 1.0) * 0.5 * gView.zw);
	float d0 = tex2Dlod(sDepth, float4(uv, 0, 0)).r;

	// Half-res: the AO texel stands for a 2x2 block. Use the NEAREST pixel of the block, so thin
	// foreground things (poles, wires, fences) are not missed by the half-res grid.
	[branch] if (scale > 1.5)
	{
		float2 tx1 = float2(gView.z, 0);
		float2 ty1 = float2(0, gView.w);
		float dB = tex2Dlod(sDepth, float4(uv + tx1, 0, 0)).r;
		float dC = tex2Dlod(sDepth, float4(uv + ty1, 0, 0)).r;
		float dD = tex2Dlod(sDepth, float4(uv + tx1 + ty1, 0, 0)).r;
		float dm = min(min(d0, dB), min(dC, dD));
		float2 pick = uv;
		if(dm == dB)      pick = uv + tx1;
		else if(dm == dC) pick = uv + ty1;
		else if(dm == dD) pick = uv + tx1 + ty1;
		d0 = dm;
		uv = pick;
	}

	float zc  = gProj.x / (gProj.y - d0 * gProj.z);
	float zs0 = min(zc, 60000.0);                              // what the blur passes see as depth
	float rPx = gProj.w / (2.0 * gView.x * zc) / gView.z;      // AO radius in full-res pixels

	// early-out: sky, beyond the fade distance, or a footprint smaller than the first lattice step (4 px)
	[branch] if (d0 >= 0.9999 || zc > gCfg.w || rPx < 4.0)
		return float4(1, zs0, 0, 0);
	rPx = min(rPx, gCfg.z);

	float3 P = ViewPos(uv, zc);
	float3 N = ReconstructNormal(uv, P);

	// per-pixel jitter from the 4x4 table (NVIDIA RandomTexture): x = rotation fraction, y = start jitter
	float2 apix = floor(uv / gCfg2.yz);
	float2 rnd  = tex2Dlod(sRand, float4((fmod(apix, 4.0) + 0.5) * 0.25, 0, 0)).rg;

	// distance LOD: beyond half the fade distance only half the directions (small on screen, already fading)
	float nd = (zc > gCfg.w * 0.5) ? max(2.0, floor(NDIR * 0.5 + 0.5)) : (float)NDIR;

	// step size in QUARTER-res pixel units, like NVIDIA ((radiusPixels / 4) / (NUM_STEPS + 1))
	float  stepQ  = (rPx * 0.25) / (NSTEP + 1.0);
	float2 texel4 = 4.0 * gView.zw;                             // one lattice cell (4 full-res px) in uv
	float  alpha  = 6.2831853 / nd;
	float  theta  = alpha * rnd.x;                              // random rotation within one direction sector

	// Directions by incremental rotation: 2 sincos in total instead of one cos+sin per direction.
	float sa, ca, st, ct;
	sincos(alpha, sa, ca);
	sincos(theta, st, ct);
	float2 dir = float2(ct, st);

	float3 V = normalize(-P);
	float visibility = 0.0;

	[unroll] for (int i = 0; i < NDIR; i++)
	{
	  [branch] if (i < nd)
	  {
		float3 sliceDir = float3(dir.x, -dir.y, 0.0);
		float3 orthoDir = sliceDir - dot(sliceDir, V) * V;
		float3 axis     = normalize(cross(sliceDir, V));
		float3 projN    = N - axis * dot(N, axis);
		float  projNLen = length(projN);
		float  cosN     = clamp(dot(projN, V) / max(projNLen, 1e-5), -1.0, 1.0);
		float  n        = sign(dot(projN, orthoDir)) * FastAcos(cosN);

		float maxCos1 = cos(n - 1.5707963);
		float maxCos2 = cos(n + 1.5707963);

		float ray = rnd.y * stepQ + 1.0;
		[unroll] for (int j = 0; j < NSTEP; j++)
		{
			float2 suv1 = uv + round(ray * dir) * texel4;
			float2 suv2 = uv - round(ray * dir) * texel4;
			if (max(abs(suv1.x - 0.5), abs(suv1.y - 0.5)) < 0.5)
			{
				float3 D1 = ViewPos(suv1, LinZ(suv1)) - P;
				float  l1 = dot(D1, D1);
				float  f1 = saturate(l1 * gCfg3.z + 1.0);
				float  c1 = dot(D1, V) * rsqrt(max(l1, 1e-6));
				maxCos1 = max(maxCos1, lerp(maxCos1, c1, f1));
			}
			if (max(abs(suv2.x - 0.5), abs(suv2.y - 0.5)) < 0.5)
			{
				float3 D2 = ViewPos(suv2, LinZ(suv2)) - P;
				float  l2 = dot(D2, D2);
				float  f2 = saturate(l2 * gCfg3.z + 1.0);
				float  c2 = dot(D2, V) * rsqrt(max(l2, 1e-6));
				maxCos2 = max(maxCos2, lerp(maxCos2, c2, f2));
			}
			ray += stepQ;
		}

		float h1 = n + max(-FastAcos(maxCos1) - n, -1.5707963);
		float h2 = n + min( FastAcos(maxCos2) - n,  1.5707963);
		visibility += projNLen * IntegrateArc(h1, h2, n);
	  }
	  dir = float2(dir.x * ca - dir.y * sa, dir.x * sa + dir.y * ca);
	}

	float ao = saturate(1.0 - visibility / nd);

	// distance fade over the last FADE_BAND of the fade distance, smoothstepped: no visible edge of the AO range
	float fade = saturate((gCfg.w - zc) / (gCfg.w * FADE_BAND));
	fade = fade * fade * (3.0 - 2.0 * fade);
	float occ = saturate(ao * 2.0) * fade;                      // NVIDIA: saturate(1 - AO*2)
	return float4(1.0 - occ, zs0, N.xy);                        // raw visibility; floor + power come in PSComp
}

// ------------------------------------------------------------------------------------
// NVIDIA Blur_Common.hlsl: cross-bilateral weight exp2(-dz^2) with DEPTH SLOPE compensation, so that
// slanted surfaces (the ground at a grazing angle) blur fully while depth edges stay sharp.
// The spatial weights are the exact 4-texel box (.5 1 1 1 .5): it averages one whole 4x4 noise tile.
float4 PSBlur(float2 uv : TEXCOORD0) : COLOR
{
	float4 c  = tex2Dlod(sAO, float4(uv, 0, 0));               // (ao, depth, normal xy)
	float  zc = c.y;
	float3 Nc = DecodeN(c.zw);
	float  sharp = gCfg.y;

	float2 d  = gDir.xy;
	float4 a1 = tex2Dlod(sAO, float4(uv + d, 0, 0));
	float4 b1 = tex2Dlod(sAO, float4(uv - d, 0, 0));
	float4 a2 = tex2Dlod(sAO, float4(uv + 2.0 * d, 0, 0));
	float4 b2 = tex2Dlod(sAO, float4(uv - 2.0 * d, 0, 0));

	// slope = depth change per texel; take the smoother side (like MinDiff) so a depth edge on one
	// side does not corrupt the prediction for the other
	float sa = a1.y - zc;
	float sb = zc - b1.y;
	float slope = (abs(sa) < abs(sb)) ? sa : sb;

	// (explicit squares: pow() of a negative number is NaN in HLSL)
	float ea1 = (a1.y - (zc + slope))       * sharp;
	float eb1 = (b1.y - (zc - slope))       * sharp;
	float ea2 = (a2.y - (zc + slope * 2.0)) * sharp;
	float eb2 = (b2.y - (zc - slope * 2.0)) * sharp;
	float wa1 = exp2(-ea1 * ea1)       * NormalWeight(Nc, DecodeN(a1.zw));
	float wb1 = exp2(-eb1 * eb1)       * NormalWeight(Nc, DecodeN(b1.zw));
	float wa2 = 0.5 * exp2(-ea2 * ea2) * NormalWeight(Nc, DecodeN(a2.zw));
	float wb2 = 0.5 * exp2(-eb2 * eb2) * NormalWeight(Nc, DecodeN(b2.zw));

	float sum  = c.x + a1.x * wa1 + b1.x * wb1 + a2.x * wa2 + b2.x * wb2;
	float wsum = 1.0 + wa1 + wb1 + wa2 + wb2;
	return float4(sum / wsum, zc, c.zw);
}

// ------------------------------------------------------------------------------------
// Interleaved gradient noise (Jimenez): cheap, well distributed screen-space noise in [0,1)
float IGN(float2 p)
{
	return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float4 PSComp(float2 uv : TEXCOORD0) : COLOR
{
	float  zc = LinZ(uv);

	// this full-res pixel's own normal (same reconstruction as in PSAO)
	float3 Pc = ViewPos(uv, zc);
	float3 Nc = ReconstructNormal(uv, Pc);

	float2 hp   = uv / gCfg2.yz - 0.5;                 // position in AO texel space
	float2 base = floor(hp);
	float2 f    = hp - base;
	float2 uv00 = (base + 0.5) * gCfg2.yz;
	float sum = 0, wsum = 0;
	[unroll] for (int y = 0; y < 2; y++)
	[unroll] for (int x = 0; x < 2; x++)
	{
		float4 s  = tex2Dlod(sAO, float4(uv00 + float2(x, y) * gCfg2.yz, 0, 0));
		float  wb = (x ? f.x : 1.0 - f.x) * (y ? f.y : 1.0 - f.y);
		// joint-bilateral on DEPTH (inverse-square) AND SURFACE NORMAL. If all four taps disagree the
		// best match still wins smoothly (no blocky thin objects, no light fringe along silhouettes).
		// COMP_DEPTH_REL sets the depth tolerance (relative to depth).
		float  dz = s.y - zc;
		float  w  = wb * NormalWeight(Nc, DecodeN(s.zw)) / (dz * dz + zc * zc * COMP_DEPTH_REL + 0.0025);
		sum  += s.x * w;
		wsum += w;
	}

	float ao = pow(saturate(sum / wsum), gCfg2.x);     // NVIDIA: pow(AO, PowerExponent) after the blur
	float v  = AO_FLOOR + (1.0 - AO_FLOOR) * ao;       // floor AFTER the power, so it is a real minimum

	// Dither against 8-bit banding of smooth AO gradients: triangular distribution, +-1/255.
	// Fully open pixels (sky, far field, v ~ 1) are left untouched so they do not shimmer.
	float2 pix = uv / gView.zw;
	float  tri = IGN(pix) + IGN(pix + 5.588238) - 1.0;
	v = (v > 0.9995) ? 1.0 : saturate(v + tri * (1.0 / 255.0));
	return float4(v, v, v, 1);
}
