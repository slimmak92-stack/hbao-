// main.cpp - HBAO+ AO + sky panorama + SMAA/CAS, GTA SA 1.0 US.
// ASI, raw game addresses. Dual pass was removed: no render callback is hooked any more.
// Everything runs from one hook on the game's colour filter (AO -> sky -> contrast -> bloom -> SMAA/sharpen -> ImGui menu).

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <d3d9.h>
#include <rwcore.h>
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx9.h"
#include <rwplcore.h>
#include <rpworld.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "MemoryMgr.h"
#include "ssao.h"
#include "post.h"
#include "sky.h"
#include "fx.h"
#include "sg/sg_glue.h"

#define DP_UNLIKELY(x) (x)

// ---------- config: one static POD, read once ----------
static struct {
	int ssao; SSAOConfig ssaoCfg;
	PostConfig postCfg;
	SkyConfig sky;
	FxConfig fx;
	int ps2Filter;
	int blurOff[4];	// left, right, top, bottom
} cfg;

static int
readInt(const char *section, const char *key, int def, const char *path)
{
	char buf[32];
	GetPrivateProfileStringA(section, key, "", buf, sizeof(buf), path);
	if(buf[0] == '\0') return def;
	return atoi(buf);
}

static void
readConfig(HINSTANCE hInst)
{
	char path[MAX_PATH];
	GetModuleFileNameA(hInst, path, MAX_PATH);
	char *dot = strrchr(path, '.');
	if(dot) strcpy(dot, ".ini"); else strcat(path, ".ini");

	cfg.ssao          = readInt("AO", "ssao", 0, path);
	cfg.ssaoCfg.quality     = readInt("AO", "quality", 1, path);
	if(cfg.ssaoCfg.quality < 0) cfg.ssaoCfg.quality = 0;
	if(cfg.ssaoCfg.quality > 2) cfg.ssaoCfg.quality = 2;
	cfg.ssaoCfg.radius      = readInt("AO", "radius", 15, path) / 10.0f;
	cfg.ssaoCfg.intensity   = readInt("AO", "intensity", 100, path) / 100.0f;
	cfg.ssaoCfg.power       = readInt("AO", "power", 200, path) / 100.0f;
	cfg.ssaoCfg.bias        = readInt("AO", "bias", 20, path) / 100.0f;
	cfg.ssaoCfg.smallScale  = readInt("AO", "smallScale", 100, path) / 100.0f;
	cfg.ssaoCfg.largeScale  = readInt("AO", "largeScale", 100, path) / 100.0f;
	cfg.ssaoCfg.blurSharpness = readInt("AO", "blurSharpness", 16, path) * 1.0f;
	cfg.ssaoCfg.normalPower   = readInt("AO", "normalPower", 8, path) * 1.0f;
	if(cfg.ssaoCfg.normalPower < 1.0f)  cfg.ssaoCfg.normalPower = 1.0f;
	if(cfg.ssaoCfg.normalPower > 32.0f) cfg.ssaoCfg.normalPower = 32.0f;
	if(cfg.ssaoCfg.power < 1.0f) cfg.ssaoCfg.power = 1.0f;
	if(cfg.ssaoCfg.power > 4.0f) cfg.ssaoCfg.power = 4.0f;
	if(cfg.ssaoCfg.bias  < 0.0f) cfg.ssaoCfg.bias  = 0.0f;
	if(cfg.ssaoCfg.bias  > 0.5f) cfg.ssaoCfg.bias  = 0.5f;
	if(cfg.ssaoCfg.smallScale < 0.0f) cfg.ssaoCfg.smallScale = 0.0f;
	if(cfg.ssaoCfg.smallScale > 2.0f) cfg.ssaoCfg.smallScale = 2.0f;
	if(cfg.ssaoCfg.largeScale < 0.0f) cfg.ssaoCfg.largeScale = 0.0f;
	if(cfg.ssaoCfg.largeScale > 2.0f) cfg.ssaoCfg.largeScale = 2.0f;
	if(cfg.ssaoCfg.blurSharpness < 0.0f)  cfg.ssaoCfg.blurSharpness = 0.0f;
	if(cfg.ssaoCfg.blurSharpness > 16.0f) cfg.ssaoCfg.blurSharpness = 16.0f;
	cfg.ssaoCfg.fadeDist    = (float)readInt("AO", "fadeDistance", 60, path);
	cfg.ssaoCfg.maxRadiusPx = readInt("AO", "maxRadiusPx", 48, path);
	cfg.ssaoCfg.floorV      = readInt("AO", "floor", 15, path) / 100.0f;
	cfg.ssaoCfg.fadeBand    = readInt("AO", "fadeBand", 55, path) / 100.0f;
	cfg.ssaoCfg.nearFade    = readInt("AO", "nearFade", 0, path) / 10.0f;
	cfg.ssaoCfg.farGrow     = readInt("AO", "farRadiusGrow", 0, path) / 100.0f;
	cfg.ssaoCfg.tint[0]     = readInt("AO", "tintR", 255, path) / 255.0f;
	cfg.ssaoCfg.tint[1]     = readInt("AO", "tintG", 255, path) / 255.0f;
	cfg.ssaoCfg.tint[2]     = readInt("AO", "tintB", 255, path) / 255.0f;
	cfg.ssaoCfg.tintStrength = readInt("AO", "tintStrength", 0, path) / 100.0f;
	cfg.ssaoCfg.compDepth   = readInt("AO", "depthTolerance", 9, path) / 10000.0f;
	cfg.ssaoCfg.minFps      = (float)readInt("AO", "minFps", 45, path);
	cfg.ssaoCfg.toggleKey   = readInt("AO", "toggleKey", 120, path);   // 120 = F9
	cfg.ssaoCfg.debugView   = readInt("AO", "debugView", 0, path);
	cfg.postCfg.smaa        = readInt("Post", "smaa", 0, path);
	cfg.postCfg.sharpen     = readInt("Post", "sharpen", 0, path);
	cfg.postCfg.sharpness   = readInt("Post", "sharpness", 50, path) / 100.0f;
	if(cfg.postCfg.sharpness < 0.0f) cfg.postCfg.sharpness = 0.0f;
	if(cfg.postCfg.sharpness > 1.0f) cfg.postCfg.sharpness = 1.0f;
	cfg.postCfg.toggleKey   = readInt("Post", "toggleKey", 121, path);                 // 121 = F10
	cfg.ssaoCfg.interval    = readInt("AO", "updateInterval", 1, path);
	cfg.fx.contrastOn      = readInt("Fx", "contrast", 0, path);
	cfg.fx.contrast        = readInt("Fx", "contrastAmount", 100, path) / 100.0f;
	cfg.fx.brightness      = readInt("Fx", "brightness", 0, path) / 100.0f;
	cfg.fx.bloomOn         = readInt("Fx", "bloom", 0, path);
	cfg.fx.bloomThreshold  = readInt("Fx", "bloomThreshold", 60, path) / 100.0f;
	cfg.fx.bloomIntensity  = readInt("Fx", "bloomIntensity", 100, path) / 100.0f;
	cfg.fx.bloomStrength   = readInt("Fx", "bloomStrength", 60, path) / 100.0f;
	cfg.fx.bloomPasses     = readInt("Fx", "bloomPasses", 2, path);
	cfg.ps2Filter  = readInt("Fx", "ps2Filter", 1, path);
	cfg.blurOff[0] = readInt("Fx", "blurLeft",   8, path);
	cfg.blurOff[1] = readInt("Fx", "blurRight",  8, path);
	cfg.blurOff[2] = readInt("Fx", "blurTop",    8, path);
	cfg.blurOff[3] = readInt("Fx", "blurBottom", 8, path);
	cfg.fx.blurMode        = readInt("Fx", "blur", 0, path);
	cfg.fx.blurRadius      = readInt("Fx", "blurRadius", 30, path) / 10.0f;
	cfg.fx.blurAmount      = readInt("Fx", "blurAmount", 50, path) / 100.0f;
	if(cfg.fx.blurMode < 0 || cfg.fx.blurMode > 2) cfg.fx.blurMode = 0;
	if(cfg.fx.blurRadius < 0.0f)  cfg.fx.blurRadius = 0.0f;
	if(cfg.fx.blurRadius > 10.0f) cfg.fx.blurRadius = 10.0f;
	if(cfg.fx.blurAmount < 0.0f) cfg.fx.blurAmount = 0.0f;
	if(cfg.fx.blurAmount > 1.0f) cfg.fx.blurAmount = 1.0f;
	if(cfg.fx.contrast < 0.5f) cfg.fx.contrast = 0.5f;
	if(cfg.fx.contrast > 2.0f) cfg.fx.contrast = 2.0f;
	if(cfg.fx.brightness < -0.5f) cfg.fx.brightness = -0.5f;
	if(cfg.fx.brightness > 0.5f)  cfg.fx.brightness = 0.5f;
	if(cfg.fx.bloomThreshold < 0.0f)  cfg.fx.bloomThreshold = 0.0f;
	if(cfg.fx.bloomThreshold > 0.95f) cfg.fx.bloomThreshold = 0.95f;
	if(cfg.fx.bloomIntensity < 0.0f) cfg.fx.bloomIntensity = 0.0f;
	if(cfg.fx.bloomIntensity > 4.0f) cfg.fx.bloomIntensity = 4.0f;
	if(cfg.fx.bloomStrength < 0.0f) cfg.fx.bloomStrength = 0.0f;
	if(cfg.fx.bloomStrength > 3.0f) cfg.fx.bloomStrength = 3.0f;
	if(cfg.fx.bloomPasses < 1) cfg.fx.bloomPasses = 1;
	if(cfg.fx.bloomPasses > 4) cfg.fx.bloomPasses = 4;
	cfg.sky.on     = readInt("Sky", "sky", 0, path);
	cfg.sky.flipX  = readInt("Sky", "flipX", 0, path);
	cfg.sky.start  = readInt("Sky", "start", 97, path) / 100.0f;
	cfg.sky.bright = readInt("Sky", "brightness", 100, path) / 100.0f;
	cfg.sky.fadeMs = readInt("Sky", "fadeMs", 700, path);
	if(cfg.sky.start < 0.5f) cfg.sky.start = 0.5f;
	if(cfg.sky.start > 1.0f) cfg.sky.start = 1.0f;
	if(cfg.sky.bright < 0.0f) cfg.sky.bright = 0.0f;
	if(cfg.sky.bright > 2.0f) cfg.sky.bright = 2.0f;
	if(cfg.sky.fadeMs < 0) cfg.sky.fadeMs = 0;
	GetPrivateProfileStringA("Sky", "file", "", cfg.sky.file, sizeof(cfg.sky.file), path);
	Sky_Init(hInst, cfg.sky.file);
	if(cfg.ssaoCfg.interval < 0) cfg.ssaoCfg.interval = 0;
	if(cfg.ssaoCfg.interval > 4) cfg.ssaoCfg.interval = 4;
}


