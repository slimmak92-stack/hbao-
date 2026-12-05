// menu.cpp - in-game settings menu for DualPass / HBAO+ / SMAA / sharpen (Dear ImGui, D3D9 + Win32 backends).
//
//  * Open / close with [Menu] toggleKey (default Insert).
//  * LIVE by default (pauseGame = 0): the game keeps running and you tune against the moving picture. The game
//    cannot see the mouse or the keyboard while the menu is open: they are blanked inside DirectInput
//    (IDirectInputDevice8::GetDeviceState / GetDeviceData), and the window messages are swallowed.
//    pauseGame = 1 additionally freezes the game logic (old behaviour, also the automatic fallback if the
//    DirectInput hook cannot be installed).
//  * The menu has its own mouse: raw input (WM_INPUT) feeds ImGui directly as queued events, so a quick click
//    is never lost and a drag never jumps (the OS cursor is re-centred by the game every frame and is ignored).
//  * Everything edits the live config, so changes show immediately. "Save to ini" writes them back.
//  * Drawn from a Present hook, straight onto the backbuffer, so it is never part of the AO / SMAA input.
//  * The AO FPS governor is frozen while the menu is open, so a slider can never be "undone" by the stabilizer.
//  * Needs the Dear ImGui sources in src\imgui\ (see readme.md). Without them this file compiles to stubs.

#define _CRT_SECURE_NO_WARNINGS
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <d3d9.h>
#include <dinput.h>
#include "MemoryMgr.h"
#include "menu.h"

#pragma comment(lib, "dinput8.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "user32.lib")

#if defined(__has_include)
#  if __has_include("imgui.h") && __has_include("imgui_impl_dx9.h") && __has_include("imgui_impl_win32.h")
#    define DP_MENU 1
#    include "imgui.h"
#    include "imgui_impl_dx9.h"
#    include "imgui_impl_win32.h"
#  endif
#endif

static void LOG(const char *fmt, ...)
{
	FILE *f = fopen("dualpass_menu.log", "a");
	if(!f) return;
	va_list ap; va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fclose(f);
}

#ifndef DP_MENU
// ---------------------------------------------------------------------------------------------------
// No Dear ImGui in src\imgui\: the mod builds and runs, there is just no menu.
void Menu_Init(const MenuContext *) { LOG("menu not compiled in: copy Dear ImGui into src\\imgui\\ (see readme.md)"); }
void Menu_Frame(void) {}

#else
// ---------------------------------------------------------------------------------------------------
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// _RwD3DDevice in SA 1.0 US
static IDirect3DDevice9 *&gDev = *(IDirect3DDevice9**)0xC97C28;

// CTimer pause flag byte (SA 1.0 US). Only used with pauseGame = 1 (or as the fallback).
static volatile uint8_t &gPauseFlag = *(volatile uint8_t*)0xB7CB49;

static MenuContext gC;
static bool gHaveCtx, gHooked, gFailed, gImInit, gOpen, gKeyWasDown, gPausedByUs;
static volatile bool gBlockInput;               // read by the DirectInput hooks
static bool gInputHooked;                       // DirectInput hooks installed
static uint8_t gPrevPause;
static HWND gWnd;
static WNDPROC gOldProc;
static float gScale = 1.0f;
static unsigned gFrames;

// The game re-centres the OS cursor every frame, so GetCursorPos is useless while the menu is open.
// The menu reads RAW mouse input (WM_INPUT) and keeps its own cursor position.
static float gMX, gMY;
static float gCursorSpeed = 1.0f;

static ImGuiStyle gBaseStyle;

// what the config looked like at start / at the last save, for "Revert"
static SSAOConfig gSnapAO;
static PostConfig gSnapPost;
static FXConfig gSnapFX;
static int gSnapSsao, gSnapDP[6];

static char  gStatus[96];
static double gStatusUntil;

typedef HRESULT (WINAPI *Present_t)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (WINAPI *Reset_t)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
static Present_t oPresent;
static Reset_t   oReset;

// ---------- DirectInput: blank mouse + keyboard for the game while the menu is open ----------
// The vtable of IDirectInputDevice8A is shared by every device of the class, so patching it through a throw-away
// device also covers the game's own mouse / keyboard devices. Mouse (DIMOUSESTATE / DIMOUSESTATE2) and keyboard
// (256 bytes) states are zeroed; joysticks are left alone.
typedef HRESULT (WINAPI *GetDeviceState_t)(IDirectInputDevice8A*, DWORD, LPVOID);
typedef HRESULT (WINAPI *GetDeviceData_t)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
static GetDeviceState_t oGetState;
static GetDeviceData_t  oGetData;

static HRESULT WINAPI hkGetDeviceState(IDirectInputDevice8A *self, DWORD cb, LPVOID data)
{
	HRESULT hr = oGetState(self, cb, data);
	if(gBlockInput && SUCCEEDED(hr) && data &&
	   (cb == 256 || cb == sizeof(DIMOUSESTATE) || cb == sizeof(DIMOUSESTATE2)))
		memset(data, 0, cb);
	return hr;
}

