// main.cpp - DualPass + HBAO+ AO + SMAA, GTA SA 1.0 US. Hot-path optimised build.
// Based on SkyGfx 4.2b by aap. ASI, raw game addresses (no plugin-sdk globals needed for the hot path).
//
// OPTIMISATION NOTES (what changed vs. the straightforward version, and why)
//  [MEM]  Zero heap use at runtime: config is one static POD, no new/malloc/std::string anywhere in
//         the render hooks. All per-frame state is static or on the stack.
//  [CALL] RwRenderStateSet/Get used to re-read RwGlobals (0xC97B24) and the device vtable on EVERY call
//         (~10 calls per dual-pass atomic, hundreds of atomics per frame). The two function pointers are
//         now resolved ONCE on the first rendered frame and called directly -> removes 2 dependent loads
//         per state change.
//  [BRANCH] Per-category flags are folded into one bitmask (cfg.mask) after load, and the pipeline
//         pointers are compared in the order of frequency. Disabled categories cost one AND + branch.
//  [STATE] The zwrite Get() is only issued for pipelines that need it (default / car / building);
//         skin pipe (peds) and grass skip it. The alpha-test state is saved/restored around the two
//         passes only (2 Get + 4 Set), nothing else is touched.
//  [INLINE] Every helper in the render path is __forceinline; the two callbacks are the only call
//         boundaries the game sees.
//  [ONCE]  The colour-filter hook is installed once on the first frame (after all other ASIs loaded),
//         with a single predictable-not-taken branch afterwards. Config is read once in DllMain.
//  [THROTTLE] Hotkey polling (GetAsyncKeyState is a syscall-ish call) runs every 8th frame instead of
//         every frame; no per-frame work happens when AO/SMAA are disabled in the ini.
//  [NOTE] CPed/CVehicle loops, distance checks and squared-distance math are not applicable here:
//         this plugin only hooks render callbacks and never iterates entities, so there is nothing
//         to cull or throttle spatially. The 'skip when paused' rule is deliberately NOT applied to
//         AO/SMAA: skipping them in the pause menu would make the frame flicker between processed and
//         unprocessed images.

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

#define DP_INLINE __forceinline
#define DP_LIKELY(x)   (x)
#define DP_UNLIKELY(x) (x)

// alpha test render states / functions (RW 3.6 numbering)
#define rwRENDERSTATEALPHATESTFUNCTION     ((RwRenderState)29)
#define rwRENDERSTATEALPHATESTFUNCTIONREF  ((RwRenderState)30)
#define rwALPHATESTFUNCTIONLESS            2
#define rwALPHATESTFUNCTIONGREATEREQUAL    7

// [CALL] device state functions, resolved once (RwGlobals* at 0xC97B24; fpRenderStateSet = +0x20, Get = +0x24)
typedef RwBool (*DPStateFn)(int state, void *value);
static DPStateFn gSetState, gGetState;
static bool gInitDone;
#define SETRS(s, v) gSetState((int)(s), (void*)(uintptr_t)(v))
#define GETRS(s, p) gGetState((int)(s), (void*)(p))

// ---------- game addresses (SA 1.0 US) ----------
static int &defaultPipeIdx = *(int*)0xC9BC60;
static RxPipeline *&skinPipe   = *(RxPipeline**)0xC978C4;
static RxPipeline *&carPipe    = *(RxPipeline**)0xC02D24;   // CCustomCarEnvMapPipeline::ObjPipeline
static RxPipeline *&bldgPipe   = *(RxPipeline**)0xC02C68;   // CCustomBuildingPipeline::ObjPipeline
static RxPipeline *&bldgDNPipe = *(RxPipeline**)0xC02C1C;   // CCustomBuildingDNPipeline::ObjPipeline
static RpAtomic *(*plantTab0)[4] = (RpAtomic *(*)[4])0xC039F0;
static RpAtomic *(*plantTab1)[4] = (RpAtomic *(*)[4])0xC03A00;

WRAPPER RxPipeline *RxPipelineExecute(RxPipeline *pipeline, void *data, RwBool heapReset) { EAXJMP(0x805710); }

// ---------- config: one static POD, read once ----------
enum { M_DEF = 1, M_VEH = 2, M_PED = 4, M_GRASS = 8, M_BLDG = 16 };
static unsigned gMaskFull;                           // per-category mask from the ini (kept for the menu toggle)
static struct {
	int global, def, vehicle, ped, grass, building;
	int zwriteThreshold;
	unsigned mask;                               // [BRANCH] folded category flags
	int ssao; SSAOConfig ssaoCfg;
	PostConfig postCfg;
	SkyConfig sky;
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

