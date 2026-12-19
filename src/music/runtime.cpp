// Shared runtime: the pane, the DevTools session, settings and transport.
// Winsock must come before windows.h so only the modern header is used.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "music.h"
#include "player-modes.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace music {
namespace runtime {
namespace {

const wchar_t videoOnlyScript[] = LR"JS((() => {
    if (!['https://music.youtube.com','https://www.youtube.com'].includes(location.origin)) return '';
    const video = document.querySelector('#movie_player video.html5-main-video, #movie_player video');
    if (!video || !video.videoWidth) return '';
    if (!document.getElementById('edge-island-video-only')) {
        const style = document.createElement('style');
        style.id = 'edge-island-video-only';
        style.textContent = `
            html, body { overflow:hidden!important; background:black!important; }
            body * { visibility:hidden!important; }
            body :is(#movie_player, :has(#movie_player), #movie_player *:has(video)) {
                display:block!important; transform:none!important; filter:none!important;
                perspective:none!important; contain:none!important; clip-path:none!important;
                overflow:visible!important; opacity:1!important; content-visibility:visible!important;
                will-change:auto!important; transition:none!important;
            }
            body #movie_player video {
                position:fixed!important; inset:0!important; margin:0!important;
                width:100vw!important; height:100vh!important; max-width:none!important;
                max-height:none!important; object-fit:cover!important; transform:none!important;
                visibility:visible!important; opacity:1!important; background:black!important;
                z-index:2147483647!important;
            }`;
        document.head.append(style);
    }
    // The total non-content height includes the bottom window border.
    const border = Math.max(0, (outerWidth-innerWidth)/2);
    return String(Math.max(0, Math.round((outerHeight-innerHeight-border)*devicePixelRatio)));
})())JS";

const wchar_t restoreVideoScript[] = LR"JS(document.getElementById('edge-island-video-only')?.remove())JS";

BraveInstall braveInstall;
Settings currentSettings;
FilterStatus currentFilters;
Pane currentPane;
cdp::Session currentSession;
// The UI thread must never wait for a pane transition. These snapshots are
// updated by whichever worker currently owns operationGate; a UI read that
// cannot take the gate immediately gets the last published value instead of
// blocking behind a cold Brave launch.
std::atomic<bool> publishedPaneAlive{};
std::atomic<bool> publishedPaneVisible{};
// A click that arrives while a launch owns operationGate is a request, not a
// lost click. The next reader applies it as soon as the gate is free.
std::atomic<int> pendingPaneVisibility{-1};
bool started{};
std::atomic<bool> playbackPendingFlag{};
std::atomic<bool> prerollActive{};
std::atomic<bool> playbackStartedFlag{};
std::mutex playbackErrorGate;
std::wstring playbackError;

std::wstring stale(const wchar_t* text) { return text; }

void rememberPlaybackError(const std::wstring& text) {
    std::lock_guard<std::mutex> lock(playbackErrorGate);
    playbackError = text;
}

// One pane operation at a time. A second Show or a second click waits for the
// first instead of launching a second browser or a second page load; recursive
// so an operation can call ensurePane while it already holds it.
std::recursive_mutex operationGate;
// While a saved queue is still playing, hold audio on the destination tab.
// This is page-local. It never changes a personal Brave session or Windows volume.
bool holdPlaybackAudio{};
constexpr wchar_t holdAudioScript[] = LR"JS(
if (!window.__eimReleaseAudio) {
    const held = new Set();
    const silence = e => {
        const media = e.target;
        if (!(media instanceof HTMLMediaElement)) return;
        held.add(media);
        if (!media.muted) media.muted = true;
    };
    const events = ['loadstart', 'play', 'playing', 'volumechange'];
    for (const event of events) document.addEventListener(event, silence, true);
    document.querySelectorAll('audio,video').forEach(target => silence({target}));
    window.__eimReleaseAudio = () => {
        for (const event of events) document.removeEventListener(event, silence, true);
        for (const media of held) if (media.isConnected) media.muted = window.__eimVolume === 0;
        delete window.__eimReleaseAudio;
    };
}
)JS";

// One script, installed in every document of the pane before the page's own
// scripts, that does three things:
//
// 1. It never lets the site register a beforeunload handler. A playlist switch
//    is programmatic - the same window, the same renderer, a new document - so
//    asking "Leave site? Changes you may not be saved" for it is noise the
//    person has to answer on every click. The quit path is unaffected: it
//    navigates to about:blank and answers any prompt that still appears.
// 2. It puts the player back into the shuffle/repeat state saved in music.ini,
//    by pressing the site's own controls until the page agrees.
// 3. It presses play once the player exists (a playlist page opens paused) and
//    then gets out of the way, stopping for good as soon as playback started so
//    pressing pause is never undone.
std::wstring documentScriptSource() {
    std::wstring source;
    source += L"(function(){try{if(window!==top||!['https://music.youtube.com','https://www.youtube.com'].includes(location.origin))return;";
    source += L"try{var add=EventTarget.prototype.addEventListener;"
              L"EventTarget.prototype.addEventListener=function(t,f,o){"
              L"if(t==='beforeunload')return;return add.call(this,t,f,o);};"
              L"try{Object.defineProperty(window,'onbeforeunload',{configurable:true,"
              L"get:function(){return null;},set:function(){}});}catch(e){}"
              L"}catch(e){}";
    // Lives on the window, not in the closure: a saved change made while this
    // document is up updates the running interval instead of contradicting it.
    wchar_t prefs[192]{};
    swprintf_s(prefs, L"window.__eimPrefs={shuffle:%d,loop:%d};window.__eimVolume=%d;",
               currentSettings.shuffle ? 1 : 0, currentSettings.loop, currentSettings.volume);
    source += prefs;
    if (holdPlaybackAudio) source += holdAudioScript;
    source += L"{";
    source += ModeHelpers;
    source += RestoreModes;
    source += L"}";
    source += L"var attempts=0,started=false;"
              L"var timer=setInterval(function(){try{attempts++;"
              L"var p=document.querySelector('#movie_player');"
              L"var state=(p&&p.getPlayerState)?p.getPlayerState():99;"
              L"var vol=typeof window.__eimVolume==='number'?window.__eimVolume:-1;"
              L"if(vol>=0&&p&&p.setVolume&&!window.__eimVolumeApplied){try{"
              // Unmute first: on this player unmute restores its old 5 percent,
              // so calling it after the set would undo a lower saved volume.
              L"if(!window.__eimReleaseAudio&&vol>0&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();"
              L"p.setVolume(vol);"
              L"if(typeof p.getVolume!=='function'||Math.abs(p.getVolume()-vol)<1)window.__eimVolumeApplied=1;}catch(e){}}"
              L"if(vol>=0&&!window.__eimVolumeApplied&&!window.__eimVolumeFallback&&attempts>=8){"
              L"try{var slider=document.querySelector('ytmusic-player-bar #volume-slider,ytmusic-player-bar .volume-slider,#volume-slider');"
              L"if(slider){if(!window.__eimReleaseAudio&&vol>0&&p&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();slider.value=vol;slider.dispatchEvent(new Event('input',{bubbles:true}));"
              L"slider.dispatchEvent(new Event('change',{bubbles:true}));window.__eimVolumeFallback=1;}}catch(e){}}"
              // Do not begin playback at YouTube's default volume while a saved
              // page volume is still being applied. After a bounded wait, leave
              // it paused rather than unmute the wrong level.
              L"var volumeReady=vol<0||window.__eimVolumeApplied||window.__eimVolumeFallback;"
              L"var v=document.querySelector('video');"
              L"if(state===1||(v&&v.currentTime>0.5)){started=true;}"
              L"if(!volumeReady){if(p&&p.pauseVideo){try{p.pauseVideo();}catch(e){}}"
              L"if(v&&!v.paused){try{v.pause();}catch(e){}}started=false;"
              L"if(attempts>28)clearInterval(timer);return;}"
              L"if(started||attempts>28){clearInterval(timer);return;}"
              // Playlist starts belong to the trusted switch driver. This script
              // only resumes a watch page that opened paused.
              L"var href=document.location.href;"
              L"var watching=href.indexOf('/watch')>=0&&href.indexOf('v=')>=0;"
              L"if(watching&&p&&p.playVideo){p.playVideo();return;}"
              L"if(watching&&v&&v.play){var r=v.play();if(r&&r.catch)r.catch(function(){});}"
              L"}catch(e){}},700);";
    source += L"}catch(e){}})();";
    return source;
}

