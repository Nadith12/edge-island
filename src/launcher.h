#pragma once
#include "apps.h"
constexpr UINT LauncherControls=WM_APP+18;
void showLauncher(HWND owner,POINT anchor,bool below,const std::vector<DockApp>& apps);
void closeLauncher();
void disposeLauncher();
