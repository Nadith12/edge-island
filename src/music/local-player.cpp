#include "local-player.h"
#include "../profile.h"
#include "../display-metrics.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <numeric>
#include <random>
#include <thread>
#include <utility>

namespace music::local {
namespace {
HWND receiver{};
std::wstring preferences;
std::mutex stateGate;
State published;
std::atomic<bool> visible{};
std::atomic<bool> stopping{true};

void notify() {
    if (receiver) PostMessageW(receiver, ChangedMessage, 0, 0);
}

void saveNumber(const wchar_t* name, int value) {
    if (preferences.empty()) return;
    WritePrivateProfileStringW(L"Local", name, std::to_wstring(value).c_str(), preferences.c_str());
}

int number(const wchar_t* name, int fallback) {
    if (preferences.empty()) return fallback;
    return int(GetPrivateProfileIntW(L"Local", name, fallback, preferences.c_str()));
}

// libVLC owns descendant windows of the video surface. Keep their parent
// pumping messages even while the decoder worker is stopping an input.
constexpr UINT RefreshVideo = WM_APP + 1, ToggleVideo = WM_APP + 2, EndVideo = WM_APP + 3;
enum class Button { None, Previous, Play, Next, Return, Hide, Resize, Drag };

struct VideoPane {
    HWND frame{}, screen{}, bar{}, island{};
    std::thread thread;
    RECT bounds{};
    POINT origin{};
    Button pressed{}, hot{};
    bool wanted{}, renderable{};
    ULONGLONG controlsUntil{};
    double aspect{16.0 / 9};

