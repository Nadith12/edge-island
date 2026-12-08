// Brave discovery, the app-mode pane process group, and the read-only filter
// list report. This module never modifies Brave: it launches the installed
// executable with its own user-data-dir and reads files Brave already wrote.
#include "music.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "version.lib")

namespace music {

namespace {

std::wstring environment(const wchar_t* name) {
    wchar_t buffer[32768]{};
    DWORD length = GetEnvironmentVariableW(name, buffer, ARRAYSIZE(buffer));
    return length && length < ARRAYSIZE(buffer) ? std::wstring(buffer, length) : std::wstring();
}

std::wstring fileVersion(const std::wstring& path) {
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size) return {};
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info) return {};
    wchar_t text[64]{};
    swprintf_s(text, L"%u.%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
               HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return text;
}

std::wstring appPathFromRegistry(HKEY root) {
    wchar_t value[32768]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\brave.exe", nullptr,
                     RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS)
        return {};
    std::wstring path = value;
    if (path.size() > 1 && path.front() == L'"' && path.back() == L'"') path = path.substr(1, path.size() - 2);
    return path;
}

bool isFile(const std::wstring& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

struct WindowSearch {
    DWORD pid{};
    HWND visible{};
    long long visibleArea{};
    HWND any{};
    long long anyArea{};
};

BOOL CALLBACK findWindow(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<WindowSearch*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != search->pid) return TRUE;
    wchar_t class_name[64]{};
    if (!GetClassNameW(window, class_name, ARRAYSIZE(class_name))) return TRUE;
    if (wcscmp(class_name, L"Chrome_WidgetWin_1") != 0) return TRUE;
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return TRUE;
    long long area = (long long)(rect.right - rect.left) * (rect.bottom - rect.top);
    if (IsWindowVisible(window)) {
        if (area > search->visibleArea) {
            search->visibleArea = area;
            search->visible = window;
        }
    }
    if (area > search->anyArea) {
        search->anyArea = area;
        search->any = window;
    }
    return TRUE;
}

// The command line the running process was actually started with. Chromium's
// --mute-audio is process-wide and cannot be undone at runtime, so the only
// way to know whether a pane can ever be audible is to read its launch line.
std::wstring processCommandLine(DWORD pid) {
    using QueryProcess = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static QueryProcess query = []() -> QueryProcess {
        HMODULE module = GetModuleHandleW(L"ntdll.dll");
        return module ? reinterpret_cast<QueryProcess>(GetProcAddress(module, "NtQueryInformationProcess"))
                      : nullptr;
    }();
    if (!query || !pid) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    struct CommandLine {
        USHORT length;
        USHORT maximum;
        PWSTR buffer;
    };
    constexpr ULONG kProcessCommandLineInformation = 60;
    ULONG size = 0;
    query(process, kProcessCommandLineInformation, nullptr, 0, &size);
    std::wstring result;
    if (size > sizeof(CommandLine) && size < 65536) {
        std::vector<unsigned char> buffer(size + sizeof(wchar_t), 0);
        ULONG needed = 0;
        if (query(process, kProcessCommandLineInformation, buffer.data(), size, &needed) >= 0) {
            auto* text = reinterpret_cast<CommandLine*>(buffer.data());
            if (text->buffer && text->length) result.assign(text->buffer, text->length / sizeof(wchar_t));
        }
    }
    CloseHandle(process);
    return result;
}

// Every descendant of the pane's root process. An attached pane has no job
// handle, so this is how its Chromium children (including the audio service)
// are found for session muting.
std::vector<DWORD> descendantProcesses(DWORD root) {
    std::vector<DWORD> children;
    std::vector<std::pair<DWORD, DWORD>> links;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry{sizeof(PROCESSENTRY32W)};
        if (Process32FirstW(snapshot, &entry)) {
            do {
                links.emplace_back(entry.th32ProcessID, entry.th32ParentProcessID);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }
    std::vector<DWORD> pending{root};
    while (!pending.empty()) {
        const DWORD parent = pending.back();
        pending.pop_back();
        for (const auto& [pid, ppid] : links) {
            if (ppid != parent) continue;
            if (std::find(children.begin(), children.end(), pid) != children.end()) continue;
            children.push_back(pid);
            pending.push_back(pid);
        }
    }
    return children;
}

struct ComponentInfo {
    std::wstring name;
    std::wstring version;
};

// Reads the two scalar fields this report needs out of a small manifest.json.
bool readManifest(const std::wstring& path, ComponentInfo& out) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) return false;
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    auto field = [&](const char* key) -> std::string {
        auto at = text.find(key);
        if (at == std::string::npos) return {};
        at = text.find(':', at);
        if (at == std::string::npos) return {};
        auto open = text.find('"', at);
        if (open == std::string::npos) return {};
        auto close = text.find('"', open + 1);
        if (close == std::string::npos) return {};
        return text.substr(open + 1, close - open - 1);
    };
    auto name = field("\"name\"");
    auto version = field("\"version\"");
    if (name.empty()) return false;
    out.name.assign(name.begin(), name.end());
    out.version.assign(version.begin(), version.end());
    return true;
}

int monthFromName(const std::string& text) {
    static const char* names[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                  "jul", "aug", "sep", "oct", "nov", "dec"};
    for (int i = 0; i < 12; ++i) {
        if (text.size() >= 3 &&
            _strnicmp(text.c_str(), names[i], 3) == 0) return i;
    }
    return -1;
}

// "2026-12-07 00:00 UTC" or "07 Dec 2026 03:31 UTC" -> sortable number.
long long stampFromHeader(const std::string& line) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    if (sscanf_s(line.c_str(), "%d-%d-%d %d:%d", &year, &month, &day, &hour, &minute) < 3) {
        char monthName[16]{};
        int matched = sscanf_s(line.c_str(), "%d %15s %d %d:%d", &day, monthName,
                               unsigned(ARRAYSIZE(monthName)), &year, &hour, &minute);
        if (matched < 3)
            matched = sscanf_s(line.c_str(), "%d %15s %d", &day, monthName,
                               unsigned(ARRAYSIZE(monthName)), &year);
        if (matched < 3) return 0;
        int index = monthFromName(monthName);
        if (index < 0) return 0;
        month = index + 1;
    }
    if (year < 2000 || year > 2200 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
    return ((long long)year * 10000 + month * 100 + day) * 10000 + hour * 100 + minute;
}

int compareVersions(const std::wstring& left, const std::wstring& right) {
    size_t li = 0, ri = 0;
    while (li < left.size() || ri < right.size()) {
        long long lv = 0, rv = 0;
        while (li < left.size() && left[li] != L'.') { if (left[li] >= L'0' && left[li] <= L'9') lv = lv * 10 + (left[li] - L'0'); ++li; }
        while (ri < right.size() && right[ri] != L'.') { if (right[ri] >= L'0' && right[ri] <= L'9') rv = rv * 10 + (right[ri] - L'0'); ++ri; }
        if (lv != rv) return lv < rv ? -1 : 1;
        if (li < left.size()) ++li;
        if (ri < right.size()) ++ri;
    }
    return 0;
}

std::wstring describeStamp(long long stamp) {
    if (stamp <= 0) return {};
    long long date = stamp / 10000;
    long long time = stamp % 10000;
    wchar_t buffer[64]{};
    swprintf_s(buffer, L"%lld-%02lld-%02lld %02lld:%02lld", date / 10000, (date / 100) % 100, date % 100,
               time / 100, time % 100);
    return buffer;
}

std::wstring joinPath(const std::wstring& left, const wchar_t* right) {
    if (left.empty()) return right;
    return left + L"\\" + right;
}

} // namespace

std::mutex& cdpGate() {
    static std::mutex gate;
    return gate;
}

