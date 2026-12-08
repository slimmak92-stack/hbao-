// sky.cpp - sky panorama post pass for GTA SA 1.0 US (D3D9). Same structure as post.cpp:
// one StretchRect copy of the frame, one full-screen draw back over it, full state block restore.

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <float.h>
#include <d3d9.h>

#include "MemoryMgr.h"
#include "ssao.h"
#include "sky.h"
#include "sky_vs.h"       // g_vsSky
#include "sky_ps.h"       // g_psSky

#define REL(p) do{ if(p){ (p)->Release(); (p) = NULL; } }while(0)

static int gLogCount;
static void LOG(const char *fmt, ...)
{
	if(gLogCount++ > 60) return;
	static bool first = true;
	FILE *f = fopen("dualpass_sky.log", first ? "w" : "a");
	first = false;
	if(!f) return;
	va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
	fputc('\n', f); fclose(f);
}

// _RwD3DDevice in SA 1.0 US (same address post.cpp / ssao.cpp use)
static IDirect3DDevice9 *&gDev = *(IDirect3DDevice9**)0xC97C28;

// ---------------------------------------------------------------- panorama list
enum { MAX_SKIES = 32 };
static char gDir[MAX_PATH];
static char gNames[MAX_SKIES][64];
static int  gCount, gSel = -1, gLoaded = -1;

void Sky_Init(HINSTANCE hInst, const char *wantedFile)
{
	char path[MAX_PATH];
	GetModuleFileNameA(hInst, path, MAX_PATH);
	char *slash = strrchr(path, '\\');
	if(slash) slash[1] = '\0';
	_snprintf(gDir, sizeof(gDir) - 1, "%ssky\\", path);
	gDir[sizeof(gDir) - 1] = '\0';

	static const char *ext[] = { "*.jpg", "*.png", "*.dds", "*.bmp", "*.tga" };
	for(int e = 0; e < 5 && gCount < MAX_SKIES; e++){
		char pat[MAX_PATH];
		_snprintf(pat, sizeof(pat) - 1, "%s%s", gDir, ext[e]);
		pat[sizeof(pat) - 1] = '\0';
		WIN32_FIND_DATAA fd;
		HANDLE h = FindFirstFileA(pat, &fd);
		if(h == INVALID_HANDLE_VALUE) continue;
		do{
			if(!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && strlen(fd.cFileName) < 64 && gCount < MAX_SKIES)
				strcpy(gNames[gCount++], fd.cFileName);
		}while(FindNextFileA(h, &fd));
		FindClose(h);
	}
	for(int i = 0; i < gCount; i++)
		if(wantedFile && wantedFile[0] && _stricmp(gNames[i], wantedFile) == 0) gSel = i;
	if(gSel < 0 && gCount > 0) gSel = 0;
}

int Sky_Count(void) { return gCount; }
const char *Sky_Name(int i) { return (i >= 0 && i < gCount) ? gNames[i] : ""; }
int Sky_Selected(void) { return gSel; }
void Sky_Select(int i) { if(i >= 0 && i < gCount) gSel = i; }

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
static IDirect3DPixelShader9 *gPS;

// panoramas are D3DPOOL_MANAGED: they survive Reset
static IDirect3DTexture9 *gSkyCur, *gSkyPrev;
static DWORD gFadeStart;
static UINT  gSkyW;

static void dropDefaultPool(void)
{
	REL(gSB); REL(gSceneSurf); REL(gScene);
	gW = gH = 0; gFmt = D3DFMT_UNKNOWN;
}

static void dropAll(void)
{
	dropDefaultPool();
	REL(gDecl); REL(gVS); REL(gPS); REL(gSkyCur); REL(gSkyPrev);
	gSkyW = 0; gLoaded = -1;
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
	dev->CreateVertexShader((const DWORD*)g_vsSky, &gVS);
	dev->CreatePixelShader((const DWORD*)g_psSky, &gPS);
	D3DVERTEXELEMENT9 el[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		D3DDECL_END()
	};
	dev->CreateVertexDeclaration(el, &gDecl);
	if(!gVS || !gPS || !gDecl){ LOG("shader/decl creation failed"); gFailed = true; return false; }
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
	LOG(fn ? "D3DX found" : "no d3dx9_NN.dll could be loaded: the sky cannot read image files");
	return fn;
}

