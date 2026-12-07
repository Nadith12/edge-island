#include "appmenu.h"
#include "paint.h"
#include "text.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>
#pragma comment(lib,"shcore.lib")
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

using namespace paint;
using Microsoft::WRL::ComPtr;

namespace appmenu {
namespace {
constexpr UINT MenuKey = WM_APP + 62;
constexpr UINT_PTR Watch = 1;
constexpr float PadX = 10.f, HeaderH = 47.f, SectionH = 20.f, RowH = 30.f, CloseRowH = 32.f, NoteH = 32.f, BottomPad = 8.f;
constexpr int MaxRecent = 6, MaxWindowRows = 8;

struct Recent {
    std::wstring label, full;
    std::vector<BYTE> id;
};
struct Row {
    enum class Kind { Recent, Window, CloseAll } kind{Kind::Recent};
    std::wstring label, target;
    std::vector<BYTE> id;
    HWND window{};
    bool link{};
};
struct Elem {
    enum class Kind { Header, Section, RecentRow, WindowRow, CloseRow, Note, Empty } kind{Kind::Header};
    float y{}, h{};
    int row{-1};
    std::wstring text;
};

HWND window{}, ownerWindow{}, foregroundAtOpen{};
HHOOK keyHook{};
bool closing{};
float width{300}, height{100}, scale{1}, widthLimit{4096};
int hot{-1};
std::shared_ptr<Bitmap> icon;
std::wstring title, subtitle, note;
std::vector<Recent> recent;
std::vector<HWND> windows;
std::vector<Row> rows;
std::vector<Elem> elems;
std::vector<RectF> rowRects;

std::wstring lowerOf(std::wstring value) { if (!value.empty()) CharLowerBuffW(value.data(), DWORD(value.size())); return value; }

bool isLink(const std::wstring& path) {
    auto lower = lowerOf(path);
    return lower.rfind(L"http://", 0) == 0 || lower.rfind(L"https://", 0) == 0 ||
           lower.find(L"://") != std::wstring::npos || lower.rfind(L"microsoft-edge:", 0) == 0;
}

std::vector<Recent> recentFor(const std::wstring& aumid, int limit) {
    std::vector<Recent> found;
    if (aumid.empty() || limit <= 0) return found;
    ComPtr<IApplicationDocumentLists> lists;
    if (FAILED(CoCreateInstance(CLSID_ApplicationDocumentLists, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&lists))))
        return found;
    // The app id is exactly what Explorer writes for the pin; never a prefix.
    if (FAILED(lists->SetAppID(aumid.c_str()))) return found;
    ComPtr<IObjectArray> array;
    if (FAILED(lists->GetList(ADLT_RECENT, MaxRecent, IID_PPV_ARGS(&array))) || !array) return found;
    UINT count{};
    if (FAILED(array->GetCount(&count))) return found;
    std::vector<std::wstring> seen;
    for (UINT i = 0; i < count && int(found.size()) < limit; ++i) {
        ComPtr<IShellItem> item;
        if (FAILED(array->GetAt(i, IID_PPV_ARGS(&item)))) continue;
        PWSTR name{}, path{};
        if (FAILED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) || !name) continue;
        bool havePath = SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &path)) && path;
        std::wstring label = text::sanitize(name), full = havePath ? path : name;
        CoTaskMemFree(name);
        if (path) CoTaskMemFree(path);
        if (label.empty()) continue;
        bool duplicate = std::any_of(seen.begin(), seen.end(), [&](const auto& value) { return _wcsicmp(value.c_str(), full.c_str()) == 0; });
        if (duplicate) continue;
        PIDLIST_ABSOLUTE id{};
        if (FAILED(SHGetIDListFromObject(item.Get(), &id)) || !id) continue;
        auto bytes = reinterpret_cast<BYTE*>(id);
        found.push_back({label, full, std::vector<BYTE>(bytes, bytes + ILGetSize(id))});
        CoTaskMemFree(id);
        seen.push_back(full);
    }
    return found;
}