namespace {

struct IslandSearch {
    HWND best{};
    HWND music{};
    long long area{};
};

// The island is a WS_POPUP window of class EdgeIsland.Native. The same class is
// also used by the dock and the Controls panel. The top island kept the
// historical title "Edge Island Music" (the retired panel used a different
// window class), so prefer it for the pane's anchor and never return Controls.
BOOL CALLBACK findIsland(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<IslandSearch*>(param);
    wchar_t class_name[64]{};
    if (!GetClassNameW(window, class_name, ARRAYSIZE(class_name))) return TRUE;
    if (wcscmp(class_name, L"EdgeIsland.Native") != 0) return TRUE;
    if (!IsWindowVisible(window)) return TRUE;
    wchar_t title[128]{};
    if (!GetWindowTextW(window, title, ARRAYSIZE(title))) return TRUE;
    if (wcscmp(title, L"Edge Island Controls") == 0) return TRUE;
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return TRUE;
    long long area = (long long)(rect.right - rect.left) * (rect.bottom - rect.top);
    if (!(GetWindowLongPtrW(window, GWL_STYLE) & WS_MINIMIZE)) {
        if (wcscmp(title, L"Edge Island Music") == 0) search->music = window;
        if (area > search->area) {
            search->area = area;
            search->best = window;
        }
    }
    return TRUE;
}

} // namespace

HWND islandWindow() {
    // Measurement and harness builds can point the pane at a synthetic island
    // without touching the installed app's live window. Normal launches never
    // set this variable.
    wchar_t overrideWindow[64]{};
    if (GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_ISLAND", overrideWindow,
                                ARRAYSIZE(overrideWindow)) > 0) {
        wchar_t* end = nullptr;
        const unsigned long long value = wcstoull(overrideWindow, &end, 16);
        HWND window = reinterpret_cast<HWND>(uintptr_t(value));
        if (end && *end == 0 && window && IsWindow(window)) return window;
    }
    IslandSearch search;
    EnumWindows(findIsland, reinterpret_cast<LPARAM>(&search));
    return search.music ? search.music : search.best;
}

const wchar_t* paneSideName(PaneSide side) {
    switch (side) {
    case PaneSide::Left: return L"left";
    case PaneSide::Below: return L"below";
    default: return L"right";
    }
}

PanePlacement placePane(const RECT& island, const RECT& work, int desiredWidth, int desiredHeight,
                        int gap, int stripHeight, int bottomMargin, int minWidth, int minHeight,
                        int offsetX, int offsetY) {
    PanePlacement result;
    const int workLeft = int(work.left), workTop = int(work.top);
    const int workRight = int(work.right), workBottom = int(work.bottom);
    const int islandLeft = int(island.left), islandTop = int(island.top);
    const int islandRight = int(island.right), islandBottom = int(island.bottom);
    const int workWidth = workRight - workLeft;
    const int workHeight = workBottom - workTop;
    const int islandWidth = islandRight - islandLeft;
    if (workWidth <= 0 || workHeight <= 0) return result;
    const int minW = (std::max)(1, (std::min)(minWidth, workWidth));
    const int minH = (std::max)(1, (std::min)(minHeight, workHeight));
    const int margin = (std::max)(0, bottomMargin);
    int top = (std::max)(islandTop, workTop);
    int bottom = workBottom - margin;
    if (bottom - top < minH) {
        // The island is low on the work area. Keep the panel on-screen and give
        // it the minimum useful height; the report marks this as clamped.
        top = (std::max)(workTop, bottom - minH);
        bottom = (std::min)(workBottom, top + minH);
        result.clamped = true;
    }
    const int availableHeight = bottom - top;
    int width = 0, left = 0, height = availableHeight;
    const int rightSpace = workRight - (islandRight + gap);
    const int leftSpace = islandLeft - gap - workLeft;
    auto preferredWidth = [&](int space) {
        if (desiredWidth <= 0) return (std::min)(space, 1280);
        return (std::min)((std::max)(desiredWidth, minW), space);
    };
    if (rightSpace >= minW && availableHeight >= minH) {
        result.side = PaneSide::Right;
        width = preferredWidth(rightSpace);
        left = islandRight + gap;
    } else if (leftSpace >= minW && availableHeight >= minH) {
        result.side = PaneSide::Left;
        width = preferredWidth(leftSpace);
        left = islandLeft - gap - width;
    } else {
        // If neither side has the minimum width, the panel goes below the
        // island. Its width may use the whole work area; when the remaining
        // height is too small the panel rises to keep the minimum height.
        result.side = PaneSide::Below;
        width = (desiredWidth > 0 ? (std::min)((std::max)(desiredWidth, minW), workWidth)
                                  : (std::min)(workWidth, 1280));
        if (width < minW) {
            width = minW;
            result.clamped = true;
        }
        left = islandLeft + (islandWidth - width) / 2;
        const int belowTop = islandBottom + gap;
        int belowHeight = workBottom - margin - belowTop;
        if (belowHeight < minH) {
            belowHeight = minH;
            top = (std::max)(workTop, workBottom - margin - minH);
            result.clamped = true;
        } else {
            top = belowTop;
        }
        height = (std::min)(belowHeight, workBottom - top);
    }
    if (desiredHeight > 0) {
        // The 8 px bottom margin is the default. A manual resize may use the
        // full work area, as the panel's bottom edge is reachable.
        const int fullHeight = workBottom - top;
        height = (std::min)((std::max)(desiredHeight, minH), fullHeight);
    }
    height = (std::max)(1, (std::min)(height, workBottom - top));
    if (width < minW) {
        width = minW;
        result.clamped = true;
    }
    width = (std::min)(width, workWidth);
    left = (std::clamp)(left, workLeft, (std::max)(workLeft, workRight - width));
    if (offsetX || offsetY) {
        const int wantedLeft = left + offsetX;
        const int wantedTop = top + offsetY;
        left = (std::clamp)(wantedLeft, workLeft, (std::max)(workLeft, workRight - width));
        top = (std::clamp)(wantedTop, workTop, (std::max)(workTop, workBottom - height));
        height = (std::max)(1, (std::min)(height, workBottom - top));
        if (left != wantedLeft || top != wantedTop) result.clamped = true;
    }
    result.body = RECT{left, top, left + width, top + height};
    result.strip = RECT{left, top, left + width, top + (std::min)(stripHeight, height)};
    return result;
}

namespace {

constexpr wchar_t PaneStripClass[] = L"EdgeIsland.PaneStrip";
constexpr UINT_PTR PaneStripTimer = 1;

void shapePaneStrip(HWND strip, int width, int height) {
    if (!strip || width <= 0 || height <= 0) return;
    // A square cover, deliberately. Rounding the strip's top corners leaves two
    // click-through triangles over Chromium's own close button; the native
    // controls must have no reachable pixel, including at the window corner.
    HRGN region = CreateRectRgn(0, 0, width + 1, height + 1);
    if (region && !SetWindowRgn(strip, region, TRUE)) DeleteObject(region);
}

} // namespace

