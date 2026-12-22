// fx.cpp - contrast + bloom for GTA SA 1.0 US (D3D9). Ported from SkyGfx Extended (contrast, radiosity).
// Contrast: one full-screen pass. Bloom: bright pass to 1/4 res, separable gaussian blur, additive draw back.

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <d3d9.h>
#include "fx.h"
#include "fx_vs.h"          // g_vsFx
#include "fx_ps_contrast.h" // g_psFxContrast
#include "fx_ps_bright.h"   // g_psFxBright
#include "fx_ps_blur.h"     // g_psFxBlur
#include "fx_ps_add.h"      // g_psFxAdd
#include "fx_ps_soft.h"     // g_psFxSoft
#include "fx_ps_ghost.h"    // g_psFxGhost
#include "fx_ps_ps2.h"      // g_psFxPs2

static void LOG(const char *fmt, ...)
{
	FILE *f = fopen("hbao_fx.log", "a");
	if(!f) return;
	va_list ap; va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fclose(f);
}

#define REL(p) do{ if(p){ (p)->Release(); (p) = NULL; } }while(0)

static IDirect3DDevice9 *&gDev = *(IDirect3DDevice9**)0xC97C28;

typedef HRESULT (WINAPI *Reset_t)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
static Reset_t oReset;

static IDirect3DDevice9 *gLastDev;
static bool gHooked, gFailed;
static UINT gW, gH;
static D3DFORMAT gFmt = D3DFMT_UNKNOWN;

static IDirect3DTexture9 *gScene;                    // full-res copy of the frame
static IDirect3DSurface9 *gSceneSurf;
static IDirect3DTexture9 *gBloomA, *gBloomB;         // quarter-res ping-pong
static IDirect3DSurface9 *gBloomASurf, *gBloomBSurf;
static UINT gBW, gBH;
static IDirect3DStateBlock9 *gSB;
static IDirect3DVertexDeclaration9 *gDecl;
static IDirect3DVertexShader9 *gVS;
static IDirect3DPixelShader9 *gPSContrast, *gPSBright, *gPSBlur, *gPSAdd;
static IDirect3DPixelShader9 *gPSSoft, *gPSGhost, *gPSPs2;

static void dropDefaultPool(void)
{
	REL(gSB);
	REL(gSceneSurf); REL(gScene);
	REL(gBloomASurf); REL(gBloomA); REL(gBloomBSurf); REL(gBloomB);
	gW = gH = gBW = gBH = 0; gFmt = D3DFMT_UNKNOWN;
}

static void dropAll(void)
{
	dropDefaultPool();
	REL(gDecl); REL(gVS);
	REL(gPSContrast); REL(gPSBright); REL(gPSBlur); REL(gPSAdd); REL(gPSSoft); REL(gPSGhost); REL(gPSPs2);
}

// chains behind the AO / post Reset hooks
static HRESULT WINAPI hkReset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
	dropDefaultPool();
	return oReset(dev, pp);
}

static void installHook(IDirect3DDevice9 *dev)
{
	void **vt = *(void***)dev;
	oReset = (Reset_t)vt[16];
	DWORD old;
	if(VirtualProtect(&vt[16], sizeof(void*), PAGE_READWRITE, &old)){
		vt[16] = (void*)hkReset;
		VirtualProtect(&vt[16], sizeof(void*), old, &old);
	}
	gHooked = true;
}

