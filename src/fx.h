#pragma once
// Panel fx passes (ported from the CM Otimizacao MTA resource): colour grade (filtro.fx), horizontal bicubic
// stretch (esticar.fx), sky panorama (skybox.fx). Call Fx_Apply once per frame, after the AO and before Post_Apply.
// A MoonLoader script drives the passes through the exports at the bottom (see moonloader/cm_panel.lua).
#include <stdint.h>

#define FX_API_VERSION 1

// Shared with Lua through ffi: keep every field 4 bytes wide and the order identical to the ffi.cdef in cm_panel.lua.
struct FxSettings {
	uint32_t size;          // sizeof(FxSettings), written by the plugin; Lua refuses to run on a mismatch
	uint32_t version;       // FX_API_VERSION
	// colour grade (filtro.fx). Neutral = 1,1,0,0,0,0,0,0,0,0
	int32_t  gradeOn;
	float saturation, contrast, brightness, vibrance, warmth, sharpen, clarity, glow, tint, vignette;
	// stretch (esticar.fx). stretchX = left edge of the stretched image in screen pixels (<= 0), stretchW = its width (>= screen width)
	int32_t  stretchOn;
	float stretchX, stretchW, stretchSharp, stretchCrisp;
	// sky panorama. skyStart = fraction of the far plane where the sky begins (0.97 in the MTA script)
	int32_t  skyOn, skyFlipX;
	float skyStart, skyBright;
	// AO control: when aoCtl = 1 these replace [AO] ssao / quality / intensity from the ini
	int32_t  aoCtl, aoOn, aoQuality;
	float aoIntensity;
	// written by the plugin: 0 = idle, 1 = running, < 0 = failed (FX_ERR_*)
	int32_t  statusGrade, statusStretch, statusSky;
};

enum {
	FX_ERR_NO_DEVICE   = -1,
	FX_ERR_NO_D3DX     = -2,   // no d3dx9_NN.dll could be loaded (needed only to read the panorama image)
	FX_ERR_NO_DEPTH    = -3,   // INTZ depth texture not available (GPU without INTZ, or game antialiasing on)
	FX_ERR_NO_TEXTURE  = -4,   // no panorama loaded
	FX_ERR_RESOURCES   = -5,   // render target / shader creation failed
	FX_ERR_BAD_ARG     = -6,
	FX_ERR_LOAD        = -7,   // image file missing or unreadable
	FX_ERR_MSAA        = -8    // frame is multisampled: turn the game antialiasing off
};

// Camera data read by main.cpp from the RwCamera (world space, Z up). right/up/at are the camera frame's LTM axes.
struct FxCamera {
	float nearZ, farZ, vwX, vwY;
	float right[3], up[3], at[3];
};

void       Fx_Apply(const FxCamera *cam);
FxSettings *Fx_Settings(void);

extern "C" {
	__declspec(dllexport) uint32_t    __cdecl DP_GetApiVersion(void);
	__declspec(dllexport) FxSettings *__cdecl DP_GetSettings(void);
	// Loads a panorama (2:1, top = zenith) and cross-fades to it. Returns 1 on success, FX_ERR_* otherwise.
	__declspec(dllexport) int         __cdecl DP_SetSky(const char *path, int fadeMs);
	__declspec(dllexport) void        __cdecl DP_ClearSky(void);
}