bool documentArmed{};
std::wstring documentScriptId;

// When the current DevTools operation started, in ms; 0 when nothing is in
// flight. A switch must never be able to wait on a page indefinitely.
std::atomic<unsigned long long> operationStarted{};
// The pane whose remembered Windows mute has already been cleared once.
std::atomic<DWORD> audioClearedPid{};
constexpr unsigned long long OperationDeadlineMs = 35000;

// The full setup script is for a document that is still loading. Running it in
// a page that is already playing would also press play, shuffle and repeat,
// and that can move the person to a different track. A live page gets only its
// variables and the beforeunload guard, neither of which changes playback.
std::wstring liveDocumentScript() {
    wchar_t prefs[192]{};
    // Only the number, never __eimVolumeApplied: a document that loaded between
    // the volume change and this write still has to apply the saved volume in
    // its own setup interval.
    swprintf_s(prefs, L"window.__eimPrefs={shuffle:%d,loop:%d};window.__eimVolume=%d;",
               currentSettings.shuffle ? 1 : 0, currentSettings.loop, currentSettings.volume);
    std::wstring source = L"if(window===top&&['https://music.youtube.com','https://www.youtube.com'].includes(location.origin)){";
    if (!currentPane.floating()) source += std::wstring(restoreVideoScript) + L";";
    source += prefs;
    if (holdPlaybackAudio) source += holdAudioScript;
    source += L"try{var add=EventTarget.prototype.addEventListener;"
              L"EventTarget.prototype.addEventListener=function(t,f,o){"
              L"if(t==='beforeunload')return;return add.call(this,t,f,o);};"
              L"try{Object.defineProperty(window,'onbeforeunload',{configurable:true,"
              L"get:function(){return null;},set:function(){}});}catch(e){}"
              L"}catch(e){}";
    source += L"}";
    return source;
}

bool armDocumentScript(bool force) {
    if (!currentSession.isOpen()) return false;
    if (documentArmed && !force) return true;
    std::lock_guard<std::mutex> lock(cdpGate());
    std::wstring error;
    // Page events (including a dialog that still manages to open) are only
    // delivered, and answered, once the domain is enabled on this connection.
    if (!documentArmed) currentSession.call(L"Page.enable", L"{}", nullptr, error, 3000);
    if (!documentScriptId.empty()) {
        currentSession.call(L"Page.removeScriptToEvaluateOnNewDocument",
                            L"{\"identifier\":\"" + documentScriptId + L"\"}", nullptr, error, 3000);
        documentScriptId.clear();
    }
    const std::string params =
        "{\"source\":" + cdp::jsonString(documentScriptSource()) + "}";
    // The script is plain ASCII, so widening byte by byte is exact.
    const std::wstring wide(params.begin(), params.end());
    std::string result;
    if (!currentSession.call(L"Page.addScriptToEvaluateOnNewDocument", wide, &result, error, 5000))
        return false;
    const std::string key = "\"identifier\":\"";
    auto at = result.find(key);
    if (at != std::string::npos) {
        auto end = result.find('"', at + key.size());
        if (end != std::string::npos)
            documentScriptId.assign(result.begin() + at + key.size(), result.begin() + end);
    }
    documentArmed = true;
    // The page that is already open must never run the setup script.
    std::wstring live, liveError;
    currentSession.evaluate(liveDocumentScript(), &live, liveError, 2000);
    return true;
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
int prepareVideo() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (!currentPane.visible() || !currentSession.isOpen()) return -1;
    std::lock_guard<std::mutex> lock(cdpGate());
    std::wstring result, error;
    if (!currentSession.evaluate(videoOnlyScript, &result, error, 1500) || result.empty()) return -1;
    return _wtoi(result.c_str());
}

void restoreVideo() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (!currentSession.isOpen() || currentPane.floating()) return;
    std::lock_guard<std::mutex> lock(cdpGate());
    std::wstring error;
    currentSession.evaluate(restoreVideoScript, nullptr, error, 1500);
}
cdp::Session& session() { return currentSession; }

bool playbackPending() { return playbackPendingFlag.load(); }
bool waitingForPreroll() { return playbackPendingFlag && prerollActive; }
bool playbackStarted() { return playbackStartedFlag.load(); }

std::wstring takePlaybackError() {
    std::lock_guard<std::mutex> lock(playbackErrorGate);
    std::wstring text = std::move(playbackError);
    playbackError.clear();
    return text;
}

bool openLibrarySession(cdp::Session& scrape, bool mute, std::wstring& error) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (!currentPane.alive() && !ensurePane(mute, error, false)) return false;
    return scrape.open(currentPane.debugPort(), error);
}

std::wstring authMarker(bool video) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) return L"unknown";
    return library::authMarker(currentSession, video);
}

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

namespace {
// The single owner of the published bits after a window transition. It records
// show()'s actual result, not the requested one: a failed show must not leave
// the page offering a visible pane that never appeared.
void publishPaneTransition(bool show) {
    if (show) {
        if (!currentPane.floating()) restoreVideo();
        publishedPaneVisible = currentPane.show(true);
        if (publishedPaneVisible && currentSession.isOpen()) {
            std::lock_guard<std::mutex> gate(cdpGate());
            currentSession.dismissInspector();
            currentSession.bringToFront();
        }
    } else {
        const bool wasFloating = currentPane.floating();
        currentPane.hide();
        if (wasFloating) restoreVideo();
        publishedPaneVisible = false;
    }
    publishedPaneAlive = currentPane.alive();
}
} // namespace