void paintPaneStrip(HWND strip, HDC dc) {
    RECT client{};
    GetClientRect(strip, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    HBRUSH background = CreateSolidBrush(RGB(20, 19, 24));
    FillRect(dc, &client, background);
    DeleteObject(background);
    // A quiet top edge, the same tone as the island's card outline.
    HPEN edge = CreatePen(PS_SOLID, 1, RGB(43, 41, 50));
    HGDIOBJ oldPen = SelectObject(dc, edge);
    MoveToEx(dc, 1, 0, nullptr);
    LineTo(dc, width - 1, 0);
    SelectObject(dc, oldPen);
    DeleteObject(edge);
    auto* pane = reinterpret_cast<Pane*>(GetWindowLongPtrW(strip, GWLP_USERDATA));
    const int dashX = width - 30;
    const int dashY = height / 2;
    const bool hovered = pane && pane->stripHover_;
    if (hovered) {
        HBRUSH hot = CreateSolidBrush(RGB(42, 42, 46));
        HGDIOBJ old = SelectObject(dc, hot);
        RoundRect(dc, dashX - 10, dashY - 10, dashX + 20, dashY + 10, 8, 8);
        SelectObject(dc, old);
        DeleteObject(hot);
    }
    HPEN dash = CreatePen(PS_SOLID, 2, RGB(240, 237, 231));
    oldPen = SelectObject(dc, dash);
    MoveToEx(dc, dashX, dashY, nullptr);
    LineTo(dc, dashX + 12, dashY);
    SelectObject(dc, oldPen);
    DeleteObject(dash);
}

LRESULT CALLBACK paneStripProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* pane = reinterpret_cast<Pane*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        paintPaneStrip(window, dc);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_SETCURSOR: {
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(window, &point);
        RECT client{};
        GetClientRect(window, &client);
        const bool overDash = point.x >= client.right - 46 && point.y < client.bottom;
        SetCursor(LoadCursorW(nullptr, overDash ? IDC_HAND : IDC_SIZEALL));
        return TRUE;
    }
    case WM_MOUSEMOVE: {
        if (!pane) return 0;
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        RECT client{};
        GetClientRect(window, &client);
        const bool hover = point.x >= client.right - 46;
        if (hover != pane->stripHover_) {
            pane->stripHover_ = hover;
            InvalidateRect(window, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
        TrackMouseEvent(&track);
        if (pane->dragging_) {
            POINT cursor{};
            GetCursorPos(&cursor);
            const int dx = cursor.x - pane->dragPoint_.x;
            const int dy = cursor.y - pane->dragPoint_.y;
            if (dx || dy) {
                pane->dragPoint_ = cursor;
                pane->dragBy(dx, dy);
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (pane && pane->stripHover_) {
            pane->stripHover_ = false;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        if (!pane) return 0;
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        RECT client{};
        GetClientRect(window, &client);
        SetCapture(window);
        pane->collapsePressed_ = point.x >= client.right - 46;
        if (!pane->collapsePressed_) {
            pane->dragging_ = true;
            GetCursorPos(&pane->dragPoint_);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!pane) return 0;
        const bool collapse = pane->collapsePressed_;
        pane->collapsePressed_ = false;
        if (pane->dragging_) {
            pane->dragging_ = false;
            pane->saveGeometry();
        }
        ReleaseCapture();
        if (collapse) pane->hide();
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (pane) {
            pane->dragging_ = false;
            pane->collapsePressed_ = false;
        }
        return 0;
    case WM_TIMER:
        if (pane && wParam == PaneStripTimer) pane->geometryTick();
        return 0;
    case WM_DESTROY:
        KillTimer(window, PaneStripTimer);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

BraveInstall detectBrave() {
    BraveInstall install;
    std::vector<std::pair<std::wstring, std::wstring>> candidates;
    auto registry = appPathFromRegistry(HKEY_CURRENT_USER);
    if (!registry.empty()) candidates.push_back({registry, L"HKCU App Paths"});
    registry = appPathFromRegistry(HKEY_LOCAL_MACHINE);
    if (!registry.empty()) candidates.push_back({registry, L"HKLM App Paths"});
    auto local = environment(L"LOCALAPPDATA");
    if (!local.empty())
        candidates.push_back({local + L"\\BraveSoftware\\Brave-Browser\\Application\\brave.exe", L"%LOCALAPPDATA%"});
    for (const wchar_t* base : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
        auto root = environment(base);
        if (!root.empty())
            candidates.push_back({root + L"\\BraveSoftware\\Brave-Browser\\Application\\brave.exe", base});
    }
    for (const auto& candidate : candidates) {
        if (!isFile(candidate.first)) continue;
        install.exe = candidate.first;
        install.source = candidate.second;
        install.version = fileVersion(candidate.first);
        break;
    }
    return install;
}

std::wstring braveDownloadUrl() { return L"https://brave.com/download/"; }

std::wstring appDataDir() {
    // Tests and measurement runs can point the engine at a temporary state
    // directory without touching the installed music.ini or Brave profile.
    wchar_t overridePath[32768]{};
    DWORD overrideLength = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_APPDATA", overridePath,
                                                    ARRAYSIZE(overridePath));
    if (overrideLength > 0 && overrideLength < ARRAYSIZE(overridePath)) {
        std::wstring result(overridePath, overrideLength);
        std::error_code ec;
        std::filesystem::create_directories(result, ec);
        return result;
    }
    PWSTR base = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base)) && base) {
        result = std::wstring(base) + L"\\EdgeIsland\\music";
        CoTaskMemFree(base);
    }
    if (result.empty()) {
        auto local = environment(L"LOCALAPPDATA");
        if (!local.empty()) result = local + L"\\EdgeIsland\\music";
    }
    std::error_code ec;
    std::filesystem::create_directories(result, ec);
    return result;
}

std::wstring defaultProfileDir() { return joinPath(appDataDir(), L"brave-profile"); }

Settings loadSettings() {
    Settings value;
    value.profileDir = defaultProfileDir();
    const std::wstring ini = joinPath(appDataDir(), L"music.ini");
    wchar_t profile[32768]{};
    if (GetPrivateProfileStringW(L"Music", L"ProfileDir", L"", profile, ARRAYSIZE(profile), ini.c_str()) > 0)
        value.profileDir = profile;
    value.debugPort = GetPrivateProfileIntW(L"Music", L"DebugPort", 0, ini.c_str());
    value.panePid = DWORD(GetPrivateProfileIntW(L"Music", L"PanePid", 0, ini.c_str()));
    value.gpuAccel = GetPrivateProfileIntW(L"Music", L"GpuAccel", 0, ini.c_str()) != 0;
    value.shuffle = GetPrivateProfileIntW(L"Music", L"Shuffle", 0, ini.c_str()) != 0;
    value.loop = GetPrivateProfileIntW(L"Music", L"Loop", 0, ini.c_str());
    const int savedVolume = int(GetPrivateProfileIntW(L"Music", L"Volume", -1, ini.c_str()));
    value.volume = savedVolume >= 0 && savedVolume <= 100 ? savedVolume : -1;
    value.paneRect.left = GetPrivateProfileIntW(L"Music", L"PaneLeft", 0, ini.c_str());
    value.paneRect.top = GetPrivateProfileIntW(L"Music", L"PaneTop", 0, ini.c_str());
    value.paneRect.right = GetPrivateProfileIntW(L"Music", L"PaneRight", 0, ini.c_str());
    value.paneRect.bottom = GetPrivateProfileIntW(L"Music", L"PaneBottom", 0, ini.c_str());
    value.paneOffsetX = GetPrivateProfileIntW(L"Music", L"PaneOffsetX", 0, ini.c_str());
    value.paneOffsetY = GetPrivateProfileIntW(L"Music", L"PaneOffsetY", 0, ini.c_str());
    value.paneLayout = GetPrivateProfileIntW(L"Music", L"PaneLayout", 0, ini.c_str());
    // A rect that does not overlap any display is a monitor change, not a place
    // to open a window: ignore it rather than putting the pane off-screen.
    if (value.paneRect.right - value.paneRect.left >= 640 && value.paneRect.bottom - value.paneRect.top >= 480) {
        RECT overlap{};
        RECT virtualScreen{-32768, -32768, 32768, 32768};
        if (IntersectRect(&overlap, &value.paneRect, &virtualScreen)) value.hasPaneRect = true;
    }
    if (value.profileDir.empty()) value.profileDir = defaultProfileDir();
    return value;
}

bool saveSettings(const Settings& value) {
    const std::wstring ini = joinPath(appDataDir(), L"music.ini");
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(ini).parent_path(), ec);
    if(ec) return false;
    bool ok = true;
    auto put = [&](const wchar_t* key, const wchar_t* text) {
        if(!WritePrivateProfileStringW(L"Music", key, text, ini.c_str())) ok = false;
    };
    put(L"ProfileDir", value.profileDir.c_str());
    wchar_t port[16]{};
    swprintf_s(port, L"%d", value.debugPort);
    put(L"DebugPort", port);
    wchar_t panePid[16]{};
    swprintf_s(panePid, L"%lu", value.panePid);
    put(L"PanePid", panePid);
    put(L"GpuAccel", value.gpuAccel ? L"1" : L"0");
    put(L"Shuffle", value.shuffle ? L"1" : L"0");
    wchar_t loop[8]{};
    swprintf_s(loop, L"%d", value.loop);
    put(L"Loop", loop);
    if (value.volume >= 0) {
        wchar_t volume[8]{};
        swprintf_s(volume, L"%d", value.volume);
        put(L"Volume", volume);
    } else put(L"Volume", nullptr);
    if (value.hasPaneRect) {
        auto write = [&](const wchar_t* key, long number) {
            wchar_t text[16]{};
            _itow_s(number, text, 10);
            put(key, text);
        };
        write(L"PaneLeft", value.paneRect.left);
        write(L"PaneTop", value.paneRect.top);
        write(L"PaneRight", value.paneRect.right);
        write(L"PaneBottom", value.paneRect.bottom);
    }
    auto writeOffset = [&](const wchar_t* key, int number) {
        wchar_t text[16]{};
        _itow_s(number, text, 10);
        put(key, text);
    };
    writeOffset(L"PaneOffsetX", value.paneOffsetX);
    writeOffset(L"PaneOffsetY", value.paneOffsetY);
    writeOffset(L"PaneLayout", value.paneLayout);
    return ok;
}

FilterStatus filterStatus(const std::wstring& profileDir) {
    FilterStatus status;
    std::error_code ec;
    if (profileDir.empty() || !std::filesystem::is_directory(profileDir, ec)) {
        status.detail = L"The profile folder does not exist yet.";
        return status;
    }
    long long newest = 0;
    int lists = 0;
    std::wstring newestVersion;
    std::wstring componentName;
    // Brave keeps each component in <profile>\<extension id>\<version>\, with
    // manifest.json and list.txt side by side inside the version folder.
    for (const auto& entry : std::filesystem::directory_iterator(profileDir, ec)) {
        if (ec) break;
        if (!entry.is_directory(ec)) continue;
        std::error_code inner;
        for (const auto& version : std::filesystem::directory_iterator(entry.path(), inner)) {
            if (inner || !version.is_directory(inner)) continue;
            const auto manifest = version.path() / "manifest.json";
            if (!isFile(manifest.wstring())) continue;
            ComponentInfo info;
            if (!readManifest(manifest.wstring(), info)) continue;
            if (info.name.rfind(L"Brave Ad Block Updater", 0) != 0) continue;
            if (newestVersion.empty() || compareVersions(info.version, newestVersion) > 0)
                newestVersion = info.version;
            componentName = L"Brave Ad Block Updater";
            const auto list = version.path() / "list.txt";
            if (!isFile(list.wstring())) continue;
            std::ifstream file(list, std::ios::binary);
            if (!file) continue;
            ++lists;
            std::string line;
            int examined = 0;
            while (std::getline(file, line) && examined < 12) {
                ++examined;
                if (line.rfind("! Last modified:", 0) != 0) continue;
                long long stamp = stampFromHeader(line.substr(16));
                if (stamp > newest) newest = stamp;
                break;
            }
        }
    }
    status.component = componentName;
    status.version = newestVersion;
    status.lists = lists;
    status.newestDate = describeStamp(newest);
    status.ok = lists > 0;
    if (status.ok) {
        wchar_t detail[512]{};
        swprintf_s(detail, L"%d lists installed by Brave's component updater; newest list header %ls.",
                   lists, status.newestDate.c_str());
        status.detail = detail;
    } else {
        status.detail = L"No ad-block lists in this profile yet (Brave installs them on first run).";
    }
    return status;
}

Pane::~Pane() { detach(); }

bool Pane::start(const PaneOptions& options) {
    shutdown(nullptr);
    mediaPrimed_ = false;
    warmupLayered_ = false;
    error_.clear();
    exe_ = options.exe;
    version_ = options.exeVersion;
    profile_ = options.profileDir;
    url_ = options.url.empty() ? L"https://music.youtube.com/" : options.url;
    port_ = options.debugPort;
    mute_ = options.mute;
    hiddenStart_ = options.startHidden;
    offsetX_ = options.offsetX;
    offsetY_ = options.offsetY;
    side_ = PaneSide::Right;
    desiredWidth_ = options.hasRestore ? options.restoreRect.right - options.restoreRect.left : 0;
    desiredHeight_ = options.hasRestore && options.layoutVersion >= 2
                        ? options.restoreRect.bottom - options.restoreRect.top
                        : 0;
    geometrySettledUntil_ = GetTickCount64() + 2000;
    bodyApplied_ = RECT{};
    stripApplied_ = RECT{};
    // The strip is created once on the island's UI thread and reused. Keep the
    // pointer here: DestroyWindow may only be called from its owning thread.
    stripHeight_ = 0;
    dragging_ = false;
    collapsePressed_ = false;

    std::error_code ec;
    std::filesystem::create_directories(profile_, ec);

    // The job groups the pane's processes for reporting. It deliberately has
    // no kill-on-close limit: the browser must outlive the island, so an
    // explicit shutdown ends it and detach() only drops the handle.
    job_ = CreateJobObjectW(nullptr, nullptr);

    std::wstring command = L"\"" + exe_ + L"\" --app=\"" + url_ + L"\" --user-data-dir=\"" + profile_ + L"\"" +
                           L" --profile-directory=Default --no-first-run --no-default-browser-check" +
                           L" --disable-session-crashed-bubble --hide-crash-restore-bubble --force-dark-mode" +
                           // Measured in stage 2: the GPU process was the single
                           // largest part of the pane (231-473 MB against 21-23 MB
                           // without it) and it kept its buffers while the pane was
                           // hidden. Software rendering dropped no video frames at
                           // 1080p, so it is the default; GpuAccel=1 puts it back.
                           L" --disable-gpu --renderer-process-limit=2 --no-service-autorun" +
                           L" --metrics-recording-only" +
                           L" --disable-features=MediaRouter,Translate,OptimizationHints," +
                           L"AutofillServerCommunication,InterestFeedContentSuggestions";
    if (options.gpuAccel) {
        const std::wstring disabled = L" --disable-gpu";
        auto at = command.find(disabled);
        if (at != std::wstring::npos) command.erase(at, disabled.size());
    }
    if (options.hasRestore) {
        // The anchor decides the position, but the saved size is yours: reopen
        // with the same body size and let layoutPanel place it beside the island.
        command += L" --window-size=" +
                   std::to_wstring(options.restoreRect.right - options.restoreRect.left) + L"," +
                   std::to_wstring(options.restoreRect.bottom - options.restoreRect.top);
    } else {
        command += L" --window-size=" + options.windowSize;
    }
    // Chromium's first window would otherwise appear where it likes for the
    // moment between creation and the hide below. A background start parks it
    // off every monitor, and layoutPanel places it properly while it is hidden.
    if (options.startHidden) command += L" --window-position=-32000,-32000";
    if (port_ > 0) command += L" --remote-debugging-port=" + std::to_wstring(port_);
    // Verification runs only: the flag silences output without telling the page
    // its media is muted, so Chromium keeps its normal playback path.
    if (mute_) command += L" --mute-audio";
    // Measurement runs append switches here; the normal launch never sets this.
    if (!options.extraArgs.empty()) command += L" " + options.extraArgs;

    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(0);
    if (!CreateProcessW(exe_.c_str(), buffer.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        nullptr, &startup, &process)) {
        error_ = L"Could not start Brave (error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    // A job is what makes "close" end renderers, the GPU process and the
    // utility processes together, and what guarantees no orphan is left if this
    // app is killed. It is best-effort only if the OS refuses to assign.
    if (job_) AssignProcessToJobObject(job_, process.hProcess);
    process_ = process.hProcess;
    pid_ = process.dwProcessId;
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);

    ULONGLONG deadline = GetTickCount64() + 30000;
    while (GetTickCount64() < deadline) {
        if (ensureWindow()) break;
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            error_ = L"Brave exited before its window appeared.";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (!hwnd_) {
        error_ = L"Brave started but its window did not appear within 30 s.";
        return false;
    }
    // A background check must not put a browser window on screen. Chromium
    // creates the app window visible; hiding it here, before the DevTools wait
    // and before adopt(), keeps a cold read invisible and means a slow first
    // page can never present a blank, unresponsive window to the person.
    if (options.startHidden) ShowWindowAsync(hwnd_, SW_HIDE);
    if (mute_) setMuted(true);
    // Before the first show, so the pane never puts a Brave button in the
    // taskbar even for one frame.
    adopt();
    return true;
}

bool Pane::alive() {
    if (!process_) return false;
    if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) return false;
    return true;
}

bool Pane::attachExisting(DWORD pid, int port, const std::wstring& profile) {
    if (!pid) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
        CloseHandle(process);
        return false;
    }
    wchar_t image[MAX_PATH]{};
    DWORD length = MAX_PATH;
    if (!QueryFullProcessImageNameW(process, 0, image, &length) || length < 9 ||
        _wcsicmp(image + length - 9, L"brave.exe") != 0) {
        CloseHandle(process);
        return false;
    }
    // A fresh Pane has no handles. Never call shutdown() here: the running
    // browser is the thing this function is trying to keep.
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    process_ = process;
    pid_ = pid;
    port_ = port;
    profile_ = profile;
    exe_ = image;
    version_.clear();
    hwnd_ = nullptr;
    mute_ = false;
    hiddenStart_ = false;
    mediaPrimed_ = false;
    warmupLayered_ = false;
    error_.clear();
    if (!ensureWindow()) {
        CloseHandle(process_);
        process_ = nullptr;
        pid_ = 0;
        port_ = 0;
        return false;
    }
    RECT existing{};
    if (GetWindowRect(hwnd_, &existing)) {
        desiredWidth_ = (std::max)(0, int(existing.right - existing.left));
        desiredHeight_ = (std::max)(0, int(existing.bottom - existing.top));
        if (loadSettings().paneLayout < 2) desiredHeight_ = 0;
    }
    geometrySettledUntil_ = GetTickCount64() + 2000;
    bodyApplied_ = RECT{};
    stripApplied_ = RECT{};
    // A pane inherited from a previous island must keep the no-taskbar,
    // no-Alt+Tab surface even before the first show/warm-up.
    adopt();
    return true;
}

void Pane::detach() {
    // The strip belongs to the island process. If the island is going away while
    // the panel is visible, hide the body first rather than leave a caption bar
    // with no Edge Island strip over it. Hiding keeps audio and the process alive.
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    // Async: an island exit must not wait for a browser that has stopped
    // answering window messages. If one stays hung its window can remain visible
    // until the browser exits; an exit that waits here would hang instead.
    if (window) ShowWindowAsync(window, SW_HIDE);
    hideStrip();
    // Closing these handles does not end the browser: the job has no
    // kill-on-close limit and the process handle is only a handle.
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    pid_ = 0;
    hwnd_ = nullptr;
    port_ = 0;
}

bool Pane::ensureWindow() {
    if (hwnd_ && IsWindow(hwnd_)) return true;
    hwnd_ = nullptr;
    if (!pid_) return false;
    WindowSearch search;
    search.pid = pid_;
    EnumWindows(findWindow, reinterpret_cast<LPARAM>(&search));
    hwnd_ = search.visible ? search.visible : search.any;
    return hwnd_ != nullptr;
}

HWND Pane::window() {
    ensureWindow();
    return hwnd_;
}

bool Pane::visible() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    return window && IsWindowVisible(window);
}

