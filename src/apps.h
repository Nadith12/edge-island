#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <memory>
#include <string>
#include <vector>

struct DockApp {
    std::wstring key, label, shortcut, exe, aumid;
    std::vector<HWND> windows;
    std::shared_ptr<Gdiplus::Bitmap> icon;
};
std::vector<DockApp> listApps(std::vector<DockApp> const& previous);
bool openApp(DockApp const& app, HWND active);
void shellKeys(WORD modifier, WORD key);
std::shared_ptr<Gdiplus::Bitmap> copyAppIcon(HICON icon);

// Windows' own notification centre. The documented Win+N shortcut is tried
// first; ms-actioncenter: is the graceful fallback when the key is refused.
enum class NoticeRoute { None, Shortcut, Uri };
NoticeRoute openNotificationCentre();
bool notificationCentreVisible();