	// -1 = "not set, use global"
	cfg.global  = readInt("DualPass", "dualPass", 1, path);
	cfg.def     = readInt("DualPass", "dualPassDefault", -1, path);
	cfg.vehicle = readInt("DualPass", "dualPassVehicle", -1, path);
	cfg.ped     = readInt("DualPass", "dualPassPed", -1, path);
	cfg.grass   = readInt("DualPass", "dualPassGrass", -1, path);
	cfg.building = readInt("DualPass", "dualPassBuilding", -1, path);
	cfg.zwriteThreshold = readInt("DualPass", "zwriteThreshold", 128, path);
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
	if(cfg.def < 0)     cfg.def = cfg.global;
	if(cfg.vehicle < 0) cfg.vehicle = cfg.global;
	if(cfg.ped < 0)     cfg.ped = cfg.global;
	if(cfg.grass < 0)   cfg.grass = cfg.global;
	if(cfg.building < 0) cfg.building = cfg.global;
	if(cfg.zwriteThreshold < 0) cfg.zwriteThreshold = 0;
	if(cfg.zwriteThreshold > 255) cfg.zwriteThreshold = 255;
}


// ---------- dual pass core ----------
// Pass 1: alpha >= threshold, z-write ON.  Pass 2: alpha < threshold, z-write OFF (no depth holes).
static DP_INLINE RxPipeline*
executeDual(RxPipeline *pipe, RpAtomic *atomic, int zwrite)
{
	int alphatest, alpharef;
	GETRS(rwRENDERSTATEALPHATESTFUNCTION, &alphatest);
	GETRS(rwRENDERSTATEALPHATESTFUNCTIONREF, &alpharef);
	SETRS(rwRENDERSTATEALPHATESTFUNCTIONREF, cfg.zwriteThreshold);
	SETRS(rwRENDERSTATEALPHATESTFUNCTION, rwALPHATESTFUNCTIONGREATEREQUAL);
	RxPipeline *p1 = RxPipelineExecute(pipe, atomic, 1);
	if(p1 == NULL){                                   // pass 1 failed: restore states and report failure, no 2nd pass
		SETRS(rwRENDERSTATEALPHATESTFUNCTION, alphatest);
		SETRS(rwRENDERSTATEALPHATESTFUNCTIONREF, alpharef);
		return NULL;
	}
	SETRS(rwRENDERSTATEZWRITEENABLE, FALSE);
	SETRS(rwRENDERSTATEALPHATESTFUNCTION, rwALPHATESTFUNCTIONLESS);
	pipe = RxPipelineExecute(pipe, atomic, 1);
	SETRS(rwRENDERSTATEZWRITEENABLE, zwrite);         // put back what the caller had, not a blind TRUE
	SETRS(rwRENDERSTATEALPHATESTFUNCTION, alphatest);
	SETRS(rwRENDERSTATEALPHATESTFUNCTIONREF, alpharef);
	return pipe;
}

static DP_INLINE int
zwriteOn(void)
{
	int z = 0;
	GETRS(rwRENDERSTATEZWRITEENABLE, &z);
	return z;
}

typedef void (__cdecl *DPColourFilterFn)(unsigned c1, unsigned c2);
static DPColourFilterFn oColourFilter = (DPColourFilterFn)0x703650;
static void __cdecl myColourFilter(unsigned c1, unsigned c2);

// first rendered frame = every other ASI is loaded; hook the filter now so we chain behind them
static void
firstFrameInit(void)
{
	DWORD g = *(DWORD*)0xC97B24;
	if(g == 0) return;                               // RenderWare not up yet: try again next call
	gSetState = (DPStateFn)*(DWORD*)(g + 0x20);
	gGetState = (DPStateFn)*(DWORD*)(g + 0x24);
	if(gSetState == NULL || gGetState == NULL){ gSetState = gGetState = NULL; return; }
	gInitDone = true;
	{                                                  // always: the Insert menu and every post effect live in this hook
		uint32_t prev = PTRFROMCALL(0x704D1E);
		if(prev != (uint32_t)myColourFilter){
			oColourFilter = (DPColourFilterFn)prev;
			InjectHook(0x704D1E, myColourFilter);
		}
	}
}

// Replaces the game's AtomicDefaultRenderCallBack (default objects, peds, vehicles, map objects)
static RpAtomic*
myDefaultCallback(RpAtomic *atomic)
{
	if(DP_UNLIKELY(!gInitDone)) firstFrameInit();
	if(DP_UNLIKELY(atomic == NULL)) return NULL;      // invalid pointer: bail before touching it
	if(DP_UNLIKELY(!gInitDone)) return RxPipelineExecute(atomic->pipeline ? atomic->pipeline : *(RxPipeline**)(*(DWORD*)0xC97B24 + 0x3C + defaultPipeIdx), atomic, 1) ? atomic : NULL;

	RxPipeline *pipe = atomic->pipeline;
	const unsigned mask = cfg.mask;
	int dodual = 0;
	int zw = 1;                                       // z-write state to restore after the dual pass

	if(pipe == NULL){
		pipe = *(RxPipeline**)(*(DWORD*)0xC97B24 + 0x3C + defaultPipeIdx);
		dodual = (mask & M_DEF) && zwriteOn();
	}else if(pipe == skinPipe){
		if(mask & M_PED){ zw = zwriteOn(); dodual = zw; }   // peds: only split when z-write is really on
	}else if(pipe == carPipe){
		dodual = (mask & M_VEH) && zwriteOn();
	}else if(pipe == bldgPipe || pipe == bldgDNPipe){
		dodual = (mask & M_BLDG) && zwriteOn();
	}

	pipe = dodual ? executeDual(pipe, atomic, zw) : RxPipelineExecute(pipe, atomic, 1);
	return pipe ? atomic : NULL;
}