    int px(int value) const {
        return MulDiv(value, int(GetDpiForWindow(frame)), 96);
    }
    void saveBounds() {
        if (IsRectEmpty(&bounds)) return;
        saveNumber(L"X", bounds.left);
        saveNumber(L"Y", bounds.top);
        saveNumber(L"Width", MulDiv(bounds.right - bounds.left, 96, int(GetDpiForWindow(frame))));
    }
    void layout(int x, int y, int width) {
        RECT request{x, y, x + width, y + LONG(std::lround(width / aspect))};
        MONITORINFO monitor{sizeof(monitor)};
        auto target=MonitorFromRect(&request,MONITOR_DEFAULTTONEAREST);
        if(pressed==Button::Drag)target=MonitorFromPoint({x+origin.x,y+origin.y},MONITOR_DEFAULTTONEAREST);
        if(!GetMonitorInfoW(target,&monitor))return;
        const int dpi=int(displayMetrics::dpi(target)),old=int(GetDpiForWindow(frame));
        if(pressed==Button::Drag && old && old!=dpi){
            const POINT grab=origin;
            origin={MulDiv(grab.x,dpi,old),MulDiv(grab.y,dpi,old)};
            x+=grab.x-origin.x;y+=grab.y-origin.y;
            width=MulDiv(width,dpi,old);
        }
        const RECT& work = monitor.rcWork;
        int limit = std::min({int(work.right - work.left), int((work.bottom - work.top) * aspect), MulDiv(960,dpi,96)});
        limit = std::max(1, limit);
        width = std::clamp(width, std::min(limit, MulDiv(190,dpi,96)), limit);
        int height = std::max(1, int(std::lround(width / aspect)));
        x = std::clamp(x, int(work.left), int(work.right) - width);
        y = std::clamp(y, int(work.top), int(work.bottom) - height);
        bounds = {x, y, x + width, y + height};
        SetWindowPos(frame, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
        SetWindowPos(screen, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        const int barHeight = std::min(height, px(34));
        SetWindowPos(bar, HWND_TOPMOST, x, y + height - barHeight, width, barHeight, SWP_NOACTIVATE);
    }
    void revealControls() {
        controlsUntil = GetTickCount64() + 1700;
        if (!IsWindowVisible(bar)) ShowWindow(bar, SW_SHOWNOACTIVATE);
        SetTimer(frame, 1, 200, nullptr);
    }
    void show(bool showFrame) {
        if (showFrame == visible.load()) return;
        if (showFrame) {
            if (IsRectEmpty(&bounds)) {
                MONITORINFO monitor{sizeof(monitor)};
                GetMonitorInfoW(MonitorFromWindow(island, MONITOR_DEFAULTTONEAREST), &monitor);
                auto work = monitor.rcWork;
                const int dpi=int(displayMetrics::dpi(MonitorFromWindow(island,MONITOR_DEFAULTTONEAREST)));
                const int logical=std::clamp(number(L"Width",480),190,960);
                POINT saved{number(L"X",work.right-MulDiv(logical+24,dpi,96)),number(L"Y",work.top+MulDiv(48,dpi,96))};
                layout(saved.x,saved.y,MulDiv(logical,displayMetrics::dpi(MonitorFromPoint(saved,MONITOR_DEFAULTTONEAREST)),96));
            } else layout(bounds.left, bounds.top, bounds.right - bounds.left);
            ShowWindow(frame, SW_SHOWNOACTIVATE);
            revealControls();
        } else {
            saveBounds();
            KillTimer(frame, 1);
            ShowWindow(bar, SW_HIDE);
            ShowWindow(frame, SW_HIDE);
        }
        visible = showFrame;
        notify();
    }
    Button hit(POINT point) const {
        const int width = bounds.right - bounds.left;
        if (point.x >= width - px(23)) return Button::Resize;
        const int step = std::min(px(36), (width - px(46)) / 5);
        const int delta = point.x - (width - 5 * step) / 2;
        if (step <= 0 || delta < 0 || delta >= 5 * step) return Button::Drag;
        return Button(int(Button::Previous) + delta / step);
    }
    void paint() const {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(bar, &paint);
        RECT area{};
        GetClientRect(bar, &area);
        SetDCBrushColor(dc, RGB(20, 20, 22));
        FillRect(dc, &area, HBRUSH(GetStockObject(DC_BRUSH)));
        HFONT font = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
        auto old = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        const wchar_t icons[] = {0xe892, wchar_t(state().track.playing ? 0xe769 : 0xe768), 0xe893, 0xe8a7, 0xe8bb};
        const int step = std::min(px(36), (int(area.right) - px(46)) / 5);
        for (int i = 0; i < 5; ++i) {
            const int x = (area.right - 5 * step) / 2 + step * i;
            RECT rect{x, 0, x + step, area.bottom};
            const bool hover = int(hot) == int(Button::Previous) + i;
            if (hover) {
                SetDCBrushColor(dc, RGB(54, 54, 57));
                FillRect(dc, &rect, HBRUSH(GetStockObject(DC_BRUSH)));
            }
            SetTextColor(dc, hover ? RGB(255, 255, 255) : RGB(235, 233, 229));
            DrawTextW(dc, &icons[i], 1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(dc, old);
        DeleteObject(font);
        auto pen = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCPenColor(dc, hot == Button::Resize ? RGB(255,255,255) : RGB(175,175,178));
        for (int offset : {12, 17}) {
            MoveToEx(dc, area.right - px(offset), area.bottom - px(5), nullptr);
            LineTo(dc, area.right - px(5), area.bottom - px(offset));
        }
        SelectObject(dc, pen);
        EndPaint(bar, &paint);
    }

    LRESULT handle(HWND window, UINT message, WPARAM w, LPARAM l) {
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        switch (message) {
        case RefreshVideo:
            renderable = w != 0;
            if (l > 0) {
                aspect = std::clamp(double(l) / 10000.0, 0.1, 10.0);
                if (visible) layout(bounds.left, bounds.top, bounds.right - bounds.left);
            }
            show(wanted && renderable);
            if (visible) InvalidateRect(bar, nullptr, FALSE);
            return 0;
        case ToggleVideo:
            island = reinterpret_cast<HWND>(w);
            wanted = l != 0 || !wanted;
            show(wanted && renderable);
            return 0;
        case EndVideo:
            show(false);
            DestroyWindow(frame);
            PostQuitMessage(0);
            return 0;
        case WM_CLOSE:
            wanted = false;
            show(false);
            return 0;
        case WM_PAINT:
            if (window == bar) { paint(); return 0; }
            break;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, window == frame || hot == Button::Drag ? IDC_SIZEALL :
                                 hot == Button::Resize ? IDC_SIZENWSE : IDC_HAND));
            return TRUE;
        case WM_LBUTTONDOWN:
            pressed = window == bar ? hit(point) : Button::Drag;
            GetCursorPos(&origin);
            if (pressed == Button::Resize) {
                origin.x -= bounds.right;
                origin.y -= bounds.bottom;
            } else {
                origin.x -= bounds.left;
                origin.y -= bounds.top;
            }
            SetCapture(window);
            return 0;
        case WM_MOUSEMOVE: {
            if (!visible) return 0;
            revealControls();
            POINT cursor{};
            GetCursorPos(&cursor);
            if (pressed == Button::Drag) {
                layout(cursor.x - origin.x, cursor.y - origin.y, bounds.right - bounds.left);
            } else if (pressed == Button::Resize) {
                double dx = cursor.x - origin.x - bounds.left, dy = cursor.y - origin.y - bounds.top;
                int width = int(std::lround((dx + dy / aspect) / (1.0 + 1.0 / (aspect * aspect))));
                layout(bounds.left, bounds.top, width);
            }
            Button over = window == bar ? hit(point) : Button::None;
            if (over != hot) { hot = over; InvalidateRect(bar, nullptr, FALSE); }
            return 0;
        }
        case WM_CAPTURECHANGED:
            pressed = Button::None;
            return 0;
        case WM_LBUTTONUP: {
            const Button action = pressed;
            if (GetCapture() == window) ReleaseCapture();
            if (action == Button::Drag || action == Button::Resize) { saveBounds(); return 0; }
            RECT area{};
            GetClientRect(bar, &area);
            if (window != bar || !PtInRect(&area, point) || hit(point) != action) return 0;
            if (action == Button::Previous) local::transport(Transport::Previous);
            if (action == Button::Play) local::transport(Transport::Toggle);
            if (action == Button::Next) local::transport(Transport::Next);
            if (action == Button::Hide || action == Button::Return) {
                wanted = false;
                show(false);
                if (action == Button::Return)
                    PostMessageW(IsWindow(island) ? island : receiver, ReturnMessage, 0, 0);
            }
            return 0;
        }
        case WM_TIMER:
            if (pressed == Button::None && GetTickCount64() >= controlsUntil) {
                ShowWindow(bar, SW_HIDE);
                KillTimer(frame, 1);
            }
            return 0;
        case WM_DPICHANGED:
            if (window == frame && visible && pressed == Button::None) {
                const auto& rect = *reinterpret_cast<RECT*>(l);
                layout(rect.left, rect.top, rect.right - rect.left);
            }
            return 0;
        case WM_DISPLAYCHANGE:
            if (window == frame && visible) layout(bounds.left, bounds.top, bounds.right - bounds.left);
            return 0;
        }
        return DefWindowProcW(window, message, w, l);
    }

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM w, LPARAM l) {
        if (message == WM_NCCREATE) {
            auto create = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto pane = reinterpret_cast<VideoPane*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        return pane ? pane->handle(window, message, w, l) : DefWindowProcW(window, message, w, l);
    }

    bool open() {
        if (thread.joinable()) return screen != nullptr;
        std::promise<bool> ready;
        auto result = ready.get_future();
        thread = std::thread([this, &ready] {
            HINSTANCE instance = GetModuleHandleW(nullptr);
            WNDCLASSW cls{};
            cls.lpfnWndProc = proc;
            cls.hInstance = instance;
            cls.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
            cls.lpszClassName = L"EdgeIsland.LocalVideo";
            RegisterClassW(&cls);
            constexpr DWORD style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
            frame = CreateWindowExW(style, cls.lpszClassName, L"Edge Island video", WS_POPUP | WS_CLIPCHILDREN,
                                    0, 0, 480, 270, nullptr, nullptr, instance, this);
            if (frame) {
                screen = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPCHILDREN,
                                        0, 0, 480, 270, frame, nullptr, instance, nullptr);
                bar = CreateWindowExW(style | WS_EX_LAYERED, cls.lpszClassName, L"Video controls", WS_POPUP,
                                      0, 0, 480, 34, frame, nullptr, instance, this);
            }
            if (!screen || !bar) {
                if (frame) DestroyWindow(frame);
                screen = frame = nullptr;
                ready.set_value(false);
                return;
            }
            SetLayeredWindowAttributes(bar, 0, 226, LWA_ALPHA);
            ready.set_value(true);
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        });
        return result.get();
    }
    void close() {
        if (frame) PostMessageW(frame, EndVideo, 0, 0);
        if (thread.joinable()) thread.join();
    }
};

// Only the Windows x64 libVLC 3 ABI is supported. Resolve the private copy
// lazily so a damaged install cannot prevent the dock or Brave from opening.
struct Vlc {
    struct Instance;
    struct Media;
    struct Player;
    enum class Status { Idle, Opening, Buffering, Playing, Paused, Stopped, Ended, Error };
    HMODULE module{};
    Instance* instance{};
    const char* (*get_version)(){};
    Instance* (*create)(int, const char* const*){};
    void (*release)(Instance*){};
    Media* (*media_new_path)(Instance*, const char*){};
    void (*media_release)(Media*){};
    int (*media_parse_with_options)(Media*, int, int){};
    int (*media_get_parsed_status)(Media*){};
    int64_t (*media_get_duration)(Media*){};
    Player* (*media_player_new_from_media)(Media*){};
    void (*media_player_release)(Player*){};
    int (*media_player_play)(Player*){};
    void (*media_player_stop)(Player*){};
    void (*media_player_set_pause)(Player*, int){};
    void (*media_player_set_hwnd)(Player*, void*){};
    void (*media_player_set_time)(Player*, int64_t){};
    int64_t (*media_player_get_time)(Player*){};
    int64_t (*media_player_get_length)(Player*){};
    Status (*media_player_get_state)(Player*){};
    int (*audio_set_volume)(Player*, int){};
    int (*video_get_size)(Player*, unsigned, unsigned*, unsigned*){};