bool ensurePane(bool mute, std::wstring& error, bool show) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    // Publish on every exit, including failures and replacement paths, so a UI
    // reader that cannot take the gate never keeps a pane that has gone away.
    struct PublishOnExit {
        ~PublishOnExit() {
            publishedPaneAlive = currentPane.alive();
            // Visibility is owned by the successful transition below. Re-reading
            // the window here would publish the old state after a fresh show or
            // hide, because both are asynchronous now.
            if (!publishedPaneAlive) publishedPaneVisible = false;
        }
    } publishOnExit{};
    // This operation decides the pane's actual visibility. A stale hide/show
    // request from before it must not be applied on the next read.
    if (!playbackPendingFlag) pendingPaneVisibility = -1;
    // A pane left by a muted verification run carries Chromium's process-wide
    // --mute-audio for its whole life. Adopting it would make the product play
    // into a silenced process while the page still reports "playing", so a
    // normal start ends that pane and starts a clean one instead.
    auto silencedLeftover = [&] { return !mute && currentPane.alive() && currentPane.mutedLaunch(); };
    // A muted pane we cannot end must not be followed by a second browser on
    // the same locked profile; report it instead of a generic start failure.
    auto leftoverRunning = [](DWORD pid) {
        if (!pid) return false;
        HANDLE handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!handle) return false;
        const bool running = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
        CloseHandle(handle);
        return running;
    };
    bool replacing = false;
    // A browser window that has stopped answering Windows messages cannot serve
    // DevTools either. An explicit start replaces it instead of retrying a dead
    // connection. This is the pane's own profile and process, never the
    // person's own Brave window.
    if (currentPane.alive() && currentSession.isOpen() && !currentPane.responding()) {
        // IsHungAppWindow turns true after five seconds without messages, which
        // a machine waking from sleep or a stalled disk can also cause. Give a
        // pane that was only briefly stalled two seconds before losing playback
        // to a replacement; a permanently hung one still cannot be reused.
        for (int i = 0; i < 20 && !currentPane.responding(); ++i) Sleep(100);
    }
    if (currentPane.alive() && currentSession.isOpen() && !currentPane.responding()) {
        documentArmed = false;
        documentScriptId.clear();
        currentSession.close();
        currentPane.shutdown(nullptr);
        replacing = true;
    }
    if (currentPane.alive() && currentSession.isOpen()) {
        if (silencedLeftover()) {
            documentArmed = false;
            documentScriptId.clear();
            currentSession.close();
            const DWORD old = currentSettings.panePid;
            currentPane.shutdown(nullptr);
            if (leftoverRunning(old)) {
                error = L"The silent test player could not be closed. Close it in Task Manager and open the player again.";
                return false;
            }
            replacing = true;
        } else {
            publishPaneTransition(show);
            return true;
        }
    }
    if (!braveInstall.found()) braveInstall = detectBrave();
    if (!braveInstall.found()) {
        error = L"Brave is not installed.";
        return false;
    }
    if (currentPane.alive()) {
        // The pane is up but the DevTools socket is not: try to reconnect before
        // restarting the browser.
        documentArmed = false;
        documentScriptId.clear();
        if (currentSession.open(currentPane.debugPort(), error)) {
            if (silencedLeftover()) {
                currentSession.close();
                const DWORD old = currentSettings.panePid;
                currentPane.shutdown(nullptr);
                if (leftoverRunning(old)) {
                    error = L"The silent test player could not be closed. Close it in Task Manager and open the player again.";
                    return false;
                }
                replacing = true;
            } else {
                armDocumentScript(false);
                publishPaneTransition(show);
                return true;
            }
        } else {
            currentSession.close();
        }
    }
    // Attach to the pane a previous island process left playing. Same profile,
    // same page, same DevTools port; this is what makes playback survive an
    // island restart and what keeps a second browser off the profile.
    if (!currentPane.alive() && currentSettings.panePid && currentSettings.debugPort > 0) {
        if (currentPane.attachExisting(currentSettings.panePid, currentSettings.debugPort,
                                       currentSettings.profileDir)) {
            if (silencedLeftover()) {
                // The pane predates this island and was started for a muted run.
                // Chromium's flag cannot be lifted, so end it and start fresh.
                const DWORD old = currentSettings.panePid;
                currentPane.shutdown(nullptr);
                if (leftoverRunning(old)) {
                    error = L"The silent test player could not be closed. Close it in Task Manager and open the player again.";
                    return false;
                }
                replacing = true;
            } else if (currentSession.open(currentPane.debugPort(), error)) {
                started = true;
                documentArmed = false;
                documentScriptId.clear();
                armDocumentScript(false);
                publishPaneTransition(show);
                refreshFilters();
                return true;
            } else {
                // The browser outlived its DevTools port and cannot be controlled.
                // End it before a fresh start so the profile is not left locked.
                currentSession.close();
                currentPane.shutdown(nullptr);
                replacing = true;
            }
        }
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
    options.layoutVersion = currentSettings.paneLayout;
    options.gpuAccel = currentSettings.gpuAccel;
    // A check that starts the pane does it behind the page: Chromium's first
    // window is created visible, so the pane hides it immediately instead of
    // presenting a browser the person did not ask to see.
    options.startHidden = !show;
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
    bool startedPane = currentPane.start(options);
    if (!startedPane && replacing) {
        // The replacement follows a pane we just ended. Its children can still
        // hold the profile for a moment, so one bounded retry is what turns
        // "no player" into sound after a muted leftover is replaced.
        trace(L"pane.retry");
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        startedPane = currentPane.start(options);
    }
    if (!startedPane) {
        error = currentPane.error();
        return false;
    }
    started = true;
    currentSettings.debugPort = port;
    currentSettings.panePid = currentPane.pid();
    documentArmed = false;
    documentScriptId.clear();
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (currentSession.open(port, error)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    armDocumentScript(false);
    // Remember the port so a support check (--diag) can attach to the pane that
    // is already running. Never in a measurement run, which must not touch the
    // installed app's settings.
    wchar_t measurement[8]{};
    if (GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE", measurement, ARRAYSIZE(measurement)) == 0) {
        // A library check may have launched this pane while the local player
        // was saving a new volume or repeat mode. Retain those preferences.
        auto saved = loadSettings();
        saved.debugPort = port;
        saved.panePid = currentPane.pid();
        saveSettings(saved);
    }
    publishPaneTransition(show);
    refreshFilters();
    return true;
}

void applyPendingPaneVisibility() {
    if (!currentPane.alive() && playbackPendingFlag) return;
    const int want = pendingPaneVisibility.exchange(-1);
    if (want < 0 || !currentPane.alive()) return;
    publishPaneTransition(want == 1);
}

bool paneAlive() {
    // try_lock: a worker read must return even while a cold pane launch is
    // holding the gate. The worker publishes the new state before releasing it.
    // This is read-only: window work is never done from a caller's thread here.
    std::unique_lock<std::recursive_mutex> operation(operationGate, std::try_to_lock);
    if (!operation.owns_lock()) return publishedPaneAlive.load();
    const bool alive = currentPane.alive();
    publishedPaneAlive = alive;
    if (!alive) publishedPaneVisible = false;
    return alive;
}

bool paneVisible() {
    std::unique_lock<std::recursive_mutex> operation(operationGate, std::try_to_lock);
    if (!operation.owns_lock()) return publishedPaneVisible.load();
    const bool alive = currentPane.alive();
    const bool visible = alive && currentPane.visible();
    publishedPaneAlive = alive;
    publishedPaneVisible = visible;
    return visible;
}

bool paneAlivePublished() { return publishedPaneAlive.load(); }
bool paneVisiblePublished() { return publishedPaneVisible.load(); }

void showPane() {
    // The page calls this on the island's UI thread. Record the request and the
    // expected state; the page poller performs the window call on its own
    // thread, safe even when the browser has stopped answering messages.
    pendingPaneVisibility = 1;
    // Do not claim a visible browser when no pane exists; the request still
    // waits for the next service and a successful show publishes itself.
    if (publishedPaneAlive.load()) publishedPaneVisible = true;
}

void hidePane() {
    pendingPaneVisibility = 0;
    publishedPaneVisible = false;
}

bool visibilityPending() { return pendingPaneVisibility.load() >= 0; }

void servicePaneVisibility() {
    // Worker-side half of showPane/hidePane. The poller calls this every tick so
    // a click is applied within about 1.5 s without touching a browser window
    // from the UI thread. No request means no gate: an idle tick must not queue
    // behind a long playlist switch.
    if (pendingPaneVisibility.load() < 0) return;
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    applyPendingPaneVisibility();
}

void maintainPane() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    applyPendingPaneVisibility();
    currentPane.maintain();
}