static bool loadSelected(IDirect3DDevice9 *dev, int fadeMs)
{
	CreateTexEx_t create = resolveD3DX();
	if(!create) return false;
	char path[MAX_PATH];
	_snprintf(path, sizeof(path) - 1, "%s%s", gDir, gNames[gSel]);
	path[sizeof(path) - 1] = '\0';

	const UINT D3DX_DEF = 0xFFFFFFFFu;
	IDirect3DTexture9 *tex = NULL;
	HRESULT hr = create(dev, path, D3DX_DEF, D3DX_DEF, D3DX_DEF, 0, D3DFMT_UNKNOWN, D3DPOOL_MANAGED,
	                    D3DX_DEF, D3DX_DEF, 0, NULL, NULL, &tex);
	if(FAILED(hr) || !tex){ LOG("load failed hr=%08lx '%s'", (unsigned long)hr, path); return false; }
	D3DSURFACE_DESC d;
	if(FAILED(tex->GetLevelDesc(0, &d)) || d.Width < 64 || d.Height < 32){ REL(tex); LOG("bad size '%s'", path); return false; }
	if(d.Width != d.Height * 2) LOG("'%s' is %ux%u, not 2:1 - it will look stretched", path, d.Width, d.Height);

	REL(gSkyPrev);
	gSkyPrev = fadeMs > 0 ? gSkyCur : NULL;           // old panorama = cross-fade source
	if(!fadeMs) REL(gSkyCur);
	gSkyCur = tex; gSkyW = d.Width;
	gFadeStart = GetTickCount();
	LOG("loaded '%s' %ux%u", path, d.Width, d.Height);
	return true;
}

// ---------------------------------------------------------------- drawing
static void setSampler(IDirect3DDevice9 *dev, DWORD stage, DWORD filter, DWORD mip, DWORD addrU, DWORD addrV)
{
	dev->SetSamplerState(stage, D3DSAMP_MINFILTER, filter);
	dev->SetSamplerState(stage, D3DSAMP_MAGFILTER, filter);
	dev->SetSamplerState(stage, D3DSAMP_MIPFILTER, mip);
	dev->SetSamplerState(stage, D3DSAMP_ADDRESSU, addrU);
	dev->SetSamplerState(stage, D3DSAMP_ADDRESSV, addrV);
}

static bool finite3(const float *v) { return _finite(v[0]) && _finite(v[1]) && _finite(v[2]); }

