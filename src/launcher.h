#pragma once
#include "apps.h"
constexpr UINT LauncherClosed=WM_APP+8;
// Windows 11 uses DWM's corner preference; Windows 10 uses a rounded window
// region so the launcher keeps the same shape. Exposed for the OS harness.
enum class WindowShape { DwmCorners, RoundedRegion, None };
WindowShape applyWindowShape(HWND window,int shapeWidth,int shapeHeight);
void showLauncher(HWND owner,POINT anchor,bool below,const std::vector<DockApp>& apps);
void closeLauncher();
bool launcherOpen();
void refreshLauncherLayout();
void disposeLauncher();
