#pragma once
// Extra effects: BLOOM (glow around bright areas) and DEPTH HAZE (far things fade into a colour).
// Fx_Apply runs once per frame after the AO and before SMAA / sharpen. Haze reads the INTZ depth of the AO module,
// so it needs AO enabled (ssao = 1). Bloom needs nothing extra.

struct FXConfig {
	int   bloom;            // 1 = on
	float bloomThreshold;   // 0.2..1  brightness above which things glow
	float bloomIntensity;   // 0..2    strength of the glow
	float bloomRadius;      // 0.5..2.5 blur width multiplier
	int   haze;             // 1 = on
	float hazeStart;        // game units: haze begins here
	float hazeEnd;          // game units: haze is full strength here
	float hazeStrength;     // 0..1    maximum haze amount
	float hazeSky;          // 0..1    how much of the haze also covers the sky (hides the horizon seam)
	float hazeNight;        // 0..1    haze brightness at night (1 = same as day)
	float hazeColor[3];     // 0..1 rgb
	int   toggleKey;        // virtual-key code, toggles both effects on / off. 0 = none
};

void Fx_Apply(const FXConfig *cfg, float nearZ, float farZ);
int  Fx_DepthReady(void);   // 1 when the AO module has a depth texture the haze can read
