// fx.cpp - colour grade, horizontal stretch and sky panorama passes for GTA SA 1.0 US (D3D9).
// Same structure as post.cpp: one StretchRect copy of the frame, one full-screen draw back over it.
// Order inside Fx_Apply: sky -> grade -> stretch (the order the MTA resource used: sky in the scene, filter, then stretch).

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <float.h>      // _finite
#include <d3d9.h>

#include "MemoryMgr.h"
#include "ssao.h"
#include "fx.h"
#include "fx_vs.h"            // g_vsFx
#include "fx_ps_grade.h"      // g_psFxGrade
#include "fx_ps_stretch.h"    // g_psFxStretch
#include "fx_ps_sky.h"        // g_psFxSky

#define REL(p) do{ if(p){ (p)->Release(); (p) = NULL; } }while(0)

static int gLogCount;
static void LOG(const char *fmt, ...)       // dualpass_fx.log in the GTA folder
{
	if(gLogCount++ > 80) return;
	static bool first = true;
	FILE *f = fopen("dualpass_fx.log", first ? "w" : "a");
	first = false;
	if(!f) return;
	va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
	fputc('\n', f); fclose(f);
}

// _RwD3DDevice in SA 1.0 US (same address post.cpp / ssao.cpp use)
static IDirect3DDevice9 *&gDev = *(IDirect3DDevice9**)0xC97C28;

// ---------------------------------------------------------------- settings
static FxSettings gS;

static void initSettings(void)
{
	if(gS.size) return;
	memset(&gS, 0, sizeof(gS));
	gS.size = sizeof(FxSettings);
	gS.version = FX_API_VERSION;
	gS.saturation = 1.0f; gS.contrast = 1.0f;
	gS.stretchW = 0.0f; gS.stretchSharp = -0.5f; gS.stretchCrisp = 0.25f;
	gS.skyStart = 0.97f; gS.skyBright = 1.0f;
	gS.aoQuality = 1; gS.aoIntensity = 1.3f;
}

FxSettings *Fx_Settings(void) { initSettings(); return &gS; }

// ---------------------------------------------------------------- D3D resources
typedef HRESULT (WINAPI *Reset_t)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
static Reset_t oReset;
static IDirect3DDevice9 *gLastDev;
static bool gHooked, gFailed;
static UINT gW, gH;
static D3DFORMAT gFmt = D3DFMT_UNKNOWN;

static IDirect3DTexture9 *gScene;
static IDirect3DSurface9 *gSceneSurf;
static IDirect3DStateBlock9 *gSB;
static IDirect3DVertexDeclaration9 *gDecl;
static IDirect3DVertexShader9 *gVS;
static IDirect3DPixelShader9 *gPSGrade, *gPSStretch, *gPSSky;

// panoramas are D3DPOOL_MANAGED: they survive Reset
static IDirect3DTexture9 *gSkyCur, *gSkyPrev;
static DWORD gSkyFadeStart, gSkyFadeMs;
static UINT  gSkyW;

static void dropDefaultPool(void)
{
	REL(gSB); REL(gSceneSurf); REL(gScene);
	gW = gH = 0; gFmt = D3DFMT_UNKNOWN;
}

static void dropAll(void)
{
	dropDefaultPool();
	REL(gDecl); REL(gVS); REL(gPSGrade); REL(gPSStretch); REL(gPSSky);
	REL(gSkyCur); REL(gSkyPrev); gSkyW = 0;
}

static HRESULT WINAPI hkReset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
	dropDefaultPool();
	return oReset(dev, pp);
}

static void installHook(IDirect3DDevice9 *dev)
{
	void **vt = *(void***)dev;
	oReset = (Reset_t)vt[16];               // chain behind whatever already hooked Reset (AO, post)
	Patch(&vt[16], (void*)hkReset);
	gHooked = true;
}

static bool ensureShaders(IDirect3DDevice9 *dev)
{
	if(gVS) return true;
	dev->CreateVertexShader((const DWORD*)g_vsFx, &gVS);
	dev->CreatePixelShader((const DWORD*)g_psFxGrade, &gPSGrade);
	dev->CreatePixelShader((const DWORD*)g_psFxStretch, &gPSStretch);
	dev->CreatePixelShader((const DWORD*)g_psFxSky, &gPSSky);
	D3DVERTEXELEMENT9 el[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		D3DDECL_END()
	};
	dev->CreateVertexDeclaration(el, &gDecl);
	if(!gVS || !gPSGrade || !gPSStretch || !gPSSky || !gDecl){
		LOG("shader/decl creation failed (vs=%p grade=%p stretch=%p sky=%p decl=%p)", gVS, gPSGrade, gPSStretch, gPSSky, gDecl);
		gFailed = true; return false;
	}
	return true;
}

