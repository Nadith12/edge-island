// The player surface: a small panel in Edge Island's palette plus a tray icon.
#include "music.h"
#include "paint.h"
#include "panel.h"

#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <thread>

using namespace Gdiplus;

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "psapi.lib")

namespace music {
namespace panel {
namespace {

constexpr wchar_t PanelClass[] = L"EdgeIslandMusicPanel";
constexpr wchar_t MenuClass[] = L"EdgeIslandMusicMenu";
constexpr UINT TrayMessage = WM_APP + 1;
constexpr UINT ShowPanelMessage = WM_APP + 9;
constexpr UINT QuitMessage = WM_APP + 10;
constexpr UINT_PTR RefreshTimer = 1;
constexpr float PanelWidth = 424.f;
constexpr float PanelHeight = 588.f;
constexpr float RowHeight = 34.f;
constexpr int VisibleRows = 6;
constexpr float ListTop = 330.f;
constexpr float ListBottom = ListTop + RowHeight * VisibleRows;

enum Action : int {
    None = 0,
    PlayPause, NextTrack, PrevTrack, ShuffleButton, LoopButton, SyncNow, PaneToggle, ShowPane, HidePane,
    ClosePane, StartPane, OpenBrave, SignInYouTube, Quit,
    PlaylistFirst = 100,
    MenuFirst = 1000,
    MenuShowPanel = MenuFirst, MenuPlayPause, MenuNext, MenuPrev, MenuShowPane, MenuHidePane,
    MenuClosePane, MenuQuit
};

struct Hit {
    RectF rect;
    int action;
};

HINSTANCE instance_{};
HWND window_{};
HWND menu_{};
HICON icon_{};
NOTIFYICONDATAW tray_{sizeof(NOTIFYICONDATAW)};
float scale_{1.f};
bool panelVisible_{};
bool mute_{};
int hover_{};
int pressed_{};
int menuHover_{-1};
int scroll_{};
bool dragArmed_{};
POINT dragStart_{};
std::wstring notice_;
ULONGLONG noticeUntil_{};
std::wstring paneReport_;
Track track_;
// The player's own shuffle/repeat state, as read back out of the page.
runtime::PlayerFlags flags_;
unsigned long long paneBytes_{};
int paneProcesses_{};
unsigned long long ownBytes_{};
int tick_{};
std::wstring signature_;
bool starting_{};
bool syncing_{};
std::thread startThread_;
std::thread syncThread_;

std::vector<Hit> hits_;
std::vector<std::pair<std::wstring, int>> menuItems_;
std::vector<std::wstring> menuDetails_;

void hit(float x, float y, float w, float h, int action) { hits_.push_back({RectF(x, y, w, h), action}); }

int actionAt(float x, float y) {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
        if (it->rect.Contains(x, y)) return it->action;
    return None;
}

std::wstring megabytes(unsigned long long bytes) {
    wchar_t text[64]{};
    swprintf_s(text, L"%.0f MB", double(bytes) / (1024.0 * 1024.0));
    return text;
}

std::wstring clockText(double seconds) {
    int total = int(std::clamp(seconds, 0.0, 359999.0));
    wchar_t text[32]{};
    if (total >= 3600) swprintf_s(text, L"%d:%02d:%02d", total / 3600, (total / 60) % 60, total % 60);
    else swprintf_s(text, L"%d:%02d", total / 60, total % 60);
    return text;
}

void say(std::wstring text) {
    notice_ = std::move(text);
    noticeUntil_ = GetTickCount64() + 6000;
    repaint();
}

void updateChrome() {
    SetWindowPos(window_, nullptr, 0, 0, int(std::lround(PanelWidth * scale_)),
                 int(std::lround(PanelHeight * scale_)), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT rc{};
    GetClientRect(window_, &rc);
    HRGN region = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, int(22 * scale_), int(22 * scale_));
    SetWindowRgn(window_, region, TRUE);
}

void startPaneNow(bool showAfter) {
    if (starting_) return;
    starting_ = true;
    say(L"Starting Brave…");
    startThread_ = std::thread([showAfter]() {
        std::wstring error;
        if (!runtime::ensurePane(mute_, error, showAfter)) say(error.empty() ? L"Brave did not start." : error);
        starting_ = false;
        PostMessageW(window_, WM_APP + 2, 0, 0);
    });
}

void closePaneNow() {
    std::wstring how;
    {
        std::lock_guard<std::mutex> gate(cdpGate());
        if (runtime::session().isOpen()) {
            // Clearing the page first means no beforeunload prompt can hold the
            // window open; if one still appears, the DevTools client accepts it.
            std::wstring error;
            runtime::session().navigate(L"about:blank", error, 6000);
            runtime::session().close();
        }
    }
    runtime::pane().shutdown(&how);
    paneReport_ = how;
    say(how.empty() ? L"Pane closed." : L"Pane closed — " + how);
}

void togglePane() {
    auto& pane = runtime::pane();
    if (!pane.alive()) {
        startPaneNow(true);
        return;
    }
    if (pane.visible()) pane.hide();
    else pane.show(true);
    repaint();
}

void doTransport(Transport command) {
    std::wstring note;
    if (runtime::transport(command, note)) repaint();
    else say(note.empty() ? L"No player control available yet." : note);
}

void playIndex(int index) {
    auto store = library::snapshot();
    if (index < 0 || index >= int(store.lists.size())) return;
    say(L"Opening " + store.lists[index].title);
    runtime::playPlaylistAsync(store.lists[index], mute_);
}

void syncNow() {
    if (syncing_) return;
    std::wstring error;
    if (!runtime::ensurePane(mute_, error, false)) {
        say(error.empty() ? L"Start the pane first." : error);
        return;
    }
    syncing_ = true;
    say(L"Reading both libraries…");
    if (syncThread_.joinable()) syncThread_.join();
    syncThread_ = std::thread([]() {
        std::wstring detail;
        bool ok = false;
        {
            std::lock_guard<std::mutex> gate(cdpGate());
            if (runtime::session().isOpen()) ok = library::syncFromPane(runtime::session(), detail);
            else detail = L"DevTools is not connected.";
        }
        if (ok) library::save();
        syncing_ = false;
        PostMessageW(window_, WM_APP + 2, 0, 0);
    });
}

void perform(int action) {
    if (action >= PlaylistFirst && action < PlaylistFirst + 500) {
        playIndex(action - PlaylistFirst);
        return;
    }
    switch (action) {
    case PlayPause:
    case MenuPlayPause: doTransport(Transport::Toggle); break;
    case NextTrack:
    case MenuNext: doTransport(Transport::Next); break;
    case PrevTrack:
    case MenuPrev: doTransport(Transport::Previous); break;
    case ShuffleButton:
    case LoopButton: {
        // Both click the page's own control and read the result back, so the
        // button here always shows what the player is actually doing.
        const bool shuffle = action == ShuffleButton;
        std::thread([shuffle]() {
            std::wstring note;
            const bool ok = shuffle ? runtime::toggleShuffle(note) : runtime::cycleLoop(note);
            flags_ = runtime::playerFlags();
            if (!ok) say(note);
            PostMessageW(window_, WM_APP + 2, 0, 0);
        }).detach();
        break;
    }
    case SyncNow: syncNow(); break;
    case PaneToggle: togglePane(); break;
    case ShowPane:
    case MenuShowPane:
        if (runtime::pane().alive()) runtime::pane().show(true);
        else startPaneNow(true);
        break;
    case HidePane:
    case MenuHidePane:
        runtime::pane().hide();
        say(L"Pane hidden — playback continues.");
        break;
    case ClosePane:
    case MenuClosePane: closePaneNow(); break;
    case StartPane: startPaneNow(true); break;
    case OpenBrave: ShellExecuteW(nullptr, L"open", braveDownloadUrl().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case SignInYouTube:
        // YouTube and YouTube Music keep separate libraries, so the pane can be
        // signed in to one and not the other. This opens the origin that is
        // missing in the pane itself, which is where the sign-in has to happen.
        say(L"Opening YouTube in the pane…");
        std::thread([]() { runtime::openUrl(L"https://www.youtube.com/", mute_, true); }).detach();
        break;
    case MenuShowPanel: show(true); break;
    case MenuQuit:
    case Quit:
        closePaneNow();
        DestroyWindow(window_);
        break;
    default: break;
    }
    repaint();
}

// ---------------------------------------------------------------- painting

void drawPill(paint::Canvas& c, float x, float y, float w, float h, const std::wstring& label, int action,
              bool enabled) {
    bool hot = enabled && (hover_ == action || menuHover_ == action);
    c.box(x, y, w, h, h * 0.5f, hot ? 0xff2f2f33 : 0xff232326);
    c.text(label, x, y, w, h, 10.5f, enabled ? paint::white : 0xff6c6c70, true, true);
    if (enabled) hit(x, y, w, h, action);
}

void drawIconButton(paint::Canvas& c, float x, float y, float size, wchar_t glyph, int action,
                    paint::Ink color = paint::white) {
    if (hover_ == action) c.box(x, y, size, size, size * 0.5f, 0xff2a2a2d);
    c.glyph(glyph, x, y, size, size, size * 0.46f, color);
    hit(x, y, size, size, action);
}

void drawTransport(paint::Canvas& c, float x, float y, wchar_t glyph, int action, bool primary) {
    if (primary) {
        c.box(x, y, 34, 34, 17, hover_ == action ? paint::white : 0xffe9e6e0);
        c.glyph(glyph, x, y, 34, 34, 15.f, paint::black);
    } else {
        if (hover_ == action) c.box(x, y, 34, 34, 17, 0xff2a2a2d);
        c.glyph(glyph, x, y, 34, 34, 14.f, paint::white);
    }
    hit(x, y, 34, 34, action);
}

// Shuffle and repeat: a state button, not a trigger. Dim when off, accent when
// on, and repeat-one adds the 1 so the three states are told apart at a glance.
void drawStateButton(paint::Canvas& c, float x, float y, wchar_t glyph, int action, bool on, bool one) {
    if (hover_ == action) c.box(x, y, 34, 34, 17, 0xff2a2a2d);
    const paint::Ink ink = on ? paint::accent : 0xff8b8b90;
    c.glyph(glyph, x, y, 34, 34, 13.f, ink);
    if (one) c.text(L"1", x + 17, y + 13, 14, 14, 8.5f, ink, true);
    hit(x, y, 34, 34, action);
}

void paintNowPlaying(paint::Canvas& c) {
    const float y = 56.f;
    c.box(16, y, 392, 164, 18, paint::tile);
    c.box(32, y + 16, 72, 72, 14, 0xff141416);
    c.glyph(0xE8D6, 32, y + 16, 72, 72, 26.f, track_.has ? paint::accent : 0xff3b3b3f);

    auto& pane = runtime::pane();
    if (track_.has) {
        c.text(track_.title, 118, y + 16, 278, 22, 14.f, paint::white, true);
        c.text(track_.artist.empty() ? L"Unknown artist" : track_.artist, 118, y + 40, 278, 20, 12.f,
               paint::muted);
        std::wstring times = clockText(track_.position) + L" / " + clockText(track_.duration);
        c.text(times, 118, y + 64, 278, 18, 10.f, paint::muted);
    } else {
        c.text(pane.alive() ? L"Nothing playing" : L"Player stopped", 118, y + 16, 278, 22, 14.f,
               paint::white, true);
        c.text(pane.alive() ? L"Pick a playlist below, or press play in the pane."
                            : L"Start the pane, sign in to Brave, then pick a playlist.",
               118, y + 40, 278, 34, 11.f, paint::muted);
    }

    const float ratio = track_.duration > 0 ? float(std::clamp(track_.position / track_.duration, 0.0, 1.0)) : 0.f;
    c.box(32, y + 94, 360, 4, 2, 0xff2c2c2e);
    if (ratio > 0) c.box(32, y + 94, 360 * ratio, 4, 2, paint::accent);

    // Five 34 px buttons on the same baseline: play stays exactly where it was,
    // the two new ones sit outward so nothing else moves.
    drawStateButton(c, 115, y + 104, 0xE8B1, ShuffleButton, flags_.valid && flags_.shuffle, false);
    drawTransport(c, 155, y + 104, 0xE892, PrevTrack, false);
    drawTransport(c, 195, y + 104, track_.playing ? 0xE769 : 0xE768, PlayPause, true);
    drawTransport(c, 235, y + 104, 0xE893, NextTrack, false);
    drawStateButton(c, 275, y + 104, 0xE8EE, LoopButton, flags_.valid && flags_.loop != 0,
                    flags_.valid && flags_.loop == 2);
}

void paintPaneCard(paint::Canvas& c) {
    auto& pane = runtime::pane();
    const bool up = pane.alive();
    const bool shown = up && pane.visible();
    c.box(16, 232, 392, 64, 16, paint::tile);
    paint::Ink dot = !up ? 0xff6a6a6e : (track_.playing ? 0xff3ecf72 : 0xffe0a33a);
    c.box(36, 252, 8, 8, 4, dot);

    std::wstring headline = !up ? (starting_ ? L"Starting Brave…" : L"Player stopped")
                                : (shown ? L"Pane visible" : L"Pane hidden · playing continues");
    c.text(headline, 54, 240, 208, 20, 11.5f, paint::white, true);
    std::wstring detail;
    if (up) {
        detail = megabytes(paneBytes_) + L" · " + std::to_wstring(paneProcesses_) + L" processes";
        if (!runtime::install().version.empty()) detail += L" · Brave " + runtime::install().version;
    } else if (runtime::install().found()) {
        detail = L"Brave " + runtime::install().version + L" ready";
    } else {
        detail = L"Brave is not installed";
    }
    c.text(detail, 54, 260, 208, 18, 9.5f, paint::muted);

    if (up) drawPill(c, 272, 246, 62, 28, shown ? L"Hide" : L"Show", shown ? HidePane : ShowPane, true);
    else drawPill(c, 272, 246, 62, 28, L"Start", StartPane, runtime::install().found());
    drawPill(c, 340, 246, 64, 28, L"Close", ClosePane, up);
}

// The YouTube side of the library, when it needs attention. A merged list looks
// complete either way, so the page's own signed-in marker decides what the
// panel says: an empty YouTube read is reported as "not signed in here", not as
// "this account has no YouTube playlists".
int youtubeAttention(const library::Store& store) {
    const OriginRead* read = store.read(L"video");
    if (!store.everSynced || !read) return 0;
    if (read->marker == L"out") return 1;   // signed out on www.youtube.com
    if (!read->ok) return 2;                // the page never rendered
    return 0;
}

int visibleRows(const library::Store& store) { return VisibleRows - (youtubeAttention(store) ? 1 : 0); }

void paintList(paint::Canvas& c) {
    auto store = library::snapshot();
    c.text(L"Playlists", 20, 302, 160, 22, 12.5f, paint::white, true);
    std::wstring count;
    if (!store.lists.empty())
        count = std::to_wstring(store.lists.size()) + (store.syncedAt.empty() ? L"" : L" · " + store.syncedAt);
    if (!count.empty()) {
        float width = std::min(200.f, text::measure(count, 10.f) + 4.f);
        c.text(count, 404 - width, 305, width, 18, 10.f, paint::muted);
    }

    const int total = int(store.lists.size());
    if (total == 0) {
        c.box(16, ListTop, 392, ListBottom - ListTop, 14, 0xff131315);
        std::wstring line = store.busy ? L"Reading both libraries…"
                            : store.signedOut ? L"Brave is signed out"
                                              : L"No playlists yet";
        c.text(line, 32, ListTop + 54, 360, 22, 12.f, paint::white, true, true);
        std::wstring hint = store.signedOut ? L"Sign in to Brave in the pane, then press Sync."
                                            : L"Press Sync to read YouTube and YouTube Music.";
        c.text(hint, 32, ListTop + 80, 360, 34, 10.f, paint::muted, false, true);
        drawPill(c, 142, ListTop + 126, 140, 30, store.busy ? L"Syncing…" : L"Sync libraries", SyncNow,
                 !store.busy);
        return;
    }

    float top = ListTop;
    int shown = VisibleRows;
    const int attention = youtubeAttention(store);
    if (attention) {
        const int action = attention == 1 ? SignInYouTube : SyncNow;
        const std::wstring label = attention == 1 ? L"YouTube is not signed in here"
                                                  : L"YouTube library could not be read";
        const std::wstring tag = attention == 1 ? L"Sign in" : L"Retry";
        if (hover_ == action) c.box(16, top, 392, 32, 12, 0xff232326);
        c.text(label, 30, top + 5, 250, 22, 11.f, 0xffe0a33a, true);
        float width = std::min(60.f, text::measure(tag, 10.f) + 6.f);
        c.text(tag, 400 - width, top + 6, width, 18, 10.f, paint::accent, true);
        hit(16, top, 392, 32, action);
        top += RowHeight - 2;
        shown -= 1;
    }

    scroll_ = std::clamp(scroll_, 0, (std::max)(0, total - shown));
    for (int row = 0; row < shown; ++row) {
        const int index = scroll_ + row;
        if (index >= total) break;
        const float y = top + row * RowHeight;
        const auto& playlist = store.lists[index];
        if (hover_ == PlaylistFirst + index) c.box(16, y, 392, 32, 12, 0xff232326);
        c.text(playlist.title, 30, y + 5, 292, 22, 11.5f, paint::white);
        std::wstring tag = playlist.both ? L"Both" : playlist.origin == L"video" ? L"YouTube" : L"YouTube Music";
        float width = std::min(140.f, text::measure(tag, 9.f) + 4.f);
        c.text(tag, 400 - width, y + 8, width, 16, 9.f, 0xff8b8b90);
        hit(16, y, 392, 32, PlaylistFirst + index);
    }
}

void paintFooter(paint::Canvas& c) {
    const auto& filters = runtime::filters();
    std::wstring line = filters.ok ? L"Filters " + filters.version + L" · " + filters.newestDate +
                                         (filters.lists ? L" · auto" : L"")
                                   : L"Filter lists not installed yet";
    c.text(line, 20, 548, 250, 16, 9.f, paint::muted);
    if (!runtime::install().found()) {
        std::wstring link = L"Get Brave";
        float width = text::measure(link, 9.5f) + 6.f;
        c.text(link, 404 - width, 548, width, 16, 9.5f, paint::accent);
        hit(404 - width, 544, width, 20, OpenBrave);
    }
    std::wstring footer = !notice_.empty() && GetTickCount64() < noticeUntil_ ? notice_ : library::snapshot().status;
    if (footer.empty()) footer = L"Sign in to Brave once; the pane keeps that session.";
    c.text(footer, 20, 566, 388, 16, 9.5f, notice_.empty() ? paint::muted : paint::accent);
}

void paintAll(HDC dc, int width, int height) {
    hits_.clear();
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(scale_, scale_);
    paint::Canvas c{g};
    (void)width;
    (void)height;
    g.Clear(Color(0xff0b0b0b));

    // Header
    c.text(L"Music", 20, 12, 220, 26, 15.f, paint::white, true);
    drawIconButton(c, 306, 11, 30, 0xE72C, SyncNow, syncing_ ? paint::accent : paint::white);
    bool up = runtime::pane().alive();
    drawIconButton(c, 340, 11, 30, up && runtime::pane().visible() ? 0xED1A : 0xE7B3, PaneToggle);
    drawIconButton(c, 374, 11, 30, 0xE7E8, Quit, 0xffb1b1b5);

    paintNowPlaying(c);
    paintPaneCard(c);
    paintList(c);
    paintFooter(c);
}

// ---------------------------------------------------------------- menu

void buildMenu() {
    menuItems_.clear();
    menuDetails_.clear();
    auto store = library::snapshot();
    const bool up = runtime::pane().alive();
    const bool shown = up && runtime::pane().visible();
    auto add = [&](const std::wstring& label, int action) {
        menuItems_.push_back({label, action});
        menuDetails_.push_back({});
    };
    auto separator = [&]() { menuItems_.push_back({L"-", None}); menuDetails_.push_back({}); };

    add(panelVisible_ ? L"Hide player" : L"Show player", MenuShowPanel);
    add(track_.playing ? L"Pause" : L"Play", MenuPlayPause);
    add(L"Next track", MenuNext);
    add(L"Previous track", MenuPrev);
    separator();
    if (up) {
        add(shown ? L"Hide video pane" : L"Show video pane", shown ? MenuHidePane : MenuShowPane);
        add(L"Close pane (stops playback)", MenuClosePane);
    } else {
        add(L"Start pane", StartPane);
    }
    separator();
    const auto& filters = runtime::filters();
    add(filters.ok ? L"Filter lists " + filters.version : L"Filter lists: none yet", None);
    add(L"Quit Edge Island Music", MenuQuit);
    (void)store;
}

int menuHeight() {
    int height = 12;
    for (const auto& item : menuItems_) height += item.second == None && item.first == L"-" ? 9 : 34;
    return height + 8;
}

void paintMenu(HDC dc, int width, int height) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(scale_, scale_);
    paint::Canvas c{g};
    (void)width;
    (void)height;
    g.Clear(Color(0xff141416));

    float y = 12;
    for (size_t i = 0; i < menuItems_.size(); ++i) {
        const auto& item = menuItems_[i];
        if (item.second == None && item.first == L"-") {
            c.stroke(12, y + 4, 252, y + 4, paint::line);
            y += 9;
            continue;
        }
        bool enabled = item.second != None;
        if (enabled && menuHover_ == int(i)) c.box(8, y, 248, 32, 10, 0xff26262a);
        c.text(item.first, 18, y, 232, 32, 11.5f, enabled ? paint::white : 0xff77777c);
        y += 34;
    }
}

int menuActionAt(float x, float y) {
    float top = 12;
    for (size_t i = 0; i < menuItems_.size(); ++i) {
        const auto& item = menuItems_[i];
        if (item.second == None && item.first == L"-") {
            top += 9;
            continue;
        }
        if (y >= top && y < top + 32 && x >= 8 && x <= 256 && item.second != None) return item.second;
        top += 34;
    }
    return None;
}

int menuIndexAt(float x, float y) {
    float top = 12;
    for (size_t i = 0; i < menuItems_.size(); ++i) {
        const auto& item = menuItems_[i];
        if (item.second == None && item.first == L"-") {
            top += 9;
            continue;
        }
        if (y >= top && y < top + 32 && x >= 8 && x <= 256 && item.second != None) return int(i);
        top += 34;
    }
    return -1;
}

void hideMenu() {
    if (!menu_) return;
    ShowWindow(menu_, SW_HIDE);
    menuHover_ = -1;
}

void showMenu() {
    buildMenu();
    const int height = int(menuHeight() * scale_);
    const int width = int(268 * scale_);
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(MONITORINFO)};
    GetMonitorInfoW(monitor, &info);
    int x = cursor.x - width / 2;
    int y = cursor.y - height - 8;
    if (y < info.rcWork.top) y = cursor.y + 8;
    x = std::clamp(x, int(info.rcWork.left), int(info.rcWork.right) - width);
    y = std::clamp(y, int(info.rcWork.top), int(info.rcWork.bottom) - height);
    SetWindowPos(menu_, HWND_TOPMOST, x, y, width, height, SWP_SHOWWINDOW);
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, int(16 * scale_), int(16 * scale_));
    SetWindowRgn(menu_, region, TRUE);
    InvalidateRect(menu_, nullptr, FALSE);
    SetForegroundWindow(menu_);
}

// ---------------------------------------------------------------- windows

LRESULT CALLBACK menuProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        RECT rc{};
        GetClientRect(window, &rc);
        HDC memory = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ previous = SelectObject(memory, bitmap);
        paintMenu(memory, rc.right, rc.bottom);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, previous);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        float x = float(GET_X_LPARAM(lparam)) / scale_;
        float y = float(GET_Y_LPARAM(lparam)) / scale_;
        int index = menuIndexAt(x, y);
        if (index != menuHover_) {
            menuHover_ = index;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        float x = float(GET_X_LPARAM(lparam)) / scale_;
        float y = float(GET_Y_LPARAM(lparam)) / scale_;
        int action = menuActionAt(x, y);
        hideMenu();
        if (action) perform(action);
        return 0;
    }
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) hideMenu();
        if (wparam == VK_RETURN && menuHover_ >= 0) {
            int action = menuItems_[menuHover_].second;
            hideMenu();
            if (action) perform(action);
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE) hideMenu();
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