static HRESULT WINAPI hkGetDeviceData(IDirectInputDevice8A *self, DWORD cb, LPDIDEVICEOBJECTDATA data, LPDWORD n, DWORD flags)
{
	HRESULT hr = oGetData(self, cb, data, n, flags);
	// buffered input: report "nothing happened" while the menu is open (only for mouse / keyboard sized streams)
	if(gBlockInput && SUCCEEDED(hr) && n && *n) *n = 0;
	return hr;
}

static bool hookDirectInput(void)
{
	IDirectInput8A *di = NULL;
	if(FAILED(DirectInput8Create(GetModuleHandleA(NULL), DIRECTINPUT_VERSION, IID_IDirectInput8A, (void**)&di, NULL)) || !di){
		LOG("DirectInput8Create failed");
		return false;
	}
	bool ok = false;
	IDirectInputDevice8A *dev = NULL;
	if(SUCCEEDED(di->CreateDevice(GUID_SysMouse, &dev, NULL)) && dev){
		void **vt = *(void***)dev;
		oGetState = (GetDeviceState_t)vt[9];        // IDirectInputDevice8::GetDeviceState
		oGetData  = (GetDeviceData_t)vt[10];        // IDirectInputDevice8::GetDeviceData
		Patch(&vt[9],  (void*)hkGetDeviceState);
		Patch(&vt[10], (void*)hkGetDeviceData);
		ok = true;
		dev->Release();
	}else
		LOG("DirectInput: could not create the dummy device");
	di->Release();
	return ok;
}

// ---------- snapshot / revert ----------
static void takeSnapshot(void)
{
	gSnapAO = *gC.ao; gSnapPost = *gC.post; gSnapFX = *gC.fx; gSnapSsao = *gC.ssaoEnabled;
	gSnapDP[0] = *gC.dpDefault; gSnapDP[1] = *gC.dpVehicle; gSnapDP[2] = *gC.dpPed;
	gSnapDP[3] = *gC.dpGrass;   gSnapDP[4] = *gC.dpBuilding; gSnapDP[5] = *gC.zwriteThreshold;
}

static void revert(void)
{
	*gC.ao = gSnapAO; *gC.post = gSnapPost; *gC.fx = gSnapFX; *gC.ssaoEnabled = gSnapSsao;
	*gC.dpDefault = gSnapDP[0]; *gC.dpVehicle = gSnapDP[1]; *gC.dpPed = gSnapDP[2];
	*gC.dpGrass = gSnapDP[3];   *gC.dpBuilding = gSnapDP[4]; *gC.zwriteThreshold = gSnapDP[5];
	gC.dpChanged();
}

static void nvidiaDefaults(void)                // NVIDIA's own HBAO+ defaults (quality / range / fps settings untouched)
{
	SSAOConfig &a = *gC.ao;
	a.radius = 1.0f; a.intensity = 1.0f; a.power = 2.0f; a.bias = 0.1f;
	a.smallScale = 1.0f; a.largeScale = 1.0f; a.blurSharpness = 16.0f; a.normalPower = 8.0f;
	a.aoFloor = 0.0f; a.fadeBand = 0.35f; a.compDepthRel = 0.0004f; a.aoTint = 0.0f;
}

// look presets (blur / range / quality settings untouched)
static void lookPreset(int which)               // 0 = soft, 1 = balanced, 2 = strong
{
	static const float P[3][10] = {
		//  radius intens power  bias  small large floor tint  band  blurSharp
		{ 4.5f, 1.00f, 1.30f, 0.16f, 0.50f, 1.10f, 0.25f, 0.25f, 0.55f, 5.0f },
		{ 3.5f, 1.30f, 1.60f, 0.14f, 0.70f, 1.30f, 0.15f, 0.30f, 0.55f, 6.0f },
		{ 3.0f, 1.60f, 1.90f, 0.12f, 0.90f, 1.40f, 0.08f, 0.35f, 0.50f, 8.0f },
	};
	SSAOConfig &a = *gC.ao;
	const float *p = P[which];
	a.radius = p[0]; a.intensity = p[1]; a.power = p[2]; a.bias = p[3];
	a.smallScale = p[4]; a.largeScale = p[5]; a.aoFloor = p[6]; a.aoTint = p[7];
	a.fadeBand = p[8]; a.blurSharpness = p[9];
}

// ---------- save to ini ----------
static bool gSaveOk;
static void wI(const char *sec, const char *key, int v)
{
	char b[32]; sprintf(b, "%d", v);
	if(!WritePrivateProfileStringA(sec, key, b, gC.iniPath)) gSaveOk = false;
}
static int rnd(float v) { return (int)floorf(v + 0.5f); }

