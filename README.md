# DualPass + HBAO+ AO + SMAA

Standalone .asi for GTA SA 1.0 US. Only three features are left:

1. **Dual pass** - SkyGfx 4.2b's PS2 dual-pass transparency (default objects, peds, vehicles, buildings, grass). `[DualPass]` in the ini.
2. **Ambient occlusion** - native port of NVIDIA HBAO+ 3.1, no ReShade. `[AO]` in the ini. Needs game antialiasing OFF. F9 cycles AO on / AO-only view / off. Log: `dualpass_ssao.log`.
3. **SMAA 1x** - 3 passes after the AO, before the HUD. `[Post]` in the ini. F10 toggles it. Log: `dualpass_post.log`.

## SMAA files (required for SMAA)
Add three files from https://github.com/iryoku/smaa to `src/` before building: `SMAA.hlsl`, `AreaTex.h`, `SearchTex.h` (the last two are in `Textures/`). Without them the mod still builds, but SMAA does nothing.

## Build on GitHub
Upload this folder to a repo (keep `.github/workflows/main.yml`), run the "main" workflow, download the `dualpass` artifact (dualpass.asi + dualpass.ini).

## Bloom + depth haze (`[FX]`)
- **Bloom** (`bloom = 1`): soft glow around bright things. Frame is shrunk to half size, bright parts go to quarter size, blurred, then screen-blended back. No full-size copy, so it is cheap.
- **Depth haze** (`haze = 1`): far things fade into a colour (`hazeR/G/B`) between `hazeStart` and `hazeEnd`. It reads the AO depth, so **AO must be on** (`ssao = 1`). The colour dims at night by the game clock (`hazeNight`). If you see a hard line at the horizon, raise `hazeSky` or match the colour to your sky.
- F11 toggles both. Log: `dualpass_fx.log`. Game antialiasing must be off.
- If your GitHub workflow compiles shaders itself, add `fx.hlsl` there too: entries `VSMain`/`g_vsFx`, `PSBright`/`g_psFxBright`, `PSBlur`/`g_psFxBlur`, `PSBloom`/`g_psFxBloom`, `PSHaze`/`g_psFxHaze`, headers `fx_vs.h fx_ps_bright.h fx_ps_blur.h fx_ps_bloom.h fx_ps_haze.h`.

## Sharpen
`sharpen = 1` in `[Post]` adds contrast adaptive sharpening (AMD FidelityFX CAS style) after SMAA, with `sharpness = 0-100`. It needs no extra files and works even with `smaa = 0`. F10 toggles the whole post pass so you can compare.

Don't run this together with skygfx.dll - they patch the same spots.

## FPS stabilizer (`minFps`)
When FPS stays under `minFps`, AO steps down to quality 0 (fast HBAO) and then switches off; it returns when there is headroom. With quality 0 there is nothing cheaper, so it goes straight to off. Default is 50 - set it about 10 below your normal FPS, or 0 to disable.

## In-game menu (Dear ImGui)
Press **Insert** (`[Menu] toggleKey`) in game: sliders for every AO / post / dual-pass setting, applied live. **Save to ini** writes them back (a `dualpass.ini.bak` copy of the original is made once). Log: `dualpass_menu.log`.

- **Live, no freeze** (`pauseGame = 0`, default): the game keeps running while the menu is open. Mouse and keyboard are blanked for the game inside DirectInput, so the camera does not turn and the character does not move. If that block can't be installed the menu pauses the game by itself (the Info tab says which one is active). `pauseGame = 1` always freezes the game logic.
- **Exact values**: hover a slider and press Left / Right for one small step (hold to repeat), or Ctrl+Click to type a number. `cursorSpeed` / the Info tab slider slow the menu cursor down for precise dragging.
- The AO FPS stabilizer (`minFps`) is frozen while the menu is open, so it can never undo a setting you just made.
- The UI is bigger by default (`uiScale = 0` = 125% at 1080p). One-click **Soft / Balanced / Strong** look presets on the AO tab.
- `aoTint` (percent): shade colour of the AO. 0 = grey, 30 = slightly cool/blue like sky-lit shadow.

Add these files from https://github.com/ocornut/imgui to `src/imgui/` before building (flat, no sub-folders):
`imgui.cpp imgui.h imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_internal.h imconfig.h imstb_rectpack.h imstb_textedit.h imstb_truetype.h`
and from its `backends/` folder: `imgui_impl_dx9.cpp imgui_impl_dx9.h imgui_impl_win32.cpp imgui_impl_win32.h`.
Without them the mod still builds, there is just no menu. The build also links `dinput8.lib` and `dxguid.lib` (both ship with the Windows SDK).

AO floor, fade band and the upsample depth tolerance are now runtime values (`aoFloor`, `fadeBand`, `compDepth` in `[AO]`) instead of shader macros.

