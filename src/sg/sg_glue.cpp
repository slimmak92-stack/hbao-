// sg_glue.cpp - the parts of SkyGfx Extended's main.cpp that the building pipe, vehicle pipe,
// sphere-map reflections and stochastic texturing need. No post effects, no dual pass.
// SkyGfx is by aap and contributors.

#include "skygfx.h"
#include "neo.h"
#include "debugmenu_public.h"
#include "sg_glue.h"
#include "imgui.h"

// ---------- globals the SkyGfx sources expect ----------
HMODULE dllModule;
HMODULE UG_mod;
DebugMenuAPI gDebugMenuAPI;
char asipath[MAX_PATH];

int numConfigs = 1;
int currentConfig = 0;
Config configs[10];
Config *config = &configs[0];

bool iCanHasbuildingPipe;
int explicitBuildingPipe = -1;
bool forceWindShader;
bool gRenderingSpheremap;
CVector reflectionCamPos;
CVector2D windPos;

void *simplePS, *simpleStochasticPS;
// post effect shaders live in SkyGfx's postfx.cpp, which is not used here
void *iiiTrailsPS, *vcTrailsPS, *gradingPS, *contrastPS, *blurPS, *radiosityPS;

RwTexture *WaterDrops::ms_maskTex;

extern char sgStochasticList[2048];	// texdb.cpp
extern float sgUniformLimit;	// buildingPipe.cpp
void envmaphooks(void);
void hooktexdb(void);

WRAPPER double CTimeCycle_GetAmbientRed(void) { EAXJMP(0x560330); }
WRAPPER double CTimeCycle_GetAmbientGreen(void) { EAXJMP(0x560340); }
WRAPPER double CTimeCycle_GetAmbientBlue(void) { EAXJMP(0x560350); }

WRAPPER RwStream* RwStreamOpen(RwStreamType type, RwStreamAccessType accessType, const void* pData) { EAXJMP(0x7ECEF0); }
WRAPPER RwBool RwStreamFindChunk(RwStream* stream, RwUInt32 type, RwUInt32* lengthOut, RwUInt32* versionOut) { EAXJMP(0x7ED2D0); }
WRAPPER RwTexDictionary* RwTexDictionaryStreamRead(RwStream* stream) { EAXJMP(0x804C30); }
WRAPPER RwBool RwStreamClose(RwStream* stream, void* pData) { EAXJMP(0x7ECE20); }
WRAPPER RwTexDictionary* RwTexDictionarySetCurrent(RwTexDictionary* pDict) { EAXJMP(0x7F3A70); }
WRAPPER RwTexture* RwTextureRead(const char *name, const char *maskName) { EAXJMP(0x7F3AC0); }
WRAPPER void _rwD3D9RenderStateFlushCache(void) { EAXJMP(0x7FC200); }

static void
sgLog(const char *msg)
{
	FILE *f = fopen("hbao_world.log", "a");
	if(f){ fprintf(f, "%s\n", msg); fclose(f); }
}

char*
getpath(char *path)
{
	static char tmppath[MAX_PATH];
	FILE *f = fopen(path, "r");
	if(f){
		fclose(f);
		return path;
	}
	strncpy(tmppath, asipath, MAX_PATH - 1);
	strncat(tmppath, path, MAX_PATH - 1 - strlen(tmppath));
	f = fopen(tmppath, "r");
	if(f){
		fclose(f);
		return tmppath;
	}
	return NULL;
}

// SAMP changes render states directly, so re-sync fog before drawing (from SkyGfx)
static bool fixingSAMP;
void
fixSAMP(void)
{
	static D3DCAPS9 *Caps=(D3DCAPS9*)0xC9BF00;
	static int *FogConvTable=(int*)0x8848FC;
	if(!fixingSAMP)
		return;
	int fog, fogtype;
	RwRenderStateGet(rwRENDERSTATEFOGENABLE, &fog);
	RwRenderStateGet(rwRENDERSTATEFOGTYPE, &fogtype);
	_rwD3D9RenderStateFlushCache();
	RwD3D9SetRenderState(D3DRS_FOGENABLE, fog);
	d3d9device->SetRenderState(D3DRS_FOGENABLE, fog);
	int table, vertex;
	if((Caps->RasterCaps & D3DPRASTERCAPS_FOGTABLE) && (Caps->RasterCaps & D3DPRASTERCAPS_WFOG)){
		table = FogConvTable[fogtype];
		vertex = D3DFOG_NONE;
	}else{
		table = D3DFOG_NONE;
		vertex = FogConvTable[fogtype];
	}
	RwD3D9SetRenderState(D3DRS_FOGTABLEMODE, table);
	RwD3D9SetRenderState(D3DRS_FOGVERTEXMODE, vertex);
	d3d9device->SetRenderState(D3DRS_FOGTABLEMODE, table);
	d3d9device->SetRenderState(D3DRS_FOGVERTEXMODE, vertex);
}