// grass (plant atomics): always rendered dual-pass when enabled, z-write forced on
static RpAtomic*
grassRenderCallback(RpAtomic *atomic)
{
	if(DP_UNLIKELY(atomic == NULL)) return NULL;
	if(DP_UNLIKELY(!gInitDone)) firstFrameInit();
	RxPipeline *pipe = atomic->pipeline;
	if(pipe == NULL)
		pipe = *(RxPipeline**)(*(DWORD*)0xC97B24 + 0x3C + defaultPipeIdx);
	if(DP_UNLIKELY(pipe == NULL)) return NULL;

	if((cfg.mask & M_GRASS) && gInitDone){
		SETRS(rwRENDERSTATEZWRITEENABLE, TRUE);
		pipe = executeDual(pipe, atomic, TRUE);
	}else
		pipe = RxPipelineExecute(pipe, atomic, 1);
	return pipe ? atomic : NULL;
}

static char (*oPlantInit)(void) = (char (*)(void))0x5DD910;

static char
CPlantMgr_Initialise_hook(void)
{
	char ret = oPlantInit();                         // whatever was there before us (other grass mods chain here too)
	RpAtomic **t0 = (RpAtomic**)plantTab0;
	RpAtomic **t1 = (RpAtomic**)plantTab1;
	for(int i = 0; i < 4; i++){
		if(t0[i]) t0[i]->renderCallBack = grassRenderCallback;
		if(t1[i]) t1[i]->renderCallBack = grassRenderCallback;
	}
	return ret;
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
	GetModuleFileNameA(NULL, path, MAX_PATH);
	char *slash = strrchr(path, '\\');
	if(slash) strcpy(slash + 1, "dualpass.ini");
	auto wrInt = [&](const char *sec, const char *key, int v){
		char b[32]; sprintf(b, "%d", v);
		WritePrivateProfileStringA(sec, key, b, path);
	};
	wrInt("DualPass", "dualPass", cfg.global);
	wrInt("DualPass", "zwriteThreshold", cfg.zwriteThreshold);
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
	wrInt("Sky", "sky", cfg.sky.on);
	wrInt("Sky", "flipX", cfg.sky.flipX);
	wrInt("Sky", "start", (int)(cfg.sky.start * 100.0f + 0.5f));
	wrInt("Sky", "brightness", (int)(cfg.sky.bright * 100.0f + 0.5f));
	WritePrivateProfileStringA("Sky", "file", Sky_Name(Sky_Selected()), path);
	wrInt("Post", "smaa", cfg.postCfg.smaa);
	wrInt("Post", "sharpen", cfg.postCfg.sharpen);
	wrInt("Post", "sharpness", (int)(cfg.postCfg.sharpness * 100.0f + 0.5f));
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
	if(ImGui::Begin("DualPass Settings (Insert)", &g_menuOpen)){
		if(ImGui::Checkbox("DualPass", (bool*)&cfg.global))
			cfg.mask = cfg.global ? (gMaskFull ? gMaskFull : 0x1Fu) : 0;
		ImGui::SliderInt("ZWrite Threshold", &cfg.zwriteThreshold, 0, 255);
		ImGui::Separator();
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
		ImGui::Checkbox("SMAA Ultra", (bool*)&cfg.postCfg.smaa);
		ImGui::Checkbox("Sharpen (CAS)", (bool*)&cfg.postCfg.sharpen);
		ImGui::SliderFloat("Sharpness", &cfg.postCfg.sharpness, 0.0f, 1.0f);
		ImGui::Separator();
		if(ImGui::Button("Save to dualpass.ini"))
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
	oColourFilter(c1, c2);                          // previous filter (game's own + any colour mod)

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
		cfg.mask = (cfg.def ? M_DEF : 0) | (cfg.vehicle ? M_VEH : 0) | (cfg.ped ? M_PED : 0) |
		           (cfg.grass ? M_GRASS : 0) | (cfg.building ? M_BLDG : 0);

		gMaskFull = cfg.mask;
		InjectHook(0x7491C0, myDefaultCallback, PATCH_JUMP);   // default atomics, peds, vehicles, map objects
		if(*(BYTE*)0x5BF8EA == 0xE8){                          // grass: only hook a real CALL, keep its current target
			ExtractCall(&oPlantInit, 0x5BF8EA);
			InjectHook(0x5BF8EA, CPlantMgr_Initialise_hook);
		}
	}
	return TRUE;
}