bool Pane::responding() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    // IsHungAppWindow is a read-only query; unlike SetWindowLongPtr it does not
    // send anything to the browser's thread, so it is safe from a UI timer.
    return window && !IsHungAppWindow(window);
}

bool Pane::toolWindow() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    return (style & WS_EX_TOOLWINDOW) != 0 && (style & WS_EX_APPWINDOW) == 0;
}

HWND Pane::owner() const {
    HWND window = const_cast<Pane*>(this)->ensureWindow() ? hwnd_ : nullptr;
    return window ? GetWindow(window, GW_OWNER) : nullptr;
}

// A surface of the island, not a launched app: a tool window carries no
// taskbar button and no Alt+Tab entry, it takes the island's topmost
// relationship so it does not fall behind ordinary windows, and it sits
// directly under the island. Deliberately not a hard owned window: Windows
// destroys a window when its owner is destroyed, and the island is restarted
// independently of what is playing, so ownership would cut a track.
void Pane::adopt() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return;
    HWND island = islandWindow();
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    LONG_PTR wanted = (style | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW;
    // The WS_EX_TOPMOST bit is a mirror, not a switch: topmost is set with
    // SetWindowPos, so the pane keeps the island's z-order band only that way.
    const bool topmost = island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST);
    if (topmost)
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    else if (style & WS_EX_TOPMOST)
        SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    // A style change is delivered to the browser's thread, so it is only safe
    // while that thread is answering. A hung browser is left alone until
    // maintain() finds it responsive again.
    if (wanted != style && !IsHungAppWindow(window)) {
        // A hidden background start must never be re-shown by the taskbar-style
        // refresh: that would put the browser on screen before the check is
        // done. show() clears this flag when the person asks for the pane.
        const bool shown = !hiddenStart_ && IsWindowVisible(window) != 0;
        SetWindowLongPtrW(window, GWL_EXSTYLE, wanted);
        // The shell re-evaluates a window's taskbar button when it is shown.
        if (shown) {
            ShowWindowAsync(window, SW_HIDE);
            ShowWindowAsync(window, SW_SHOWNOACTIVATE);
        }
    }
    layoutPanel();
}