typedef void (__cdecl *DPColourFilterFn)(unsigned c1, unsigned c2);
static DPColourFilterFn oColourFilter = (DPColourFilterFn)0x703650;
static void __cdecl myColourFilter(unsigned c1, unsigned c2);

// hook the game's colour filter call (chains behind whatever is already there)
static void
installColourFilterHook(void)
{
	uint32_t prev = PTRFROMCALL(0x704D1E);
	if(prev != (uint32_t)myColourFilter){
		oColourFilter = (DPColourFilterFn)prev;
		InjectHook(0x704D1E, myColourFilter);
	}
}

// once per frame, after the game's colour filter: AO, then SMAA, both before the HUD
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static bool g_imguiInit = false;
static bool g_menuOpen = false;
static WNDPROC g_origWndProc = nullptr;
static BYTE g_origRsMouseByte = 0;

static void SetMouseLock(bool unlock)
{
	DWORD oldProt;
	void *addr = (void*)0x7453F0; // RsMouseSetPos
	if(VirtualProtect(addr, 1, PAGE_EXECUTE_READWRITE, &oldProt)){
		if(unlock){
			if(!g_origRsMouseByte) g_origRsMouseByte = *(BYTE*)addr;
			*(BYTE*)addr = 0xC3; // ret
		}else if(g_origRsMouseByte){
			*(BYTE*)addr = g_origRsMouseByte;
		}
		VirtualProtect(addr, 1, oldProt, &oldProt);
	}
}

