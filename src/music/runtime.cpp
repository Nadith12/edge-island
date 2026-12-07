// Shared runtime: the pane, the DevTools session, settings and transport.
// Winsock must come before windows.h so only the modern header is used.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "music.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace music {
namespace runtime {
namespace {

BraveInstall braveInstall;
Settings currentSettings;
FilterStatus currentFilters;
Pane currentPane;
cdp::Session currentSession;
bool started{};

std::wstring stale(const wchar_t* text) { return text; }

// One pane operation at a time. A second Show or a second click waits for the
// first instead of launching a second browser or a second page load; recursive
// so an operation can call ensurePane while it already holds it.
std::recursive_mutex operationGate;

// Runs in every new document of the pane, before the page's own scripts: a
// playlist page opens paused, so this presses play once the player exists and
// then gets out of the way. Installed once, it removes the post-navigation
// DevTools call, which was the slow part of a switch (a busy page could hold it
// for a minute or more). It stops for good as soon as playback has started, so
// pressing pause is never undone.
const wchar_t* autoplayScript =
    L"(function(){try{var attempts=0,started=false;"
    L"var timer=setInterval(function(){try{attempts++;"
    L"var p=document.querySelector('#movie_player');"
    L"var state=(p&&p.getPlayerState)?p.getPlayerState():99;"
    L"var v=document.querySelector('video');"
    L"if(state===1||(v&&v.currentTime>0.5)){started=true;}"
    L"if(started||attempts>28){clearInterval(timer);return;}"
    L"if(p&&p.playVideo){p.playVideo();return;}"
    L"var b=document.querySelector('ytmusic-play-button-renderer,#play-pause-button');"
    L"if(b&&b.click){b.click();return;}"
    L"var n=document.querySelector('ytd-playlist-video-renderer a#thumbnail,a#video-title-link,a#video-title');"
    L"if(n){n.click();return;}"
    L"if(v&&v.play){var r=v.play();if(r&&r.catch)r.catch(function(){});}"
    L"}catch(e){}},700);}catch(e){}})();";

bool autoplayArmed{};

// When the current DevTools operation started, in ms; 0 when nothing is in
// flight. A switch must never be able to wait on a page indefinitely.
std::atomic<unsigned long long> operationStarted{};
constexpr unsigned long long OperationDeadlineMs = 20000;

void armAutoplay() {
    if (autoplayArmed || !currentSession.isOpen()) return;
    std::lock_guard<std::mutex> lock(cdpGate());
    const std::string params = "{\"source\":" + cdp::jsonString(autoplayScript) + ",\"runImmediately\":true}";
    // The script is plain ASCII, so widening byte by byte is exact.
    const std::wstring wide(params.begin(), params.end());
    std::wstring error;
    if (currentSession.call(L"Page.addScriptToEvaluateOnNewDocument", wide, nullptr, error, 5000))
        autoplayArmed = true;
}

} // namespace

void trace(const wchar_t* step) {
    static const bool enabled = [] {
        wchar_t value[4]{};
        DWORD length = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_TRACE", value, ARRAYSIZE(value));
        return length && length < ARRAYSIZE(value) && value[0] == L'1';
    }();
    if (!enabled) return;
    static FILE* file = nullptr;
    if (!file) {
        const std::wstring path = appDataDir() + L"\\trace.txt";
        // Shared for reading: this file exists to be watched while a run is in
        // progress, which is exactly when the writer still holds it.
        file = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    }
    if (!file) return;
    fwprintf(file, L"%llu %ls\n", GetTickCount64(), step);
    fflush(file);
}

BraveInstall& install() { return braveInstall; }
Settings& settings() { return currentSettings; }
FilterStatus& filters() { return currentFilters; }
Pane& pane() { return currentPane; }
cdp::Session& session() { return currentSession; }

void refreshFilters() {
    if (currentSettings.profileDir.empty()) return;
    currentFilters = filterStatus(currentSettings.profileDir);
}

int freePort() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 0;
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int port = 0;
    if (socket != INVALID_SOCKET) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
            sockaddr_in bound{};
            int length = sizeof(bound);
            if (getsockname(socket, reinterpret_cast<sockaddr*>(&bound), &length) == 0)
                port = ntohs(bound.sin_port);
        }
        closesocket(socket);
    }
    WSACleanup();
    return port;
}