static void saveIni(void)
{
	char bak[MAX_PATH + 8];                     // keep the original once (fails silently if a .bak already exists)
	_snprintf(bak, sizeof(bak), "%s.bak", gC.iniPath); bak[sizeof(bak) - 1] = 0;
	CopyFileA(gC.iniPath, bak, TRUE);

	gSaveOk = true;
	const SSAOConfig &a = *gC.ao;
	wI("AO", "ssao", *gC.ssaoEnabled);
	wI("AO", "quality", a.quality);
	wI("AO", "radius", rnd(a.radius * 10.0f));
	wI("AO", "intensity", rnd(a.intensity * 100.0f));
	wI("AO", "power", rnd(a.power * 100.0f));
	wI("AO", "bias", rnd(a.bias * 100.0f));
	wI("AO", "smallScale", rnd(a.smallScale * 100.0f));
	wI("AO", "largeScale", rnd(a.largeScale * 100.0f));
	wI("AO", "blurSharpness", rnd(a.blurSharpness));
	wI("AO", "normalPower", rnd(a.normalPower));
	wI("AO", "fadeDistance", rnd(a.fadeDist));
	wI("AO", "maxRadiusPx", a.maxRadiusPx);
	wI("AO", "updateInterval", a.interval);
	wI("AO", "minFps", rnd(a.minFps));
	wI("AO", "aoFloor", rnd(a.aoFloor * 100.0f));
	wI("AO", "fadeBand", rnd(a.fadeBand * 100.0f));
	wI("AO", "compDepth", rnd(a.compDepthRel * 10000.0f));
	wI("AO", "aoTint", rnd(a.aoTint * 100.0f));

	wI("Post", "smaa", gC.post->smaa);
	wI("Post", "sharpen", gC.post->sharpen);
	wI("Post", "sharpness", rnd(gC.post->sharpness * 100.0f));

	const FXConfig &f = *gC.fx;
	wI("FX", "bloom", f.bloom);
	wI("FX", "bloomThreshold", rnd(f.bloomThreshold * 100.0f));
	wI("FX", "bloomIntensity", rnd(f.bloomIntensity * 100.0f));
	wI("FX", "bloomRadius", rnd(f.bloomRadius * 100.0f));
	wI("FX", "haze", f.haze);
	wI("FX", "hazeStart", rnd(f.hazeStart));
	wI("FX", "hazeEnd", rnd(f.hazeEnd));
	wI("FX", "hazeStrength", rnd(f.hazeStrength * 100.0f));
	wI("FX", "hazeSky", rnd(f.hazeSky * 100.0f));
	wI("FX", "hazeNight", rnd(f.hazeNight * 100.0f));
	wI("FX", "hazeR", rnd(f.hazeColor[0] * 100.0f));
	wI("FX", "hazeG", rnd(f.hazeColor[1] * 100.0f));
	wI("FX", "hazeB", rnd(f.hazeColor[2] * 100.0f));

	wI("DualPass", "dualPassDefault", *gC.dpDefault);
	wI("DualPass", "dualPassVehicle", *gC.dpVehicle);
	wI("DualPass", "dualPassPed", *gC.dpPed);
	wI("DualPass", "dualPassGrass", *gC.dpGrass);
	wI("DualPass", "dualPassBuilding", *gC.dpBuilding);
	wI("DualPass", "zwriteThreshold", *gC.zwriteThreshold);

	wI("Menu", "uiScale", rnd(gScale * 100.0f));
	wI("Menu", "cursorSpeed", rnd(gCursorSpeed * 100.0f));

	snprintf(gStatus, sizeof(gStatus), gSaveOk ? "Saved to %s" : "Could not write %s (read-only?)", strrchr(gC.iniPath, '\\') ? strrchr(gC.iniPath, '\\') + 1 : gC.iniPath);
	gStatusUntil = ImGui::GetTime() + 4.0;
	if(gSaveOk) takeSnapshot();
}

// ---------- small widget helpers ----------
static const char *kFineHint = "\n[hover + Left/Right = fine step, Ctrl+Click = type a value]";

static void Tip(const char *t, bool fine = false)
{
	if(!ImGui::IsItemHovered()) return;
	ImGui::BeginTooltip();
	ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
	ImGui::TextUnformatted(t);
	if(fine) ImGui::TextDisabled("%s", kFineHint + 1);
	ImGui::PopTextWrapPos();
	ImGui::EndTooltip();
}
static void Header(const char *t) { ImGui::Spacing(); ImGui::Separator(); ImGui::TextDisabled("%s", t); }

// Left / Right arrow while the pointer is over the slider = one small step (hold = repeat).
// Dragging a slider with a mouse is coarse; this is how you land on an exact value.
static int arrowStep(void)
{
	if(!ImGui::IsItemHovered() && !ImGui::IsItemActive()) return 0;
	if(ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) return  1;
	if(ImGui::IsKeyPressed(ImGuiKey_LeftArrow,  true)) return -1;
	return 0;
}