void Pane::ensureStrip() {
    if (strip_ && IsWindow(strip_)) return;
    strip_ = nullptr;
    static bool registered = false;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW windowClass{sizeof(WNDCLASSEXW)};
        windowClass.style = CS_DBLCLKS;
        windowClass.lpfnWndProc = paneStripProc;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.hbrBackground = nullptr;
        windowClass.lpszClassName = PaneStripClass;
        if (!RegisterClassExW(&windowClass)) return;
        registered = true;
    }
    strip_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, PaneStripClass, L"", WS_POPUP,
                             0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (strip_) {
        SetWindowLongPtrW(strip_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        // Owned by the island, not the browser: the strip lives on the island's
        // UI thread and survives a pane close/crash. It is hidden whenever the
        // pane is hidden.
        if (HWND island = islandWindow())
            SetWindowLongPtrW(strip_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(island));
    }
}

void Pane::hideStrip() {
    // The strip is island-owned and created on the island UI thread. It is
    // deliberately never destroyed here: hiding it keeps the next pane from
    // creating a worker-owned window with no message pump.
    if (strip_ && IsWindow(strip_)) {
        ShowWindow(strip_, SW_HIDE);
        KillTimer(strip_, PaneStripTimer);
    }
    stripHeight_ = 0;
    stripHover_ = false;
    dragging_ = false;
    collapsePressed_ = false;
    geometryTimer_ = false;
}