void maintainMute(bool probe) {
    // Called from the page poller: the same gate as start/stop means a pane
    // cannot be replaced while its job handle or pid is being read here.
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (!currentPane.alive()) return;
    if (probe) {
        // A verification pane is silent by contract, including an audio session
        // the page opens after the pane started.
        currentPane.setMuted(true);
        return;
    }
    const DWORD pid = currentPane.pid();
    if (!pid || audioClearedPid.load() == pid) return;
    if (currentPane.mutedLaunch()) return;
    if (!currentPane.setMuted(false)) return;   // no audio session yet
    audioClearedPid = pid;
    trace(L"audio.unmuted");
}

void stopPane(std::wstring* how) {
    // Pane::shutdown writes the geometry itself, because the panel's Close and
    // the measurement runs close the pane without coming through here.
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    holdPlaybackAudio = false;
    documentArmed = false;
    documentScriptId.clear();
    currentSession.close();
    currentPane.shutdown(how);
    publishedPaneAlive = false;
    publishedPaneVisible = false;
    pendingPaneVisibility = -1;
    started = false;
}

bool closePlaybackPane() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    holdPlaybackAudio = false;
    // An island restart can leave its dedicated browser running. attachExisting
    // verifies the executable, profile and debugging port before adopting it.
    if (!currentPane.alive() && currentSettings.panePid && currentSettings.debugPort > 0)
        currentPane.attachExisting(currentSettings.panePid, currentSettings.debugPort, currentSettings.profileDir);
    if (!currentPane.alive()) return true;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, currentPane.pid());
    if (!process) return false;
    stopPane(nullptr);
    const bool stopped = WaitForSingleObject(process, 1000) == WAIT_OBJECT_0;
    CloseHandle(process);
    if (stopped) {
        currentSettings.panePid = 0;
        currentSettings.debugPort = 0;
    }
    return stopped;
}

void detachPane() {
    // Island exit, not a stop: the pane's page keeps playing and PanePid stays
    // in music.ini so the next island process attaches to it. Wait for any
    // playlist switch that is mid-navigation, then drop only our handles.
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::lock_guard<std::mutex> gate(cdpGate());
    documentArmed = false;
    documentScriptId.clear();
    if (currentPane.floating()) {
        std::wstring error;
        currentSession.evaluate(restoreVideoScript, nullptr, error, 1000);
    }
    currentSession.close();
    currentPane.detach();
    publishedPaneAlive = false;
    publishedPaneVisible = false;
    pendingPaneVisibility = -1;
    started = false;
}

namespace {

bool paneScript(const std::wstring& expression, std::wstring& result) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::wstring error;
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) return false;
    return currentSession.evaluate(expression, &result, error, 5000);
}

// The transport button and background poll must interpret the same media clock.
const wchar_t playbackSample[] = LR"JS(
    const p = document.querySelector('#movie_player');
    // YouTube may retain a paused preroll element alongside the content.
    const first = p?.querySelector('video') || document.querySelector('video');
    const v = first && (first.paused || first.ended || !first.readyState) && p?.querySelectorAll
        ? [...p.querySelectorAll('video')].find(media => !media.paused && !media.ended && media.readyState > 0) || first
        : first;
    const state = p?.getPlayerState?.();
    const visible = el => el.getClientRects().length && getComputedStyle(el).visibility === 'visible';
    const dialog = [...document.querySelectorAll('tp-yt-paper-dialog, [role="alertdialog"], [role="dialog"]')].find(visible);
    const confirm = dialog && /\bcontinue (watching|listening)\?/i.test(dialog.innerText) &&
        [...dialog.querySelectorAll('button, [role="button"]')].find(el =>
            visible(el) && !el.disabled && el.getAttribute('aria-disabled') !== 'true' && /^yes$/i.test(el.innerText.trim()));
    const blocked = !!dialog || !!v?.error;
    const active = !!v && !v.paused && !v.ended && !v.seeking && !blocked &&
        (state === undefined || state === 1 || state === 3);
    const now = performance.now();
    const videoData = p?.getVideoData?.();
    const videoId = videoData?.video_id;
    const key = videoId || v?.currentSrc;
    let sample = window.__eimPlaybackSample;
    if (!sample || sample.video !== v || sample.key !== key || !active ||
        !sample.active || sample.position !== v.currentTime || now - sample.seen > 30000) {
        sample = window.__eimPlaybackSample = {video:v, key, position:v?.currentTime,
            since:now, active, retried:false};
    }
    sample.seen = now;
    const stalled = active && now - sample.since >= 12000;
    const playing = active && state !== 3 && !stalled;
)JS";

const std::wstring trackScript = std::wstring(L"(() => {") + playbackSample + LR"JS(
    if (!v) return '';
    const d = Number.isFinite(v.duration) ? v.duration : 0;
    if (!blocked && d <= 0 && v.currentTime < 0.5) return '';
    if (stalled && !sample.retried && p?.playVideo) {
        sample.retried = true;
        // When YouTube already claims to be playing, another play request
        // alone can be a no-op. Restart transport at the existing position.
        if (state === 1 && p.pauseVideo) p.pauseVideo();
        p.playVideo();
    }
    const metadata = navigator.mediaSession?.metadata;
    // Read the playing queue from the player. The browser can be showing
    // another playlist's browse page while this song continues in the bar.
    let playlistId = '';
    if (playing && videoId) {
        const queue = p?.getPlaylistId?.() || videoData?.list;
        if (typeof queue === 'string') playlistId = queue;
        if (!playlistId) {
            try {
                const watch = new URL(p?.getVideoUrl?.());
                if (watch.pathname === '/watch' && watch.searchParams.get('v') === videoId)
                    playlistId = watch.searchParams.get('list') || '';
            } catch {}
        }
        if (!playlistId) {
            try {
                const watch = new URL(document.location.href);
                if (watch.pathname === '/watch' && watch.searchParams.get('v') === videoId)
                    playlistId = watch.searchParams.get('list') || '';
            } catch {}
        }
    }
    const clean = value => (value || '').replace(/\u001f/g, ' ');
    return [playing ? 1 : 0, clean(metadata?.title || document.title), clean(metadata?.artist),
        v.currentTime.toFixed(2), d.toFixed(2), confirm ? 'confirm' : blocked ? 'pane' : stalled ? 'stall' : '',
        videoId || '', typeof playlistId === 'string' ? clean(playlistId) : ''].join(String.fromCharCode(31));
})())JS";

