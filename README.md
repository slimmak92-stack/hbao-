# DualPass + HBAO+ AO + SMAA

Standalone .asi for GTA SA 1.0 US. Only three features are left:

1. **Dual pass** - SkyGfx 4.2b's PS2 dual-pass transparency (default objects, peds, vehicles, buildings, grass). `[DualPass]` in the ini.
2. **Ambient occlusion** - native port of NVIDIA HBAO+ 3.1, no ReShade. `[AO]` in the ini. Needs game antialiasing OFF. F9 cycles AO on / AO-only view / off. Log: `dualpass_ssao.log`.
3. **SMAA 1x** - 3 passes after the AO, before the HUD. `[Post]` in the ini. F10 toggles it. Log: `dualpass_post.log`.

## SMAA files (required for SMAA)
Add three files from https://github.com/iryoku/smaa to `src/` before building: `SMAA.hlsl`, `AreaTex.h`, `SearchTex.h` (the last two are in `Textures/`). Without them the mod still builds, but SMAA does nothing.

## Build on GitHub
Upload this folder to a repo (keep `.github/workflows/main.yml`), run the "main" workflow, download the `dualpass` artifact (dualpass.asi + dualpass.ini).

## Sharpen
`sharpen = 1` in `[Post]` adds contrast adaptive sharpening (AMD FidelityFX CAS style) after SMAA, with `sharpness = 0-100`. It needs no extra files and works even with `smaa = 0`. F10 toggles the whole post pass so you can compare.

Don't run this together with skygfx.dll - they patch the same spots.

## FPS stabilizer (`minFps`)
When FPS stays under `minFps`, AO steps down to quality 0 (fast HBAO) and then switches off; it returns when there is headroom. With quality 0 there is nothing cheaper, so it goes straight to off. Default is 50 - set it about 10 below your normal FPS, or 0 to disable.

## Panel fx (`[Fx]`, cm_panel.lua)
`post_fx.hlsl` holds the shaders ported from the CM Otimizacao MTA resource: colour grade (filtro.fx), horizontal bicubic stretch (esticar.fx) and a sky panorama (skybox.fx, rebuilt as a depth-masked pass). They run after the AO and before SMAA/sharpen, and stay idle until `moonloader\\cm_panel.lua` turns them on through the exports `DP_GetSettings` / `DP_SetSky` (struct in `src/fx.h`). The panel can also drive the AO (on / quality / intensity). Log: `dualpass_fx.log`.
The old ssao3d*.fx (dr_ssao) are not ported: the HBAO+ pass already is the AO, the panel's "Graphic 3D" controls map onto it.