static bool ensureShaders(IDirect3DDevice9 *dev)
{
	if(!gDecl){
		D3DVERTEXELEMENT9 el[] = {
			{ 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			D3DDECL_END()
		};
		dev->CreateVertexDeclaration(el, &gDecl);
	}
	if(!gVS) dev->CreateVertexShader((const DWORD*)g_vsFx, &gVS);
	if(!gPSContrast) dev->CreatePixelShader((const DWORD*)g_psFxContrast, &gPSContrast);
	if(!gPSBright)   dev->CreatePixelShader((const DWORD*)g_psFxBright, &gPSBright);
	if(!gPSBlur)     dev->CreatePixelShader((const DWORD*)g_psFxBlur, &gPSBlur);
	if(!gPSAdd)      dev->CreatePixelShader((const DWORD*)g_psFxAdd, &gPSAdd);
	if(!gPSSoft)     dev->CreatePixelShader((const DWORD*)g_psFxSoft, &gPSSoft);
	if(!gPSGhost)    dev->CreatePixelShader((const DWORD*)g_psFxGhost, &gPSGhost);
	if(!gPSPs2)      dev->CreatePixelShader((const DWORD*)g_psFxPs2, &gPSPs2);
	if(!gDecl || !gVS || !gPSContrast || !gPSBright || !gPSBlur || !gPSAdd || !gPSSoft || !gPSGhost || !gPSPs2){
		gFailed = true; LOG("fx: shader creation failed"); return false;
	}
	return true;
}

static bool ensureTargets(IDirect3DDevice9 *dev, const D3DSURFACE_DESC &d, bool bloom)
{
	if(gScene && (gW != d.Width || gH != d.Height || gFmt != d.Format)){
		REL(gSceneSurf); REL(gScene);
		REL(gBloomASurf); REL(gBloomA); REL(gBloomBSurf); REL(gBloomB);
	}
	if(!gScene){
		if(FAILED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format,
		                             D3DPOOL_DEFAULT, &gScene, NULL))){
			gFailed = true; LOG("fx: scene copy target failed"); return false;
		}
		gScene->GetSurfaceLevel(0, &gSceneSurf);
		gW = d.Width; gH = d.Height; gFmt = d.Format;
	}
	if(bloom && !gBloomA){
		gBW = (gW + 3) / 4; gBH = (gH + 3) / 4;
		if(FAILED(dev->CreateTexture(gBW, gBH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gBloomA, NULL)) ||
		   FAILED(dev->CreateTexture(gBW, gBH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gBloomB, NULL))){
			REL(gBloomA); REL(gBloomB);
			LOG("fx: bloom targets failed, bloom disabled");
			return false;
		}
		gBloomA->GetSurfaceLevel(0, &gBloomASurf);
		gBloomB->GetSurfaceLevel(0, &gBloomBSurf);
	}
	if(!gSB && FAILED(dev->CreateStateBlock(D3DSBT_ALL, &gSB))) return false;
	return gScene && gSceneSurf && gSB;
}

static void setSampler(IDirect3DDevice9 *dev, DWORD filter)
{
	dev->SetSamplerState(0, D3DSAMP_MINFILTER, filter);
	dev->SetSamplerState(0, D3DSAMP_MAGFILTER, filter);
	dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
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

static void drawQuad(IDirect3DDevice9 *dev, UINT w, UINT h)
{
	static const float quad[8] = { -1, 1,   1, 1,   -1, -1,   1, -1 };
	float rt[4] = { 1.0f / (float)w, 1.0f / (float)h, 0, 0 };
	dev->SetVertexShaderConstantF(8, rt, 1);
	dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));
}

static void setViewport(IDirect3DDevice9 *dev, UINT w, UINT h)
{
	D3DVIEWPORT9 vp = { 0, 0, w, h, 0.0f, 1.0f };
	dev->SetViewport(&vp);
}

static void runContrast(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, const FxConfig *c)
{
	dev->StretchRect(rt, NULL, gSceneSurf, NULL, D3DTEXF_NONE);
	float mult = c->contrast;
	float add = 0.5f * (1.0f - mult) + c->brightness;    // contrast pivots on mid grey
	float pc[4] = { 0, 0, 0, 0 };
	float cc[4] = { mult, add, 0, 0 };
	dev->SetPixelShaderConstantF(0, pc, 1);
	dev->SetPixelShaderConstantF(1, cc, 1);
	setSampler(dev, D3DTEXF_POINT);
	dev->SetTexture(0, gScene);
	dev->SetVertexShader(gVS);
	dev->SetPixelShader(gPSContrast);
	drawQuad(dev, gW, gH);
}