bool ensurePane(bool mute, std::wstring& error, bool show) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (currentPane.alive() && currentSession.isOpen()) return true;
    if (!braveInstall.found()) braveInstall = detectBrave();
    if (!braveInstall.found()) {
        error = L"Brave is not installed.";
        return false;
    }
    if (currentPane.alive()) {
        // The pane is up but the DevTools socket is not: try to reconnect before
        // restarting the browser.
        autoplayArmed = false;
        if (currentSession.open(currentPane.debugPort(), error)) {
            armAutoplay();
            return true;
        }
        currentSession.close();
    }
    const int port = freePort();
    PaneOptions options;
    options.exe = braveInstall.exe;
    options.exeVersion = braveInstall.version;
    options.profileDir = currentSettings.profileDir;
    options.url = L"https://music.youtube.com/";
    options.debugPort = port;
    options.mute = mute;
    options.hasRestore = currentSettings.hasPaneRect;
    options.restoreRect = currentSettings.paneRect;
    options.gpuAccel = currentSettings.gpuAccel;
    std::vector<wchar_t> gpu(8);
    DWORD gpuLength = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_GPU", gpu.data(), DWORD(gpu.size()));
    if (gpuLength && gpuLength < gpu.size()) options.gpuAccel = gpu.data()[0] == L'1';
    wchar_t size[32]{};
    DWORD length = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_WINDOW", size, ARRAYSIZE(size));
    if (length && length < ARRAYSIZE(size)) options.windowSize = size;
    // Measurement runs only: a separate profile and extra switches, so a
    // benchmark never touches the profile a person is signed in to.
    std::vector<wchar_t> buffer(32768);
    DWORD got = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE", buffer.data(), DWORD(buffer.size()));
    if (got && got < buffer.size()) options.profileDir = buffer.data();
    std::vector<wchar_t> flags(2048);
    DWORD flagLength = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_FLAGS", flags.data(), DWORD(flags.size()));
    if (flagLength && flagLength < flags.size()) options.extraArgs = flags.data();
    if (!currentPane.start(options)) {
        error = currentPane.error();
        return false;
    }
    started = true;
    currentSettings.debugPort = port;
    autoplayArmed = false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (currentSession.open(port, error)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    armAutoplay();
    // Remember the port so a support check (--diag) can attach to the pane that
    // is already running. Never in a measurement run, which must not touch the
    // installed app's settings.
    wchar_t measurement[8]{};
    if (GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE", measurement, ARRAYSIZE(measurement)) == 0) {
        currentSettings.debugPort = port;
        saveSettings(currentSettings);
    }
    if (show) currentPane.show(true);
    refreshFilters();
    return true;
}

void stopPane(std::wstring* how) {
    // Pane::shutdown writes the geometry itself, because the panel's Close and
    // the measurement runs close the pane without coming through here.
    autoplayArmed = false;
    currentSession.close();
    currentPane.shutdown(how);
    started = false;
}

namespace {

bool paneScript(const std::wstring& expression, std::wstring& result) {
    std::wstring error;
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) return false;
    return currentSession.evaluate(expression, &result, error, 5000);
}

const wchar_t* trackScript =
    L"(function(){var vs=Array.prototype.slice.call(document.querySelectorAll('video'));"
    L"if(!vs.length)return '';vs.sort(function(a,b){return b.clientWidth-a.clientWidth;});"
    L"var v=vs[0];var m=navigator.mediaSession&&navigator.mediaSession.metadata;"
    L"var t=((m&&m.title)||document.title||'').replace(/\\u001f/g,' ');"
    L"var a=((m&&m.artist)||'').replace(/\\u001f/g,' ');"
    L"var d=isFinite(v.duration)?v.duration:0;"
    L"if(d<=0&&v.currentTime<0.5)return '';"
    L"var p=document.querySelector('#movie_player');"
    L"var playing=(p&&p.getPlayerState)?(p.getPlayerState()===1):!(v.paused);"
    L"return [(playing?1:0),t,a,v.currentTime.toFixed(2),d.toFixed(2)]"
    L".join(String.fromCharCode(31));})()";