static bool ensureTargets(IDirect3DDevice9 *dev, const D3DSURFACE_DESC &d)
{
	if(gScene && (gW != d.Width || gH != d.Height || gFmt != d.Format)){ REL(gSceneSurf); REL(gScene); }
	if(!gScene){
		if(FAILED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format, D3DPOOL_DEFAULT, &gScene, NULL))){
			LOG("scene copy target failed %ux%u fmt=%d", d.Width, d.Height, (int)d.Format);
			gFailed = true; return false;
		}
		gScene->GetSurfaceLevel(0, &gSceneSurf);
		gW = d.Width; gH = d.Height; gFmt = d.Format;
	}
	if(!gSB && FAILED(dev->CreateStateBlock(D3DSBT_ALL, &gSB))) return false;
	return gScene && gSceneSurf && gSB;
}

// ---------------------------------------------------------------- panorama loading (D3DX resolved at run time)
typedef HRESULT (WINAPI *CreateTexEx_t)(IDirect3DDevice9*, LPCSTR, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                        DWORD, DWORD, D3DCOLOR, void*, PALETTEENTRY*, IDirect3DTexture9**);

static CreateTexEx_t resolveD3DX(void)
{
	static CreateTexEx_t fn;
	static bool tried;
	if(tried) return fn;
	tried = true;
	for(int v = 43; v >= 24 && !fn; v--){            // d3dx9_43.dll (June 2010) down to d3dx9_24.dll
		char name[32]; sprintf(name, "d3dx9_%d.dll", v);
		HMODULE m = LoadLibraryA(name);
		if(m) fn = (CreateTexEx_t)GetProcAddress(m, "D3DXCreateTextureFromFileExA");
	}
	LOG(fn ? "D3DX found" : "no d3dx9_NN.dll could be loaded");
	return fn;
}

int __cdecl DP_SetSky(const char *path, int fadeMs)
{
	initSettings();
	if(!path || !path[0] || strlen(path) >= MAX_PATH) return FX_ERR_BAD_ARG;
	IDirect3DDevice9 *dev = gDev;
	if(!dev) return FX_ERR_NO_DEVICE;
	CreateTexEx_t create = resolveD3DX();
	if(!create) return FX_ERR_NO_D3DX;

	const UINT D3DX_DEF = 0xFFFFFFFFu;
	IDirect3DTexture9 *tex = NULL;
	HRESULT hr = create(dev, path, D3DX_DEF, D3DX_DEF, D3DX_DEF, 0, D3DFMT_UNKNOWN, D3DPOOL_MANAGED,
	                    D3DX_DEF, D3DX_DEF, 0, NULL, NULL, &tex);
	if(FAILED(hr) || !tex){ LOG("sky load failed hr=%08lx '%s'", (unsigned long)hr, path); return FX_ERR_LOAD; }

	D3DSURFACE_DESC d;
	if(FAILED(tex->GetLevelDesc(0, &d)) || d.Width < 64 || d.Height < 32){ REL(tex); return FX_ERR_LOAD; }
	if(d.Width != d.Height * 2) LOG("sky '%s' is %ux%u, not 2:1 - the panorama will look stretched", path, d.Width, d.Height);

	REL(gSkyPrev);
	gSkyPrev = gSkyCur;                               // old panorama becomes the cross-fade source
	gSkyCur = tex; gSkyW = d.Width;
	gSkyFadeStart = GetTickCount();
	gSkyFadeMs = fadeMs < 0 ? 0 : (DWORD)fadeMs;
	return 1;
}

void __cdecl DP_ClearSky(void) { REL(gSkyCur); REL(gSkyPrev); gSkyW = 0; }
uint32_t __cdecl DP_GetApiVersion(void) { return FX_API_VERSION; }
FxSettings *__cdecl DP_GetSettings(void) { initSettings(); return &gS; }