static bool Check(const char *label, int *v, const char *tip)
{
	bool b = *v != 0;
	bool ch = ImGui::Checkbox(label, &b);
	if(ch) *v = b ? 1 : 0;
	Tip(tip);
	return ch;
}
static bool SliderF(const char *label, float *v, float lo, float hi, const char *fmt, const char *tip, bool log = false)
{
	bool ch = ImGui::SliderFloat(label, v, lo, hi, fmt, log ? ImGuiSliderFlags_Logarithmic : 0);
	int st = arrowStep();
	if(st){
		float nv = log ? *v * (st > 0 ? 1.04f : 1.0f / 1.04f) : *v + st * (hi - lo) / 200.0f;
		*v = nv; ch = true;
	}
	if(*v < lo) *v = lo;                         // always inside the range, whatever typed / stepped
	if(*v > hi) *v = hi;
	Tip(tip, true);
	return ch;
}
static bool SliderFI(const char *label, float *v, int lo, int hi, const char *tip)   // float stored, whole numbers shown
{
	int i = rnd(*v);
	bool ch = ImGui::SliderInt(label, &i, lo, hi);
	int st = arrowStep();
	if(st){ i += st; ch = true; }
	if(i < lo) i = lo;
	if(i > hi) i = hi;
	if(ch) *v = (float)i;
	Tip(tip, true);
	return ch;
}
static bool SliderI(const char *label, int *v, int lo, int hi, const char *tip)
{
	bool ch = ImGui::SliderInt(label, v, lo, hi);
	int st = arrowStep();
	if(st){ *v += st; ch = true; }
	if(*v < lo) *v = lo;
	if(*v > hi) *v = hi;
	Tip(tip, true);
	return ch;
}

static void applyScale(float s)
{
	ImGuiStyle &st = ImGui::GetStyle();
	st = gBaseStyle;                             // rescale from the pristine style, so sizes never pile up
	st.ScaleAllSizes(s);
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19200
	st.FontScaleMain = s;
#else
	ImGui::GetIO().FontGlobalScale = s;
#endif
}

// ---------- the window ----------
static void tabAO(void)
{
	SSAOConfig &a = *gC.ao;
	Check("Enable AO", gC.ssaoEnabled, "Master switch for the ambient occlusion pass.");

	int mode = SSAO_GetMode();
	ImGui::TextUnformatted("View:"); ImGui::SameLine();
	if(ImGui::RadioButton("AO on", mode == 0)) SSAO_SetMode(0);
	ImGui::SameLine();
	if(ImGui::RadioButton("AO only", mode == 1)) SSAO_SetMode(1);
	Tip("Grayscale AO alone, to check for artifacts (same as the F9 hotkey).");
	ImGui::SameLine();
	if(ImGui::RadioButton("Off", mode == 2)) SSAO_SetMode(2);

	static const char *q[] = { "0  Fast (4 directions, half res)", "1  HBAO+ (8 directions, half res)", "2  HBAO+ FULL (full res, 4x cost)" };
	ImGui::SetNextItemWidth(-1);
	ImGui::Combo("##quality", &a.quality, q, 3);
	Tip("Quality preset. Changes the shader and the AO resolution on the fly.");

	ImGui::TextDisabled("Look preset:"); ImGui::SameLine();
	if(ImGui::SmallButton("Soft"))     lookPreset(0);
	ImGui::SameLine();
	if(ImGui::SmallButton("Balanced")) lookPreset(1);
	ImGui::SameLine();
	if(ImGui::SmallButton("Strong"))   lookPreset(2);
	Tip("One-click starting points for the Look sliders. Fine-tune with the sliders after.");

	Header("Look");
	SliderF("Radius (m)", &a.radius, 0.2f, 15.0f, "%.1f", "World-space AO radius. Bigger = broader, softer shading (and more samples spread out).");
	SliderF("Intensity", &a.intensity, 0.0f, 3.0f, "%.2f", "Overall strength, multiplies both scales below. 1.00 = NVIDIA default.");
	SliderF("Power", &a.power, 1.0f, 4.0f, "%.2f", "Final AO = pow(AO, power). Higher = darker with more contrast.");
	SliderF("Bias", &a.bias, 0.0f, 0.5f, "%.2f", "Hides low-poly / curved-surface artifacts. Raise it if flat surfaces look dirty.");
	SliderF("Small scale", &a.smallScale, 0.0f, 2.0f, "%.2f", "Crisp contact darkening where things touch (first step of each ray).");
	SliderF("Large scale", &a.largeScale, 0.0f, 2.0f, "%.2f", "Soft, broad shading (steps 2..4 of each ray).");
	SliderF("AO floor", &a.aoFloor, 0.0f, 0.9f, "%.2f", "Darkest the AO may get, applied after Power. 0 = can go black, higher = softer grey crevices.");
	SliderF("Cool tint", &a.aoTint, 0.0f, 1.0f, "%.2f", "Shade colour. 0 = neutral grey. Higher = crevices lean blue (lit by the sky), like real shadow.");

	Header("Blur / edges");
	SliderFI("Blur sharpness", &a.blurSharpness, 0, 16, "Higher = the blur keeps depth edges sharper. Lower = smoother, softer AO.");
	SliderFI("Normal match", &a.normalPower, 1, 32, "How strictly blur / upsample match surface normals. High = clean silhouettes, low-poly may look faceted.");
	SliderF("Upsample depth tol.", &a.compDepthRel, 0.0001f, 0.01f, "%.4f", "Depth tolerance of the half-res upsample. Bigger = softer, but can bleed over silhouettes.", true);

	Header("Range / speed");
	SliderFI("Fade distance", &a.fadeDist, 10, 500, "AO fades out and is skipped beyond this distance (game units). Lower = faster.");
	SliderF("Fade band", &a.fadeBand, 0.05f, 1.0f, "%.2f", "Width of the distance fade as a fraction of Fade distance. Wide = far terrain fades slowly.");
	SliderI("Max radius (px)", &a.maxRadiusPx, 8, 128, "Cap on the screen-space radius. Lower = faster.");
	SliderI("Update interval", &a.interval, 0, 4, "Recompute AO every N frames. 1 = every frame (smoothest), 0 = auto (every 2nd frame above ~200 FPS).");
	SliderFI("Min FPS", &a.minFps, 0, 144, "FPS stabilizer: below this AO steps down to quality 0, then off. 0 = disabled. (Frozen while this menu is open.)");
}

