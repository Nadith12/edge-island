// Brave discovery, the app-mode pane process group, and the read-only filter
// list report. This module never modifies Brave: it launches the installed
// executable with its own user-data-dir and reads files Brave already wrote.
#include "music.h"
#include "../profile.h"
#include "../display-metrics.h"

#include <audiopolicy.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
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

std::atomic<HWND> paneIsland{};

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
    if (HWND window = paneIsland.load(); window && IsWindowVisible(window)) return window;
    IslandSearch search;
    EnumWindows(findIsland, reinterpret_cast<LPARAM>(&search));
    return search.music ? search.music : search.best;
}

bool isPaneIsland(HWND island) { return island && paneIsland.load() == island; }

void setPaneIsland(HWND island) { paneIsland = island; }

const wchar_t* paneSideName(PaneSide side) {
    switch (side) {
    case PaneSide::Below: return L"below";
    default: return L"right";
    }
}

PanePlacement placePane(const RECT& island, const RECT& work, int height,
                        int gap, int stripHeight, int minRightWidth) {
    PanePlacement result;
    const LONG right = work.right - gap;
    const LONG bottom = work.bottom - gap;
    LONG left = (std::max)(work.left + gap, island.right + gap);
    LONG top = (std::max)(work.top, island.top);
    if (right - left < minRightWidth) {
        result.side = PaneSide::Below;
        left = work.left + gap;
        top = (std::max)(work.top, island.bottom + gap);
    }
    if (right <= left || bottom <= top) return result;
    const LONG fittedHeight = (std::min)(LONG(height), bottom - top);
    result.clamped = fittedHeight < height;
    result.body = RECT{left, top, right, top + fittedHeight};
    result.strip = RECT{left, top, right, top + (std::min)(LONG(stripHeight), fittedHeight)};
    return result;
}