bool Pane::layoutPanel() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    HWND island = islandWindow();
    if (!window || !island) return false;
    RECT islandRect{};
    if (!GetWindowRect(island, &islandRect)) return false;
    // A collapsed or 1x1 island has no meaningful place to hang a panel from.
    if (islandRect.right - islandRect.left < 200 || islandRect.bottom - islandRect.top < 32) return false;
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromWindow(island, MONITOR_DEFAULTTONEAREST), &info)) return false;
    const int dpi = int(GetDpiForWindow(window));
    const int scale = dpi > 0 ? dpi : 96;
    auto scaled = [&](int value) { return value * scale / 96; };
    const int gap = scaled(8);
    const int stripHeight = scaled(36);
    ensureStrip();
    if (!strip_) return false;
    // The strip is owned by the island (same UI thread). The foreground hook
    // raises it when the pane is activated, and the 120 ms tick reasserts it, so
    // Chromium's native caption never stays above this bar.
    if (GetWindowLongPtrW(strip_, GWLP_HWNDPARENT) != reinterpret_cast<LONG_PTR>(island))
        SetWindowLongPtrW(strip_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(island));
    const PanePlacement placement =
        placePane(islandRect, info.rcWork, desiredWidth_, desiredHeight_, gap, stripHeight, gap,
                  scaled(640), scaled(480), offsetX_, offsetY_);
    side_ = placement.side;
    stripHeight_ = (std::min)(stripHeight, int(placement.body.bottom - placement.body.top));
    const bool bodyChanged = !EqualRect(&placement.body, &bodyApplied_);
    const bool stripChanged = !EqualRect(&placement.strip, &stripApplied_);
    const bool stripShowing = IsWindowVisible(strip_) != 0;
    if (bodyChanged) {
        // Chromium owns the body window on another thread. Position it with an
        // asynchronous request: a browser that has stopped pumping messages can
        // then never park the caller. This matters most on the strip's 120 ms
        // timer, which runs on the island's UI thread.
        SetWindowPos(window, nullptr, placement.body.left, placement.body.top,
                     placement.body.right - placement.body.left,
                     placement.body.bottom - placement.body.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        // The strip is Edge Island's own window, so it can be moved directly;
        // only the browser's window crosses an input queue.
        SetWindowPos(strip_, nullptr, placement.strip.left, placement.strip.top,
                     placement.strip.right - placement.strip.left, stripHeight_,
                     SWP_NOZORDER | SWP_NOACTIVATE | (stripShowing ? 0 : SWP_HIDEWINDOW));
        bodyApplied_ = placement.body;
    } else if (stripChanged) {
        SetWindowPos(strip_, nullptr, placement.strip.left, placement.strip.top,
                     placement.strip.right - placement.strip.left, stripHeight_,
                     SWP_NOZORDER | SWP_NOACTIVATE | (stripShowing ? 0 : SWP_HIDEWINDOW));
    }
    stripApplied_ = placement.strip;
    const int stripWidth = placement.strip.right - placement.strip.left;
    if (stripWidth != stripShapeWidth_ || stripHeight_ != stripShapeHeight_) {
        shapePaneStrip(strip_, stripWidth, stripHeight_);
        stripShapeWidth_ = stripWidth;
        stripShapeHeight_ = stripHeight_;
    }
    // Keep the strip in the island's z-order band and above the pane it covers.
    const bool topmost = GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST;
    SetWindowPos(strip_, topmost ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return true;
}

void Pane::geometryTick() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) {
        if (strip_ && IsWindowVisible(strip_)) ShowWindow(strip_, SW_HIDE);
        KillTimer(strip_, PaneStripTimer);
        geometryTimer_ = false;
        return;
    }
    HWND islandHandle = islandWindow();
    if (islandHandle) {
        RECT islandRect{};
        const bool usable = IsWindowVisible(islandHandle) && GetWindowRect(islandHandle, &islandRect) &&
                            islandRect.right - islandRect.left >= 200 &&
                            islandRect.bottom - islandRect.top >= 32;
        if (!usable) {
            // An island-owned strip is hidden with its owner. Hiding the body as
            // well keeps a visible Chromium window from exposing the native
            // caption with no strip to cover it. Playback continues hidden.
            ShowWindowAsync(window, SW_HIDE);
            if (strip_) ShowWindow(strip_, SW_HIDE);
            KillTimer(strip_, PaneStripTimer);
            geometryTimer_ = false;
            return;
        }
    }
    if (dragging_) return;
    // Chromium restores its own last bounds asynchronously. Let the anchor win
    // during that short settling window instead of adopting those bounds as a
    // manual resize and pushing the panel past the bottom margin.
    if (GetTickCount64() < geometrySettledUntil_) {
        layoutPanel();
        return;
    }
    // A border resize changes the body rect outside our layout. Accept the
    // user's new width/height, then re-anchor the top/left beside the island.
    RECT current{};
    if (GetWindowRect(window, &current) && !EqualRect(&current, &bodyApplied_)) {
        const int dpi = int(GetDpiForWindow(window));
        const int scale = dpi > 0 ? dpi : 96;
        const int minWidth = 640 * scale / 96;
        const int minHeight = 480 * scale / 96;
        const int width = current.right - current.left;
        const int height = current.bottom - current.top;
        if (width >= minWidth && height >= minHeight) {
            desiredWidth_ = width;
            desiredHeight_ = height;
            saveGeometry();
        }
    }
    HWND islandWindowHandle = islandWindow();
    if (!islandWindowHandle) return;
    // Recompute whenever the island, work area or body has moved. layoutPanel
    // itself is a no-op when the result is unchanged, so this cannot flicker.
    layoutPanel();
}

void Pane::dragBy(int dx, int dy) {
    offsetX_ += dx;
    offsetY_ += dy;
    layoutPanel();
}

void Pane::saveGeometry() {
    wchar_t measurement[8]{};
    if (GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE", measurement, ARRAYSIZE(measurement)) > 0) return;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return;
    RECT body{};
    if (!GetWindowRect(window, &body)) return;
    Settings saved = loadSettings();
    saved.paneRect = body;
    saved.hasPaneRect = true;
    saved.paneLayout = 2;
    saved.paneOffsetX = offsetX_;
    saved.paneOffsetY = offsetY_;
    saveSettings(saved);
}

void Pane::setManualOffset(int x, int y) {
    offsetX_ = x;
    offsetY_ = y;
    layoutPanel();
}

void Pane::prepareStrip() { ensureStrip(); }

void Pane::raiseStrip() {
    if (!strip_ || !IsWindow(strip_) || !IsWindowVisible(strip_)) return;
    HWND island = islandWindow();
    const bool topmost = island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST);
    SetWindowPos(strip_, topmost ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

HWND Pane::stripWindow() { return strip_; }

bool Pane::stripVisible() { return strip_ && IsWindowVisible(strip_); }

RECT Pane::bodyRect() {
    RECT result{};
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (window) GetWindowRect(window, &result);
    return result;
}

RECT Pane::stripRect() {
    RECT result{};
    if (strip_) GetWindowRect(strip_, &result);
    return result;
}

// Called from the panel's timer: the browser can reset its window styles on a
// theme change or a restore, and a taskbar button appearing later is exactly
// what this must not do. Never repositions while open.
void Pane::maintain() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return;
    HWND island = islandWindow();
    if (island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
        !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST))
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    // Style messages go to the browser thread; skip them while it is hung and
    // try again on a later tick.
    if (!responding()) return;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    LONG_PTR wanted = (style | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW;
    if (wanted == style) return;
    const bool shown = IsWindowVisible(window) != 0;
    SetWindowLongPtrW(window, GWL_EXSTYLE, wanted);
    if (shown) {
        ShowWindowAsync(window, SW_HIDE);
        ShowWindowAsync(window, SW_SHOWNOACTIVATE);
    }
}

bool Pane::beginMediaWarmUp() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    adopt();
    // Already visible (a person opened the pane) or already shown once in this
    // pane's life: Chromium has initialized the media pipeline, and there is no
    // reason to make it transparent again or hide its strip.
    if (IsWindowVisible(window) || mediaPrimed_) return false;
    // The warm-up is a hidden, transparent body. Never let the strip flash over
    // it while the page's first frame is being initialized.
    if (strip_) ShowWindow(strip_, SW_HIDE);
    KillTimer(strip_, PaneStripTimer);
    geometryTimer_ = false;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    SetWindowLongPtrW(window, GWL_EXSTYLE, style | WS_EX_LAYERED);
    // 1/255 alpha is effectively invisible, but Windows still treats the app
    // window as shown, which is what starts the media pipeline.
    SetLayeredWindowAttributes(window, 0, 1, LWA_ALPHA);
    ShowWindowAsync(window, SW_SHOWNOACTIVATE);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
    warmupLayered_ = true;
    mediaPrimed_ = true;
    return true;
}