std::wstring windowTitle(HWND w) {
    wchar_t buffer[512]{};
    GetWindowTextW(w, buffer, 512);
    auto value = text::sanitize(buffer);
    return value.empty() ? L"Window" : value;
}

void addRow(Row row) { rows.push_back(std::move(row)); }

void prepare(const DockApp& app) {
    title = text::sanitize(app.label);
    if (title.empty()) title = L"App";
    auto executable = std::filesystem::path(app.exe.empty() ? app.shortcut : app.exe).filename().wstring();
    subtitle = text::sanitize(executable);
    windows.clear();
    for (HWND w : app.windows) {
        if (!IsWindow(w)) continue;
        if (std::find(windows.begin(), windows.end(), w) == windows.end()) windows.push_back(w);
    }
    // Windows' own recent store is the only documented cross-app list.
    recent = recentFor(app.aumid, MaxRecent);
}

// Rebuilt with smaller caps when the menu would not fit the display.
void buildRows(int recentCap, int windowCap) {
    rows.clear();
    elems.clear();
    rowRects.clear();
    hot = -1;
    for (auto& entry : recent) {
        if (int(rows.size()) >= recentCap) break;
        Row row; row.kind = Row::Kind::Recent; row.label = entry.label; row.id = entry.id;
        row.target = entry.full; row.link = isLink(entry.full);
        addRow(std::move(row));
    }
    if (windows.size() == 1) {
        Row row; row.kind = Row::Kind::CloseAll; row.label = L"Close window";
        addRow(std::move(row));
    } else if (windows.size() > 1) {
        for (size_t i = 0; i < windows.size() && int(i) < windowCap; ++i) {
            Row row; row.kind = Row::Kind::Window; row.label = windowTitle(windows[i]); row.window = windows[i];
            addRow(std::move(row));
        }
        Row row; row.kind = Row::Kind::CloseAll; row.label = L"Close all windows";
        addRow(std::move(row));
    }
}

void layout() {
    // Width follows the longest real label, then the work area constrains it.
    float wanted = std::max(246.f, text::measure(title, 14.5f, true) + 54.f + PadX);
    for (auto& row : rows) {
        float extra = row.kind == Row::Kind::Window ? 26.f : 0.f;
        wanted = std::max(wanted, text::measure(row.label, 12.4f) + 46.f + extra + PadX);
    }
    width = std::min({wanted, 360.f, widthLimit});
    elems.clear();
    rowRects.assign(rows.size(), RectF());
    float y = 0.f;
    elems.push_back({Elem::Kind::Header, y, HeaderH, -1, {}}); y += HeaderH;
    int rowIndex = 0;
    auto addSection = [&](const wchar_t* label) {
        elems.push_back({Elem::Kind::Section, y, SectionH, -1, label}); y += SectionH;
    };
    auto addRowElem = [&](Elem::Kind kind) {
        float h = rows[size_t(rowIndex)].kind == Row::Kind::CloseAll ? CloseRowH : RowH;
        elems.push_back({kind, y, h, rowIndex, {}});
        rowRects[size_t(rowIndex)] = RectF(PadX - 2, y, width - (PadX - 2) * 2, h);
        y += h; ++rowIndex;
    };
    int recentCount = 0;
    for (auto& row : rows) if (row.kind == Row::Kind::Recent) ++recentCount;
    if (recentCount) {
        addSection(L"RECENT");
        for (int i = 0; i < recentCount; ++i) addRowElem(Elem::Kind::RecentRow);
    }
    if (windows.size() == 1) {
        addRowElem(Elem::Kind::CloseRow);
    } else if (windows.size() > 1) {
        int shown = 0;
        for (auto& row : rows) if (row.kind == Row::Kind::Window) ++shown;
        // A very short display can shed every window row; do not leave an empty
        // heading above Close all windows.
        if (shown) {
            addSection(L"WINDOWS");
            for (int i = 0; i < shown; ++i) addRowElem(Elem::Kind::WindowRow);
        }
        addRowElem(Elem::Kind::CloseRow);
    }
    if (rows.empty()) {
        elems.push_back({Elem::Kind::Empty, y, 28.f, -1, L"No recent items in Windows' list"}); y += 28.f;
    }
    note = L"Windows doesn't expose pinning or app tasks to other apps.";
    elems.push_back({Elem::Kind::Note, y + 2.f, NoteH, -1, note});
    y += NoteH + BottomPad;
    height = y;
}

