#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <memory>
#include <string>
#include <vector>

struct DockApp {
    std::wstring key, label, shortcut;
    std::vector<HWND> windows;
    std::shared_ptr<Gdiplus::Bitmap> icon;
};
std::vector<DockApp> listApps(std::vector<DockApp> const& previous);
void openApp(DockApp const& app, HWND active);
void shellKeys(WORD modifier, WORD key);
std::shared_ptr<Gdiplus::Bitmap> copyAppIcon(HICON icon);
