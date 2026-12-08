# DualPass + HBAO+ AO + SMAA

Standalone .asi for GTA SA 1.0 US. Only three features are left:

1. **Dual pass** - SkyGfx 4.2b's PS2 dual-pass transparency (default objects, peds, vehicles, buildings, grass). `[DualPass]` in the ini.
2. **Ambient occlusion** - native port of NVIDIA HBAO+ 3.1, no ReShade. `[AO]` in the ini. Needs game antialiasing OFF. F9 cycles AO on / AO-only view / off. Log: `dualpass_ssao.log`.
3. **SMAA 1x** - 3 passes after the AO, before the HUD. `[Post]` in the ini. F10 toggles it. Log: `dualpass_post.log`.

## SMAA files (required for SMAA)
Add two files from https://github.com/iryoku/smaa to `src/` before building: `SMAA.hlsl` and `Textures/SearchTex.h`. The area lookup table is generated at runtime (`src/areatex_gen.h`), so `AreaTex.h` is not needed. Diagonal pattern detection is off (SMAA_DISABLE_DIAG_DETECTION); orthogonal edges, which are most of what you see, are full SMAA 1x. Without those two files the mod still builds, but SMAA does nothing.

## Build on GitHub
Upload this folder to a repo (keep `.github/workflows/main.yml`), run the "main" workflow, download the `dualpass` artifact (dualpass.asi + dualpass.ini).

## Sharpen
`sharpen = 1` in `[Post]` adds contrast adaptive sharpening (AMD FidelityFX CAS style) after SMAA, with `sharpness = 0-100`. It needs no extra files and works even with `smaa = 0`. F10 toggles the whole post pass so you can compare.

Don't run this together with skygfx.dll - they patch the same spots.

## FPS stabilizer (`minFps`)
When FPS stays under `minFps`, AO steps down to quality 0 (fast HBAO) and then switches off; it returns when there is headroom. With quality 0 there is nothing cheaper, so it goes straight to off. Default is 50 - set it about 10 below your normal FPS, or 0 to disable.

## Sky panorama (`[Sky]`)
Replaces the sky with a 2:1 panorama from `sky\` next to the .asi (ported from the CM Otimizacao skybox). It is a depth-masked post pass (`post_sky.hlsl`, `sky.cpp`) after the AO and before SMAA/sharpen. Needs game antialiasing OFF, INTZ support and a d3dx9_NN.dll (to read the image). Pick the file and tweak it in the Insert menu. Log: `dualpass_sky.log`.