void paintSurface(HDC dc, int px, int py) {
    int samples = scale < 1.75f ? 2 : 1;
    std::unique_ptr<Bitmap> hi;
    if (samples > 1) hi = std::make_unique<Bitmap>(px * samples, py * samples, PixelFormat32bppPARGB);
    if (hi && hi->GetLastStatus() != Ok) { hi.reset(); samples = 1; }
    Bitmap image(px, py, PixelFormat32bppPARGB);
    {
        Graphics g(hi ? hi.get() : &image);
        g.Clear(Color(0));
        g.SetPageUnit(UnitPixel);
        g.ScaleTransform(scale * samples, scale * samples);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        Canvas c{g};
        c.box(0, 0, width, height, 18.f, black);
        GraphicsPath border;
        roundPath(border, .5f, .5f, width - 1.f, height - 1.f, 18.f);
        Pen pen(Color(line), 1.f);
        c.g.DrawPath(&pen, &border);
        for (auto& elem : elems) {
            float y = elem.y;
            switch (elem.kind) {
            case Elem::Kind::Header:
                if (icon) c.g.DrawImage(icon.get(), PadX + 4, 11.f, 30.f, 30.f);
                else { c.box(PadX + 4, 11, 30, 30, 8, tile); c.glyph(0xe737, PadX + 4, 11, 30, 30, 15); }
                c.text(title, 52.f, 7.f, width - 62.f, 21.f, 14.5f, white, true);
                if (!subtitle.empty()) c.text(subtitle, 52.f, 27.f, width - 62.f, 15.f, 10.2f, muted);
                break;
            case Elem::Kind::Section:
                c.text(elem.text, PadX + 4, y + 4.f, width - PadX * 2 - 8, 16.f, 9.2f, 0xff8e8e93, true);
                break;
            case Elem::Kind::RecentRow:
            case Elem::Kind::WindowRow:
            case Elem::Kind::CloseRow: {
                auto& row = rows[size_t(elem.row)];
                bool selected = hot == elem.row;
                if (selected) c.box(PadX - 2, y + 1.f, width - (PadX - 2) * 2, elem.h - 2.f, 9.f, 0xff232326);
                wchar_t glyph = row.kind == Row::Kind::CloseAll ? 0xe711 : row.kind == Row::Kind::Window ? 0xe737 : 0xe8a5;
                if (row.kind == Row::Kind::Recent && row.link) glyph = 0xe774;
                c.glyph(glyph, PadX + 5, y + 1, 22.f, elem.h - 2.f, 12.5f, row.kind == Row::Kind::CloseAll ? 0xffe8b4b4 : muted);
                float right = row.kind == Row::Kind::Window ? 30.f : 0.f;
                auto label = text::truncate(row.label, width - 46.f - right, 12.4f);
                c.text(label, PadX + 31, y + 1, width - 46.f - right, elem.h - 2.f, 12.4f, white);
                if (row.kind == Row::Kind::Window) c.glyph(0xe711, width - PadX - 24, y + 1, 20.f, elem.h - 2.f, 10.f, muted);
                break;
            }
            case Elem::Kind::Empty:
                c.text(elem.text, PadX + 4, y + 4, width - PadX * 2 - 8, 20.f, 10.8f, muted);
                break;
            case Elem::Kind::Note: {
                auto first = elem.text;
                size_t split = first.rfind(L' ', first.size() * 2 / 3);
                std::wstring second;
                if (split != std::wstring::npos) { second = first.substr(split + 1); first = first.substr(0, split); }
                c.text(first, PadX + 4, y + 2, width - PadX * 2 - 8, 14.f, 9.2f, 0xff77777c);
                if (!second.empty()) c.text(second, PadX + 4, y + 14, width - PadX * 2 - 8, 14.f, 9.2f, 0xff77777c);
                break;
            }
            }
        }
    }
    if (hi) {
        Graphics output(&image);
        output.SetCompositingMode(CompositingModeSourceCopy);
        output.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        output.SetPixelOffsetMode(PixelOffsetModeHalf);
        output.DrawImage(hi.get(), Rect(0, 0, px, py), 0, 0, px * samples, py * samples, UnitPixel);
    }
    Graphics target(dc);
    target.DrawImage(&image, 0, 0, px, py);
}