// Our vertex shaders write no fog factor, so use per-pixel (table) fog set from the game's own fog values.
// Only when the game has fog on; the sphere-map pass turns it off and computes its own.
static int fogFix = 2;		// 0 = off, 1 = only when the game says fog is on, 2 = always (except the sphere-map pass)
static int fogWasOn;

static bool
applyFog(void)
{
	static D3DCAPS9 *Caps=(D3DCAPS9*)0xC9BF00;
	if(!fogFix || gRenderingSpheremap || Scene.camera == NULL)
		return false;
	int on = 0, color = 0;
	RwRenderStateGet(rwRENDERSTATEFOGENABLE, &on);
	RwRenderStateGet(rwRENDERSTATEFOGCOLOR, &color);
	float start = RwCameraGetFogDistance(Scene.camera);
	float end = RwCameraGetFarClipPlane(Scene.camera);
	bool table = (Caps->RasterCaps & D3DPRASTERCAPS_FOGTABLE) != 0;

	// a few samples in hbao_world.log, 5 seconds apart, to see what the game is really doing
	static DWORD last;
	static int samples;
	if(samples < 12 && GetTickCount() - last > 5000){
		last = GetTickCount();
		samples++;
		char msg[160];
		sprintf(msg, "fog: gameOn=%d color=%08X start=%.1f far=%.1f tableFog=%d samp=%d",
		        on, (unsigned)color, start, end, table, fixingSAMP);
		sgLog(msg);
	}

	if(!table || end <= start || (fogFix == 1 && !on))
		return false;
	fogWasOn = on;
	_rwD3D9RenderStateFlushCache();		// so RW does not overwrite what we set below
	d3d9device->SetRenderState(D3DRS_FOGENABLE, TRUE);
	d3d9device->SetRenderState(D3DRS_FOGCOLOR, (DWORD)color);
	d3d9device->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
	d3d9device->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
	d3d9device->SetRenderState(D3DRS_FOGSTART, *(DWORD*)&start);
	d3d9device->SetRenderState(D3DRS_FOGEND, *(DWORD*)&end);
	return true;
}

void
D3D9Render(RxD3D9ResEntryHeader *resEntryHeader, RxD3D9InstanceData *instanceData)
{
	fixSAMP();
	bool fogged = applyFog();
	if(resEntryHeader->indexBuffer)
		RwD3D9DrawIndexedPrimitive(resEntryHeader->primType, instanceData->baseIndex, 0, instanceData->numVertices, instanceData->startIndex, instanceData->numPrimitives);
	else
		RwD3D9DrawPrimitive(resEntryHeader->primType, instanceData->baseIndex, instanceData->numPrimitives);
	if(fogged)	// put the switch back so 2D drawing is not fogged
		d3d9device->SetRenderState(D3DRS_FOGENABLE, fogWasOn);
}

// the pipes call this name; dual pass was removed, so it is a single draw
void
D3D9RenderDual(int, RxD3D9ResEntryHeader *resEntryHeader, RxD3D9InstanceData *instanceData, TexInfo *)
{
	D3D9Render(resEntryHeader, instanceData);
}

// ---------- gang tags go through the building pipe ----------
static void (*CTagManager__RenderTagForPC)(RpAtomic *atomic);
static void (*CTagManager__SetupAtomic_orig)(RpAtomic *atomic);

static void
CTagManager__SetupAtomic(RpAtomic *atomic)
{
	CTagManager__SetupAtomic_orig(atomic);
	SetPipelineID(atomic, RSPIPE_PC_CustomBuilding_PipeID);
	RpAtomicSetPipeline(atomic, CCustomBuildingPipeline__ObjPipeline);
	atomic->pipeline = CCustomBuildingPipeline__ObjPipeline;
}

