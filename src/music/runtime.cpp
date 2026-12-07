// Shared runtime: the pane, the DevTools session, settings and transport.
// Winsock must come before windows.h so only the modern header is used.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "music.h"

#include <algorithm>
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

} // namespace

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
    if (currentPane.alive() && currentSession.isOpen()) return true;
    if (!braveInstall.found()) braveInstall = detectBrave();
    if (!braveInstall.found()) {
        error = L"Brave is not installed.";
        return false;
    }
    if (currentPane.alive()) {
        // The pane is up but the DevTools socket is not: try to reconnect before
        // restarting the browser.
        if (currentSession.open(currentPane.debugPort(), error)) return true;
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
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (currentSession.open(port, error)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    if (show) currentPane.show(true);
    refreshFilters();
    return true;
}

void stopPane(std::wstring* how) {
    // Pane::shutdown writes the geometry itself, because the panel's Close and
    // the measurement runs close the pane without coming through here.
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

void playPlaylistAsync(const Playlist& playlist, bool mute) {
    Playlist copy = playlist;
    std::thread([copy, mute]() {
        std::wstring error;
        if (!ensurePane(mute, error, true)) return;
        const std::wstring url = library::urlFor(copy);
        {
            std::lock_guard<std::mutex> lock(cdpGate());
            if (!currentSession.isOpen()) return;
            currentSession.navigate(url, error, 15000);
        }
        currentPane.show(true);
        // The playlist page opens paused; press its own play button (or start
        // the video) once the player exists.
        const wchar_t* start =
            L"(function(){var v0=document.querySelector('video');"
            L"if(v0&&v0.readyState>1&&v0.currentTime>0.5&&!v0.paused)return 'already';"
            L"var b=document.querySelector('ytmusic-play-button-renderer,#play-pause-button');"
            L"if(b){b.click();return 'playlist';}"
            L"var p=document.querySelector('#movie_player');"
            L"if(p&&p.playVideo){p.playVideo();return 'player';}"
            L"var n=document.querySelector('ytd-playlist-video-renderer a#thumbnail,a#video-title-link,a#video-title');"
            L"if(n){n.click();return 'first';}"
            L"var v=document.querySelector('video');if(v){v.play();return 'video';}return 'none';})()";
        for (int attempt = 0; attempt < 16; ++attempt) {
            std::wstring result;
            if (paneScript(start, result) && result != L"none") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
        }
    }).detach();
}

} // namespace runtime
} // namespace music
