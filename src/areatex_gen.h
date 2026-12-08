// Runtime generator for the SMAA area lookup table (replaces the precomputed AreaTex.h).
//
// Same layout/format as the original 160x560 A8L8 texture (byte0 = L = .r, byte1 = A = .a):
//   - x 0..79: orthogonal patterns, 5x5 tiles of 16x16 (tile x = e1, tile y = e2, texel x = sqrt-scaled
//     distance to the left line end, texel y = same to the right end), 7 sub-pixel offset rows of 80 texels
//   - x 80..159: diagonal patterns. NOT generated here: SMAA_DISABLE_DIAG_DETECTION is set in post_smaa.hlsl,
//     so the shader never reads that half and it stays zero.
// The orthogonal part reproduces the reference table exactly (verified byte for byte).
#pragma once
#include <math.h>
#include <string.h>

#define AREATEX_WIDTH  160
#define AREATEX_HEIGHT 560
#define AREATEX_PITCH  (AREATEX_WIDTH * 2)

namespace areagen {

struct V2 { double x, y; };
struct A2 { double pos, neg; };      // area above / below the pixel edge line (-> .r / .a)

static A2 areaSeg(V2 p1, V2 p2, double x)
{
	double dx = p2.x - p1.x, dy = p2.y - p1.y;
	double x1 = x, x2 = x + 1.0;
	double a = x1 > p1.x ? x1 : p1.x;
	double c = x2 < p2.x ? x2 : p2.x;
	A2 r = { 0.0, 0.0 };
	if(c <= a) return r;
	double ya = p1.y + dy * (a - p1.x) / dx;
	double yc = p1.y + dy * (c - p1.x) / dx;
	if(ya * yc >= 0.0 || fabs(ya) < 1e-9 || fabs(yc) < 1e-9){
		double s = (ya + yc) / 2.0 * (c - a);
		if(s < 0.0) r.neg = -s; else r.pos = s;
		return r;
	}
	double xm = -p1.y * dx / dy + p1.x;
	double s1 = ya * (xm - a) / 2.0, s2 = yc * (c - xm) / 2.0;
	if(s1 < 0.0) r.neg += -s1; else r.pos += s1;
	if(s2 < 0.0) r.neg += -s2; else r.pos += s2;
	return r;
}
static A2 addA(A2 a, A2 b){ A2 r = { a.pos + b.pos, a.neg + b.neg }; return r; }

static A2 smoothArea(double d, A2 a1, A2 a2)
{
	double t = d / 32.0; if(t > 1.0) t = 1.0; if(t < 0.0) t = 0.0;
	double bp = (sqrt(a1.pos * 8.0) / 2.0 + sqrt(a2.pos * 8.0) / 2.0) / 2.0;
	double bn = (sqrt(a1.neg * 8.0) / 2.0 + sqrt(a2.neg * 8.0) / 2.0) / 2.0;
	A2 r = { bp * (1.0 - t) + (a1.pos + a2.pos) * t, bn * (1.0 - t) + (a1.neg + a2.neg) * t };
	return r;
}

// cl / cr: 0 = no crossing edge, 1 = crossing edge below the line, 2 = above, 3 = both
static A2 areaOrtho(int cl, int cr, double l, double r, double off)
{
	A2 z = { 0.0, 0.0 };
	double d = l + r + 1.0;
	double o1 = 0.5 + off, o2 = 0.5 + off - 1.0;
	V2 L1 = { 0, o1 }, L2 = { 0, o2 }, M = { d / 2.0, 0 }, R1 = { d, o1 }, R2 = { d, o2 };
	if(cl == 0 && cr == 0) return z;
	if(cl == 3 && (cr == 0 || cr == 3)) return z;
	if(cr == 3 && cl == 0) return z;
	if(cr == 0) return areaSeg(cl == 1 ? L2 : L1, M, l);
	if(cl == 0) return areaSeg(M, cr == 1 ? R2 : R1, l);
	if(cl == 1 && cr == 1) return smoothArea(d, areaSeg(L2, M, l), areaSeg(M, R2, l));
	if(cl == 2 && cr == 2) return smoothArea(d, areaSeg(L1, M, l), areaSeg(M, R1, l));
	// Z shapes
	bool leftTop;
	if(cl == 3) leftTop = (cr == 1); else if(cr == 3) leftTop = (cl == 2); else leftTop = (cl == 2);
	V2 a = leftTop ? L1 : L2, b = leftTop ? R2 : R1;
	A2 full = areaSeg(a, b, l);
	if((cl != 3 && cr != 3) && fabs(off) > 0.0){
		A2 h = addA(areaSeg(a, M, l), areaSeg(M, b, l));
		A2 o = { (full.pos + h.pos) / 2.0, (full.neg + h.neg) / 2.0 };
		return o;
	}
	return full;
}

static void generate(unsigned char *out)       // AREATEX_PITCH * AREATEX_HEIGHT bytes
{
	static const double offs[7] = { 0.0, 0.25, -0.25, 0.125, -0.125, 0.375, -0.375 };
	static const int state[5] = { 0, 1, -1 /* e = 2: never occurs, left empty */, 2, 3 };
	memset(out, 0, AREATEX_PITCH * AREATEX_HEIGHT);
	for(int sub = 0; sub < 7; sub++)
		for(int e2 = 0; e2 < 5; e2++)
			for(int e1 = 0; e1 < 5; e1++){
				if(state[e1] < 0 || state[e2] < 0) continue;
				for(int y = 0; y < 16; y++)
					for(int x = 0; x < 16; x++){
						A2 a = areaOrtho(state[e1], state[e2], (double)(x * x), (double)(y * y), offs[sub]);
						unsigned char *p = out + ((80 * sub + 16 * e2 + y) * AREATEX_WIDTH + 16 * e1 + x) * 2;
						double v0 = a.pos * 255.0, v1 = a.neg * 255.0;
						p[0] = (unsigned char)(v0 > 255.0 ? 255 : (int)v0);
						p[1] = (unsigned char)(v1 > 255.0 ? 255 : (int)v1);
					}
			}
}

} // namespace areagen