    bool load() {
        if (instance) return true;
        if (!module) {
            wchar_t exe[32768]{};
            DWORD size = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
            if (!size || size >= ARRAYSIZE(exe)) return false;
            std::wstring path(exe, size);
            path.resize(path.find_last_of(L'\\') + 1);
            path += L"vlc\\libvlc.dll";
            module = LoadLibraryExW(path.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!module) return false;
        }
#define LOAD_VLC(member, symbol) \
        member = reinterpret_cast<decltype(member)>(GetProcAddress(module, "libvlc_" #symbol)); \
        if (!member) return false
        LOAD_VLC(create, new);
        LOAD_VLC(get_version, get_version);
        LOAD_VLC(release, release);
        LOAD_VLC(media_new_path, media_new_path);
        LOAD_VLC(media_release, media_release);
        LOAD_VLC(media_parse_with_options, media_parse_with_options);
        LOAD_VLC(media_get_parsed_status, media_get_parsed_status);
        LOAD_VLC(media_get_duration, media_get_duration);
        LOAD_VLC(media_player_new_from_media, media_player_new_from_media);
        LOAD_VLC(media_player_release, media_player_release);
        LOAD_VLC(media_player_play, media_player_play);
        LOAD_VLC(media_player_stop, media_player_stop);
        LOAD_VLC(media_player_set_pause, media_player_set_pause);
        LOAD_VLC(media_player_set_hwnd, media_player_set_hwnd);
        LOAD_VLC(media_player_set_time, media_player_set_time);
        LOAD_VLC(media_player_get_time, media_player_get_time);
        LOAD_VLC(media_player_get_length, media_player_get_length);
        LOAD_VLC(media_player_get_state, media_player_get_state);
        LOAD_VLC(audio_set_volume, audio_set_volume);
        LOAD_VLC(video_get_size, video_get_size);
#undef LOAD_VLC
        if (strncmp(get_version(), "3.", 2) != 0) return false;
        // Use a private DirectSound buffer. The default MMDevice output writes
        // to the Windows app volume session. Start the buffer at zero until
        // this track's saved volume has been applied, including after a skip.
        wchar_t mute[8]{};
        bool silent = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_MUTE", mute, ARRAYSIZE(mute)) && mute[0] == L'1';
#ifdef EDGE_ISLAND_LOCAL_PLAYER_TEST
        silent = true;
#endif
        const char* options[] = {"--ignore-config", "--no-video-title-show", "--no-osd", "--quiet",
                                 "--no-volume-save", "--directx-volume=0",
                                 silent ? "--aout=dummy" : "--aout=directsound"};
        instance = create(int(std::size(options)), options);
        return instance != nullptr;
    }
    ~Vlc() {
        if (instance) release(instance);
        if (module) FreeLibrary(module);
    }
    Media* open(const std::wstring& path) const {
        DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return nullptr;
        int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (!bytes) return nullptr;
        std::string utf8(bytes, '\0');
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);
        return media_new_path(instance, utf8.c_str());
    }
};

struct Queue {
    std::vector<downloads::Item> items;
    std::wstring id;
    runtime::PlayerFlags flags;
    std::vector<size_t> order;
    std::deque<size_t> history;
    size_t cursor{};
    int resumeMs{};
    const downloads::Item& current() const { return items[order[cursor]]; }