// ---------------------------------------------------------------- drawing helpers (same states as post.cpp)
static void setSampler(IDirect3DDevice9 *dev, DWORD stage, DWORD filter, DWORD mip, DWORD addrU, DWORD addrV)
{
	dev->SetSamplerState(stage, D3DSAMP_MINFILTER, filter);
	dev->SetSamplerState(stage, D3DSAMP_MAGFILTER, filter);
	dev->SetSamplerState(stage, D3DSAMP_MIPFILTER, mip);
	dev->SetSamplerState(stage, D3DSAMP_ADDRESSU, addrU);
	dev->SetSamplerState(stage, D3DSAMP_ADDRESSV, addrV);
}

static void setCommonStates(IDirect3DDevice9 *dev)
{
	dev->SetRenderState(D3DRS_ZENABLE, FALSE);
	dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
	dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
	dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
	dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
	dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
}

static void drawQuad(IDirect3DDevice9 *dev)
{
	static const float quad[8] = { -1, 1,  1, 1,  -1, -1,  1, -1 };
	dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));
}

static bool finite3(const float *v) { return _finite(v[0]) && _finite(v[1]) && _finite(v[2]); }

// copy of the frame -> shader -> back over the frame. 'ps' is bound by the caller through 'setup'.
static void beginPass(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, IDirect3DPixelShader9 *ps, DWORD filter)
{
	dev->StretchRect(rt, NULL, gSceneSurf, NULL, D3DTEXF_NONE);
	setCommonStates(dev);
	float tex[4] = { 1.0f / (float)gW, 1.0f / (float)gH, (float)gW, (float)gH };
	dev->SetVertexShaderConstantF(8, tex, 1);
	dev->SetPixelShaderConstantF(0, tex, 1);
	dev->SetVertexDeclaration(gDecl);
	setSampler(dev, 0, filter, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP);
	dev->SetTexture(0, gScene);
	dev->SetVertexShader(gVS);
	dev->SetPixelShader(ps);
}

static int runSky(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, const FxCamera *cam)
{
	if(!gSkyCur) return FX_ERR_NO_TEXTURE;
	SSAO_EnsureDepth();                                   // makes sure the INTZ swap is installed even with the AO off
	IDirect3DTexture9 *depth = SSAO_GetDepthTexture();
	if(!depth) return FX_ERR_NO_DEPTH;
	if(!finite3(cam->right) || !finite3(cam->up) || !finite3(cam->at) ||
	   !_finite(cam->nearZ) || !_finite(cam->farZ) || !_finite(cam->vwX) || !_finite(cam->vwY) ||
	   cam->nearZ <= 0.0f || cam->farZ <= cam->nearZ || cam->vwX <= 0.0f || cam->vwY <= 0.0f) return FX_ERR_BAD_ARG;

	float mix = 1.0f;
	if(gSkyPrev){
		mix = gSkyFadeMs ? (float)(GetTickCount() - gSkyFadeStart) / (float)gSkyFadeMs : 1.0f;
		if(mix >= 1.0f){ mix = 1.0f; REL(gSkyPrev); }
	}
	IDirect3DTexture9 *prev = gSkyPrev ? gSkyPrev : gSkyCur;

	float flip = gS.skyFlipX ? -1.0f : 1.0f;              // RW camera right axis vs screen right: unverified, see ini skyFlipX
	float start = gS.skyStart < 0.5f ? 0.5f : (gS.skyStart > 1.0f ? 1.0f : gS.skyStart);
	float lodBase = log2f((float)gSkyW * cam->vwX / ((float)gW * 3.14159265f));   // texels per screen pixel along the panorama
	float c0[4] = { cam->right[0] * cam->vwX * flip, cam->right[1] * cam->vwX * flip, cam->right[2] * cam->vwX * flip, start };
	float c1[4] = { cam->up[0] * cam->vwY, cam->up[1] * cam->vwY, cam->up[2] * cam->vwY, mix };
	float c2[4] = { cam->at[0], cam->at[1], cam->at[2], gS.skyBright };
	float c3[4] = { cam->nearZ * cam->farZ, cam->farZ, cam->farZ - cam->nearZ, lodBase };

	IDirect3DSurface9 *ds = NULL;
	dev->GetDepthStencilSurface(&ds);
	dev->SetDepthStencilSurface(NULL);                    // depth must not be bound while it is sampled
	beginPass(dev, rt, gPSSky, D3DTEXF_POINT);
	setSampler(dev, 1, D3DTEXF_POINT, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP);
	setSampler(dev, 2, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTADDRESS_WRAP, D3DTADDRESS_CLAMP);
	setSampler(dev, 3, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTADDRESS_WRAP, D3DTADDRESS_CLAMP);
	dev->SetTexture(1, depth);
	dev->SetTexture(2, gSkyCur);
	dev->SetTexture(3, prev);
	dev->SetPixelShaderConstantF(1, c0, 1);
	dev->SetPixelShaderConstantF(2, c1, 1);
	dev->SetPixelShaderConstantF(3, c2, 1);
	dev->SetPixelShaderConstantF(4, c3, 1);
	drawQuad(dev);
	dev->SetTexture(1, NULL); dev->SetTexture(2, NULL); dev->SetTexture(3, NULL);
	dev->SetDepthStencilSurface(ds);
	REL(ds);
	return 1;
}

