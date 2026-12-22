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
	int blurMode;       // 0 = off, 1 = PS2 soft blur (shifted copy), 2 = full screen blur
	float blurRadius;   // size in pixels of a 640 wide screen, scales with resolution
	float blurAmount;   // 0..1, how strongly the blur replaces the sharp frame
};

void Fx_Apply(const FxConfig *cfg);

// PS2 colour filter with blur (SkyGfx). Replaces the game's colour filter call: c1, c2 are its two colours.
// off = blurLeft, blurRight, blurTop, blurBottom (4000 = use the game's value from stream.ini).
// Returns false if it could not draw, then call the game's filter instead.
bool Fx_PS2Filter(unsigned c1, unsigned c2, const int off[4]);
