#pragma once
#include "apps.h"
constexpr UINT LauncherClosed=WM_APP+8;
void showLauncher(HWND owner,POINT anchor,bool below,const std::vector<DockApp>& apps);
void closeLauncher();
bool launcherOpen();
void disposeLauncher();