static int runGrade(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt)
{
	float g0[4] = { gS.saturation, gS.contrast, gS.brightness, gS.vibrance };
	float g1[4] = { gS.warmth, gS.sharpen, gS.clarity, gS.glow };
	float g2[4] = { gS.tint, gS.vignette, 0.0f, 0.0f };
	if(!_finite(g0[0]) || !_finite(g0[1]) || !_finite(g0[2]) || !_finite(g0[3]) ||
	   !_finite(g1[0]) || !_finite(g1[1]) || !_finite(g1[2]) || !_finite(g1[3]) || !_finite(g2[0]) || !_finite(g2[1])) return FX_ERR_BAD_ARG;
	beginPass(dev, rt, gPSGrade, D3DTEXF_LINEAR);         // the taps sit between texels: bilinear, as in the .fx
	dev->SetPixelShaderConstantF(1, g0, 1);
	dev->SetPixelShaderConstantF(2, g1, 1);
	dev->SetPixelShaderConstantF(3, g2, 1);
	drawQuad(dev);
	return 1;
}

static int runStretch(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt)
{
	float w = (float)gW;
	if(!_finite(gS.stretchX) || !_finite(gS.stretchW) || gS.stretchW < w || gS.stretchW > w * 4.0f) return FX_ERR_BAD_ARG;
	if(gS.stretchX > 0.0f || gS.stretchX + gS.stretchW < w) return FX_ERR_BAD_ARG;   // would leave a gap at the screen edge
	float s0[4] = { gS.stretchSharp, gS.stretchCrisp, gS.stretchX, gS.stretchW };
	beginPass(dev, rt, gPSStretch, D3DTEXF_POINT);        // the shader does its own bicubic taps at texel centres
	dev->SetPixelShaderConstantF(1, s0, 1);
	drawQuad(dev);
	return 1;
}

void Fx_Apply(const FxCamera *cam)
{
	initSettings();
	IDirect3DDevice9 *dev = gDev;
	bool sky = gS.skyOn != 0, grade = gS.gradeOn != 0, stretch = gS.stretchOn != 0;
	if(!dev || gFailed || !cam || (!sky && !grade && !stretch)){
		if(!sky) gS.statusSky = 0;
		if(!grade) gS.statusGrade = 0;
		if(!stretch) gS.statusStretch = 0;
		return;
	}

	if(dev != gLastDev){
		dropAll();
		gLastDev = dev;
		if(!gHooked) installHook(dev);
	}

	IDirect3DSurface9 *rt = NULL;
	if(FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return;
	D3DSURFACE_DESC d;
	if(FAILED(rt->GetDesc(&d)) || !d.Width || !d.Height){ REL(rt); return; }
	if(d.MultiSampleType != D3DMULTISAMPLE_NONE){
		gS.statusSky = gS.statusGrade = gS.statusStretch = FX_ERR_MSAA;
		REL(rt); return;
	}
	if(!ensureShaders(dev) || !ensureTargets(dev, d)){ gS.statusSky = gS.statusGrade = gS.statusStretch = FX_ERR_RESOURCES; REL(rt); return; }

	gSB->Capture();                                        // RenderWare caches states, so restore them exactly
	if(sky)     gS.statusSky     = runSky(dev, rt, cam);     else gS.statusSky = 0;
	if(grade)   gS.statusGrade   = runGrade(dev, rt);        else gS.statusGrade = 0;
	if(stretch) gS.statusStretch = runStretch(dev, rt);      else gS.statusStretch = 0;
	gSB->Apply();
	REL(rt);
}