const std::wstring toggleScript = std::wstring(L"(() => {") + playbackSample + LR"JS(
    if (confirm) { confirm.click(); return 'play'; }
    if (blocked || (stalled && sample.retried)) return 'pane';
    if (p?.playVideo && p?.pauseVideo) {
        if (playing) { p.pauseVideo(); return 'pause'; }
        p.playVideo(); return 'play';
    }
    if (!v) return 'none';
    if (playing) { v.pause(); return 'pause'; }
    v.play().catch(() => {}); return 'play';
})())JS";
const std::wstring flagsScript = std::wstring(L"(() => {") + ModeHelpers + LR"JS(
    const p = document.querySelector('#movie_player');
    const volume = p?.getVolume?.();
    const muted = p?.isMuted?.() ?? document.querySelector('video')?.muted;
    return [readMode('shuffle'), readMode('repeat'), Number.isFinite(volume) ? Math.round(volume) : -1,
            muted ? 1 : 0].join('|');
})())JS";

std::vector<std::wstring> splitOn(const std::wstring& text, wchar_t separator) {
    std::vector<std::wstring> fields;
    size_t at = 0;
    while (at <= text.size()) {
        size_t end = text.find(separator, at);
        if (end == std::wstring::npos) end = text.size();
        fields.push_back(text.substr(at, end - at));
        if (end == text.size()) break;
        at = end + 1;
    }
    return fields;
}

Track cached;

} // namespace

Track paneTrack() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (!currentPane.alive()) {
        cached = Track{};
        return cached;
    }
    // Never let the UI thread queue behind a library sync.
    std::unique_lock<std::mutex> gate(cdpGate(), std::try_to_lock);
    if (!gate.owns_lock()) return cached;
    std::wstring text, error;
    if (!currentSession.isOpen()) {
        static ULONGLONG nextAttempt{};
        const auto now = GetTickCount64();
        if (now < nextAttempt) return cached = Track{};
        nextAttempt = now + 15000;
        if (!currentSession.open(currentPane.debugPort(), error)) return cached = Track{};
        gate.unlock();
        documentArmed = false;
        armDocumentScript(false);
        gate.lock();
    }
    if (publishedPaneVisible) currentSession.dismissInspector();
    if (currentPane.floating()) currentSession.evaluate(videoOnlyScript, nullptr, error, 1000);
    if (!currentSession.evaluate(trackScript, &text, error, 2500)) return cached = Track{};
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
    track.playbackIssue = fields.size() > 5 ? fields[5] : L"";
    track.videoId = fields.size() > 6 ? fields[6] : L"";
    if (fields.size() > 7) track.playlistId = fields[7];
    track.title = fields[1];
    track.artist = fields[2];
    track.position = _wtof(fields[3].c_str());
    track.duration = _wtof(fields[4].c_str());
    track.stamp = GetTickCount64();
    if (track.title.empty()) track.has = false;
    cached = track;
    return cached;
}

namespace {

PlayerFlags readFlags(bool blocking) {
    PlayerFlags flags;
    std::unique_lock<std::mutex> gate(cdpGate(), std::defer_lock);
    if (blocking) gate.lock();
    else if (!gate.try_lock()) return flags;
    if (!currentSession.isOpen()) { flags.sampled = true; return flags; }
    std::wstring text, error;
    if (!currentSession.evaluate(flagsScript, &text, error, 2500)) return flags;
    auto fields = splitOn(text, L'|');
    if (fields.size() != 4) return flags;
    flags.sampled = true;
    flags.shuffleKnown = fields[0] == L"1" || fields[0] == L"0";
    flags.shuffle = fields[0] == L"1";
    flags.loop = _wtoi(fields[1].c_str());
    flags.volume = _wtoi(fields[2].c_str());
    flags.muted = fields[3] == L"1";
    flags.valid = flags.shuffleKnown || flags.loop >= 0 || flags.volume >= 0;
    return flags;
}

// Saves what the page reported and re-arms the document script, so every
// playlist the pane loads from now on comes back in the same state. Only the
// two flags are written onto the file's own values, so this is safe even from a
// measurement run that uses a different profile.
void persistFlags() {
    Settings saved = loadSettings();
    saved.shuffle = currentSettings.shuffle;
    saved.loop = currentSettings.loop;
    saveSettings(saved);
    armDocumentScript(true);
}

} // namespace

PlayerFlags playerFlags() {
    std::unique_lock<std::recursive_mutex> operation(operationGate, std::try_to_lock);
    if (!operation.owns_lock()) return {};
    if (!currentSession.isOpen() && currentPane.alive()) {
        static ULONGLONG nextAttempt{};
        if (GetTickCount64() < nextAttempt) return PlayerFlags{.sampled = true};
        nextAttempt = GetTickCount64() + 5000;
        std::wstring error;
        {
            std::lock_guard<std::mutex> lock(cdpGate());
            if (!currentSession.open(currentPane.debugPort(), error)) return PlayerFlags{.sampled = true};
        }
        documentArmed = false;
        documentScriptId.clear();
        armDocumentScript(false);
    }
    return readFlags(false);
}

int changeMode(bool shuffle, std::wstring& note) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::wstring script = shuffle ? L"(async()=>{const mode='shuffle';" : L"(async()=>{const mode='repeat';";
    script += ModeHelpers;
    script += ChangeMode;
    script += L"})()";
    std::wstring result, error;
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.evaluate(script, &result, error, 4200)) {
            note = L"The player did not answer.";
            return -1;
        }
    }
    if (result != L"0" && result != L"1" && (shuffle || result != L"2")) {
        note = result == L"unavailable" ? L"This player control is unavailable."
                                        : L"The player did not confirm the change.";
        return -1;
    }
    const int confirmed = int(result[0] - L'0');
    if (shuffle) currentSettings.shuffle = confirmed != 0;
    else currentSettings.loop = confirmed;
    persistFlags();
    return confirmed;
}