    void arrange(size_t first) {
        order.resize(items.size());
        std::iota(order.begin(), order.end(), size_t(0));
        cursor = first;
        if (flags.shuffle) {
            static std::mt19937 random{unsigned(GetTickCount64())};
            std::swap(order[0], order[first]);
            std::shuffle(order.begin() + 1, order.end(), random);
            cursor = 0;
        }
    }
};

class Playback {
    Vlc api;
    VideoPane pane;
    Vlc::Player* player{};
    Queue current, pending;
    State status;
    bool ended{}, paused{}, started{};
    bool suspended{}, resumePlaying{};
    unsigned failedInRow{};
    ULONGLONG lastRefresh{}, openingAt{};
    int aspect{};

    void saveControl(const wchar_t* key, int value) {
        // Save just this control. A concurrent library read can update the
        // browser's process, port and geometry in the same preferences file.
        if (preferences.empty() ||
            !WritePrivateProfileStringW(L"Music", key, std::to_wstring(value).c_str(), preferences.c_str()))
            status.error = L"Couldn’t save player settings.";
    }

    void publish(bool surface = false) {
        status.flags = current.flags;
        {
            std::lock_guard lock(stateGate);
            published = status;
        }
        if (surface && pane.frame)
            PostMessageW(pane.frame, RefreshVideo, status.active && status.video, aspect);
        lastRefresh = GetTickCount64();
        notify();
    }
    void closeInput() {
        if (!player) return;
        api.media_player_stop(player);
        api.media_player_release(player);
        player = nullptr;
    }
    bool startInput() {
        const auto& item = current.current();
        auto* media = api.open(item.path);
        if (!media) return false;
        player = api.media_player_new_from_media(media);
        api.media_release(media);
        if (!player) return false;
        api.media_player_set_hwnd(player, pane.screen);
        api.audio_set_volume(player, current.flags.volume);
        if (api.media_player_play(player) != 0) {
            closeInput();
            return false;
        }
        status = {};
        status.active = true;
        status.video = item.video;
        status.art = item.art;
        auto& track = status.track;
        track.has = true;
        track.playing = true;
        track.title = item.title;
        track.artist = item.artist;
        track.videoId = item.id;
        track.playlistId = current.id;
        track.app = L"Edge Island";
        track.duration = item.duration;
        track.position = current.resumeMs / 1000.0;
        track.stamp = openingAt = GetTickCount64();
        paused = ended = started = false;
        aspect = 0;
        publish(true);
        return true;
    }
    bool startAvailable(int direction = 1, bool canWrap = true) {
        closeInput();
        while (failedInRow < current.order.size()) {
            if (startInput()) return true;
            ++failedInRow;
            if (!canWrap && current.cursor + 1 == current.order.size()) break;
            step(direction);
        }
        status = {};
        status.error = L"Saved files unavailable. Reconnect the folder or repair this playlist.";
        publish(true);
        return false;
    }
    void step(int direction, bool remember = false) {
        size_t count = current.order.size();
        if (direction < 0 && !current.history.empty()) {
            const auto index = current.history.back();
            current.history.pop_back();
            current.cursor = size_t(std::find(current.order.begin(), current.order.end(), index) - current.order.begin());
        } else {
            if (remember && direction > 0) {
                if (current.history.size() >= 1024) current.history.pop_front();
                current.history.push_back(current.order[current.cursor]);
            }
            current.cursor = (current.cursor + (direction < 0 ? count - 1 : 1)) % count;
        }
        current.resumeMs = 0;
    }
    void advance(bool failed) {
        if (failed) {
            ++failedInRow;
            if (!current.flags.loop && current.cursor + 1 == current.order.size()) {
                closeInput();
                status = {};
                status.error = L"Saved track unavailable. Check the folder or repair this playlist.";
                publish(true);
                return;
            }
            step(1);
        } else {
            failedInRow = 0;
            if (!current.flags.loop && current.cursor + 1 == current.order.size()) {
                status.track.position = status.track.duration;
                status.track.playing = false;
                ended = true;
                publish(true);
                return;
            }
            if (current.flags.loop != 2) step(1, true);
        }
        // A missing last file must never restart a non-repeating playlist.
        startAvailable(1, current.flags.loop != 0);
    }

public:
    ~Playback() {
        if (!preferences.empty() && status.active && !ended && status.track.position >= 2) {
            saveNumber(L"Index", int(current.order[current.cursor]));
            saveNumber(L"Position", int(status.track.position * 1000));
            WritePrivateProfileStringW(L"Local", L"Playlist", current.id.c_str(), preferences.c_str());
            WritePrivateProfileStringW(L"Local", L"Track", status.track.videoId.c_str(), preferences.c_str());
        }
        closeInput();
        pane.close();
    }
    bool stage(const Playlist& list, const std::vector<downloads::Item>& items,
               int volume, bool shuffle, int loop, std::wstring& error) {
        pending = {};
        if (items.empty()) { error = L"No playable files are saved."; return false; }
        if (!api.load() || !pane.open()) {
            error = L"Edge Island’s local player could not load. Repair the installation.";
            return false;
        }
        wchar_t savedList[256]{}, savedId[256]{};
        GetPrivateProfileStringW(L"Local", L"Playlist", L"", savedList, ARRAYSIZE(savedList), preferences.c_str());
        GetPrivateProfileStringW(L"Local", L"Track", L"", savedId, ARRAYSIZE(savedId), preferences.c_str());
        size_t first = size_t(number(L"Index", -1));
        bool resume = list.id == savedList && first < items.size() && items[first].id == savedId;
        if (!resume) first = 0;
        // Parse the first file without an audio output before relinquishing Brave.
        const ULONGLONG deadline = GetTickCount64() + 6000;
        for (size_t attempt = 0; !stopping && attempt < items.size() && GetTickCount64() < deadline; ++attempt) {
            const size_t index = (first + attempt) % items.size();
            auto* media = api.open(items[index].path);
            if (!media) continue;
            int parsed = 0;
            if (api.media_parse_with_options(media, 0, 1800) == 0) {
                ULONGLONG limit = GetTickCount64() + 2000;
                while (!stopping && !(parsed = api.media_get_parsed_status(media)) && GetTickCount64() < limit)
                    Sleep(15);
            }
            const auto length = api.media_get_duration(media);
            api.media_release(media);
            if (parsed != 4 || length <= 0) continue; // libvlc_media_parsed_status_done
            pending.items = items;
            pending.id = list.id;
            pending.flags.valid = pending.flags.sampled = pending.flags.shuffleKnown = true;
            pending.flags.shuffle = shuffle;
            pending.flags.loop = std::clamp(loop, 0, 2);
            pending.flags.volume = volume < 0 ? 70 : std::clamp(volume, 0, 100);
            pending.items[index].duration = length / 1000.0;
            pending.arrange(index);
            if (resume && index == first) {
                int position = number(L"Position", 0);
                if (position > 0 && position + 2000LL < length) pending.resumeMs = position;
            }
            return true;
        }
        error = L"The saved playlist could not be opened. Check the drive or repair the files.";
        return false;
    }
    void discard() { pending = {}; }
    bool commit() {
        if (pending.items.empty()) return false;
        suspended = false;
        current = std::exchange(pending, Queue{});
        failedInRow = 0;
        if (!preferences.empty()) WritePrivateProfileStringW(L"Local", L"Playlist", nullptr, preferences.c_str());
        return startAvailable();
    }
    void stop() {
        closeInput();
        suspended = false;
        pending = {};
        current = {};
        status = {};
        publish(true);
    }
    bool pause() {
        if (!player || ended || paused) return false;
        api.media_player_set_pause(player, 1);
        paused = true;
        status.track.playing = false;
        publish(true);
        return true;
    }
    bool suspend() {
        if (!suspended) {
            suspended = true;
            resumePlaying = pause();
            if (player) api.audio_set_volume(player, 0);
        }
        return resumePlaying;
    }
    void restore() {
        if (!suspended) return;
        suspended = false;
        if (player) api.audio_set_volume(player, current.flags.volume);
        if (resumePlaying && paused) transport(Transport::Toggle);
    }
    void transport(Transport command) {
        if (!player || suspended) return;
        if (command != Transport::Toggle) {
            int direction = command == Transport::Previous ? -1 : 1;
            step(direction, true);
            failedInRow = 0;
            startAvailable(direction);
        } else if (ended) {
            current.cursor = 0;
            startAvailable();
        } else if (paused) {
            api.media_player_set_pause(player, 0);
            paused = false;
            status.track.playing = true;
            status.track.stamp = GetTickCount64();
            publish(true);
        } else pause();
    }
    void seek(double fraction) {
        if (!player || suspended || status.track.duration <= 0) return;
        const double position = status.track.duration * std::clamp(fraction, 0.0, 1.0);
        if (ended && !startAvailable()) return;
        if (started) api.media_player_set_time(player, int64_t(position * 1000));
        else current.resumeMs = int(position * 1000);
        status.track.position = position;
        status.track.stamp = GetTickCount64();
        publish();
    }
    void volume(int percent) {
        if (!player || suspended) return;
        current.flags.volume = std::clamp(percent, 0, 100);
        api.audio_set_volume(player, current.flags.volume);
        saveControl(L"Volume", current.flags.volume);
        publish();
    }
    void shuffle() {
        if (!player || suspended) return;
        current.flags.shuffle = !current.flags.shuffle;
        current.arrange(current.order[current.cursor]);
        saveControl(L"Shuffle", current.flags.shuffle);
        publish();
    }
    void cycleLoop() {
        if (!player || suspended) return;
        current.flags.loop = (current.flags.loop + 1) % 3;
        saveControl(L"Loop", current.flags.loop);
        publish();
    }
    void displayVideo(HWND owner, bool forceShow) {
        if (status.active && status.video && !suspended)
            PostMessageW(pane.frame, ToggleVideo, reinterpret_cast<WPARAM>(owner), forceShow);
    }

