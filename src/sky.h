#pragma once
// Sky panorama pass (from the CM Otimizacao skybox.fx). Call Sky_Apply once per frame, after the AO and before Post_Apply.
// Needs the INTZ depth texture (SSAO_EnsureDepth installs it, the AO itself may be off), game antialiasing OFF, and a
// d3dx9_NN.dll on the machine (only to decode the image file). Log: dualpass_sky.log.
#include <windows.h>

struct SkyConfig {
	int   on;          // 1 = replace the sky with the panorama
	int   flipX;       // 1 = mirror the horizontal direction (sign of the RW camera right axis is unverified)
	float start;       // fraction of the far plane where the sky starts (0.97 = the MTA radius)
	float bright;      // brightness multiplier, 1 = unchanged
	int   fadeMs;      // cross-fade time when the panorama changes
	char  file[64];    // file name inside the sky\ folder next to the .asi ("" = first one found)
};

struct SkyCamera {     // world space, Z up; right/up/at = camera frame LTM axes
	float nearZ, farZ, vwX, vwY;
	float right[3], up[3], at[3];
};

void        Sky_Init(HINSTANCE hInst, const char *wantedFile);  // scans <asi dir>\sky\*.jpg|png|dds|bmp|tga
int         Sky_Count(void);
const char *Sky_Name(int i);
int         Sky_Selected(void);                // index of the requested panorama, -1 = none
void        Sky_Select(int i);                 // loaded on the next Sky_Apply (render thread)
void        Sky_Apply(const SkyConfig *cfg, const SkyCamera *cam);