void render() {
    if (!window) return;
    int px = int(std::ceil(width * scale)), py = int(std::ceil(height * scale));
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), px, -py, 1, 32, BI_RGB};
    void* pixels{};
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!pixels) { DeleteDC(dc); return; }
    auto old = SelectObject(dc, dib);
    paintSurface(dc, px, py);
    RECT bounds{};
    GetWindowRect(window, &bounds);
    POINT dst{bounds.left, bounds.top};
    POINT src{};
    SIZE size{px, py};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(window, nullptr, &dst, &size, dc, &src, 0, &blend, ULW_ALPHA);
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
}

int rowAt(float x, float y) {
    for (size_t i = 0; i < rowRects.size(); ++i)
        if (rowRects[i].Contains(x, y)) return int(i);
    return -1;
}

void launch(const Row& row) {
    if (!row.id.empty()) {
        SHELLEXECUTEINFOW exec{sizeof(exec)};
        exec.fMask = SEE_MASK_IDLIST;
        exec.lpVerb = L"open";
        exec.lpIDList = const_cast<BYTE*>(row.id.data());
        exec.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&exec)) return;
    }
    // A destination that vanished keeps its parsing name; let the shell report
    // the real failure instead of the menu pretending nothing happened.
    if (!row.target.empty()) ShellExecuteW(nullptr, L"open", row.target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool activate(HWND w) {
    if (!IsWindow(w)) return false;
    if (IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
    SetForegroundWindow(w);
    if (GetForegroundWindow() == w) return true;
    HWND prior = GetForegroundWindow();
    DWORD us = GetCurrentThreadId(), them = prior ? GetWindowThreadProcessId(prior, nullptr) : 0;
    bool attached = them && them != us && AttachThreadInput(us, them, TRUE);
    SetForegroundWindow(w);
    if (attached) AttachThreadInput(us, them, FALSE);
    return GetForegroundWindow() == w;
}

void invoke(int index,bool closeWindow=false) {
    if (index < 0 || size_t(index) >= rows.size()) return;
    Row row = rows[size_t(index)];
    std::vector<HWND> targets = windows;
    close();
    switch (row.kind) {
    case Row::Kind::Recent:
        launch(row);
        break;
    case Row::Kind::Window:
        if (closeWindow) {
            if (IsWindow(row.window)) PostMessageW(row.window, WM_CLOSE, 0, 0);
        } else if (!activate(row.window)) {
            // Windows refused the foreground change. Flash the taskbar button so
            // the click still has a visible result rather than doing nothing.
            FLASHWINFO flash{sizeof(flash), row.window, FLASHW_ALL, 3, 0};
            FlashWindowEx(&flash);
        }
        break;
    case Row::Kind::CloseAll:
        // WM_CLOSE is the graceful route: the app keeps the right to show its
        // unsaved-work prompt instead of being terminated.
        for (HWND w : targets) if (IsWindow(w)) PostMessageW(w, WM_CLOSE, 0, 0);
        break;
    }
}

void moveSelection(int step) {
    if (rows.empty()) return;
    int next = hot;
    if (next < 0) next = step > 0 ? 0 : int(rows.size()) - 1;
    else next = (next + step + int(rows.size())) % int(rows.size());
    if (next != hot) { hot = next; render(); }
}

LRESULT CALLBACK keyProc(int code, WPARAM message, LPARAM data) {
    if (code < 0) return CallNextHookEx(nullptr, code, message, data);
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
        auto vk = WORD(reinterpret_cast<KBDLLHOOKSTRUCT*>(data)->vkCode);
        bool ctrl = GetAsyncKeyState(VK_CONTROL) < 0, alt = GetAsyncKeyState(VK_MENU) < 0;
        bool win = GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0;
        if (hookHandles(vk, ctrl, alt, win)) {
            if (window) PostMessageW(window, MenuKey, vk, 0);
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

LRESULT CALLBACK procedure(HWND w, UINT message, WPARAM wp, LPARAM lp) {
    float x = GET_X_LPARAM(lp) / scale, y = GET_Y_LPARAM(lp) / scale;
    switch (message) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case MenuKey: {
        switch (keyCommand(WORD(wp))) {
        case Key::Close: close(); break;
        case Key::Next: moveSelection(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); break;
        case Key::Previous: moveSelection(-1); break;
        case Key::First: hot = rows.empty() ? -1 : 0; render(); break;
        case Key::Last: hot = rows.empty() ? -1 : int(rows.size()) - 1; render(); break;
        case Key::Invoke: if (hot < 0 && !rows.empty()) hot = 0; invoke(hot); break;
        case Key::Remove:
            if (hot >= 0 && size_t(hot) < rows.size() && rows[size_t(hot)].kind == Row::Kind::Window) invoke(hot, true);
            break;
        case Key::None: break;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int found = rowAt(x, y);
        if (found >= 0 && found >= int(rows.size())) found = -1;
        if (found != hot) { hot = found; render(); }
        SetCursor(LoadCursor(nullptr, found >= 0 ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_LBUTTONUP: {
        int found = rowAt(x, y);
        if (found >= 0) {
            // The × on a window row is a real target; the rest of the row switches
            // to that window.
            bool onClose = size_t(found) < rows.size() && rows[size_t(found)].kind == Row::Kind::Window &&
                           x >= width - PadX - 28.f;
            invoke(found, onClose);
        } else close();
        return 0;
    }
    case WM_RBUTTONUP: close(); return 0;
    case WM_MBUTTONDOWN: close(); return 0;
    case WM_CAPTURECHANGED:
        // Losing capture means another surface took the mouse; do not stay stale.
        if (!closing && reinterpret_cast<HWND>(lp) != w) close();
        return 0;
    case WM_TIMER:
        if (wp == Watch) {
            // A window that closed under the menu would leave a Close row that can
            // no longer do anything; take the whole menu away instead.
            bool stale = false;
            for (auto& row : rows)
                if (row.kind == Row::Kind::Window && !IsWindow(row.window)) { stale = true; break; }
            if (!stale && !windows.empty() &&
                std::none_of(windows.begin(), windows.end(), [](HWND w) { return IsWindow(w) != 0; }))
                stale = true;
            // Alt+Tab or a shell transition moves the foreground; the menu belongs
            // to whatever was in front when it opened.
            HWND current = GetForegroundWindow();
            if (stale || (current && foregroundAtOpen && current != foregroundAtOpen)) close();
        }
        return 0;
    case WM_CLOSE: close(); return 0;
    case WM_DESTROY: return 0;
    }
    return DefWindowProcW(w, message, wp, lp);
}

void ensureClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
    cls.lpfnWndProc = procedure;
    cls.lpszClassName = L"EdgeIsland.AppMenu";
    RegisterClassW(&cls);
    registered = true;
}

void uninstallHook() {
    if (keyHook) { UnhookWindowsHookEx(keyHook); keyHook = nullptr; }
}
}

void close() {
    if (!window) return;
    closing = true;
    KillTimer(window, Watch);
    uninstallHook();
    if (GetCapture() == window) ReleaseCapture();
    HWND w = window;
    window = nullptr;
    DestroyWindow(w);
    closing = false;
    hot = -1;
    rows.clear();
    elems.clear();
    rowRects.clear();
    recent.clear();
    windows.clear();
    icon.reset();
    if (ownerWindow) PostMessageW(ownerWindow, Closed, 0, 0);
}

Key keyCommand(WORD vk) {
    switch (vk) {
    case VK_ESCAPE: return Key::Close;
    case VK_DOWN: case VK_TAB: return Key::Next;
    case VK_UP: return Key::Previous;
    case VK_HOME: return Key::First;
    case VK_END: return Key::Last;
    case VK_RETURN: return Key::Invoke;
    case VK_DELETE: return Key::Remove;
    }
    return Key::None;
}

bool hookHandles(int vk, bool ctrl, bool alt, bool win) {
    // Never steal a system shortcut: Alt+Tab, Win+Tab, Ctrl+Escape and friends
    // must reach the shell, and the menu closes when the foreground changes.
    if (ctrl || alt || win) return false;
    return keyCommand(WORD(vk)) != Key::None;
}

int heightBudget(const RECT& work, float dpiScale, int gap) {
    int available = int(work.bottom - work.top);
    return std::max(0, int(available / std::max(.25f, dpiScale)) - gap * 2);
}

POINT placedAt(POINT anchor, SIZE size, const RECT& work, int gap) {
    POINT place{};
    int left = int(work.left) + gap, top = int(work.top) + gap;
    int right = int(work.right) - gap - size.cx, bottom = int(work.bottom) - gap - size.cy;
    place.x = anchor.x - size.cx / 2;
    place.y = anchor.y - size.cy - gap;
    if (place.y < top) place.y = anchor.y + gap;
    place.x = LONG(std::clamp(int(place.x), left, std::max(left, right)));
    place.y = LONG(std::clamp(int(place.y), top, std::max(top, bottom)));
    return place;
}

bool show(HWND owner, POINT anchor, const DockApp& app) {
    close();
    ensureClass();
    ownerWindow = owner;
    icon = app.icon;
    HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitor, &info)) return false;
    // The menu is drawn on the pointer's display, not necessarily the dock's.
    UINT dpiX = 96, dpiY = 96;
    float dpiScale = 1.f;
    if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX) dpiScale = float(dpiX) / 96.f;
    scale = std::max(.75f, dpiScale);
    widthLimit = std::max(240.f, float(info.rcWork.right - info.rcWork.left) / scale - 16.f);
    int budget = heightBudget(info.rcWork, scale);
    prepare(app);
    // Drop window rows first, then recent rows, until the whole menu fits. The
    // honesty note and Close all windows are the last things to go.
    int recentCap = MaxRecent, windowCap = MaxWindowRows;
    for (;;) {
        buildRows(recentCap, windowCap);
        layout();
        if (height <= float(budget)) break;
        if (windowCap > 0 && windows.size() > 1) { --windowCap; continue; }
        if (recentCap > 0) { --recentCap; continue; }
        break;
    }
    int px = int(std::ceil(width * scale)), py = int(std::ceil(height * scale));
    if (!window) {
        window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                                 L"EdgeIsland.AppMenu", L"Edge Island app menu", WS_POPUP,
                                 0, 0, px, py, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return false;
    }
    auto place = placedAt(anchor, SIZE{px, py}, info.rcWork);
    SetWindowPos(window, HWND_TOPMOST, place.x, place.y, px, py, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    foregroundAtOpen = GetForegroundWindow();
    render();
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetCapture(window);
    keyHook = SetWindowsHookExW(WH_KEYBOARD_LL, keyProc, GetModuleHandleW(nullptr), 0);
    // A menu that cannot receive keys or lose the mouse on an outside click is
    // not the navigable, dismissible surface it claims to be. Do not show it.
    if (GetCapture() != window || !keyHook) { close(); return false; }
    SetTimer(window, Watch, 250, nullptr);
    return true;
}
}