void refresh() {
    auto& pane = runtime::pane();
    if (++tick_ % 4 == 0) {
        paneBytes_ = pane.privateBytes();
        paneProcesses_ = pane.processCount();
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                    sizeof(counters)))
            ownBytes_ = counters.PrivateUsage;
    }
    // A browser can reset its window styles; a taskbar button reappearing later
    // is exactly what this pane must never do.
    if (tick_ % 8 == 0) pane.maintain();
    if (tick_ % 2 == 0) runtime::maintainSession();
    if (tick_ % 2 == 0) track_ = runtime::paneTrack();
    // Pick up shuffle/repeat changed inside the pane as well as from here.
    if (tick_ % 4 == 2) flags_ = runtime::playerFlags();
    Track current = track_;
    auto store = library::snapshot();

    wchar_t buffer[256]{};
    swprintf_s(buffer, L"%ls|%ls|%d|%d|%d|%d|%d|%d|%llu|%d|%d|%d|%d|%ls|%ls|%ls",
               current.title.c_str(), current.artist.c_str(), current.playing ? 1 : 0, int(current.position),
               int(current.duration), pane.alive() ? 1 : 0, pane.visible() ? 1 : 0, hover_, paneBytes_,
               paneProcesses_, int(store.lists.size()), scroll_, int(store.busy), store.status.c_str(),
               runtime::filters().version.c_str(), store.syncedAt.c_str());
    std::wstring next = buffer;
    if (const OriginRead* video = store.read(L"video")) next += L"|y" + video->marker;
    else next += L"|y-";
    if (flags_.valid)
        next += L"|f" + std::to_wstring(flags_.shuffle ? 1 : 0) + std::to_wstring(flags_.loop);
    else next += L"|f-";
    if (notice_.empty() || GetTickCount64() >= noticeUntil_) next += L"|n";
    else next += L"|" + notice_;
    if (next != signature_) {
        signature_ = next;
        InvalidateRect(window_, nullptr, FALSE);
    }
    track_ = current;
}

