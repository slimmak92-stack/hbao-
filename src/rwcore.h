#pragma once
#include "rwplcore.h"

struct RxPipeline;

struct RwV2d
{
	float x;
	float y;
};

struct RwCamera
{
	char _pad0[0x34];
	RwV2d viewWindow;   // 0x34
	char _pad1[0x2C];   // 0x3C..0x67
	float farPlane;     // 0x68
	float nearPlane;    // 0x6C
};