static void tabPost(void)
{
	PostConfig &p = *gC.post;
	Check("SMAA 1x", &p.smaa, "Needs SMAA.hlsl, AreaTex.h, SearchTex.h in src\\ at build time, otherwise nothing is drawn. Game AA must be off.");
	Check("Sharpen (CAS)", &p.sharpen, "Contrast adaptive sharpening, runs after SMAA. Needs no extra files.");
	SliderF("Sharpness", &p.sharpness, 0.0f, 1.0f, "%.2f", "0.5 = default. Above ~0.8 can look crunchy.");
	ImGui::Spacing();
	ImGui::TextDisabled("F10 (hotkey) switches the whole post pass off/on to compare.");
}

static void tabFX(void)
{
	FXConfig &f = *gC.fx;
	Check("Bloom", &f.bloom, "Soft glow around bright things (sky, lights, chrome, water sparkle). Cheap: works on small buffers.");
	SliderF("Threshold", &f.bloomThreshold, 0.2f, 1.0f, "%.2f", "How bright a pixel must be to glow. Lower = more of the picture glows.");
	SliderF("Intensity", &f.bloomIntensity, 0.0f, 2.0f, "%.2f", "Strength of the glow. Screen-blended, so it never clips to white.");
	SliderF("Radius", &f.bloomRadius, 0.5f, 2.5f, "%.2f", "Width of the glow. Above ~1.8 it can look blocky.");

	Header("Depth haze");
	Check("Depth haze", &f.haze, "Far things fade into a colour. Reads the AO depth, so AO must be on (ssao = 1).");
	if(!Fx_DepthReady())
		ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "No depth yet: turn AO on (needs ssao = 1 at start).");
	SliderF("Start (m)", &f.hazeStart, 0.0f, 500.0f, "%.0f", "Distance where the haze begins.");
	SliderF("End (m)", &f.hazeEnd, 20.0f, 1500.0f, "%.0f", "Distance where the haze reaches full strength.");
	SliderF("Strength", &f.hazeStrength, 0.0f, 1.0f, "%.2f", "Maximum haze amount at the End distance.");
	SliderF("Sky amount", &f.hazeSky, 0.0f, 1.0f, "%.2f", "How much haze also covers the sky. Raise it if you see a hard line at the horizon.");
	SliderF("Night level", &f.hazeNight, 0.0f, 1.0f, "%.2f", "Haze brightness at night (the game clock drives it). 1 = same as day, low = no glowing fog in the dark.");
	ImGui::ColorEdit3("Haze color", f.hazeColor);
	Tip("Match it to your sky colour near the horizon.");
	ImGui::Spacing();
	ImGui::TextDisabled("F11 (hotkey) switches bloom + haze off/on to compare.");
}

static void tabDual(void)
{
	bool ch = false;
	ch |= Check("Default objects", gC.dpDefault, "SkyGfx PS2-style dual-pass transparency for default atomics.");
	ch |= Check("Vehicles", gC.dpVehicle, "Dual pass for vehicles.");
	ch |= Check("Peds", gC.dpPed, "Dual pass for peds.");
	ch |= Check("Grass", gC.dpGrass, "Dual pass for grass.");
	ch |= Check("Buildings / map objects", gC.dpBuilding, "Palms, fences... Turn off if FPS drops.");
	if(ch) gC.dpChanged();
	SliderI("Z-write threshold", gC.zwriteThreshold, 0, 255, "Alpha value that splits the two passes. PS2 look = 128.");
}