void Pane::endMediaWarmUp() {
    if (!warmupLayered_) return;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (window) {
        // Hide before dropping the layer so the fully opaque player can never
        // flash on screen for a frame.
        ShowWindowAsync(window, SW_HIDE);
        LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
    }
    if (strip_) ShowWindow(strip_, SW_HIDE);
    KillTimer(strip_, PaneStripTimer);
    geometryTimer_ = false;
    warmupLayered_ = false;
}

bool Pane::show(bool foreground) {
    endMediaWarmUp();
    // From here the person has asked for the browser, so the usual style/taskbar
    // refresh and any later adopt() may show it again.
    hiddenStart_ = false;
    mediaPrimed_ = true;
    geometrySettledUntil_ = GetTickCount64() + 800;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    adopt();
    if (!layoutPanel()) {
        // Fail closed: no island anchor means no visible native-caption window.
        ShowWindowAsync(window, SW_HIDE);
        if (strip_) {
            ShowWindow(strip_, SW_HIDE);
            KillTimer(strip_, PaneStripTimer);
            geometryTimer_ = false;
        }
        return false;
    }
    if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
    ShowWindowAsync(window, SW_SHOW);
    if (strip_ && stripApplied_.right > stripApplied_.left) {
        ShowWindow(strip_, SW_SHOWNOACTIVATE);
        SetWindowPos(strip_, nullptr, stripApplied_.left, stripApplied_.top,
                     stripApplied_.right - stripApplied_.left, stripHeight_,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (!geometryTimer_) {
            SetTimer(strip_, PaneStripTimer, 120, nullptr);
            geometryTimer_ = true;
        }
    } else if (strip_) {
        ShowWindow(strip_, SW_HIDE);
    }
    if (foreground) {
        SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
        // Taking the foreground can also wait on the window's thread. The pane
        // is still shown without focus when the browser has stopped answering.
        if (responding()) SetForegroundWindow(window);
    }
    // Showing the body can put it above the strip. Reassert the strip after the
    // body is shown, whether or not this show also took the foreground.
    raiseStrip();
    return true;
}

bool Pane::showForSignIn() {
    // The panel stays anchored beside the island. Grow it within that slot
    // rather than moving it to the middle of the screen: the credential form
    // is readable, and the user's spatial model of the panel is preserved.
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return false;
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) return false;
    const int dpi = int(GetDpiForWindow(window));
    const int scale = dpi > 0 ? dpi : 96;
    desiredWidth_ = (std::max)(desiredWidth_, 1000 * scale / 96);
    desiredHeight_ = (std::max)(desiredHeight_, 760 * scale / 96);
    if (!show(true)) return false;
    if (!layoutPanel()) {
        if (window) ShowWindowAsync(window, SW_HIDE);
        if (strip_) ShowWindow(strip_, SW_HIDE);
        return false;
    }
    return true;
}

bool Pane::mutedLaunch() {
    const std::wstring command = processCommandLine(pid_);
    const std::wstring flag = L"--mute-audio";
    for (size_t at = command.find(flag); at != std::wstring::npos; at = command.find(flag, at + 1)) {
        const bool start = at == 0 || command[at - 1] == L' ' || command[at - 1] == L'"';
        const size_t end = at + flag.size();
        const bool stop = end == command.size() || command[end] == L' ' || command[end] == L'"';
        if (start && stop) return true;
    }
    return false;
}

bool Pane::setMuted(bool mute) {
    // Both layers: the launch flag silences the output, and this silences the
    // process' own audio session in case the flag is ever dropped. An attached
    // pane may predate this island process, so the launch flag is not a gate.
    std::vector<DWORD> pids = processes();
    if (pid_) {
        // Chromium's audio service is a child process; without the job handle
        // an attached pane would otherwise mute only the browser process.
        for (DWORD child : descendantProcesses(pid_)) {
            if (std::find(pids.begin(), pids.end(), child) == pids.end()) pids.push_back(child);
        }
    }
    return muteProcessAudio(pids, mute);
}

bool muteProcessAudio(const std::vector<DWORD>& pids, bool mute) {
    if (pids.empty()) return false;
    // COM is per-thread. This runs on the pane start thread and on the page
    // poller, neither of which is the island's UI thread, and a thread that
    // never initialized COM makes CoCreateInstance fail with
    // CO_E_NOTINITIALIZED. That silently skipped the one unmute a listener
    // needs: Brave kept whatever mute or zero level Windows remembered while
    // the page reported a normal volume and played. Initialize here, and leave
    // an apartment the caller already chose alone.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ownCom = SUCCEEDED(com);
    struct ReleaseCom {
        bool active;
        ~ReleaseCom() { if (active) CoUninitialize(); }
    } releaseCom{ownCom};
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                               IID_PPV_ARGS(&enumerator))) ||
        !enumerator)
        return false;
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) return false;
    ComPtr<IAudioSessionManager2> manager;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(manager.GetAddressOf()))) ||
        !manager)
        return false;
    ComPtr<IAudioSessionEnumerator> sessions;
    if (FAILED(manager->GetSessionEnumerator(&sessions)) || !sessions) return false;
    int count = 0;
    if (FAILED(sessions->GetCount(&count))) return false;
    bool touched = false;
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> control;
        if (FAILED(sessions->GetSession(i, &control)) || !control) continue;
        ComPtr<IAudioSessionControl2> control2;
        if (FAILED(control.As(&control2)) || !control2) continue;
        DWORD pid = 0;
        if (FAILED(control2->GetProcessId(&pid))) continue;
        if (std::find(pids.begin(), pids.end(), pid) == pids.end()) continue;
        ComPtr<ISimpleAudioVolume> volume;
        if (FAILED(control.As(&volume)) || !volume) continue;
        if (SUCCEEDED(volume->SetMute(mute ? TRUE : FALSE, nullptr))) touched = true;
        if (!mute) {
            // Windows remembers a per-app mixer level, and a session left at
            // zero is as silent as a muted one. Clearing the remembered state
            // once per pane therefore lifts a zero level too; any other level
            // is left the way the person set it.
            float level = 1.0f;
            if (SUCCEEDED(volume->GetMasterVolume(&level)) && level < 0.02f &&
                SUCCEEDED(volume->SetMasterVolume(1.0f, nullptr))) {
                touched = true;
                runtime::trace(L"audio.volume");
            }
        }
    }
    return touched;
}

bool Pane::hide() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    // Hiding keeps the renderer and the audio pipeline alive: that is what lets
    // playback continue at the measured idle cost. Never use TerminateProcess
    // here, and never close the window. Async so the caller cannot sit inside a
    // browser that is not pumping messages.
    ShowWindowAsync(window, SW_HIDE);
    if (strip_) ShowWindow(strip_, SW_HIDE);
    KillTimer(strip_, PaneStripTimer);
    geometryTimer_ = false;
    return true;
}

std::vector<DWORD> Pane::processes() {
    std::vector<DWORD> result;
    if (!job_) {
        if (pid_ && alive()) result.push_back(pid_);
        return result;
    }
    JOBOBJECT_BASIC_PROCESS_ID_LIST list{};
    DWORD returned = 0;
    const DWORD size = DWORD(sizeof(list) + sizeof(ULONG_PTR) * 512);
    std::vector<unsigned char> buffer(size, 0);
    auto* ids = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer.data());
    if (!QueryInformationJobObject(job_, JobObjectBasicProcessIdList, ids, size, &returned)) return result;
    for (DWORD i = 0; i < ids->NumberOfProcessIdsInList && i < 512; ++i) {
        if (ids->ProcessIdList[i]) result.push_back(DWORD(ids->ProcessIdList[i]));
    }
    return result;
}