void Sky_Apply(const SkyConfig *cfg, const SkyCamera *cam)
{
	IDirect3DDevice9 *dev = gDev;
	if(!cfg->on || !dev || gFailed || !cam || gSel < 0) return;
	if(!finite3(cam->right) || !finite3(cam->up) || !finite3(cam->at) ||
	   !_finite(cam->nearZ) || !_finite(cam->farZ) || !_finite(cam->vwX) || !_finite(cam->vwY) ||
	   cam->nearZ <= 0.0f || cam->farZ <= cam->nearZ || cam->vwX <= 0.0f || cam->vwY <= 0.0f) return;

	if(dev != gLastDev){
		dropAll();
		gLastDev = dev;
		if(!gHooked) installHook(dev);
	}

	SSAO_EnsureDepth();                                // installs the INTZ swap even when the AO is off
	IDirect3DTexture9 *depth = SSAO_GetDepthTexture();
	if(!depth) return;                                 // swap happens on a later frame, or INTZ is unavailable

	IDirect3DSurface9 *rt = NULL;
	if(FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return;
	D3DSURFACE_DESC d;
	if(FAILED(rt->GetDesc(&d)) || !d.Width || !d.Height){ REL(rt); return; }
	if(d.MultiSampleType != D3DMULTISAMPLE_NONE){
		static bool warned;
		if(!warned){ warned = true; LOG("sky skipped: game antialiasing is on (turn it off)"); }
		REL(rt); return;
	}
	if(!ensureShaders(dev) || !ensureTargets(dev, d)){ REL(rt); return; }

	if(gLoaded != gSel){
		bool first = gSkyCur == NULL;
		if(loadSelected(dev, first ? 0 : cfg->fadeMs)) gLoaded = gSel;
		else { gLoaded = gSel; }                       // do not retry the same broken file every frame
	}
	if(!gSkyCur){ REL(rt); return; }

	float mix = 1.0f;
	if(gSkyPrev){
		mix = cfg->fadeMs > 0 ? (float)(GetTickCount() - gFadeStart) / (float)cfg->fadeMs : 1.0f;
		if(mix >= 1.0f){ mix = 1.0f; REL(gSkyPrev); }
	}
	IDirect3DTexture9 *prev = gSkyPrev ? gSkyPrev : gSkyCur;

	float flip  = cfg->flipX ? -1.0f : 1.0f;
	float start = cfg->start < 0.5f ? 0.5f : (cfg->start > 1.0f ? 1.0f : cfg->start);
	float lod   = log2f((float)gSkyW * cam->vwX / ((float)gW * 3.14159265f));   // texels per screen pixel along the panorama
	if(lod < 0.0f) lod = 0.0f;
	float c0[4] = { cam->right[0] * cam->vwX * flip, cam->right[1] * cam->vwX * flip, cam->right[2] * cam->vwX * flip, start };
	float c1[4] = { cam->up[0] * cam->vwY, cam->up[1] * cam->vwY, cam->up[2] * cam->vwY, mix };
	float c2[4] = { cam->at[0], cam->at[1], cam->at[2], cfg->bright };
	float c3[4] = { cam->nearZ * cam->farZ, cam->farZ, cam->farZ - cam->nearZ, lod };
	float rtc[4] = { 1.0f / (float)gW, 1.0f / (float)gH, 0, 0 };

	gSB->Capture();                                    // RenderWare caches states, so restore them exactly
	IDirect3DSurface9 *ds = NULL;
	dev->GetDepthStencilSurface(&ds);
	dev->SetDepthStencilSurface(NULL);                 // depth must not be bound while it is sampled

	dev->StretchRect(rt, NULL, gSceneSurf, NULL, D3DTEXF_NONE);
	dev->SetRenderState(D3DRS_ZENABLE, FALSE);
	dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
	dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
	dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
	dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
	dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	setSampler(dev, 0, D3DTEXF_POINT, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP);
	setSampler(dev, 1, D3DTEXF_POINT, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP);
	setSampler(dev, 2, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTADDRESS_WRAP, D3DTADDRESS_CLAMP);
	setSampler(dev, 3, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTADDRESS_WRAP, D3DTADDRESS_CLAMP);
	dev->SetTexture(0, gScene);
	dev->SetTexture(1, depth);
	dev->SetTexture(2, gSkyCur);
	dev->SetTexture(3, prev);
	dev->SetVertexDeclaration(gDecl);
	dev->SetVertexShader(gVS);
	dev->SetPixelShader(gPS);
	dev->SetVertexShaderConstantF(8, rtc, 1);
	dev->SetPixelShaderConstantF(0, c0, 1);
	dev->SetPixelShaderConstantF(1, c1, 1);
	dev->SetPixelShaderConstantF(2, c2, 1);
	dev->SetPixelShaderConstantF(3, c3, 1);
	static const float quad[8] = { -1, 1,  1, 1,  -1, -1,  1, -1 };
	dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));

	dev->SetTexture(0, NULL); dev->SetTexture(1, NULL); dev->SetTexture(2, NULL); dev->SetTexture(3, NULL);
	dev->SetDepthStencilSurface(ds);
	REL(ds);
	gSB->Apply();
	REL(rt);
}
