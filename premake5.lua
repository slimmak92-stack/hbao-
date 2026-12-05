workspace "dualpass"
	configurations { "Release", "Debug" }
	location "build"
	platforms { "x32" }

	includedirs { "src", "src/imgui", "src/display", "src/display/d3d11_backend", "src/display/shaders", os.getenv("RWSDK36") }
	files { "src/*.*", "src/imgui/*.cpp", "src/imgui/*.h", "src/display/**.cpp", "src/display/**.h", "src/core/*.cpp", "src/core/*.h" }   -- Dear ImGui for the in-game menu (see readme.md)
	removefiles { "src/*.hlsl", "src/display/shaders/*.hlsl", "src/imgui/imgui_demo.cpp" }

project "dualpass"
	kind "SharedLib"
	language "C++"
	targetdir "bin/%{cfg.buildcfg}"
	targetextension ".asi"
	characterset "MBCS"
	buildoptions { "/Zc:threadSafeInit-", "/std:c++20" }
	defines { "NOMINMAX" }
	files { "src/display/sky_layers.rc" }
	flags { "StaticRuntime" }
	links { "imm32", "dinput8", "dxguid", "d3d11", "dxgi", "ole32", "windowscodecs" }   -- Dear ImGui Win32 backend (IME) + DirectInput (blocks game input while the menu is open)
	-- compile the AO shaders into headers (fxc comes with the Windows SDK)
	prebuildcommands {
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsQuad /Fh ..\\src\\ssao_vs.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAO /Vn g_psAO0 /D NDIR=4 /D NSTEP=4 /Fh ..\\src\\ssao_ps_ao0.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAO /Vn g_psAO1 /D NDIR=8 /D NSTEP=4 /Fh ..\\src\\ssao_ps_ao1.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAO /Vn g_psAO2 /D NDIR=8 /D NSTEP=4 /Fh ..\\src\\ssao_ps_ao2.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsSharpen /Fh ..\\src\\sharpen_vs.h ..\\src\\post_sharpen.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSSharpen /Vn g_psSharpen /Fh ..\\src\\sharpen_ps.h ..\\src\\post_sharpen.hlsl',
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsFx /Fh ..\\src\\fx_vs.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBright /Vn g_psFxBright /Fh ..\\src\\fx_ps_bright.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBlur /Vn g_psFxBlur /Fh ..\\src\\fx_ps_blur.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBloom /Vn g_psFxBloom /Fh ..\\src\\fx_ps_bloom.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSHaze /Vn g_psFxHaze /Fh ..\\src\\fx_ps_haze.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBlur /Vn g_psBlur /Fh ..\\src\\ssao_ps_blur.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSComp /Vn g_psComp /Fh ..\\src\\ssao_ps_comp.h ..\\src\\ssao.hlsl',
	}

	filter "configurations:Release"
		defines { "NDEBUG" }
		optimize "On"
	filter "configurations:Debug"
		defines { "DEBUG" }
		symbols "On"