int Pane::processCount() { return int(processes().size()); }

unsigned long long Pane::privateBytes() {
    unsigned long long total = 0;
    for (DWORD pid : processes()) {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) continue;
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                    sizeof(counters)))
            total += counters.PrivateUsage;
        CloseHandle(process);
    }
    return total;
}

namespace {

// Reads a child's own command line so a process can be named by the switch
// Chromium launched it with. Best effort: any failure leaves the name empty and
// the report falls back to the image name.
std::wstring commandLineOf(HANDLE process) {
#if defined(_M_X64)
    using QueryFn = NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static QueryFn query = reinterpret_cast<QueryFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    if (!query) return {};
    struct ProcessInfo {
        PVOID reserved1;
        PVOID peb;
        PVOID reserved2[2];
        ULONG_PTR pid;
        PVOID reserved3;
    } info{};
    ULONG length = 0;
    if (query(process, 0, &info, sizeof(info), &length) != 0 || !info.peb) return {};
    ULONG_PTR parameters = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<BYTE*>(info.peb) + 0x20, &parameters, sizeof(parameters),
                           nullptr) ||
        !parameters)
        return {};
    struct CommandLineField {
        USHORT length;
        USHORT maximum;
        ULONG_PTR buffer;
    } field{};
    if (!ReadProcessMemory(process, reinterpret_cast<BYTE*>(parameters) + 0x70, &field, sizeof(field), nullptr) ||
        !field.buffer || !field.length)
        return {};
    std::wstring text(field.length / sizeof(wchar_t), L'\0');
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(field.buffer), text.data(), field.length, nullptr))
        return {};
    return text;
#else
    (void)process;
    return {};
#endif
}

std::wstring labelFor(const std::wstring& commandLine, const std::wstring& image) {
    if (commandLine.empty()) return image.empty() ? L"?" : image;
    auto valueOf = [&](const wchar_t* key) -> std::wstring {
        size_t at = commandLine.find(key);
        if (at == std::wstring::npos) return {};
        at += wcslen(key);
        size_t end = commandLine.find(L' ', at);
        return commandLine.substr(at, end == std::wstring::npos ? std::wstring::npos : end - at);
    };
    std::wstring type = valueOf(L"--type=");
    if (type.empty()) return L"browser";
    if (type == L"renderer") return L"renderer";
    if (type == L"gpu-process") return L"gpu-process";
    if (type == L"utility") {
        std::wstring sub = valueOf(L"--utility-sub-type=");
        if (sub.empty()) return L"utility";
        auto dot = sub.find_last_of(L'.');
        if (dot != std::wstring::npos) sub = sub.substr(dot + 1);
        return L"utility:" + sub;
    }
    return type;
}

} // namespace

unsigned long long Pane::cpuTime() {
    unsigned long long total = 0;
    for (DWORD pid : processes()) {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) continue;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
            auto ticks = [](const FILETIME& value) {
                return (static_cast<unsigned long long>(value.dwHighDateTime) << 32) |
                       static_cast<unsigned long long>(value.dwLowDateTime);
            };
            total += ticks(kernel) + ticks(user);
        }
        CloseHandle(process);
    }
    return total;
}

std::vector<ProcessMemory> Pane::memoryDetail() {
    std::vector<ProcessMemory> result;
    for (DWORD pid : processes()) {
        // VM_READ is what lets the command-line read below name the process by
        // its Chromium --type switch; without it every part reports "brave.exe".
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!process) continue;
        ProcessMemory item;
        item.pid = pid;
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
            item.privateBytes = counters.PrivateUsage;
        wchar_t path[1024]{};
        DWORD size = ARRAYSIZE(path);
        std::wstring image;
        if (QueryFullProcessImageNameW(process, 0, path, &size)) {
            image.assign(path, size);
            auto at = image.find_last_of(L'\\');
            if (at != std::wstring::npos) image = image.substr(at + 1);
        }
        item.name = labelFor(commandLineOf(process), image);
        CloseHandle(process);
        result.push_back(item);
    }
    std::sort(result.begin(), result.end(),
              [](const ProcessMemory& a, const ProcessMemory& b) { return a.privateBytes > b.privateBytes; });
    return result;
}

void Pane::shutdown(std::wstring* how) {
    std::wstring report;
    bool graceful = false;
    bool ended = false;
    // A measurement run uses its own profile and must never write the installed
    // app's settings; the pane geometry in particular, since that is where the
    // person's pane reopens.
    const bool measurement = [] {
        wchar_t value[8]{};
        return GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE", value, ARRAYSIZE(value)) > 0;
    }();
    Settings saved = measurement ? Settings{} : loadSettings();
    bool savedChanged = false;
    hideStrip();
    if (process_) {
        HWND window = ensureWindow() ? hwnd_ : nullptr;
        if (window) {
            // Remember where it was, so the next start reopens on the same
            // screen at the same size. Done here rather than in the caller so
            // every close path (tray Quit, the panel's Close button, a script)
            // remembers it.
            RECT rect{};
            if (!measurement && GetWindowRect(window, &rect) && rect.right > rect.left + 640 &&
                rect.bottom > rect.top + 480) {
                saved.paneRect = rect;
                saved.hasPaneRect = true;
                savedChanged = true;
            }
            // Hide first so the pane cannot flash a white frame on its way out.
            // Both calls are asynchronous: shutdown must still be able to end a
            // browser that has stopped answering.
            ShowWindowAsync(window, SW_HIDE);
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
        if (WaitForSingleObject(process_, 2600) == WAIT_OBJECT_0) {
            graceful = true;
            ended = true;
            report = L"the browser closed by itself";
        } else {
            report = L"the browser did not exit in 2.6 s; the process group was ended";
        }
    }
    if (job_) {
        // Even after a graceful exit, ending the job guarantees no renderer or
        // GPU process is left behind, which is the measured requirement.
        TerminateJobObject(job_, 0);
    } else if (process_) {
        // Termination is a separate, on-demand right: an adopted pane should
        // still be usable read-only when its ACL does not allow killing it.
        HANDLE terminate = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid_);
        if (terminate) {
            TerminateProcess(terminate, 0);
            ended = WaitForSingleObject(terminate, 5000) == WAIT_OBJECT_0;
            CloseHandle(terminate);
        }
        // An attached pane has no job handle, so its renderer and audio service
        // would otherwise hold the profile open and block the replacement.
        std::vector<HANDLE> children;
        for (DWORD child : descendantProcesses(pid_)) {
            HANDLE handle = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, child);
            if (!handle) continue;
            TerminateProcess(handle, 0);
            children.push_back(handle);
        }
        // Wait for the whole tree before a replacement opens the same profile.
        for (HANDLE handle : children) {
            WaitForSingleObject(handle, 2000);
            CloseHandle(handle);
        }
    }
    if (process_) {
        if (WaitForSingleObject(process_, 3000) == WAIT_OBJECT_0) ended = true;
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    if (!measurement && ended && pid_ && saved.panePid == pid_) {
        // An explicit close is the one path that should forget the pane, and
        // only once its process is really gone; otherwise the next launch still
        // needs the pid to attach or retry instead of starting a locked profile.
        saved.panePid = 0;
        saved.debugPort = 0;
        savedChanged = true;
    }
    if (!measurement) {
        saved.paneOffsetX = offsetX_;
        saved.paneOffsetY = offsetY_;
        saved.paneLayout = 2;
        savedChanged = true;
    }
    if (savedChanged) saveSettings(saved);
    hideStrip();
    pid_ = 0;
    hwnd_ = nullptr;
    if (how) *how = graceful ? report + L" (no prompt)" : report;
}

} // namespace music