static void runBloom(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, const FxConfig *c)
{
	dev->StretchRect(rt, NULL, gSceneSurf, NULL, D3DTEXF_NONE);

	IDirect3DSurface9 *ds = NULL;
	dev->GetDepthStencilSurface(&ds);
	dev->SetDepthStencilSurface(NULL);       // our targets are smaller than the game's depth buffer
	setViewport(dev, gBW, gBH);

	// 1) bright pass: full-res copy -> A (bilinear downsample)
	float bp[4] = { c->bloomThreshold, c->bloomIntensity, 0, 0 };
	dev->SetRenderTarget(0, gBloomASurf);
	dev->SetPixelShaderConstantF(0, bp, 1);
	setSampler(dev, D3DTEXF_LINEAR);
	dev->SetTexture(0, gScene);
	dev->SetVertexShader(gVS);
	dev->SetPixelShader(gPSBright);
	drawQuad(dev, gBW, gBH);

	// 2) blur: A -> B (horizontal), B -> A (vertical), repeated
	dev->SetPixelShader(gPSBlur);
	for(int i = 0; i < c->bloomPasses; i++){
		float h[4] = { 1.0f / (float)gBW, 0, 0, 0 };
		dev->SetRenderTarget(0, gBloomBSurf);
		dev->SetPixelShaderConstantF(0, h, 1);
		dev->SetTexture(0, gBloomA);
		drawQuad(dev, gBW, gBH);

		float v[4] = { 0, 1.0f / (float)gBH, 0, 0 };
		dev->SetRenderTarget(0, gBloomASurf);
		dev->SetPixelShaderConstantF(0, v, 1);
		dev->SetTexture(0, gBloomB);
		drawQuad(dev, gBW, gBH);
	}

	// 3) add result over the real frame
	dev->SetRenderTarget(0, rt);
	dev->SetDepthStencilSurface(ds);
	REL(ds);
	setViewport(dev, gW, gH);
	dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
	dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
	dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
	float cc[4] = { c->bloomStrength, 0, 0, 0 };
	dev->SetPixelShaderConstantF(1, cc, 1);
	dev->SetTexture(0, gBloomA);
	dev->SetPixelShader(gPSAdd);
	drawQuad(dev, gW, gH);
}

static void blurPass(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, IDirect3DPixelShader9 *ps, float dx, float dy, float amount)
{
	dev->SetTexture(0, NULL);
	dev->StretchRect(rt, NULL, gSceneSurf, NULL, D3DTEXF_NONE);
	float pc[4] = { dx, dy, 0, 0 };
	float cc[4] = { amount, 0, 0, 0 };
	dev->SetPixelShaderConstantF(0, pc, 1);
	dev->SetPixelShaderConstantF(1, cc, 1);
	setSampler(dev, D3DTEXF_LINEAR);
	dev->SetTexture(0, gScene);
	dev->SetVertexShader(gVS);
	dev->SetPixelShader(ps);
	dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
	dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
	dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
	drawQuad(dev, gW, gH);
	dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
}

static void runBlur(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, const FxConfig *c)
{
	float px = c->blurRadius * (float)gW / 640.0f;	// same look at every resolution
	if(c->blurMode == 1)
		blurPass(dev, rt, gPSGhost, px / (float)gW, px / (float)gH, c->blurAmount);
	else{
		blurPass(dev, rt, gPSSoft, 0.0f, px / (float)gH, c->blurAmount);
		blurPass(dev, rt, gPSSoft, px / (float)gW, 0.0f, c->blurAmount);
	}
}