static LRESULT CALLBACK MenuWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if(msg == WM_KEYDOWN && wParam == VK_INSERT && !(lParam & 0x40000000)){
		g_menuOpen = !g_menuOpen;
		ImGui::GetIO().MouseDrawCursor = g_menuOpen;
		SetMouseLock(g_menuOpen);
		if(g_menuOpen) ClipCursor(NULL);
		return 0;
	}
	if(g_menuOpen){
		ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
		if(msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)
			return 1;
	}
	return CallWindowProcA(g_origWndProc, hWnd, msg, wParam, lParam);
}

static void SaveIni()
{
	char path[MAX_PATH];
	// same file that readConfig loads: hbao.ini next to the .asi
	HMODULE self = NULL;
	GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                   (LPCSTR)&SaveIni, &self);
	GetModuleFileNameA(self, path, MAX_PATH);
	char *dot = strrchr(path, '.');
	if(dot) strcpy(dot, ".ini");
	auto wrInt = [&](const char *sec, const char *key, int v){
		char b[32]; sprintf(b, "%d", v);
		WritePrivateProfileStringA(sec, key, b, path);
	};
	wrInt("AO", "ssao", cfg.ssao);
	wrInt("AO", "quality", cfg.ssaoCfg.quality);
	wrInt("AO", "radius", (int)(cfg.ssaoCfg.radius * 10.0f + 0.5f));
	wrInt("AO", "intensity", (int)(cfg.ssaoCfg.intensity * 100.0f + 0.5f));
	wrInt("AO", "power", (int)(cfg.ssaoCfg.power * 100.0f + 0.5f));
	wrInt("AO", "bias", (int)(cfg.ssaoCfg.bias * 100.0f + 0.5f));
	wrInt("AO", "smallScale", (int)(cfg.ssaoCfg.smallScale * 100.0f + 0.5f));
	wrInt("AO", "largeScale", (int)(cfg.ssaoCfg.largeScale * 100.0f + 0.5f));
	wrInt("AO", "blurSharpness", (int)(cfg.ssaoCfg.blurSharpness + 0.5f));
	wrInt("AO", "normalPower", (int)(cfg.ssaoCfg.normalPower + 0.5f));
	wrInt("AO", "fadeDistance", (int)(cfg.ssaoCfg.fadeDist + 0.5f));
	wrInt("AO", "maxRadiusPx", cfg.ssaoCfg.maxRadiusPx);
	wrInt("AO", "floor", (int)(cfg.ssaoCfg.floorV * 100.0f + 0.5f));
	wrInt("AO", "fadeBand", (int)(cfg.ssaoCfg.fadeBand * 100.0f + 0.5f));
	wrInt("AO", "nearFade", (int)(cfg.ssaoCfg.nearFade * 10.0f + 0.5f));
	wrInt("AO", "farRadiusGrow", (int)(cfg.ssaoCfg.farGrow * 100.0f + 0.5f));
	wrInt("AO", "tintR", (int)(cfg.ssaoCfg.tint[0] * 255.0f + 0.5f));
	wrInt("AO", "tintG", (int)(cfg.ssaoCfg.tint[1] * 255.0f + 0.5f));
	wrInt("AO", "tintB", (int)(cfg.ssaoCfg.tint[2] * 255.0f + 0.5f));
	wrInt("AO", "tintStrength", (int)(cfg.ssaoCfg.tintStrength * 100.0f + 0.5f));
	wrInt("AO", "depthTolerance", (int)(cfg.ssaoCfg.compDepth * 10000.0f + 0.5f));
	wrInt("Fx", "contrast", cfg.fx.contrastOn);
	wrInt("Fx", "contrastAmount", (int)(cfg.fx.contrast * 100.0f + 0.5f));
	wrInt("Fx", "brightness", (int)(cfg.fx.brightness * 100.0f + (cfg.fx.brightness < 0 ? -0.5f : 0.5f)));
	wrInt("Fx", "bloom", cfg.fx.bloomOn);
	wrInt("Fx", "bloomThreshold", (int)(cfg.fx.bloomThreshold * 100.0f + 0.5f));
	wrInt("Fx", "bloomIntensity", (int)(cfg.fx.bloomIntensity * 100.0f + 0.5f));
	wrInt("Fx", "bloomStrength", (int)(cfg.fx.bloomStrength * 100.0f + 0.5f));
	wrInt("Fx", "bloomPasses", cfg.fx.bloomPasses);
	wrInt("Fx", "ps2Filter", cfg.ps2Filter);
	wrInt("Fx", "blurLeft", cfg.blurOff[0]);
	wrInt("Fx", "blurRight", cfg.blurOff[1]);
	wrInt("Fx", "blurTop", cfg.blurOff[2]);
	wrInt("Fx", "blurBottom", cfg.blurOff[3]);
	wrInt("Fx", "blur", cfg.fx.blurMode);
	wrInt("Fx", "blurRadius", (int)(cfg.fx.blurRadius * 10.0f + 0.5f));
	wrInt("Fx", "blurAmount", (int)(cfg.fx.blurAmount * 100.0f + 0.5f));
	wrInt("Sky", "sky", cfg.sky.on);
	wrInt("Sky", "flipX", cfg.sky.flipX);
	wrInt("Sky", "start", (int)(cfg.sky.start * 100.0f + 0.5f));
	wrInt("Sky", "brightness", (int)(cfg.sky.bright * 100.0f + 0.5f));
	WritePrivateProfileStringA("Sky", "file", Sky_Name(Sky_Selected()), path);
	wrInt("Post", "smaa", cfg.postCfg.smaa);
	wrInt("Post", "sharpen", cfg.postCfg.sharpen);
	wrInt("Post", "sharpness", (int)(cfg.postCfg.sharpness * 100.0f + 0.5f));
	SG_Save(path);
}