static void tabInfo(void)
{
	SSAOStatus st; SSAO_GetStatus(&st);
	ImGui::Text("FPS (smoothed): %.1f", st.fps);
	static const char *gl[] = { "configured quality", "stepped down to quality 0", "AO switched off by the governor" };
	ImGui::Text("Governor: %s", gl[st.governorLevel < 0 ? 0 : (st.governorLevel > 2 ? 2 : st.governorLevel)]);
	ImGui::TextDisabled("(frozen while this menu is open)");
	ImGui::Text("Rendering quality: %d", st.quality);
	ImGui::Text("AO target: %d x %d", st.aoWidth, st.aoHeight);
	ImGui::Text("Input block: %s", gInputHooked ? "DirectInput (live)" : "NOT installed (set pauseGame = 1 if camera turns)");

	Header("Menu");
	if(ImGui::SliderFloat("UI scale", &gScale, 0.6f, 3.0f, "%.2f")) applyScale(gScale);
	ImGui::SliderFloat("Cursor speed", &gCursorSpeed, 0.2f, 3.0f, "%.2f");
	Tip("Menu cursor speed. Lower = more precise sliders.");
	ImGui::TextDisabled("Open / close: key %d (set in [Menu] toggleKey).", gC.cfg->toggleKey);
	ImGui::TextDisabled("F9: AO on / AO only / off   F10: post pass   F11: bloom + haze");
}

static void buildUI(void)
{
	const float fs = ImGui::GetFontSize();
	ImGui::SetNextWindowPos(ImVec2(fs, fs), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize(ImVec2(fs * 27.0f, fs * 34.0f), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowBgAlpha(0.92f);
	if(!ImGui::Begin("DualPass / HBAO+  settings", NULL, ImGuiWindowFlags_NoCollapse)){ ImGui::End(); return; }

	ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);    // wide sliders = fine control with the mouse

	// leave room for the button row at the bottom: the tabs scroll, the buttons stay in view
	const float footer = ImGui::GetFrameHeightWithSpacing() * 1.4f + ImGui::GetStyle().ItemSpacing.y;
	if(ImGui::BeginChild("##tabs", ImVec2(0, -footer), false)){
		if(ImGui::BeginTabBar("tabs")){
			if(ImGui::BeginTabItem("AO"))        { tabAO();   ImGui::EndTabItem(); }
			if(ImGui::BeginTabItem("Post"))      { tabPost(); ImGui::EndTabItem(); }
			if(ImGui::BeginTabItem("FX"))        { tabFX();   ImGui::EndTabItem(); }
			if(ImGui::BeginTabItem("Dual pass")) { tabDual(); ImGui::EndTabItem(); }
			if(ImGui::BeginTabItem("Info"))      { tabInfo(); ImGui::EndTabItem(); }
			ImGui::EndTabBar();
		}
	}
	ImGui::EndChild();
	ImGui::PopItemWidth();

	ImGui::Separator();
	if(ImGui::Button("Save to ini")) saveIni();
	Tip("Writes the current values to the ini (a .bak copy of the original is made once). Inline ; comments on those lines may be lost.");
	ImGui::SameLine();
	if(ImGui::Button("Revert")) revert();
	Tip("Back to the values at start / the last save.");
	ImGui::SameLine();
	if(ImGui::Button("NVIDIA defaults")) nvidiaDefaults();
	Tip("NVIDIA's HBAO+ defaults for the look / blur values (quality, range and FPS settings are kept).");
	if(ImGui::GetTime() < gStatusUntil) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "%s", gStatus); }

	ImGui::End();
}

// ---------- open / close ----------
static void rawMouse(bool on);

static void setOpen(bool open)
{
	if(open == gOpen) return;
	gOpen = open;
	ImGuiIO &io = ImGui::GetIO();
	io.MouseDrawCursor = open;
	SSAO_SetTuning(open ? 1 : 0);                // the FPS governor must not move anything while the user tunes
	for(int i = 0; i < 3; i++) io.AddMouseButtonEvent(i, false);     // never carry a stuck button over
	if(open){
		RECT rc; GetClientRect(gWnd, &rc);
		gMX = (float)(rc.right / 2); gMY = (float)(rc.bottom / 2);
		rawMouse(true);
		gBlockInput = gInputHooked;              // the game stops seeing mouse + keyboard
		if(gC.cfg->pauseGame){ gPrevPause = gPauseFlag; gPauseFlag = 1; gPausedByUs = true; }
	}else{
		rawMouse(false);
		gBlockInput = false;
		if(gPausedByUs){ gPauseFlag = gPrevPause; gPausedByUs = false; }
	}
}

static bool gameIsForeground(void)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &pid);
	return pid == GetCurrentProcessId();
}

// The game (or a server mod) may have its OWN raw-mouse registration. RIDEV_REMOVE would kill it for good and the
// mouse would be dead after the menu closes. So the previous registration is saved and put back exactly.
static RAWINPUTDEVICE gPrevRid;
static bool gHadPrevRid;

