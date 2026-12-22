workspace "hbao"
	configurations { "Release", "Debug" }
	location "build"
	platforms { "x32" }

	includedirs { "src", "src/sg", os.getenv("RWSDK36") }
	files { "src/*.*", "src/sg/*.*" }
	removefiles { "src/*.hlsl" }

project "hbao"
	kind "SharedLib"
	language "C++"
	targetdir "bin/%{cfg.buildcfg}"
	targetextension ".asi"
	characterset "MBCS"
	buildoptions { "/Zc:threadSafeInit-" }
	flags { "StaticRuntime" }
	-- compile the AO shaders into headers (fxc comes with the Windows SDK)
	prebuildcommands {
		-- SkyGfx Extended world shaders (same profiles SkyGfx uses). 2_a runs last and wins on equal names.
		'if not exist ..\\src\\sg\\shaders mkdir ..\\src\\sg\\shaders',
		'for %%f in (..\\shaders_sg\\vs\\*.hlsl) do fxc /nologo /T vs_2_0 /E main /Vn g_%%~nf /Fh ..\\src\\sg\\shaders\\%%~nf.h %%f',
		'for %%f in (..\\shaders_sg\\ps\\*.hlsl) do fxc /nologo /T ps_2_a /E main /Vn g_%%~nf /Fh ..\\src\\sg\\shaders\\%%~nf.h %%f',
		'for %%f in (..\\shaders_sg\\ps\\2_a\\*.hlsl) do fxc /nologo /T ps_2_a /E main /Vn g_%%~nf /Fh ..\\src\\sg\\shaders\\%%~nf.h %%f',
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsQuad /Fh ..\\src\\ssao_vs.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAO /Vn g_psAO0 /D NDIR=4 /D NSTEP=4 /Fh ..\\src\\ssao_ps_ao0.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAO /Vn g_psAO1 /D NDIR=8 /D NSTEP=4 /Fh ..\\src\\ssao_ps_ao1.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAO /Vn g_psAO2 /D NDIR=8 /D NSTEP=4 /Fh ..\\src\\ssao_ps_ao2.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsSharpen /Fh ..\\src\\sharpen_vs.h ..\\src\\post_sharpen.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSSharpen /Vn g_psSharpen /Fh ..\\src\\sharpen_ps.h ..\\src\\post_sharpen.hlsl',
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsSky /Fh ..\\src\\sky_vs.h ..\\src\\post_sky.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSSky /Vn g_psSky /Fh ..\\src\\sky_ps.h ..\\src\\post_sky.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBlur /Vn g_psBlur /Fh ..\\src\\ssao_ps_blur.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSComp /Vn g_psComp /Fh ..\\src\\ssao_ps_comp.h ..\\src\\ssao.hlsl',
		'fxc /nologo /O3 /T vs_3_0 /E VSMain /Vn g_vsFx /Fh ..\\src\\fx_vs.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSContrast /Vn g_psFxContrast /Fh ..\\src\\fx_ps_contrast.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBright /Vn g_psFxBright /Fh ..\\src\\fx_ps_bright.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSBlur /Vn g_psFxBlur /Fh ..\\src\\fx_ps_blur.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSAdd /Vn g_psFxAdd /Fh ..\\src\\fx_ps_add.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSSoft /Vn g_psFxSoft /Fh ..\\src\\fx_ps_soft.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSGhost /Vn g_psFxGhost /Fh ..\\src\\fx_ps_ghost.h ..\\src\\fx.hlsl',
		'fxc /nologo /O3 /T ps_3_0 /E PSPs2 /Vn g_psFxPs2 /Fh ..\\src\\fx_ps_ps2.h ..\\src\\fx.hlsl',
	}

	filter "configurations:Release"
		defines { "NDEBUG" }
		optimize "On"
	filter "configurations:Debug"
		defines { "DEBUG" }
		symbols "On"