static void
CTagManager__RenderTag(RpAtomic *atomic)
{
	atomic->renderCallBack(atomic);
}

// ---------- per frame ----------
static uint32_t RenderScene_A;
static WRAPPER void RenderScene(void) { VARJMP(RenderScene_A); }

static void
RenderScene_hook(void)
{
	// far and fog planes are set after BeginUpdate in Idle(), so restart the update
	RwCameraEndUpdate(Scene.camera);
	RwCameraBeginUpdate(Scene.camera);
	windPos.x += (0.01f + 0.01f * CWeather__WindDir.x) * CTimer__ms_fTimeStep;
	windPos.y += (0.01f + 0.01f * CWeather__WindDir.y) * CTimer__ms_fTimeStep;
	RenderScene();
}

// ---------- init ----------
static int (*PipelinePluginAttach)(void);
static int
myPluginAttach(void)
{
	return (bool)(PipelinePluginAttach() && PDSPipePluginAttach() && TexDBPluginAttach() && EDEDPluginAttach());
}

static void (*InitialiseGame)(void);
static void
InitialiseGame_hook(void)
{
	static bool done;
	if(!done){
		done = true;
		if(iCanHasbuildingPipe){
			InterceptCall(&RenderScene_A, RenderScene_hook, 0x53EABF);
			envmaphooks();
		}
		if(config->vehiclePipe == CAR_ENV){
			neoInit();
			if(!iCanHasNeoCar){
				config->vehiclePipe = CAR_MOBILE;
				sgLog("neo\\neo.txd or neo\\carTweakingTable.dat missing: vehiclePipe falls back to mobile (4)");
			}
		}
		initTexDB();
	}
	InitialiseGame();
}

static int (*IsAlreadyRunning)();
static int
InjectDelayedPatches()
{
	if(IsAlreadyRunning())
		return TRUE;

	fixingSAMP = GetModuleHandleA("samp.dll") != NULL || GetModuleHandleA("SAMPGraphicRestore.asi") != NULL;
	InterceptCall(&InitialiseGame, InitialiseGame_hook, 0x748CFB);

	if(iCanHasbuildingPipe)
		hookBuildingPipe();
	if(config->vehiclePipe >= 0){
		hookVehiclePipe();
		InjectHook(0x4C88F0, 0x5DA610, PATCH_JUMP);	// vehicle pipe for upgrade parts
		static float multipassMultiplier = 1000.0f;	// default 45.0
		Patch<float*>(0x73290A+2, &multipassMultiplier);
	}
	return FALSE;
}

static int
iniInt(const char *ini, const char *key, int def)
{
	return (int)GetPrivateProfileIntA("World", key, def, ini);
}

static float
iniFloat(const char *ini, const char *key, float def)
{
	char buf[32];
	GetPrivateProfileStringA("World", key, "", buf, sizeof(buf), ini);
	return buf[0] >= '-' && buf[0] <= '9' ? (float)atof(buf) : def;
}

