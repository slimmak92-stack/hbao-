#pragma once
// Contrast + bloom, ported from SkyGfx Extended (contrastPS / radiosity). Full-screen passes over the finished frame.
// Call Fx_Apply once per frame, after AO and sky, before SMAA / sharpen.

struct FxConfig {
	int contrastOn;     // 1 = contrast / brightness pass
	float contrast;     // multiplier around mid grey, 1.0 = no change
	float brightness;   // added after contrast, -1..1, 0 = no change
	int bloomOn;        // 1 = bloom
	float bloomThreshold; // 0..0.95, pixels brighter than this glow
	float bloomIntensity; // bright-pass gain
	float bloomStrength;  // how much bloom is added back
	int bloomPasses;    // blur iterations 1..4
};

void Fx_Apply(const FxConfig *cfg);