bool setPlayerVolume(int percent, int& actual, std::wstring& note) {
    percent = std::clamp(percent, 0, 100);
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) {
        note = L"The pane is not running.";
        return false;
    }
    const std::wstring script =
        L"(function(){var want=" + std::to_wstring(percent) + L";"
        L"var p=document.querySelector('#movie_player');var path='none',got=-1;"
        L"if(p&&p.setVolume&&p.getVolume){try{"
        // Unmute first: on this player unmute restores its old 5 percent, so
        // calling it after the set makes every value below 5 read back as 5.
        L"if(want>0&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();"
        L"p.setVolume(want);got=Math.round(p.getVolume());"
        L"if(got===want)path='api';}catch(e){}}"
        L"if(path==='none'){var s=document.querySelector('ytmusic-player-bar #volume-slider,"
        L"ytmusic-player-bar tp-yt-paper-slider#volume-slider,#volume-slider,tp-yt-paper-slider#volume-slider');"
        L"if(s){try{"
        L"if(want>0){var v=document.querySelector('video');if(v)v.muted=false;if(p&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();}"
        L"s.value=want;"
        L"['value-change','change','input'].forEach(function(n){s.dispatchEvent(new CustomEvent(n,{bubbles:true,detail:{value:want}}));});"
        L"path='slider';got=(p&&p.getVolume)?Math.round(p.getVolume()):Math.round(Number(s.value));}catch(e){}}}"
        L"return path+'|'+got;})()";
    std::wstring result, error;
    if (!currentSession.evaluate(script, &result, error, 4000)) {
        note = L"The page did not answer the volume change.";
        return false;
    }
    const auto fields = splitOn(result, L'|');
    if (fields.size() < 2 || fields[0] == L"none") {
        note = L"This page has no volume control.";
        return false;
    }
    const int path = fields[0] == L"slider" ? 1 : 0;
    actual = _wtoi(fields[1].c_str());
    // The site can apply a slider change on its own tick, and a busy page can
    // answer with the old value once. Read the player a few times, then require
    // the page's own number: a two-level tolerance used to accept an old 5
    // percent reading for a 3 or 4 percent request, which looked like a floor.
    for (int tries = 0; tries < 3 && actual != percent; ++tries) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        std::wstring read;
        if (currentSession.evaluate(
                L"(function(){var p=document.querySelector('#movie_player');"
                L"if(p&&p.getVolume)return Math.round(p.getVolume());"
                L"var s=document.querySelector('#volume-slider');return s?Math.round(Number(s.value)):-1;})()",
                &read, error, 2500))
            actual = _wtoi(read.c_str());
    }
    wchar_t step[96]{};
    swprintf_s(step, L"volume.set path=%ls want=%d read=%d",
               path ? L"slider" : L"api", percent, actual);
    trace(step);
    if (actual != percent) {
        note = path ? L"YouTube Music's volume slider did not move." : L"YouTube refused the player volume change.";
        return false;
    }
    note = path ? L"YouTube Music volume slider" : L"YouTube player volume";
    return true;
}

namespace {
// Below this, a page is inaudible on ordinary speakers. A profile with no saved
// Edge Island volume can still remember its own YouTube volume, and the live
// profile came back at 4%: the queue played, the row said 4%, and nothing was
// audible. That is a leftover, not a preference.
constexpr int SilentVolume = 5;
constexpr int DefaultVolume = 70;
} // namespace

bool settlePlayerVolume() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (holdPlaybackAudio) return false;
    if (!currentPane.alive() || !currentSession.isOpen()) return false;
    int target = currentSettings.volume;
    bool adopt = false;
    if (target < 0) {
        const PlayerFlags flags = readFlags(true);
        if (!flags.valid) return false;                 // the page is still loading
        if (flags.volume > SilentVolume && !flags.muted) return true;  // audible
        // A muted page at a normal volume is silent too. Apply that volume (or
        // the default when it was low) through the same call, which unmutes.
        target = flags.volume > SilentVolume ? flags.volume : DefaultVolume;
        adopt = true;
    }
    int actual = -1;
    std::wstring note;
    if (!setPlayerVolume(target, actual, note)) return false;
    if (adopt && actual > 0) {
        currentSettings.volume = actual;
        Settings saved = loadSettings();
        saved.volume = actual;
        saveSettings(saved);
        // Every later document starts at the adopted value too, not just this
        // one, so a reload cannot bring the silent volume back.
        armDocumentScript(true);
        trace(L"volume.adopted");
    }
    return true;
}

bool releasePlaybackAudio() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (!holdPlaybackAudio || !currentPane.alive() || !currentSession.isOpen()) return false;
    holdPlaybackAudio = false;
    if (!armDocumentScript(true)) return false;
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        std::wstring error, result;
        if (!currentSession.evaluate(
                L"(() => { if(!window.__eimReleaseAudio)return 'lost';window.__eimReleaseAudio();return 'ok'; })()",
                &result,error,2000) || result!=L"ok") return false;
    }
    settlePlayerVolume();
    // Hiding a watch page while its media is still muted can make Chromium
    // suspend the video. Release the hold and set volume before hiding it.
    currentPane.endMediaWarmUp();
    return true;
}

void rearmDocumentScript() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    // New documents get the volume through their setup script. The page that is
    // already open gets only its variables: the volume itself was applied above.
    armDocumentScript(true);
}