static void rawMouse(bool on)
{
	if(on){
		gHadPrevRid = false;
		UINT n = 0;
		if(GetRegisteredRawInputDevices(NULL, &n, sizeof(RAWINPUTDEVICE)) == (UINT)-1 && n && n <= 32){
			RAWINPUTDEVICE list[32];
			UINT got = n;
			if(GetRegisteredRawInputDevices(list, &got, sizeof(RAWINPUTDEVICE)) != (UINT)-1)
				for(UINT i = 0; i < got; i++)
					if(list[i].usUsagePage == 0x01 && list[i].usUsage == 0x02){ gPrevRid = list[i]; gHadPrevRid = true; }
		}
		RAWINPUTDEVICE rid;
		rid.usUsagePage = 0x01;                  // generic desktop
		rid.usUsage     = 0x02;                  // mouse
		rid.dwFlags     = 0;
		rid.hwndTarget  = gWnd;
		RegisterRawInputDevices(&rid, 1, sizeof(rid));
	}else{
		RAWINPUTDEVICE rid;
		if(gHadPrevRid) rid = gPrevRid;          // give the game its own registration back
		else{
			rid.usUsagePage = 0x01; rid.usUsage = 0x02;
			rid.dwFlags = RIDEV_REMOVE; rid.hwndTarget = NULL;
		}
		RegisterRawInputDevices(&rid, 1, sizeof(rid));
	}
}

// Raw mouse -> ImGui. Buttons and the wheel go in as QUEUED events right when they happen (a click that is
// pressed and released between two frames is still seen as a click). The position is kept in gMX / gMY and
// handed over once per frame in drawMenu().
static void onRawInput(LPARAM l)
{
	RAWINPUT ri; UINT sz = sizeof(ri);
	if(GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
	if(ri.header.dwType != RIM_TYPEMOUSE) return;
	const RAWMOUSE &m = ri.data.mouse;
	RECT rc; GetClientRect(gWnd, &rc);
	if(m.usFlags & MOUSE_MOVE_ABSOLUTE){         // tablets / remote desktop
		gMX = (float)m.lLastX / 65535.0f * (float)rc.right;
		gMY = (float)m.lLastY / 65535.0f * (float)rc.bottom;
	}else{
		gMX += (float)m.lLastX * gCursorSpeed;
		gMY += (float)m.lLastY * gCursorSpeed;
	}
	if(gMX < 0) gMX = 0;
	if(gMY < 0) gMY = 0;
	if(gMX > (float)(rc.right - 1))  gMX = (float)(rc.right - 1);
	if(gMY > (float)(rc.bottom - 1)) gMY = (float)(rc.bottom - 1);

	ImGuiIO &io = ImGui::GetIO();
	USHORT b = m.usButtonFlags;
	if(b) io.AddMousePosEvent(gMX, gMY);         // only with a click / wheel: it lands exactly where the cursor is (plain moves go in once per frame)
	if(b & RI_MOUSE_LEFT_BUTTON_DOWN)   io.AddMouseButtonEvent(0, true);
	if(b & RI_MOUSE_LEFT_BUTTON_UP)     io.AddMouseButtonEvent(0, false);
	if(b & RI_MOUSE_RIGHT_BUTTON_DOWN)  io.AddMouseButtonEvent(1, true);
	if(b & RI_MOUSE_RIGHT_BUTTON_UP)    io.AddMouseButtonEvent(1, false);
	if(b & RI_MOUSE_MIDDLE_BUTTON_DOWN) io.AddMouseButtonEvent(2, true);
	if(b & RI_MOUSE_MIDDLE_BUTTON_UP)   io.AddMouseButtonEvent(2, false);
	if(b & RI_MOUSE_WHEEL) io.AddMouseWheelEvent(0.0f, (float)(short)m.usButtonData / (float)WHEEL_DELTA);
}

// ---------- window procedure: feed ImGui and keep the game from seeing mouse / keyboard while open ----------
static LRESULT CALLBACK hkWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
	if(gOpen){
		if(m == WM_INPUT){ onRawInput(l); return DefWindowProcA(h, m, w, l); }
		if(m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) return 0;     // the OS mouse is ignored: raw input drives the menu
		ImGui_ImplWin32_WndProcHandler(h, m, w, l);               // keyboard / chars / IME / focus
		switch(m){
		case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_CHAR:
			return 0;
		}
	}
	return CallWindowProcA(gOldProc, h, m, w, l);
}