static void DrawImGuiMenu(IDirect3DDevice9 *dev)
{
	if(!g_imguiInit){
		HWND hwnd = *(HWND*)0xC97C1C;
		if(!hwnd) return;
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGui::StyleColorsDark();
		ImGui_ImplWin32_Init(hwnd);
		ImGui_ImplDX9_Init(dev);
		g_origWndProc = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)MenuWndProc);
		g_imguiInit = true;
	}
	if(!g_menuOpen) return;

	ImGui_ImplDX9_NewFrame();
	ImGui_ImplWin32_NewFrame();
	ImGui::NewFrame();

	ImGui::SetNextWindowSize(ImVec2(380, 560), ImGuiCond_FirstUseEver);
	if(ImGui::Begin("HBAO Settings (Insert)", &g_menuOpen)){
		ImGui::Checkbox("AO (HBAO+)", (bool*)&cfg.ssao);
		ImGui::SliderInt("AO Quality", &cfg.ssaoCfg.quality, 0, 2);
		ImGui::SliderFloat("AO Radius", &cfg.ssaoCfg.radius, 0.5f, 30.0f);
		ImGui::SliderFloat("AO Intensity", &cfg.ssaoCfg.intensity, 0.1f, 3.0f);
		ImGui::SliderFloat("AO Power", &cfg.ssaoCfg.power, 0.5f, 4.0f);
		ImGui::SliderFloat("AO Bias", &cfg.ssaoCfg.bias, 0.0f, 0.5f);
		if(ImGui::CollapsingHeader("AO range / advanced", ImGuiTreeNodeFlags_DefaultOpen)){
			ImGui::SliderFloat("Fade distance", &cfg.ssaoCfg.fadeDist, 10.0f, 500.0f);
			ImGui::SliderFloat("Fade softness", &cfg.ssaoCfg.fadeBand, 0.05f, 1.0f);
			ImGui::SliderFloat("Near fade", &cfg.ssaoCfg.nearFade, 0.0f, 20.0f);
			ImGui::SliderFloat("Far radius growth", &cfg.ssaoCfg.farGrow, 0.0f, 4.0f);
			ImGui::SliderInt("Max radius (px)", &cfg.ssaoCfg.maxRadiusPx, 8, 160);
			ImGui::SliderFloat("Small scale (contact)", &cfg.ssaoCfg.smallScale, 0.0f, 2.0f);
			ImGui::SliderFloat("Large scale (broad)", &cfg.ssaoCfg.largeScale, 0.0f, 2.0f);
			ImGui::SliderFloat("Min brightness (floor)", &cfg.ssaoCfg.floorV, 0.0f, 0.9f);
			ImGui::SliderFloat("Blur sharpness", &cfg.ssaoCfg.blurSharpness, 0.0f, 16.0f);
			ImGui::SliderFloat("Normal power", &cfg.ssaoCfg.normalPower, 1.0f, 32.0f);
			ImGui::SliderFloat("Depth tolerance", &cfg.ssaoCfg.compDepth, 0.0001f, 0.01f, "%.4f");
			ImGui::ColorEdit3("Shadow tint", cfg.ssaoCfg.tint);
			ImGui::SliderFloat("Tint strength", &cfg.ssaoCfg.tintStrength, 0.0f, 1.0f);
		}
		ImGui::Separator();
		if(ImGui::Checkbox("Sky panorama", (bool*)&cfg.sky.on) && cfg.sky.on) SSAO_EnsureDepth();
		if(Sky_Count() > 0){
			int si = Sky_Selected();
			if(ImGui::BeginCombo("Sky", Sky_Name(si))){
				for(int i = 0; i < Sky_Count(); i++)
					if(ImGui::Selectable(Sky_Name(i), i == si)) Sky_Select(i);
				ImGui::EndCombo();
			}
		}else
			ImGui::TextUnformatted("no files in sky\\ next to the .asi");
		ImGui::Checkbox("Flip sky horizontally", (bool*)&cfg.sky.flipX);
		ImGui::SliderFloat("Sky starts at (x far)", &cfg.sky.start, 0.5f, 1.0f);
		ImGui::SliderFloat("Sky brightness", &cfg.sky.bright, 0.0f, 2.0f);
		ImGui::Separator();
		ImGui::Checkbox("Contrast", (bool*)&cfg.fx.contrastOn);
		ImGui::SliderFloat("Contrast amount", &cfg.fx.contrast, 0.5f, 2.0f);
		ImGui::SliderFloat("Brightness", &cfg.fx.brightness, -0.5f, 0.5f);
		ImGui::Checkbox("Bloom", (bool*)&cfg.fx.bloomOn);
		ImGui::SliderFloat("Bloom threshold", &cfg.fx.bloomThreshold, 0.0f, 0.95f);
		ImGui::SliderFloat("Bloom intensity", &cfg.fx.bloomIntensity, 0.0f, 4.0f);
		ImGui::SliderFloat("Bloom strength", &cfg.fx.bloomStrength, 0.0f, 3.0f);
		ImGui::SliderInt("Bloom blur passes", &cfg.fx.bloomPasses, 1, 4);
		ImGui::Checkbox("PS2 colour filter", (bool*)&cfg.ps2Filter);
		ImGui::SliderInt("blurLeft", &cfg.blurOff[0], -64, 64);
		ImGui::SliderInt("blurRight", &cfg.blurOff[1], -64, 64);
		ImGui::SliderInt("blurTop", &cfg.blurOff[2], -64, 64);
		ImGui::SliderInt("blurBottom", &cfg.blurOff[3], -64, 64);
		ImGui::SliderInt("Blur (0 off, 1 PS2, 2 full)", &cfg.fx.blurMode, 0, 2);
		ImGui::SliderFloat("Blur radius", &cfg.fx.blurRadius, 0.0f, 10.0f);
		ImGui::SliderFloat("Blur amount", &cfg.fx.blurAmount, 0.0f, 1.0f);
		ImGui::Separator();
		ImGui::Checkbox("SMAA Ultra", (bool*)&cfg.postCfg.smaa);
		ImGui::Checkbox("Sharpen (CAS)", (bool*)&cfg.postCfg.sharpen);
		ImGui::SliderFloat("Sharpness", &cfg.postCfg.sharpness, 0.0f, 1.0f);
		ImGui::Separator();
		ImGui::Separator();
		SG_DrawMenu();
		if(ImGui::Button("Save to hbao.ini"))
			SaveIni();
	}
	ImGui::End();

	ImGui::EndFrame();
	ImGui::Render();
	ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