bool transport(Transport command, std::wstring& note) {
    std::wstring script;
    switch (command) {
    case Transport::Next:
        script = L"(function(){var b=document.querySelector('.next-button,.ytp-next-button');"
                 L"if(b){if(b.disabled||b.getAttribute('aria-disabled')==='true')return 'none';b.click();return 'next';}"
                 L"var p=document.querySelector('#movie_player');"
                 L"if(p&&p.nextVideo){p.nextVideo();return 'next';}return 'none';})()";
        break;
    case Transport::Previous:
        script = L"(function(){var b=document.querySelector('.previous-button,.ytp-prev-button');"
                 L"if(b){if(b.disabled||b.getAttribute('aria-disabled')==='true')return 'none';b.click();return 'previous';}"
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
    if (result == L"pane") showPane();
    note = result == L"none" ? stale(L"no player") : L"pane player";
    return result != L"none";
}

bool seek(double fraction, std::wstring& note) {
    const double target = std::clamp(fraction, 0.0, 1.0);
    // The site player's seekTo is the same path a click on the time line takes;
    // the raw video is the fallback for a plain YouTube watch page.
    const std::wstring script =
        L"(function(){var v=document.querySelector('video');"
        L"if(!v||!isFinite(v.duration)||v.duration<=0)return 'none';"
        L"var t=v.duration*" + std::to_wstring(target) + L";"
        L"var p=document.querySelector('#movie_player');"
        L"if(p&&p.seekTo)p.seekTo(t,true);else v.currentTime=t;"
        L"return 'seek';})()";
    std::wstring result;
    if (!paneScript(script, result)) {
        note = stale(L"pane not connected");
        return false;
    }
    if (result != L"seek") {
        note = stale(L"no player");
        return false;
    }
    note = L"pane player";
    return true;
}

namespace {

// Playlist switching goes through one queue with one pending request. A second
// click replaces the pending one rather than starting another page load in
// parallel, so clicking through playlists cannot accumulate pages, renderers,
// windows or history entries.
struct Request {
    Playlist playlist;
    bool mute{};
    bool fromLocal{};
};

std::mutex queueGate;
std::condition_variable queueWake;
Request pending;
bool pendingValid{};
bool queueStop{};
std::thread playlistWorker;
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

bool waitForSwitchChange(int version, std::chrono::milliseconds delay) {
    std::unique_lock<std::mutex> lock(queueGate);
    return queueWake.wait_for(lock, delay, [&] { return queueVersion != version; });
}

void switchError(int version, const std::wstring& message) {
    std::lock_guard<std::mutex> lock(queueGate);
    if (version == queueVersion) rememberPlaybackError(message);
}

// location.replace navigates without adding a history entry. Page.navigate
// would grow a back/forward list of full YouTube documents, and Chromium keeps
// those alive for a fast back navigation, which is memory that only ever grows
// while somebody clicks through playlists.
bool replacePage(const std::wstring& url, std::wstring& error) {
    const std::string script = "(function(){var u=" + cdp::jsonString(url) +
                               ";if(location.href===u)return 'same';try{window.onbeforeunload=null;}catch(e){};" +
                               (legacyNavigate() ? "return 'navigate';" :
                                "setTimeout(function(){location.replace(u);},0);return 'go';") + "})()";
    // The expression is a URL and ASCII, so widening byte by byte is exact.
    const std::wstring expression(script.begin(), script.end());
    std::wstring result;
    // Quiet: without a user gesture Chromium does not treat this as a
    // user-initiated navigation, which is half of why the prompt appeared.
    return currentSession.evaluateQuiet(expression, &result, error, 1500) &&
           (result == L"go" || result == L"same");
}

// Drives the chosen playlist after the page has loaded. YouTube Music's SPA
// keeps the old player when only the browse page changes, and on a cold open it
// can restore that list's last track instead of its first. Selecting a playlist
// therefore always presses the playlist's own Play control once, then waits for
// the player to move to a track that belongs to the requested list.
bool startPlaylist(const Playlist& playlist, int version, std::wstring* detail = nullptr) {
    if (playlist.id.empty()) {
        if (detail) *detail = L"This playlist has no id, so the player cannot open it.";
        return false;
    }
    std::string script = R"JS((function(){try{
var want=__WANT__;
var href=document.location.href||'';
var p=document.querySelector('#movie_player');
var data=(p&&p.getVideoData)?p.getVideoData():null;
var vid=(data&&data.video_id)||((href.match(/[?&]v=([^&]+)/)||[])[1]||'');
var queue=p?.getPlaylistId?.()||data?.list;
var list=(typeof queue==='string'&&queue)||((href.match(/[?&]list=([^&]+)/)||[])[1]||'');
var state=(p&&p.getPlayerState)?p.getPlayerState():99;
var links=document.querySelectorAll('a[href*="v="]');
var rows=0,member=false,first='';
for(var i=0;i<links.length;i++){
  var h=links[i].getAttribute('href')||'';
  if(new URL(links[i].href).searchParams.get('list')!==want)continue;
  if(!(links[i].offsetWidth||links[i].offsetHeight))continue;
  rows++;
  var m=h.match(/[?&]v=([^&]+)/);
  if(!first&&m)first=m[1];
  if(m&&m[1]===vid)member=true;
}
var playing=state===1;
var address=new URL(href);
// The watch page can show a different first recommendation after navigation.
// Confirm its actual queue and playing video instead of comparing it to that link.
var watch=address.pathname==='/watch'&&address.searchParams.get('list')===want&&
    address.searchParams.get('v')===vid&&list===want;
if(watch&&p?.classList?.contains('ad-showing')){
  // A break can span several media files. Only renew the startup timeout
  // when a real clock advances, never from the ad-showing class alone.
  var ad=[...p.querySelectorAll('video')].find(v=>!v.paused&&!v.ended&&v.readyState>0);
  if(!ad)return 'preroll-idle';
  var last=window.__eimPreroll;
  window.__eimPreroll={video:ad,time:ad.currentTime};
  return last&&last.video===ad&&ad.currentTime>last.time?'preroll':'preroll-idle';
}
if(playing&&watch&&data?.video_id)return 'done';
var proven=list===want&&((data&&data.list===want)||member||
    (address.pathname==='/watch'&&address.searchParams.get('v')===vid));
var clicked=window.__eimClickedFor===want;
var hp=document.querySelector('ytmusic-responsive-header-renderer ytmusic-play-button-renderer,ytmusic-editable-playlist-detail-header-renderer ytmusic-play-button-renderer');
// Already playing the requested list with no playlist control on the page (a
// reloaded watch page): accept it, since there is nothing else to press.
if(!clicked&&playing&&vid&&proven&&!hp)return 'done';
// A selection always starts the list itself, even when its last track is
// already playing. The guide rail's play button is a different control and
// only toggles the old queue, so it is never used here.
if(!watch&&!clicked&&rows>0){
  if(hp&&hp.click){
    window.__eimClickedFor=want;
    window.__eimBeforeVid=vid;
    window.__eimClickAt=Date.now();
    (hp.querySelector('button')||hp).click();
    return 'header';
  }
  if(first){
    window.__eimClickedFor=want;
    window.__eimBeforeVid=vid;
    window.__eimRowTried=want;
    for(var j=0;j<links.length;j++){
      if(new URL(links[j].href).searchParams.get('list')===want&&(links[j].offsetWidth||links[j].offsetHeight)){
        links[j].click();
        return 'row';
      }
    }
  }
}
var moved=!!(vid&&((window.__eimBeforeVid&&vid!==window.__eimBeforeVid)||(first&&vid===first)));
// One fallback if the header control did not take: press the first row of the
// requested list. Never repeat it, so a slow page cannot be re-triggered.
if(!watch&&clicked&&!moved&&rows>0&&first&&window.__eimRowTried!==want&&Date.now()-(window.__eimClickAt||0)>2500){
  window.__eimRowTried=want;
  for(var k=0;k<links.length;k++){
    if(new URL(links[k].href).searchParams.get('list')===want&&(links[k].offsetWidth||links[k].offsetHeight)){
      links[k].click();
      return 'row';
    }
  }
}
if(playing&&vid&&proven&&(clicked?moved:(!hp)))
  return 'done';
if(vid&&proven&&p&&p.playVideo&&(state===2||state===-1||state===5)){
  // A freshly loaded YouTube watch page can be cued or unstarted. Give
  // it a user-initiated start without repeatedly resetting a buffering page.
  if(Date.now()-(window.__eimResumeAt||0)>2500){
    window.__eimResumeAt=Date.now();
    p.playVideo();
    return 'resume';
  }
}
return 'wait';
}catch(e){return 'error';}})())JS";
    const std::string want = cdp::jsonString(playlist.id);
    const auto at = script.find("__WANT__");
    if (at != std::string::npos) script.replace(at, 8, want);
    const std::wstring expression(script.begin(), script.end());
    // A cold, software-rendered YouTube Music page can still be building its
    // playlist header after the first document load. Keep pressing for long
    // enough to cover that (the page already says Starting player...), but
    // never wait forever on a page that will not produce a player.
    const auto start = GetTickCount64();
    auto deadline = start + 30000;
    int polls = 0;
    while (GetTickCount64() < deadline) {
        if (superseded(version)) return false;
        std::wstring result, error;
        {
            std::lock_guard<std::recursive_mutex> operation(operationGate);
            if (superseded(version)) return false;
            applyPendingPaneVisibility();
            std::lock_guard<std::mutex> lock(cdpGate());
            if (!currentSession.isOpen()) return false;
            if (!currentSession.evaluate(expression, &result, error, 2500)) {
                trace((L"playlist.evalfail " + error).c_str());
            }
        }
        if (++polls == 1) trace(L"playlist.poll");
        prerollActive = result == L"preroll" || result == L"preroll-idle";
        if (result == L"preroll") deadline = std::min(start + 300000, GetTickCount64() + 30000);
        if (result == L"done") {
            trace(L"playlist.playing");
            return true;
        }
        if (result == L"error") trace(L"playlist.error");
        if (waitForSwitchChange(version, std::chrono::milliseconds(200))) return false;
    }
    trace(L"playlist.timeout");
    if (detail)
        *detail = L"The playlist opened but no track started. Try again.";
    return false;
}