namespace {

constexpr wchar_t PaneStripClass[] = L"EdgeIsland.PaneStrip";
constexpr UINT_PTR PaneStripTimer = 1;

int videoBar(HWND window) { return MulDiv(26, GetDpiForWindow(window), 96); }

void shapePaneStrip(HWND strip, int width, int height, int videoHeight = 0) {
    if (!strip || width <= 0 || height <= 0) return;
    const int diameter = std::min(width, std::max(2, height / 2));
    HRGN region = CreateRoundRectRgn(0, 0, width, height + diameter, diameter, diameter);
    HRGN bounds = CreateRectRgn(0, 0, width, height);
    if (region && bounds && CombineRgn(region, region, bounds, RGN_AND) != ERROR) {
        // Leave the entire picture interactive except for the resize corner.
        if (videoHeight) {
            const int bottom = height + videoHeight;
            const int grip = MulDiv(20,height,26);
            SetRectRgn(bounds,width-grip,bottom-grip,width,bottom);
            CombineRgn(region,region,bounds,RGN_OR);
        }
        if (SetWindowRgn(strip, region, TRUE)) region = nullptr;
    }
    if (region) DeleteObject(region);
    if (bounds) DeleteObject(bounds);
}

bool overPaneCollapse(HWND window, POINT point) {
    RECT client{};
    GetClientRect(window, &client);
    auto* pane = reinterpret_cast<Pane*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if (pane && pane->floating()) client.bottom = videoBar(window);
    return PtInRect(&client, point) && point.x >= client.right - MulDiv(46, client.bottom, 36);
}

StripAction stripAction(HWND window, POINT point, bool floating) {
    RECT client{};
    GetClientRect(window, &client);
    if (!PtInRect(&client, point)) return StripAction::None;
    if (floating) {
        const int bar = videoBar(window);
        const int grip = MulDiv(20,bar,26);
        if (point.x >= client.right-grip && point.y >= client.bottom-grip) return StripAction::Resize;
        if (point.y >= bar) return StripAction::None;
        client.bottom = bar;
    }
    if (overPaneCollapse(window, point)) return StripAction::Minimize;
    if (point.x >= client.right - MulDiv(86, client.bottom, 36)) return StripAction::Video;
    return floating ? StripAction::Drag : StripAction::None;
}

void lockPaneFrame(HWND window) {
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    const LONG_PTR locked = style & ~(WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    if (locked == style || IsHungAppWindow(window)) return;
    SetWindowLongPtrW(window, GWL_STYLE, locked);
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE |
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

} // namespace

void paintPaneStrip(HWND strip, HDC dc) {
    RECT client{};
    GetClientRect(strip, &client);
    const int width = client.right - client.left;
    auto* pane = reinterpret_cast<Pane*>(GetWindowLongPtrW(strip, GWLP_USERDATA));
    const int height = pane && pane->floating() ? videoBar(strip) : client.bottom;
    HBRUSH background = CreateSolidBrush(pane && pane->floating() ? RGB(32,32,32) : RGB(21,21,21));
    FillRect(dc, &client, background);
    DeleteObject(background);
    const auto scaled = [height](int value){return MulDiv(value, height, 36);};
    const int dashX = width - scaled(30);
    const int dashY = height / 2;
    const int videoX = width - scaled(66);
    const auto hover = pane ? pane->stripHover_ : StripAction::None;
    if (hover == StripAction::Minimize || hover == StripAction::Video) {
        const int center = hover == StripAction::Video ? videoX : dashX + scaled(6);
        HBRUSH hot = CreateSolidBrush(RGB(42, 42, 46));
        HGDIOBJ old = SelectObject(dc, hot);
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, center - scaled(15), dashY - scaled(10), center + scaled(15),
                  dashY + scaled(10), scaled(8), scaled(8));
        SelectObject(dc, oldPen);
        SelectObject(dc, old);
        DeleteObject(hot);
    }
    HPEN dash = CreatePen(PS_SOLID, std::max(1, scaled(2)), RGB(240, 237, 231));
    HGDIOBJ oldPen = SelectObject(dc, dash);
    MoveToEx(dc, dashX, dashY, nullptr);
    LineTo(dc, dashX + scaled(12), dashY);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, videoX-scaled(9), dashY-scaled(6), videoX+scaled(9), dashY+scaled(6));
    SelectObject(dc, oldBrush);
    const bool floating = pane && pane->floating();
    if (floating) {
        for (int length : {12,20}) {
            MoveToEx(dc,width-scaled(length),client.bottom-scaled(6),nullptr);
            LineTo(dc,width-scaled(6),client.bottom-scaled(length));
        }
    }
    const int left = videoX + scaled(floating ? -6 : -1);
    const int top = dashY + scaled(floating ? -3 : -1);
    RECT inset{left, top, left+scaled(7), top+scaled(5)};
    HBRUSH fill = CreateSolidBrush(RGB(240,237,231));
    FillRect(dc, &inset, fill);
    DeleteObject(fill);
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
        const auto action = stripAction(window, point, pane && pane->floating());
        SetCursor(LoadCursorW(nullptr, action == StripAction::Resize ? IDC_SIZENWSE :
                              action == StripAction::Drag ? IDC_SIZEALL :
                              action == StripAction::None ? IDC_ARROW : IDC_HAND));
        return TRUE;
    }
    case WM_MOUSEMOVE: {
        if (!pane) return 0;
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (pane->pressed_ == StripAction::Resize && GetCapture() == window && pane->floating()) {
            auto& rect = pane->floatingRect_;
            // Project both pointer axes onto the 16:9 diagonal.
            const int w = point.x + pane->dragOffset_.x;
            const int h = point.y + pane->dragOffset_.y - videoBar(window);
            rect.right = rect.left + (256*w + 144*h + 168)/337;
            pane->layoutVideo();
            return 0;
        }
        if (pane->pressed_ == StripAction::Drag && GetCapture() == window && pane->floating()) {
            POINT cursor = point;
            ClientToScreen(window, &cursor);
            auto& rect = pane->floatingRect_;
            OffsetRect(&rect, cursor.x - pane->dragOffset_.x - rect.left,
                       cursor.y - pane->dragOffset_.y - rect.top);
            pane->layoutVideo();
            return 0;
        }
        const auto hover = stripAction(window, point, pane->floating());
        if (hover != pane->stripHover_) {
            pane->stripHover_ = hover;
            InvalidateRect(window, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (pane && pane->stripHover_ != StripAction::None) {
            pane->stripHover_ = StripAction::None;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        if (!pane) return 0;
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        pane->pressed_ = stripAction(window, point, pane->floating());
        if (pane->pressed_ == StripAction::Drag) pane->dragOffset_ = point;
        if (pane->pressed_ == StripAction::Resize) {
            RECT client{};
            GetClientRect(window,&client);
            pane->dragOffset_ = {client.right-point.x,client.bottom-point.y};
        }
        if (pane->pressed_ != StripAction::None) SetCapture(window);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!pane) return 0;
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const auto pressed = pane->pressed_;
        const auto released = stripAction(window, point, pane->floating());
        pane->pressed_ = StripAction::None;
        if (GetCapture() == window) ReleaseCapture();
        if (pressed != released) return 0;
        if (pressed == StripAction::Minimize) {
            if (pane->floating()) runtime::hidePane();
            else pane->hide();
        }
        if (pressed == StripAction::Video) {
            HWND owner = paneIsland.load();
            if (!IsWindow(owner)) {
                owner = pane->fallbackIsland_;
                setPaneIsland(owner);
            }
            if (IsWindow(owner)) PostMessageW(owner, PaneModeMessage, 0, 0);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (pane) {
            pane->pressed_ = StripAction::None;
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
    wchar_t last[512]{};
    GetPrivateProfileStringW(L"Music", L"LastPlaylist", L"", last, ARRAYSIZE(last), ini.c_str());
    value.lastPlaylist = last;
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
    value.hasPaneRect = LONGLONG(value.paneRect.right) - value.paneRect.left >= 640 &&
                        LONGLONG(value.paneRect.bottom) - value.paneRect.top >= 480 &&
                        MonitorFromRect(&value.paneRect, MONITOR_DEFAULTTONULL) != nullptr;
    if (value.profileDir.empty()) value.profileDir = defaultProfileDir();
    return value;
}

bool saveLastPlaylist(const std::wstring& id) {
    const std::wstring ini = joinPath(appDataDir(), L"music.ini");
    return profile::prepare(ini) && WritePrivateProfileStringW(L"Music", L"LastPlaylist", id.c_str(), ini.c_str());
}

bool saveSettings(const Settings& value) {
    const std::wstring ini = joinPath(appDataDir(), L"music.ini");
    if(!profile::prepare(ini)) return false;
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
    wchar_t loop[16]{};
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
    hiddenStart_ = true;
    side_ = PaneSide::Right;
    desiredHeight_ = options.hasRestore && options.layoutVersion >= 2
                        ? options.restoreRect.bottom - options.restoreRect.top
                        : 0;
    stripApplied_ = RECT{};
    // The strip is created once on the island's UI thread and reused. Keep the
    // pointer here: DestroyWindow may only be called from its owning thread.
    stripHeight_ = 0;
    pressed_ = StripAction::None;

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
                           // The floating player renders an offscreen, non-minimized source.
                           L" --disable-backgrounding-occluded-windows --disable-renderer-backgrounding" +
                           L" --disable-features=CalculateNativeWinOcclusion,MediaRouter,Translate,OptimizationHints," +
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
    // Keep Chromium's first window out of the way until the pane is positioned.
    command += L" --window-position=-32000,-32000";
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
    // Chromium creates the app window visible. Hide it before applying the
    // saved size or moving it from the parked launch position.
    ShowWindowAsync(hwnd_, SW_HIDE);
    if (mute_) setMuted(true);
    // Before the first show, so the pane never puts a Brave button in the
    // taskbar even for one frame.
    if (options.startHidden) adopt();
    else show(false);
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
    // PIDs can be recycled. Only adopt the browser launched for this profile
    // and port, even when another Brave installation happens to own the PID.
    int argc{};
    LPWSTR* argv = CommandLineToArgvW(processCommandLine(pid).c_str(), &argc);
    const std::wstring profileArg = L"--user-data-dir=" + profile;
    const std::wstring portArg = L"--remote-debugging-port=" + std::to_wstring(port);
    bool hasProfile = false, hasPort = false;
    for (int i = 1; argv && i < argc; ++i) {
        hasProfile |= _wcsicmp(argv[i], profileArg.c_str()) == 0;
        hasPort |= argv[i] == portArg;
    }
    if (argv) LocalFree(argv);
    if (!hasProfile || !hasPort) {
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
        desiredHeight_ = (std::max)(0, int(existing.bottom - existing.top));
        if (loadSettings().paneLayout < 2) desiredHeight_ = 0;
    }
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
    return window && !warmupLayered_ && IsWindowVisible(window);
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
    lockPaneFrame(window);
    // The WS_EX_TOPMOST bit is a mirror, not a switch: topmost is set with
    // SetWindowPos, so the pane keeps the island's z-order band only that way.
    const bool topmost = floating() || (island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST));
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
    dockVideo();
    // The strip is island-owned and created on the island UI thread. It is
    // deliberately never destroyed here: hiding it keeps the next pane from
    // creating a worker-owned window with no message pump.
    if (strip_ && IsWindow(strip_)) {
        ShowWindow(strip_, SW_HIDE);
        KillTimer(strip_, PaneStripTimer);
    }
    stripHeight_ = 0;
    stripHover_ = StripAction::None;
    pressed_ = StripAction::None;
    geometryTimer_ = false;
}

void Pane::floatVideo(int chrome) {
    if (floating() || !strip_ || !visible()) return;
    RECT body = bodyRect();
    // Brave enforces its own minimum size and can replace its window region.
    // Keep a stable render target and composite just its picture into our popup.
    if (!IsWindow(videoSurface_))
        videoSurface_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"",
            WS_POPUP | SS_BLACKRECT, 0,0,1,1,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!videoSurface_ || FAILED(DwmRegisterThumbnail(videoSurface_,hwnd_,&videoThumb_))) return;
    const int dpi = GetDpiForWindow(strip_);
    const int width = std::min(int(body.right-body.left), MulDiv(520, dpi, 96));
    controlsUntil_ = GetTickCount64() + 1400;
    chrome_ = chrome > 0 ? MulDiv(chrome, 96, GetDpiForWindow(hwnd_)) : 36;
    floatingRect_ = {body.left, body.top, body.left+width, body.top+MulDiv(width,9,16)};
    floating_ = true;
    stripApplied_ = {};
    SetWindowLongPtrW(strip_, GWLP_HWNDPARENT, 0);
    layoutVideo();
    InvalidateRect(strip_, nullptr, FALSE);
}

void Pane::dockVideo() {
    if (!floating_.exchange(false)) return;
    if (videoThumb_) DwmUnregisterThumbnail(videoThumb_);
    videoThumb_ = nullptr;
    if (videoSurface_) ShowWindow(videoSurface_, SW_HIDE);
    stripApplied_ = {};
    if (strip_ && GetCapture()==strip_) ReleaseCapture();
    if (strip_) InvalidateRect(strip_, nullptr, FALSE);
}

void Pane::layoutVideo() {
    auto& rect = floatingRect_;
    MONITORINFO monitor{sizeof(monitor)};
    const auto screen = pressed_ == StripAction::Resize
        ? MonitorFromPoint({rect.left,rect.top}, MONITOR_DEFAULTTONEAREST)
        : MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(screen, &monitor)) return;
    const RECT& work = monitor.rcWork;
    const int dpi = int(displayMetrics::dpi(screen));
    const int bar = MulDiv(26,dpi,96);
    if(pressed_==StripAction::Drag && stripHeight_>0 && stripHeight_!=bar){
        const POINT before=dragOffset_;
        dragOffset_={MulDiv(before.x,bar,stripHeight_),MulDiv(before.y,bar,stripHeight_)};
        rect.right=rect.left+MulDiv(rect.right-rect.left,bar,stripHeight_);
        OffsetRect(&rect,before.x-dragOffset_.x,before.y-dragOffset_.y);
    }
    const int limit = std::max(1,std::min({MulDiv(960,dpi,96),int(work.right-work.left),
                                           int(work.bottom-work.top-bar)*16/9}));
    const int width = std::clamp(int(rect.right-rect.left),std::min(limit,MulDiv(128,dpi,96)),limit);
    const int height = MulDiv(width,9,16);
    rect.right = rect.left + width;
    rect.bottom = rect.top + height;
    if (pressed_ != StripAction::Drag) {
        const LONG x = std::clamp(rect.left, work.left, std::max(work.left,work.right-width));
        const LONG y = std::clamp(rect.top, work.top, std::max(work.top,work.bottom-height-bar));
        OffsetRect(&rect, x-rect.left, y-rect.top);
    }
    const RECT body{rect.left,rect.top+bar,rect.right,rect.bottom+bar};
    const RECT header{rect.left,rect.top,rect.right,rect.top+bar};
    // Keep the browser rendering outside the entire virtual desktop. It never
    // moves or resizes during a drag, including below Chromium's minimum size.
    const int sourceDpi = GetDpiForWindow(hwnd_);
    const int caption = MulDiv(chrome_,sourceDpi,96);
    // Leave an overscan margin for browser borders and fractional DPI rounding.
    const int sourceW = 1344, sourceH = 756;
    const int parked = GetSystemMetrics(SM_XVIRTUALSCREEN)-sourceW-64;
    RECT source{};
    GetWindowRect(hwnd_,&source);
    const bool park = source.left!=parked || source.top!=0 ||
        source.right-source.left!=sourceW || source.bottom-source.top!=sourceH+caption;
    if (park && responding())
        SetWindowPos(hwnd_,HWND_NOTOPMOST,parked,0,sourceW,sourceH+caption,SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS);
    const bool raise = !(GetWindowLongPtrW(videoSurface_, GWL_EXSTYLE) & WS_EX_TOPMOST);
    POINT cursor{};
    GetCursorPos(&cursor);
    const auto now = GetTickCount64();
    if (cursor.x != lastPointer_.x || cursor.y != lastPointer_.y) {
        lastPointer_ = cursor;
        controlsUntil_ = now + 1400;
    }
    const RECT video{rect.left,header.bottom,rect.right,body.bottom};
    const bool controls = GetCapture()==strip_ || PtInRect(&header,cursor) ||
                          (PtInRect(&video,cursor) && cursor.x>=video.right-bar && cursor.y>=video.bottom-bar) ||
                          (PtInRect(&video,cursor) && now < controlsUntil_);
    const bool changed = !EqualRect(&header,&stripApplied_);
    if (!park && !raise && !changed && controls==bool(IsWindowVisible(strip_))) return;
    DWM_THUMBNAIL_PROPERTIES props{};
    props.dwFlags = DWM_TNP_RECTSOURCE | DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE;
    props.fVisible = TRUE;
    // Exclude rounded frame edges while retaining the picture's aspect ratio.
    const int inset = 32, vertical = 18;
    props.rcSource = {inset,caption+vertical,sourceW-inset,caption+sourceH-vertical};
    props.rcDestination = {0,0,width,height};
    if (FAILED(DwmUpdateThumbnailProperties(videoThumb_,&props))) return;
    if (stripApplied_.right-stripApplied_.left != width || stripHeight_ != bar) {
        shapePaneStrip(strip_,width,bar,height);
        stripHeight_ = bar;
    }

    // Both windows now belong to Edge Island's UI thread.
    HDWP batch = BeginDeferWindowPos(2);
    if (batch) batch = DeferWindowPos(batch,videoSurface_,HWND_TOPMOST,body.left,body.top,
                                      width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    if (batch) {
        UINT flags = SWP_NOACTIVATE | (controls ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);
        batch = DeferWindowPos(batch,strip_,HWND_TOPMOST,header.left,header.top,width,bar+height,flags);
    }
    if (batch && EndDeferWindowPos(batch)) stripApplied_ = header;
}

bool Pane::layoutPanel() {
    if (floating()) return true;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    HWND island = islandWindow();
    if (!window || !island) return false;
    RECT islandRect{};
    if (!GetWindowRect(island, &islandRect)) return false;
    // A collapsed or 1x1 island has no meaningful place to hang a panel from.
    if (islandRect.right - islandRect.left < 200 || islandRect.bottom - islandRect.top < 32) return false;
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromWindow(island, MONITOR_DEFAULTTONEAREST), &info)) return false;
    const int dpi = int(GetDpiForWindow(island));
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
    const PanePlacement placement = placePane(islandRect, info.rcWork,
        desiredHeight_ > 0 ? desiredHeight_ : scaled(760), gap, stripHeight, scaled(360));
    if (IsRectEmpty(&placement.body)) return false;
    side_ = placement.side;
    RECT actual{};
    if (!GetWindowRect(window, &actual)) return false;
    if (!EqualRect(&placement.body, &actual)) {
        // Chromium owns the body window on another thread. Position it with an
        // asynchronous request: a browser that has stopped pumping messages can
        // then never park the caller. This matters most on the strip's 120 ms
        // timer, which runs on the island's UI thread.
        SetWindowPos(window, nullptr, placement.body.left, placement.body.top,
                     placement.body.right - placement.body.left,
                     placement.body.bottom - placement.body.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }

    // DWM excludes the invisible resize border that GetWindowRect can include.
    // Apply the insets to the target position while Chromium catches up.
    RECT header = placement.strip;
    RECT visible{};
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible))) &&
        !IsRectEmpty(&visible) && visible.left >= actual.left && visible.right <= actual.right &&
        visible.top >= actual.top && visible.bottom <= actual.bottom) {
        header.left += visible.left - actual.left;
        header.right -= actual.right - visible.right;
        header.top += visible.top - actual.top;
        header.bottom = std::min(header.top + stripHeight, placement.body.bottom);
    }
    if (IsRectEmpty(&header)) header = placement.strip;
    if (!EqualRect(&header, &stripApplied_)) {
        const int width = header.right - header.left;
        const int height = header.bottom - header.top;
        SetWindowPos(strip_, nullptr, header.left, header.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        if (width != stripApplied_.right - stripApplied_.left || height != stripHeight_)
            shapePaneStrip(strip_, width, height);
        stripHeight_ = height;
        stripApplied_ = header;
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
        dockVideo();
        if (strip_ && IsWindowVisible(strip_)) ShowWindow(strip_, SW_HIDE);
        KillTimer(strip_, PaneStripTimer);
        geometryTimer_ = false;
        return;
    }
    if (floating()) {
        layoutVideo();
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
    layoutPanel();
}

void Pane::prepareStrip(HWND primary) {
    fallbackIsland_ = primary;
    ensureStrip();
}

void Pane::raiseStrip() {
    if (!strip_ || !IsWindow(strip_) || !IsWindowVisible(strip_)) return;
    HWND island = islandWindow();
    const bool topmost = floating() || (island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST));
    SetWindowPos(strip_, topmost ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

HWND Pane::stripWindow() { return strip_; }

bool Pane::stripVisible() { return strip_ && IsWindowVisible(strip_); }

RECT Pane::bodyRect() {
    RECT result{};
    if (floating()) {
        GetWindowRect(videoSurface_,&result);
        return result;
    }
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
    lockPaneFrame(window);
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
    SetWindowLongPtrW(window, GWL_EXSTYLE, style | WS_EX_LAYERED | WS_EX_TRANSPARENT);
    // 1/255 alpha is effectively invisible, but Windows still treats the app
    // window as shown, which is what starts the media pipeline.
    SetLayeredWindowAttributes(window, 0, 1, LWA_ALPHA);
    // If the island collapsed during launch, layoutPanel could not anchor
    // the parked browser. Chromium suspends off-screen video in this state.
    if (!MonitorFromWindow(window,MONITOR_DEFAULTTONULL)) {
        RECT work{};
        if (SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0))
            SetWindowPos(window,nullptr,work.left,work.top,0,0,
                         SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS);
    }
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
        SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~(WS_EX_LAYERED | WS_EX_TRANSPARENT));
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
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    lockPaneFrame(window);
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
    adopt();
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
    const UINT dpi = GetDpiForWindow(islandWindow());
    desiredHeight_ = (std::max)(desiredHeight_, MulDiv(760, dpi ? dpi : 96, 96));
    return show(true);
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
    dockVideo();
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
    if (savedChanged) saveSettings(saved);
    hideStrip();
    pid_ = 0;
    hwnd_ = nullptr;
    if (how) *how = graceful ? report + L" (no prompt)" : report;
}

} // namespace music
