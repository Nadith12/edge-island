#pragma once
#include <array>

namespace os {
// The real kernel build, with the test-only EDGEISLAND_FAKE_OS override applied.
// Callers must use this instead of the manifest or GetVersionEx marketing lie.
struct Version {
    int major{};
    int minor{};
    int build{};
    bool fake{};
};

Version version();
void resetForTests();

bool isWindows11();
bool supportsRoundedCorners();
bool supportsPowerModes();
bool supportsNotifyIconSnapshots();

// Windows 10 uses Win+A for Action Center; Windows 11 uses Win+N for
// Notification Center. ms-actioncenter: remains the fallback on both.
wchar_t notificationShortcut();

// Preferred shell window classes for notification center and hidden-tray
// overflow, followed by the other generation's classes as a fallback.
std::array<const wchar_t*, 2> notificationCentreClasses();
std::array<const wchar_t*, 2> trayOverflowClasses();
}