void performOpen(const Request& request, int version) {
    trace(L"switch.begin");
    std::unique_lock<std::recursive_mutex> operation(operationGate);
    struct PendingClear {
        int version;
        ~PendingClear() {
            std::lock_guard<std::mutex> lock(queueGate);
            if (version == queueVersion) playbackPendingFlag = false;
        }
    } pendingClear{version};
    if (superseded(version)) return;
    std::wstring error;
    // The local decoder also persists these preferences. Re-read them under
    // the browser operation lock before creating the next page script.
    const auto saved = loadSettings();
    currentSettings.volume = saved.volume;
    currentSettings.shuffle = saved.shuffle;
    currentSettings.loop = saved.loop;
    holdPlaybackAudio = request.fromLocal;
    // Playback belongs behind the island's page. The pane button and the
    // sign-in rows are the only paths that show the browser.
    const bool keepShown = publishedPaneVisible && currentPane.alive() && currentSession.isOpen();
    if (!keepShown && !ensurePane(request.mute, error, false)) {
        switchError(version, error.empty() ? L"The player could not start." : error);
        return;
    }
    trace(L"switch.pane");
    if (superseded(version)) return;
    if (request.fromLocal && !armDocumentScript(true)) {
        switchError(version,L"Could not prepare the browser player.");
        return;
    }
    // A pane created hidden has never been shown to Chromium, and its media
    // pipeline stays uninitialized: the playlist header can be pressed but the
    // video never buffers. Show the pane as an effectively transparent layered
    // window for the switch, then hide it again below.
    struct WarmGuard {
        Pane& pane;
        bool active{true};
        void finish() {
            if (!active) return;
            active = false;
            pane.endMediaWarmUp();
        }
        ~WarmGuard() { finish(); }
    } warmGuard{currentPane};
    const bool warmup = currentPane.beginMediaWarmUp();
    if (warmup) {
        operation.unlock();
        waitForSwitchChange(version, std::chrono::milliseconds(1000));
        operation.lock();
    }
    if (superseded(version)) return;
    const std::wstring url = library::urlFor(request.playlist);
    {
        trace(L"switch.gate");
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) {
            switchError(version, L"The player did not connect.");
            return;
        }
        if (superseded(version)) return;
        if (!replacePage(url, error) && !superseded(version))
            currentSession.navigate(url, error, 2500);
    }
    if (superseded(version)) return;
    // The new-document script restores volume as the media element appears.
    // Start looking for the playlist immediately, then verify its volume below.
    operation.unlock();
    trace(L"switch.startlist");
    std::wstring playbackDetail;
    const bool playlistStarted = startPlaylist(request.playlist, version, &playbackDetail);
    operation.lock();
    if (!playlistStarted && !superseded(version)) {
        switchError(version, playbackDetail.empty()
                                  ? L"The selected playlist did not start. Check that YouTube Music is still signed in."
                                  : playbackDetail);
    }
    if (superseded(version)) return;
    if (playlistStarted) {
        saveLastPlaylist(request.playlist.id);
        std::lock_guard<std::mutex> lock(queueGate);
        if (version == queueVersion) playbackStartedFlag = true;
    }
    // The player exists once a list has started. Settle the volume again here,
    // so a document that was still loading before the press cannot play its
    // first track silently.
    settlePlayerVolume();
    if (playlistStarted && request.fromLocal) warmGuard.active = false;
    else {
        trace(L"switch.hide");
        warmGuard.finish();
    }
    trace(L"switch.end");
}

void queueWorker(void (*open)(const Request&, int)) {
    for (;;) {
        Request request;
        int version = 0;
        {
            std::unique_lock<std::mutex> lock(queueGate);
            queueWake.wait(lock, [] { return pendingValid || queueStop; });
            if (queueStop) return;
            // Let a burst of row selections settle before touching Brave.
            version = queueVersion;
            if (queueWake.wait_for(lock, std::chrono::milliseconds(180),
                                   [&] { return queueStop || queueVersion != version; })) continue;
            request = pending;
            pendingValid = false;
        }
        open(request, version);
    }
}

} // namespace

void playPlaylistAsync(const Playlist& playlist, bool mute, bool fromLocal) {
    {
        std::lock_guard<std::mutex> lock(queueGate);
        if (queueStop) return;
        rememberPlaybackError({});
        playbackStartedFlag = false;
        prerollActive = false;
        playbackPendingFlag = true;
        pending.playlist = playlist;
        pending.mute = mute;
        pending.fromLocal = fromLocal;
        pendingValid = true;
        ++queueVersion;
        if (!playlistWorker.joinable()) playlistWorker = std::thread(queueWorker, performOpen);
    }
    queueWake.notify_all();
}

void cancelPlaylistSwitches() {
    {
        std::lock_guard<std::mutex> lock(queueGate);
        ++queueVersion;
        pendingValid = false;
        playbackPendingFlag = false;
        rememberPlaybackError({});
    }
    queueWake.notify_all();
}

void stopPlaylistWorker() {
    {
        std::lock_guard<std::mutex> lock(queueGate);
        queueStop = true;
        ++queueVersion;
        pendingValid = false;
        playbackPendingFlag = false;
    }
    queueWake.notify_one();
    if (playlistWorker.joinable()) {
        // The worker may be finishing a synchronous window call to our pane
        // strip. Service sent messages while the UI thread waits for it.
        HANDLE thread = playlistWorker.native_handle();
        while (MsgWaitForMultipleObjects(1, &thread, FALSE, INFINITE, QS_SENDMESSAGE) == WAIT_OBJECT_0 + 1) {
            MSG msg{};
            PeekMessageW(&msg, nullptr, WM_NULL, WM_NULL, PM_NOREMOVE);
        }
        playlistWorker.join();
    }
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
        pendingValid = false;
        playbackPendingFlag = true;
        ++queueVersion;
        version = queueVersion;
    }
    performOpen(request, version);
}

void maintainSession() {
    const unsigned long long operationStart = operationStarted.load();
    if (!operationStart || operationStart == 1) return;
    if (GetTickCount64() - operationStart < OperationDeadlineMs) return;
    // Pane replacement and reconnect own this gate while changing both the
    // socket and its document-script registration. Never close a newer session
    // on the strength of a timeout sampled from an earlier switch.
    std::unique_lock<std::recursive_mutex> operation(operationGate, std::try_to_lock);
    if (!operation.owns_lock() || operationStarted.load() != operationStart) return;
    operationStarted = 0;
    // The page stopped answering. Dropping the socket ends the blocked call and
    // the next switch reconnects; a stuck click is worse than a reconnect.
    documentArmed = false;
    documentScriptId.clear();
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        currentSession.close();
    }
}

bool openUrl(const std::wstring& url, bool mute, bool show, std::wstring* errorOut) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::wstring error;
    if (!ensurePane(mute, error, show)) {
        if (errorOut) *errorOut = error.empty() ? L"The browser could not start." : error;
        return false;
    }
    operationStarted = GetTickCount64() + 1;
    struct ClearOperation {
        ~ClearOperation() { operationStarted = 0; }
    } clearOperation;
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) {
            if (errorOut) *errorOut = L"The browser did not connect.";
            return false;
        }
        if (!currentSession.navigate(url, error, 15000)) {
            if (errorOut) *errorOut = error.empty() ? L"The sign-in page did not load." : error;
            return false;
        }
    }
    if (show) {
        // The sign-in form needs a readable window; the ordinary player pane
        // stays hidden behind the island.
        if (!currentPane.showForSignIn()) {
            if (errorOut) *errorOut = L"The sign-in window did not appear.";
            return false;
        }
    }
    return true;
}

} // namespace runtime
} // namespace music