LRESULT CALLBACK panelProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        RECT rc{};
        GetClientRect(window, &rc);
        HDC memory = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ previous = SelectObject(memory, bitmap);
        paintAll(memory, rc.right, rc.bottom);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, previous);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        scale_ = float(HIWORD(wparam)) / 96.f;
        updateChrome();
        InvalidateRect(window_, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (wparam == RefreshTimer) refresh();
        return 0;
    case WM_APP + 2:
        refresh();
        return 0;
    case ShowPanelMessage:
        show(true);
        return 0;
    case QuitMessage:
        // Used by the installer and by scripts: a quit that closes the pane
        // gracefully instead of killing the process tree.
        perform(MenuQuit);
        return 0;
    case WM_MOUSEMOVE: {
        float x = float(GET_X_LPARAM(lparam)) / scale_;
        float y = float(GET_Y_LPARAM(lparam)) / scale_;
        int action = actionAt(x, y);
        if (action != hover_) {
            hover_ = action;
            InvalidateRect(window_, nullptr, FALSE);
        }
        if (!hover_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (hover_) {
            hover_ = None;
            InvalidateRect(window_, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        float x = float(GET_X_LPARAM(lparam)) / scale_;
        float y = float(GET_Y_LPARAM(lparam)) / scale_;
        pressed_ = actionAt(x, y);
        if (pressed_ == None) {
            dragArmed_ = y < 50.f;
            dragStart_ = POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        float x = float(GET_X_LPARAM(lparam)) / scale_;
        float y = float(GET_Y_LPARAM(lparam)) / scale_;
        int action = actionAt(x, y);
        if (action != None && action == pressed_) perform(action);
        pressed_ = None;
        dragArmed_ = false;
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wparam);
        auto store = library::snapshot();
        int maxScroll = (std::max)(0, int(store.lists.size()) - visibleRows(store));
        scroll_ = std::clamp(scroll_ - (delta > 0 ? 1 : -1), 0, maxScroll);
        InvalidateRect(window_, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wparam == VK_SPACE) doTransport(Transport::Toggle);
        if (wparam == VK_RIGHT) doTransport(Transport::Next);
        if (wparam == VK_LEFT) doTransport(Transport::Previous);
        if (wparam == VK_ESCAPE) show(false);
        return 0;
    case WM_CLOSE:
        // Closing the panel keeps music playing: only the tray menu quits.
        show(false);
        return 0;
    case WM_DESTROY:
        KillTimer(window, RefreshTimer);
        PostQuitMessage(0);
        return 0;
    case TrayMessage:
        switch (LOWORD(lparam)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            toggle();
            break;
        case WM_RBUTTONUP:
            showMenu();
            break;
        default:
            break;
        }
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

HICON buildIcon(int size) {
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof(header);
    header.bV5Width = size;
    header.bV5Height = -size;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;
    HDC screen = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&header), DIB_RGB_COLORS, &bits,
                                     nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color || !bits) return nullptr;
    {
        Gdiplus::Bitmap bitmap(size, size, size * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        Gdiplus::Graphics g(&bitmap);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.Clear(Color(0, 0, 0, 0));
        paint::Canvas c{g};
        c.box(size * 0.05f, size * 0.05f, size * 0.90f, size * 0.90f, size * 0.28f, paint::white);
        c.glyph(0xE8D6, size * 0.14f, size * 0.14f, size * 0.72f, size * 0.72f, size * 0.5f, paint::black);
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = color;
    info.hbmMask = mask;
    HICON result = CreateIconIndirect(&info);
    DeleteObject(color);
    DeleteObject(mask);
    return result;
}

} // namespace

bool create(HINSTANCE instance, bool mute) {
    instance_ = instance;
    mute_ = mute;
    scale_ = float(GetDpiForSystem()) / 96.f;

    WNDCLASSEXW panel{sizeof(WNDCLASSEXW)};
    panel.style = CS_DROPSHADOW;
    panel.lpfnWndProc = panelProc;
    panel.hInstance = instance;
    panel.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    panel.hbrBackground = nullptr;
    panel.lpszClassName = PanelClass;
    if (!RegisterClassExW(&panel)) return false;

    WNDCLASSEXW menu{sizeof(WNDCLASSEXW)};
    menu.style = CS_DROPSHADOW;
    menu.lpfnWndProc = menuProc;
    menu.hInstance = instance;
    menu.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    menu.lpszClassName = MenuClass;
    RegisterClassExW(&menu);

    int width = int(std::lround(PanelWidth * scale_));
    int height = int(std::lround(PanelHeight * scale_));
    MONITORINFO info{sizeof(MONITORINFO)};
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &info);
    int x = info.rcWork.right - width - int(18 * scale_);
    int y = info.rcWork.bottom - height - int(18 * scale_);
    x = (std::max)(x, int(info.rcWork.left));
    y = (std::max)(y, int(info.rcWork.top));

    window_ = CreateWindowExW(0, PanelClass, L"Edge Island Music", WS_POPUP, x, y, width, height, nullptr,
                              nullptr, instance, nullptr);
    if (!window_) return false;
    menu_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, MenuClass, L"", WS_POPUP, 0, 0, 300, 200,
                            window_, nullptr, instance, nullptr);
    updateChrome();

    icon_ = buildIcon(int(32 * scale_));
    if (!icon_) icon_ = LoadIconW(nullptr, IDI_APPLICATION);
    tray_.hWnd = window_;
    tray_.uID = 1;
    tray_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    tray_.uCallbackMessage = TrayMessage;
    tray_.hIcon = icon_;
    wcscpy_s(tray_.szTip, L"Edge Island Music");
    Shell_NotifyIconW(NIM_ADD, &tray_);

    SetTimer(window_, RefreshTimer, 500, nullptr);
    refresh();
    return true;
}

void show(bool visible) {
    if (!window_) return;
    if (visible) {
        ShowWindow(window_, SW_SHOW);
        SetForegroundWindow(window_);
        panelVisible_ = true;
    } else {
        ShowWindow(window_, SW_HIDE);
        panelVisible_ = false;
    }
    runtime::settings().panelShown = panelVisible_;
    saveSettings(runtime::settings());
    repaint();
}

void toggle() { show(!panelVisible_); }

bool visible() { return panelVisible_; }

void repaint() {
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}

void destroy() {
    if (icon_) {
        Shell_NotifyIconW(NIM_DELETE, &tray_);
        DestroyIcon(icon_);
        icon_ = nullptr;
    }
    if (startThread_.joinable()) startThread_.join();
    if (syncThread_.joinable()) syncThread_.join();
    if (menu_) DestroyWindow(menu_);
    if (window_) DestroyWindow(window_);
}

} // namespace panel
} // namespace music