static bool initImGui(IDirect3DDevice9 *dev)
{
	D3DDEVICE_CREATION_PARAMETERS cp;
	if(FAILED(dev->GetCreationParameters(&cp)) || !cp.hFocusWindow){ LOG("no focus window"); return false; }
	gWnd = cp.hFocusWindow;

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = NULL;                       // no imgui.ini in the GTA folder
	io.LogFilename = NULL;
	ImGui::StyleColorsDark();
	{   // a calmer, easier to hit look: round corners, roomy frames, thick slider grabs
		ImGuiStyle &st = ImGui::GetStyle();
		st.WindowRounding = 6.0f; st.FrameRounding = 4.0f; st.GrabRounding = 4.0f;
		st.TabRounding = 4.0f;    st.ScrollbarRounding = 6.0f;
		st.FramePadding = ImVec2(6.0f, 4.0f);
		st.ItemSpacing  = ImVec2(8.0f, 6.0f);
		st.GrabMinSize  = 14.0f;
		gBaseStyle = st;
	}
	if(!ImGui_ImplWin32_Init(gWnd) || !ImGui_ImplDX9_Init(dev)){ LOG("ImGui backend init failed"); return false; }

	RECT rc; GetClientRect(gWnd, &rc);
	float h = (float)(rc.bottom - rc.top);
	gScale = gC.cfg->scale > 0.0f ? gC.cfg->scale : 1.25f * h / 1080.0f;   // 0 = automatic from the resolution (bigger than before)
	if(gScale < 0.9f) gScale = 0.9f;
	if(gScale > 2.5f) gScale = 2.5f;
	gCursorSpeed = gC.cfg->cursorSpeed > 0.0f ? gC.cfg->cursorSpeed : 1.0f;
	applyScale(gScale);

	gOldProc = (WNDPROC)SetWindowLongPtrA(gWnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);
	gImInit = true;

	// Warm-up: build the font atlas and the device objects NOW (one empty frame), not on the first Insert press.
	// That first-use work was a visible hitch right when the menu opened.
	ImGui_ImplDX9_NewFrame();
	ImGui_ImplWin32_NewFrame();
	ImGui::NewFrame();
	ImGui::EndFrame();

	LOG("ImGui menu ready (window %p, scale %.2f)", (void*)gWnd, gScale);
	return true;
}

static void drawMenu(IDirect3DDevice9 *dev)
{
	IDirect3DSurface9 *oldRT = NULL, *bb = NULL;
	dev->GetRenderTarget(0, &oldRT);
	dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
	if(bb && bb != oldRT) dev->SetRenderTarget(0, bb);

	if(SUCCEEDED(dev->BeginScene())){
		ImGui_ImplDX9_NewFrame();
		ImGui_ImplWin32_NewFrame();
		// the backend just read the (stuck) OS cursor: put the raw-input cursor on top, once per frame
		ImGui::GetIO().AddMousePosEvent(gMX, gMY);
		ImGui::NewFrame();
		buildUI();
		ImGui::Render();
		ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());     // saves / restores the device state itself
		dev->EndScene();
	}

	if(bb && bb != oldRT) dev->SetRenderTarget(0, oldRT);
	if(bb) bb->Release();
	if(oldRT) oldRT->Release();
}

static HRESULT WINAPI hkPresent(IDirect3DDevice9 *dev, const RECT *a, const RECT *b, HWND w, const RGNDATA *d)
{
	if(!gFailed){
		// build ImGui a couple of seconds after the hooks went in, so the first Insert press does no heavy work
		if(!gImInit && ++gFrames == 120 && !initImGui(dev)){ gFailed = true; LOG("pre-init failed, menu disabled"); }

		const int key = gC.cfg->toggleKey;
		bool down = key && (GetAsyncKeyState(key) & 0x8000) != 0;
		if(down && !gKeyWasDown && gameIsForeground()){
			if(gImInit || initImGui(dev)) setOpen(!gOpen);
			else gFailed = true;
		}
		gKeyWasDown = down;

		if(gOpen){
			if(gPausedByUs) gPauseFlag = 1;         // keep the game paused while the menu is up (pause mode only)
			drawMenu(dev);
		}
	}
	return oPresent(dev, a, b, w, d);
}

static HRESULT WINAPI hkReset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
	if(gImInit) ImGui_ImplDX9_InvalidateDeviceObjects();    // NewFrame recreates them after the reset
	return oReset(dev, pp);
}

void Menu_Init(const MenuContext *ctx)
{
	if(gHaveCtx) return;
	gC = *ctx;
	gHaveCtx = true;
	takeSnapshot();
}

void Menu_Frame(void)
{
	if(gHooked || gFailed || !gHaveCtx) return;
	if(!gC.cfg->toggleKey){ gFailed = true; return; }       // toggleKey = 0: menu disabled
	IDirect3DDevice9 *dev = gDev;
	if(!dev) return;
	void **vt = *(void***)dev;
	oReset   = (Reset_t)vt[16];                             // IDirect3DDevice9::Reset
	oPresent = (Present_t)vt[17];                           // IDirect3DDevice9::Present
	Patch(&vt[16], (void*)hkReset);
	Patch(&vt[17], (void*)hkPresent);
	gHooked = true;
	gInputHooked = hookDirectInput();
	LOG("menu hooks installed (toggle key %d, live input block %s)", gC.cfg->toggleKey, gInputHooked ? "on" : "OFF");
}
#endif // DP_MENU
