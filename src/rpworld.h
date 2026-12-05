#pragma once
#include "rwcore.h"

struct RpAtomic;
typedef RpAtomic *(*RpAtomicCallBackRender)(RpAtomic *atomic);

struct RpAtomic
{
	char _pad0[0x48];
	RpAtomicCallBackRender renderCallBack; // 0x48
	char _pad1[0x14];                      // 0x4C..0x5F
	RxPipeline *pipeline;                  // 0x60
};