void
SG_Init(HMODULE module)
{
	dllModule = module;

	char ini[MAX_PATH];
	GetModuleFileNameA(module, asipath, MAX_PATH);
	strcpy(ini, asipath);
	char *p = strrchr(asipath, '\\');
	if(p) p[1] = '\0';
	p = strrchr(ini, '.');
	if(p) strcpy(p, ".ini");

	if(!iniInt(ini, "world", 0)){
		sgLog("[World] world = 0: building/vehicle pipes not installed");
		return;
	}

	Config *c = config;
	c->version = VERSION;
	c->buildingPipe = iniInt(ini, "buildingPipe", BUILDING_XBOX);
	iCanHasbuildingPipe = c->buildingPipe == BUILDING_PS2 || c->buildingPipe == BUILDING_XBOX;
	if(!iCanHasbuildingPipe)
		c->buildingPipe = BUILDING_PS2;
	c->vehiclePipe = iniInt(ini, "vehiclePipe", CAR_MOBILE);
	if(!((c->vehiclePipe >= CAR_PS2 && c->vehiclePipe <= CAR_MOBILE) || c->vehiclePipe == CAR_ENV))
		c->vehiclePipe = -1;
	if(!iCanHasbuildingPipe && (c->vehiclePipe == CAR_MOBILE || c->vehiclePipe == CAR_ENV))
		c->vehiclePipe = -1;	// sphere maps need the building pipe

	fogFix = iniInt(ini, "fogFix", 2);
	c->stochastic = iniInt(ini, "stochastic", 1) != 0;
	sgUniformLimit = iniFloat(ini, "stochasticLimit", 14.0f);
	c->detailMaps = iniInt(ini, "detailMaps", 0) != 0;
	GetPrivateProfileStringA("World", "stochasticTextures", "*grass*,*sand*,*dirt*,*rock*,*ground*,des_*,!*road*,!*blend*,!*blnd*,!*edge*,!*verge*,!*path*,!*track*,!*kerb*", sgStochasticList, sizeof(sgStochasticList), ini);

	c->envMapSize = iniInt(ini, "envMapSize", 256);
	int size = 64;
	while(size < c->envMapSize && size < 1024) size *= 2;
	c->envMapSize = size;
	c->envMapFarClipMult = iniFloat(ini, "envMapFarClipMult", 1.0f);
	c->envMapUseLODs = iniInt(ini, "envMapUseLODs", 0) != 0;
	c->envShininessMult = iniFloat(ini, "envShininessMult", 1.0f);
	c->envSpecularityMult = iniFloat(ini, "envSpecularityMult", 1.0f);
	c->envPower = iniFloat(ini, "envPower", 20.0f);
	c->envFresnel = iniFloat(ini, "envFresnel", 0.7f);
	c->neoShininessMult = c->neoSpecularityMult = c->leedsShininessMult = 1.0f;

	// fix order of matrix multiplication
	InjectHook(0x7646E0, _rwD3D9VSGetComposedTransformMatrix, PATCH_JUMP);
	IsAlreadyRunning = (int(*)())(*(int*)(0x74872D+1) + 0x74872D + 5);
	InjectHook(0x74872D, InjectDelayedPatches);
	InterceptCall(&PipelinePluginAttach, myPluginAttach, 0x53D903);
	hooktexdb();

	if(iCanHasbuildingPipe){
		InterceptCall(&CTagManager__RenderTagForPC, CTagManager__RenderTag, 0x534335);
		InterceptCall(&CTagManager__SetupAtomic_orig, CTagManager__SetupAtomic, 0x4C4412);
		*(void**)0xA9AD78 = (void*)TagRenderCB;
	}
	sgLog("world pipes installed (build v11)");
}

void
SG_DrawMenu(void)
{
	if(!ImGui::CollapsingHeader("World (SkyGfx)"))
		return;
	if(config->version != VERSION){
		ImGui::Text("Off. Set world = 1 in hbao.ini and restart.");
		return;
	}
	ImGui::Checkbox("Stochastic texturing", (bool*)&config->stochastic) ;
	ImGui::Checkbox("Detail maps", (bool*)&config->detailMaps);
	ImGui::SliderFloat("Env map distance", &config->envMapFarClipMult, 0.25f, 4.0f);
	ImGui::SliderFloat("Env shininess", &config->envShininessMult, 0.0f, 4.0f);
	ImGui::SliderFloat("Env specularity", &config->envSpecularityMult, 0.0f, 4.0f);
	ImGui::SliderFloat("Env power", &config->envPower, 1.0f, 100.0f);
	ImGui::SliderFloat("Env fresnel", &config->envFresnel, 0.0f, 1.0f);
}

void
SG_Save(const char *ini)
{
	if(config->version != VERSION)
		return;
	auto wr = [&](const char *key, float v){
		char buf[32];
		sprintf(buf, "%g", v);
		WritePrivateProfileStringA("World", key, buf, ini);
	};
	wr("stochastic", config->stochastic ? 1.0f : 0.0f);
	wr("detailMaps", config->detailMaps ? 1.0f : 0.0f);
	wr("envMapFarClipMult", config->envMapFarClipMult);
	wr("envShininessMult", config->envShininessMult);
	wr("envSpecularityMult", config->envSpecularityMult);
	wr("envPower", config->envPower);
	wr("envFresnel", config->envFresnel);
}