// The page's own player is the reliable control. Calling play() on the raw
// <video> element leaves YouTube's player in the "unstarted" state; its own
// playVideo()/pauseVideo() is what a click on the player reaches.
const wchar_t* toggleScript =
    L"(function(){var p=document.querySelector('#movie_player');"
    L"if(p&&p.playVideo&&p.getPlayerState){var s=p.getPlayerState();"
    L"if(s===1){p.pauseVideo();return 'pause';}p.playVideo();return 'play';}"
    L"var b=document.querySelector('#play-pause-button,.play-pause-button,ytmusic-player-bar .play-pause-button');"
    L"if(b){b.click();return 'click';}"
    L"var vs=Array.prototype.slice.call(document.querySelectorAll('video'));"
    L"if(!vs.length)return 'none';vs.sort(function(a,b){return b.clientWidth-a.clientWidth;});"
    L"var v=vs[0];if(v.paused){var r=v.play();if(r&&r.catch)r.catch(function(){});return 'play';}"
    L"v.pause();return 'pause';})()";

Track cached;

} // namespace

Track paneTrack() {
    if (!currentPane.alive()) {
        cached = Track{};
        return cached;
    }
    // Never let the UI thread queue behind a library sync.
    std::unique_lock<std::mutex> gate(cdpGate(), std::try_to_lock);
    if (!gate.owns_lock() || !currentSession.isOpen()) return cached;
    std::wstring text, error;
    if (!currentSession.evaluate(trackScript, &text, error, 2500)) return cached;
    if (text.empty()) {
        cached = Track{};
        return cached;
    }
    std::vector<std::wstring> fields;
    size_t at = 0;
    while (at <= text.size()) {
        size_t end = text.find(wchar_t(31), at);
        if (end == std::wstring::npos) end = text.size();
        fields.push_back(text.substr(at, end - at));
        if (end == text.size()) break;
        at = end + 1;
    }
    if (fields.size() < 5) return cached;
    Track track;
    track.has = true;
    track.playing = fields[0] == L"1";
    track.title = fields[1];
    track.artist = fields[2];
    track.position = _wtof(fields[3].c_str());
    track.duration = _wtof(fields[4].c_str());
    track.stamp = GetTickCount64();
    if (track.title.empty()) track.has = false;
    cached = track;
    return cached;
}

bool transport(Transport command, std::wstring& note) {
    std::wstring script;
    switch (command) {
    case Transport::Next:
        script = L"(function(){var b=document.querySelector('.next-button,.ytp-next-button');"
                 L"if(b){b.click();return 'next';}"
                 L"var p=document.querySelector('#movie_player');"
                 L"if(p&&p.nextVideo){p.nextVideo();return 'next';}return 'none';})()";
        break;
    case Transport::Previous:
        script = L"(function(){var b=document.querySelector('.previous-button,.ytp-prev-button');"
                 L"if(b){b.click();return 'previous';}"
                 L"var p=document.querySelector('#movie_player');"
                 L"if(p&&p.previousVideo){p.previousVideo();return 'previous';}return 'none';})()";
        break;
    default:
        script = toggleScript;
        break;
    }
    std::wstring result;
    if (!paneScript(script, result)) {
        note = stale(L"pane not connected");
        return false;
    }
    note = result == L"none" ? stale(L"no player") : L"pane player";
    return result != L"none";
}

