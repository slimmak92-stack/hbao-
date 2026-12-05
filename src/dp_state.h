#pragma once
// Light device-state save / restore for full-screen passes (much cheaper than a D3DSBT_ALL state block).
// Saves what the FX passes touch: 11 render states, 2 sampler stages, 2 textures, shaders, declaration, stream 0,
// the shader constants we overwrite, the viewport, render target 0 and the depth surface.
// dpSave() returns false (after releasing everything) if the device refuses a Get* call: then do not run the pass.
#include <d3d9.h>
#include <string.h>

static const D3DRENDERSTATETYPE kDPRS[11] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHATESTENABLE, D3DRS_STENCILENABLE,
	D3DRS_FOGENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_CULLMODE, D3DRS_COLORWRITEENABLE, D3DRS_ALPHABLENDENABLE,
	D3DRS_SRCBLEND, D3DRS_DESTBLEND };
static const D3DSAMPLERSTATETYPE kDPSS[5] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV };

struct DPState {
	DWORD rs[11], ss[2][5];
	IDirect3DBaseTexture9 *tex[2];
	IDirect3DVertexShader9 *vs;
	IDirect3DPixelShader9 *ps;
	IDirect3DVertexDeclaration9 *decl;
	DWORD fvf;
	IDirect3DVertexBuffer9 *vb; UINT off, stride;
	float vc8[4], pc[3][4];
	D3DVIEWPORT9 vp;
	IDirect3DSurface9 *rt, *ds;
};

static inline void dpRelease(DPState &s)
{
#define DPREL(p) do{ if(p){ (p)->Release(); (p) = NULL; } }while(0)
	for(int i = 0; i < 2; i++) DPREL(s.tex[i]);
	DPREL(s.vs); DPREL(s.ps); DPREL(s.decl); DPREL(s.vb); DPREL(s.rt); DPREL(s.ds);
#undef DPREL
}

static inline bool dpSave(IDirect3DDevice9 *dev, DPState &s)
{
	memset(&s, 0, sizeof(s));
	bool ok = true;
	for(int i = 0; i < 11 && ok; i++) ok = SUCCEEDED(dev->GetRenderState(kDPRS[i], &s.rs[i]));
	for(int st = 0; st < 2 && ok; st++)
		for(int i = 0; i < 5 && ok; i++) ok = SUCCEEDED(dev->GetSamplerState(st, kDPSS[i], &s.ss[st][i]));
	for(int i = 0; i < 2 && ok; i++) ok = SUCCEEDED(dev->GetTexture(i, &s.tex[i]));
	ok = ok && SUCCEEDED(dev->GetVertexShader(&s.vs));
	ok = ok && SUCCEEDED(dev->GetPixelShader(&s.ps));
	ok = ok && SUCCEEDED(dev->GetVertexDeclaration(&s.decl));
	ok = ok && SUCCEEDED(dev->GetFVF(&s.fvf));
	ok = ok && SUCCEEDED(dev->GetStreamSource(0, &s.vb, &s.off, &s.stride));
	ok = ok && SUCCEEDED(dev->GetVertexShaderConstantF(8, s.vc8, 1));
	ok = ok && SUCCEEDED(dev->GetPixelShaderConstantF(0, &s.pc[0][0], 3));
	ok = ok && SUCCEEDED(dev->GetViewport(&s.vp));
	ok = ok && SUCCEEDED(dev->GetRenderTarget(0, &s.rt));
	dev->GetDepthStencilSurface(&s.ds);                      // may legitimately be NULL
	if(!ok) dpRelease(s);
	return ok;
}

static inline void dpRestore(IDirect3DDevice9 *dev, DPState &s)
{
	dev->SetRenderTarget(0, s.rt);
	dev->SetDepthStencilSurface(s.ds);
	for(int i = 0; i < 11; i++) dev->SetRenderState(kDPRS[i], s.rs[i]);
	for(int st = 0; st < 2; st++)
		for(int i = 0; i < 5; i++) dev->SetSamplerState(st, kDPSS[i], s.ss[st][i]);
	for(int i = 0; i < 2; i++) dev->SetTexture(i, s.tex[i]);
	dev->SetVertexShader(s.vs);
	dev->SetPixelShader(s.ps);
	if(s.fvf) dev->SetFVF(s.fvf); else dev->SetVertexDeclaration(s.decl);
	dev->SetStreamSource(0, s.vb, s.off, s.stride);
	dev->SetVertexShaderConstantF(8, s.vc8, 1);
	dev->SetPixelShaderConstantF(0, &s.pc[0][0], 3);
	dev->SetViewport(&s.vp);
	dpRelease(s);
}
