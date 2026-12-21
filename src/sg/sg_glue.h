#pragma once
// SkyGfx Extended world features inside hbao.asi. Plain interface so main.cpp does not need the SkyGfx headers.
#include <windows.h>

void SG_Init(HMODULE module);        // call once from DllMain: reads [World] from hbao.ini and installs hooks
void SG_DrawMenu(void);              // ImGui section, call inside the settings window
void SG_Save(const char *iniPath);   // write the live settings back
