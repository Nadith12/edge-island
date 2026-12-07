#include "os.h"
#include <windows.h>
#include <winternl.h>
#include <cwchar>
#include <mutex>

namespace {
std::mutex versionGate;
os::Version cached;
bool cachedReady{};

os::Version actualVersion() {
    typedef LONG(WINAPI* RtlGetVersionFn)(RTL_OSVERSIONINFOW*);
    auto ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(
        GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    RTL_OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (rtlGetVersion && rtlGetVersion(&version) == 0) {
        return {int(version.dwMajorVersion), int(version.dwMinorVersion),
                int(version.dwBuildNumber), false};
    }
    // RtlGetVersion is present on every supported Windows. If ntdll cannot be
    // queried, use the documented minimum rather than a manifest-dependent
    // GetVersionEx result that can lie about Windows 10 vs 11.
    return {10, 0, 19045, false};
}

bool parseFake(const wchar_t* text, os::Version& result) {
    int major{}, minor{}, build{};
    if (!text || swscanf_s(text, L"%d.%d.%d", &major, &minor, &build) != 3) return false;
    // Reject accidental or nonsensical values. The switch is for tests, but a
    // typo must not make the app believe it is on an unsupported OS.
    if (major < 6 || minor < 0 || build < 10240 || build > 99999) return false;
    result = {major, minor, build, true};
    return true;
}

os::Version detect() {
    auto found = actualVersion();
    wchar_t overrideValue[64]{};
    DWORD length = GetEnvironmentVariableW(L"EDGEISLAND_FAKE_OS", overrideValue,
                                           ARRAYSIZE(overrideValue));
    if (length > 0 && length < ARRAYSIZE(overrideValue)) {
        os::Version fake;
        if (parseFake(overrideValue, fake)) found = fake;
    }
    return found;
}
}

namespace os {
Version version() {
    std::lock_guard guard(versionGate);
    if (!cachedReady) {
        cached = detect();
        cachedReady = true;
    }
    return cached;
}

void resetForTests() {
    std::lock_guard guard(versionGate);
    cached = {};
    cachedReady = false;
}

bool isWindows11() {
    return version().build >= 22000;
}

bool supportsRoundedCorners() {
    return isWindows11();
}

bool supportsPowerModes() {
    // PowerGet/PowerSetUserConfigured*PowerMode are Windows 11 APIs. They are
    // loaded dynamically, but the Controls surface must not draw three dead
    // buttons on Windows 10.
    return isWindows11();
}

bool supportsNotifyIconSnapshots() {
    // Windows 11's NotifyIconSettings registry snapshots do not exist on 10.
    // The UIA/capture fallback remains available there.
    return isWindows11();
}

wchar_t notificationShortcut() {
    return isWindows11() ? L'N' : L'A';
}

std::array<const wchar_t*, 2> notificationCentreClasses() {
    if (isWindows11())
        return {L"XamlExplorerHostIslandWindow", L"Windows.UI.Core.CoreWindow"};
    return {L"Windows.UI.Core.CoreWindow", L"XamlExplorerHostIslandWindow"};
}

std::array<const wchar_t*, 2> trayOverflowClasses() {
    if (isWindows11())
        return {L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow"};
    return {L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland"};
}
}