static void __cdecl
myColourFilter(unsigned c1, unsigned c2)
{
	// PS2 filter replaces the previous one; otherwise keep the previous filter (game's own + any colour mod)
	if(!cfg.ps2Filter || !Fx_PS2Filter(c1, c2, cfg.blurOff))
		oColourFilter(c1, c2);

	RwCamera *cam = *(RwCamera**)0xC1703C;
	if(DP_UNLIKELY(cam == NULL)) return;

	// Force 16x anisotropic filtering for sharper angled textures
	if(IDirect3DDevice9 *dev = *(IDirect3DDevice9**)0xC97C28){
		for(DWORD s = 0; s < 4; s++){
			dev->SetSamplerState(s, D3DSAMP_MAXANISOTROPY, 16);
			dev->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_ANISOTROPIC);
			dev->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC);
		}
	}

	// AFTER the colour filter so the AO is not tinted by it
	if(cfg.ssao)
		SSAO_Apply(cam->nearPlane, cam->farPlane, cam->viewWindow.x, cam->viewWindow.y, &cfg.ssaoCfg);
	if(cfg.sky.on){
		// camera frame LTM = world-space right / up / at (Z up). Assumes RwFrame::ltm is current after RwCameraBeginUpdate.
		RwFrame *fr = (RwFrame*)cam->object.object.parent;
		if(fr){
			SkyCamera sc;
			sc.nearZ = cam->nearPlane; sc.farZ = cam->farPlane; sc.vwX = cam->viewWindow.x; sc.vwY = cam->viewWindow.y;
			sc.right[0] = fr->ltm.right.x; sc.right[1] = fr->ltm.right.y; sc.right[2] = fr->ltm.right.z;
			sc.up[0] = fr->ltm.up.x;       sc.up[1] = fr->ltm.up.y;       sc.up[2] = fr->ltm.up.z;
			sc.at[0] = fr->ltm.at.x;       sc.at[1] = fr->ltm.at.y;       sc.at[2] = fr->ltm.at.z;
			Sky_Apply(&cfg.sky, &sc);
		}
	}
	if(cfg.fx.contrastOn || cfg.fx.bloomOn || cfg.fx.blurMode)
		Fx_Apply(&cfg.fx);
	if(cfg.postCfg.smaa || cfg.postCfg.sharpen)
		Post_Apply(&cfg.postCfg);
	if(IDirect3DDevice9 *dev = *(IDirect3DDevice9**)0xC97C28)
		DrawImGuiMenu(dev);
}

BOOL WINAPI
DllMain(HINSTANCE hInst, DWORD reason, LPVOID)
{
	if(reason == DLL_PROCESS_ATTACH){
		// same exe-version check SkyGfx uses (SA 1.0 US only)
		if(*(DWORD*)DynBaseAddress(0x82457C) != 0x94BF &&
		   *(DWORD*)DynBaseAddress(0x8245BC) == 0x94BF)
			return FALSE;

		DisableThreadLibraryCalls(hInst);           // no per-thread DllMain callbacks
		readConfig(hInst);
		installColourFilterHook();
		SG_Init(hInst);
	}
	return TRUE;
}