void Fx_Apply(const FxConfig *c)
{
	IDirect3DDevice9 *dev = gDev;
	bool doContrast = c->contrastOn && (c->contrast != 1.0f || c->brightness != 0.0f);
	bool doBloom = c->bloomOn != 0;
	static bool bloomBad;
	if(bloomBad) doBloom = false;
	bool doBlur = c->blurMode > 0 && c->blurAmount > 0.0f && c->blurRadius > 0.0f;
	if(!dev || gFailed || (!doContrast && !doBloom && !doBlur)) return;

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
		static bool warned;
		if(!warned){ warned = true; LOG("fx skipped: game antialiasing is on (turn it off)"); }
		REL(rt); return;
	}
	if(!ensureShaders(dev)){ REL(rt); return; }
	if(!ensureTargets(dev, d, doBloom)){
		if(doBloom && !gBloomA) bloomBad = true;
		if(gFailed || !gScene){ REL(rt); return; }
		doBloom = false;
	}

	gSB->Capture();                           // RenderWare caches states: put them back exactly
	setCommonStates(dev);
	dev->SetVertexDeclaration(gDecl);

	if(doContrast){
		static bool logged;
		if(!logged){ logged = true; LOG("using contrast"); }
		runContrast(dev, rt, c);
	}
	if(doBloom){
		static bool logged;
		if(!logged){ logged = true; LOG("using bloom"); }
		runBloom(dev, rt, c);
	}
	if(doBlur){
		static int loggedMode;
		if(loggedMode != c->blurMode){
			loggedMode = c->blurMode;
			LOG("using blur mode=%d radius=%.1f amount=%.2f screen=%ux%u", c->blurMode, c->blurRadius, c->blurAmount, gW, gH);
		}
		runBlur(dev, rt, c);
	}

	dev->SetTexture(0, NULL);
	gSB->Apply();
	REL(rt);
}

static bool drawOffsetPass(unsigned c1, unsigned c2, const int off[4])
{
	IDirect3DDevice9 *dev = gDev;
	if(!dev || gFailed) return false;
	if(dev != gLastDev){
		dropAll();
		gLastDev = dev;
		if(!gHooked) installHook(dev);
	}
	IDirect3DSurface9 *rt = NULL;
	if(FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return false;
	D3DSURFACE_DESC d;
	if(FAILED(rt->GetDesc(&d)) || !d.Width || !d.Height || d.MultiSampleType != D3DMULTISAMPLE_NONE ||
	   !ensureShaders(dev) || !ensureTargets(dev, d, false)){
		REL(rt);
		return false;
	}

	const int *game = (const int*)0x8D5150;		// left, right, top, bottom as loaded from stream.ini
	float v[4];
	for(int i = 0; i < 4; i++)
		v[i] = (float)(off[i] == 4000 ? game[i] : off[i]);
	// SkyGfx: offset * (width/640) / 16 pixels
	float scale = (float)gW / 640.0f / 16.0f;
	float uvOff[4] = { v[0]*scale/(float)gW, v[1]*scale/(float)gW, v[2]*scale/(float)gH, v[3]*scale/(float)gH };

	const unsigned char *a = (const unsigned char*)&c1, *b = (const unsigned char*)&c2;	// r, g, b, a
	float col1[4] = { a[0]/255.0f, a[1]/255.0f, a[2]/255.0f, 1.0f };
	float col2[4] = { b[0]/255.0f, b[1]/255.0f, b[2]/255.0f, b[3]/255.0f };

	static bool logged;
	if(!logged){
		logged = true;
		LOG("using offset blur: %.0f %.0f %.0f %.0f (game: %d %d %d %d)",
		    v[0], v[1], v[2], v[3], game[0], game[1], game[2], game[3]);
	}

	gSB->Capture();
	setCommonStates(dev);
	dev->SetVertexDeclaration(gDecl);
	dev->SetTexture(0, NULL);
	dev->StretchRect(rt, NULL, gSceneSurf, NULL, D3DTEXF_NONE);
	dev->SetPixelShaderConstantF(0, uvOff, 1);
	dev->SetPixelShaderConstantF(1, col1, 1);
	dev->SetPixelShaderConstantF(2, col2, 1);
	setSampler(dev, D3DTEXF_LINEAR);
	dev->SetTexture(0, gScene);
	dev->SetVertexShader(gVS);
	dev->SetPixelShader(gPSPs2);
	drawQuad(dev, gW, gH);
	dev->SetTexture(0, NULL);
	gSB->Apply();
	REL(rt);
	return true;
}

void Fx_OffsetBlur(const int off[4])
{
	if(!off[0] && !off[1] && !off[2] && !off[3])
		return;
	// Colour neutral weights for PSPs2: frame * (64/255 * 2) + shifted * 1.0 * (127/255) = half + half.
	// The bytes are r, g, b, a in memory.
	drawOffsetPass(0xFF404040, 0x7F808080, off);
}