    // All decoder calls and queue changes run on this one thread. Sampling
    // the current input avoids any stale libVLC callbacks after a track swap.
    bool ticking() const { return player && !ended; }
    void tick() {
        if (!ticking()) return;
        const auto phase = api.media_player_get_state(player);
        if (suspended && (started || phase != Vlc::Status::Playing)) return;
        if (phase == Vlc::Status::Ended || phase == Vlc::Status::Error) {
            advance(phase == Vlc::Status::Error || !started);
            return;
        }
        ULONGLONG now = GetTickCount64();
        if (!started && phase != Vlc::Status::Playing && phase != Vlc::Status::Paused) {
            if (now - openingAt > 10000) advance(true);
            return;
        }
        if (!started) {
            started = true;
            api.audio_set_volume(player, suspended ? 0 : current.flags.volume);
            if (current.resumeMs) api.media_player_set_time(player, current.resumeMs);
            current.resumeMs = 0;
            if (paused) api.media_player_set_pause(player, 1);
        }
        if (status.video && !aspect) {
            unsigned width{}, height{};
            if (!api.video_get_size(player, 0, &width, &height) && width && height) {
                aspect = int(std::lround(10000.0 * width / height));
                PostMessageW(pane.frame, RefreshVideo, TRUE, aspect);
            }
        }
        if (now - lastRefresh < 750 || paused) return;
        const auto length = api.media_player_get_length(player);
        const auto position = api.media_player_get_time(player);
        if (length > 0) status.track.duration = length / 1000.0;
        if (position >= 0) status.track.position = position / 1000.0;
        status.track.stamp = now;
        publish();
    }
};

// A single worker owns all libVLC objects, including the queue being prepared.
// Only the page's source-switch worker waits for a result. The UI and video
// overlay just enqueue control changes and read an immutable state copy.
using Command = std::function<void(Playback&)>;
std::thread worker;
std::mutex commandGate;
std::condition_variable wake;
std::deque<Command> commands;

void service() {
    Playback playback;
    for (;;) {
        Command job;
        {
            std::unique_lock lock(commandGate);
            auto ready = [] { return stopping || !commands.empty(); };
            if (playback.ticking()) wake.wait_for(lock, std::chrono::milliseconds(75), ready);
            else wake.wait(lock, ready);
            if (!commands.empty()) {
                job = std::move(commands.front());
                commands.pop_front();
            } else if (stopping) break;
        }
        if (job) job(playback);
        if (!stopping) playback.tick();
    }
}

bool enqueue(Command command) {
    {
        std::lock_guard lock(commandGate);
        if (stopping) return false;
        commands.push_back(std::move(command));
    }
    wake.notify_one();
    return true;
}

template<class Function>
bool request(Function action) {
    std::promise<bool> completed;
    auto result = completed.get_future();
    if (!enqueue([&](Playback& playback) { completed.set_value(action(playback)); })) return false;
    return result.get();
}
} // namespace

void initialize(HWND island) {
    if (worker.joinable()) return;
    receiver = island;
    preferences = appDataDir() + L"\\music.ini";
    if (!profile::prepare(preferences)) preferences.clear();
    stopping = false;
    worker = std::thread(service);
}

void shutdown() {
    {
        std::lock_guard lock(commandGate);
        stopping = true;
    }
    wake.notify_one();
    if (worker.joinable()) worker.join();
    receiver = nullptr;
    visible = false;
    std::lock_guard lock(stateGate);
    published = {};
}

State state() {
    std::lock_guard lock(stateGate);
    State result = published;
    result.visible = visible && result.active && result.video;
    return result;
}

bool prepare(const Playlist& list, const std::vector<downloads::Item>& items,
             int volume, bool shuffle, int loop, std::wstring& error) {
    return request([&](Playback& p) { return p.stage(list, items, volume, shuffle, loop, error); });
}
bool play() { return request([](Playback& p) { return p.commit(); }); }
void cancelPrepare() { enqueue([](Playback& p) { p.discard(); }); }
bool pause() { return request([](Playback& p) { return p.suspend(); }); }
void resumeAfterHandoff() { enqueue([](Playback& p) { p.restore(); }); }
void stop() { request([](Playback& p) { p.stop(); return true; }); }
void transport(Transport action) { enqueue([action](Playback& p) { p.transport(action); }); }
void seek(double fraction) { enqueue([fraction](Playback& p) { p.seek(fraction); }); }
void setVolume(int percent) { enqueue([percent](Playback& p) { p.volume(percent); }); }
void toggleShuffle() { enqueue([](Playback& p) { p.shuffle(); }); }
void cycleLoop() { enqueue([](Playback& p) { p.cycleLoop(); }); }
void toggleVideo(HWND owner) { enqueue([owner](Playback& p) { p.displayVideo(owner, false); }); }
void showVideo(HWND owner) { enqueue([owner](Playback& p) { p.displayVideo(owner, true); }); }
} // namespace music::local
