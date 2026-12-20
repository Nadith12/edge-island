#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <memory>
#include <filesystem>
#include <string>
#include <vector>

struct DockApp {
    std::wstring key, label, shortcut, exe, aumid;
    std::vector<HWND> windows;
    std::shared_ptr<Gdiplus::Bitmap> icon;
    bool pinned{};
};
bool initializeDockPins(const std::filesystem::path& storage, const std::filesystem::path& shortcuts,
                        std::vector<DockApp>& pins);
std::filesystem::path windowsTaskbarShortcuts();
bool toggleDockPin(const std::filesystem::path& storage, std::vector<DockApp>& pins, const DockApp& app);
std::vector<DockApp> listApps(const std::vector<DockApp>& previous, const std::vector<DockApp>& pins);
bool openApp(DockApp const& app, HWND active);
void shellKeys(WORD modifier, WORD key);
std::shared_ptr<Gdiplus::Bitmap> copyAppIcon(HICON icon);
std::shared_ptr<Gdiplus::Bitmap> launcherIcon(const std::vector<BYTE>& item,int pixels);

// Windows' own notification centre. Win+A (Windows 10) or Win+N (Windows 11)
// is tried first; ms-actioncenter: is the graceful fallback when refused.
enum class NoticeRoute { None, Shortcut, Uri };
NoticeRoute openNotificationCentre();
bool notificationCentreVisible();
// Right-edge flyout shape shared by the route and the harness; widgets and
// other shell windows must not be mistaken for the notification centre.
bool notificationFlyoutWindow(HWND window);