namespace {

// Playlist switching goes through one queue with one pending request. A second
// click replaces the pending one rather than starting another page load in
// parallel, so clicking through playlists cannot accumulate pages, renderers,
// windows or history entries.
struct Request {
    Playlist playlist;
    bool mute{};
};

std::mutex queueGate;
std::condition_variable queueWake;
Request pending;
bool pendingValid{};
bool queueStop{};
bool queueRunning{};
int queueVersion{};

// Measurement only: EDGEISLAND_MUSIC_NAV=page reproduces the old switch, a
// full Page.navigate that adds a history entry every time.
bool legacyNavigate() {
    wchar_t value[8]{};
    DWORD length = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_NAV", value, ARRAYSIZE(value));
    return length && length < ARRAYSIZE(value) && value[0] == L'p';
}

bool superseded(int version) {
    std::lock_guard<std::mutex> lock(queueGate);
    return queueVersion != version;
}

// location.replace navigates without adding a history entry. Page.navigate
// would grow a back/forward list of full YouTube documents, and Chromium keeps
// those alive for a fast back navigation, which is memory that only ever grows
// while somebody clicks through playlists.
bool replacePage(const std::wstring& url, std::wstring& error) {
    const std::string script = "(function(){var u=" + cdp::jsonString(url) +
                               ";setTimeout(function(){location.replace(u);},0);return 'go';})()";
    // The expression is a URL and ASCII, so widening byte by byte is exact.
    const std::wstring expression(script.begin(), script.end());
    std::wstring result;
    return currentSession.evaluate(expression, &result, error, 5000) && result == L"go";
}

void performOpen(const Request& request, int version) {
    trace(L"switch.begin");
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::wstring error;
    if (!ensurePane(request.mute, error, true)) return;
    trace(L"switch.pane");
    operationStarted = GetTickCount64() + 1;
    struct ClearOperation {
        ~ClearOperation() { operationStarted = 0; }
    } clearOperation;
    const std::wstring url = library::urlFor(request.playlist);
    {
        trace(L"switch.gate");
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) return;
        std::wstring current;
        const bool elsewhere = !currentSession.evaluate(L"document.location.href", &current, error, 3000) ||
                               current != url;
        trace(elsewhere ? L"switch.elsewhere" : L"switch.samepage");
        if (elsewhere) {
            if (legacyNavigate()) {
                currentSession.navigate(url, error, 15000);
            } else if (!replacePage(url, error)) {
                currentSession.navigate(url, error, 15000);
            }
            trace(L"switch.navigated");
        }
    }
    if (superseded(version)) return;
    trace(L"switch.show");
    currentPane.show(true);
    // Playback is started by the document script armed in armAutoplay(), so a
    // switch ends here instead of waiting on the page.
    trace(L"switch.end");
}

void queueWorker() {
    for (;;) {
        Request request;
        int version = 0;
        {
            std::unique_lock<std::mutex> lock(queueGate);
            queueWake.wait(lock, [] { return pendingValid || queueStop; });
            if (queueStop) return;
            request = pending;
            version = queueVersion;
            pendingValid = false;
        }
        performOpen(request, version);
    }
}

} // namespace

void playPlaylistAsync(const Playlist& playlist, bool mute) {
    {
        std::lock_guard<std::mutex> lock(queueGate);
        pending.playlist = playlist;
        pending.mute = mute;
        pendingValid = true;
        ++queueVersion;
        if (!queueRunning) {
            queueRunning = true;
            std::thread(queueWorker).detach();
        }
    }
    queueWake.notify_one();
}

// The same switch, synchronously, for the measurement runs: they need to know
// when a switch has finished before sampling.
void openPlaylist(const Playlist& playlist, bool mute) {
    Request request;
    request.playlist = playlist;
    request.mute = mute;
    int version = 0;
    {
        std::lock_guard<std::mutex> lock(queueGate);
        ++queueVersion;
        version = queueVersion;
    }
    performOpen(request, version);
}

void maintainSession() {
    const unsigned long long started = operationStarted.load();
    if (!started || started == 1) return;
    if (GetTickCount64() - started < OperationDeadlineMs) return;
    operationStarted = 0;
    // The page stopped answering. Dropping the socket ends the blocked call and
    // the next switch reconnects; a stuck click is worse than a reconnect.
    autoplayArmed = false;
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        currentSession.close();
    }
}

void openUrl(const std::wstring& url, bool mute, bool show) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::wstring error;
    if (!ensurePane(mute, error, show)) return;
    operationStarted = GetTickCount64() + 1;
    struct ClearOperation {
        ~ClearOperation() { operationStarted = 0; }
    } clearOperation;
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) return;
        currentSession.navigate(url, error, 15000);
    }
    if (show) currentPane.show(true);
}

} // namespace runtime
} // namespace music
