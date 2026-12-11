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
    source += L"(function(){try{";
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
    // Applied once, by counted presses, never re-checked: the page reports these
    // values a moment after a press, so a correcting loop would press a second
    // time and undo itself. The click counts are what make it deterministic.
    source += L"var ptries=0,applied=false;var pt=setInterval(function(){try{ptries++;"
              L"if(applied||window.__eimBusy||Date.now()<(window.__eimBusyUntil||0)){"
              L"if(applied)clearInterval(pt);return;}"
              L"var v=document.querySelector('video');"
              L"if(!v||v.paused||v.currentTime<0.5){if(ptries>40)clearInterval(pt);return;}"
              L"var prefs=window.__eimPrefs||{shuffle:0,loop:0};"
              L"var bar=document.querySelector('ytmusic-player-bar');var seen=false;"
              L"if(bar&&typeof bar.shuffleOn!=='undefined'){seen=true;"
              L"if(prefs.shuffle!==!!bar.shuffleOn){"
              L"var sh=bar.querySelector('yt-icon-button.shuffle');if(sh)sh.click();}}"
              L"if(bar&&bar.repeatMode){seen=true;var m=String(bar.repeatMode).toLowerCase();"
              L"var cur=(m==='one')?2:((m==='all')?1:0);var steps=(prefs.loop-cur+3)%3;"
              L"var rp=bar.querySelector('yt-icon-button.repeat');"
              L"if(rp&&steps>0){(function step(i){if(i>=steps)return;"
              L"setTimeout(function(){(rp.querySelector('button')||rp).click();step(i+1);},"
              L"i===0?0:700);})(0);}}"
              L"if(seen){applied=true;clearInterval(pt);}"
              L"else if(ptries>30){clearInterval(pt);}"
              L"}catch(e){}},600);";
    source += L"var attempts=0,started=false;"
              L"var timer=setInterval(function(){try{attempts++;"
              L"var p=document.querySelector('#movie_player');"
              L"var state=(p&&p.getPlayerState)?p.getPlayerState():99;"
              L"var vol=typeof window.__eimVolume==='number'?window.__eimVolume:-1;"
              L"if(vol>=0&&p&&p.setVolume&&!window.__eimVolumeApplied){try{"
              // Unmute first: on this player unmute restores its old 5 percent,
              // so calling it after the set would undo a lower saved volume.
              L"if(vol>0&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();"
              L"p.setVolume(vol);"
              L"if(typeof p.getVolume!=='function'||Math.abs(p.getVolume()-vol)<1)window.__eimVolumeApplied=1;}catch(e){}}"
              L"if(vol>=0&&!window.__eimVolumeApplied&&!window.__eimVolumeFallback&&attempts>=8){"
              L"try{var slider=document.querySelector('ytmusic-player-bar #volume-slider,ytmusic-player-bar .volume-slider,#volume-slider');"
              L"if(slider){if(vol>0&&p&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();slider.value=vol;slider.dispatchEvent(new Event('input',{bubbles:true}));"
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
    std::wstring source = prefs;
    source += L"try{var add=EventTarget.prototype.addEventListener;"
              L"EventTarget.prototype.addEventListener=function(t,f,o){"
              L"if(t==='beforeunload')return;return add.call(this,t,f,o);};"
              L"try{Object.defineProperty(window,'onbeforeunload',{configurable:true,"
              L"get:function(){return null;},set:function(){}});}catch(e){}"
              L"}catch(e){}";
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
cdp::Session& session() { return currentSession; }

bool playbackPending() { return playbackPendingFlag.load(); }

std::wstring takePlaybackError() {
    std::lock_guard<std::mutex> lock(playbackErrorGate);
    std::wstring text = std::move(playbackError);
    playbackError.clear();
    return text;
}

std::wstring authMarker() {
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) return L"unknown";
    return library::authMarker(currentSession);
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
        publishedPaneVisible = currentPane.show(true);
    } else {
        currentPane.hide();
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
    pendingPaneVisibility = -1;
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
                currentPane.setManualOffset(currentSettings.paneOffsetX, currentSettings.paneOffsetY);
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
    options.offsetX = currentSettings.paneOffsetX;
    options.offsetY = currentSettings.paneOffsetY;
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
        currentSettings.debugPort = port;
        currentSettings.panePid = currentPane.pid();
        saveSettings(currentSettings);
    }
    publishPaneTransition(show);
    refreshFilters();
    return true;
}

void applyPendingPaneVisibility() {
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
    documentArmed = false;
    documentScriptId.clear();
    currentSession.close();
    currentPane.shutdown(how);
    publishedPaneAlive = false;
    publishedPaneVisible = false;
    pendingPaneVisibility = -1;
    started = false;
}

void detachPane() {
    // Island exit, not a stop: the pane's page keeps playing and PanePid stays
    // in music.ini so the next island process attaches to it. Wait for any
    // playlist switch that is mid-navigation, then drop only our handles.
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::lock_guard<std::mutex> gate(cdpGate());
    documentArmed = false;
    documentScriptId.clear();
    currentSession.close();
    currentPane.detach();
    publishedPaneAlive = false;
    publishedPaneVisible = false;
    pendingPaneVisibility = -1;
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
// The player's own state, read from the player bar the site keeps it in.
// `shuffleOn` and `repeatMode` are YT Music's own properties, not our guess: the
// bar's shuffle/repeat buttons only carry a title, and their inner button
// ignores a click, so the property is both the read and the thing we compare to.
const wchar_t* flagsScript =
    L"(function(){var bar=document.querySelector('ytmusic-player-bar');"
    L"var p=document.querySelector('#movie_player');var s='?',l='?';"
    L"if(bar&&typeof bar.shuffleOn!=='undefined'){s=bar.shuffleOn?'1':'0';}"
    L"if(bar&&bar.repeatMode){var m=String(bar.repeatMode).toLowerCase();"
    L"l=(m==='one')?'2':((m==='all')?'1':'0');}"
    L"if(s==='?'&&p&&p.getShuffle){s=p.getShuffle()?'1':'0';}"
    L"if(l==='?'&&p&&p.getLoopVideo){l=p.getLoopVideo()?'2':'0';}"
    L"var vol=(p&&p.getVolume)?Math.round(p.getVolume()):-1;"
    L"var v=document.querySelector('video');"
    L"var muted=(p&&p.isMuted)?(p.isMuted()?'1':'0'):((v&&v.muted)?'1':'0');"
    L"var known=(bar&&typeof bar.shuffleOn!=='undefined')||(p&&(p.getShuffle||p.setLoopVideo));"
    L"return s+'|'+l+'|'+(known?'1':'0')+'|'+vol+'|'+muted;})()";

// Clicking the yt-icon-button itself is what the site listens to; its inner
// button does nothing for shuffle.
const wchar_t* shuffleScript =
    L"(function(){window.__eimBusy=1;"
    L"var sh=document.querySelector('ytmusic-player-bar yt-icon-button.shuffle');"
    L"if(sh){sh.click();return 'click';}"
    L"var p=document.querySelector('#movie_player');"
    L"if(p&&p.getShuffle&&p.setShuffle){p.setShuffle(!p.getShuffle());return 'api';}"
    L"return 'none';})()";

// One click is one step of the site's own cycle: off -> repeat all -> repeat one.
const wchar_t* loopScript =
    L"(function(){window.__eimBusy=1;"
    L"var rp=document.querySelector('ytmusic-player-bar yt-icon-button.repeat');"
    L"if(rp){(rp.querySelector('button')||rp).click();return 'click';}"
    L"var p=document.querySelector('#movie_player');"
    L"if(p&&p.setLoopVideo){p.setLoopVideo(!p.getLoopVideo());return 'api';}"
    L"return 'none';})()";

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

namespace {

PlayerFlags readFlags(bool blocking) {
    PlayerFlags flags;
    std::unique_lock<std::mutex> gate(cdpGate(), std::defer_lock);
    if (blocking) gate.lock();
    else if (!gate.try_lock()) return flags;
    if (!currentSession.isOpen()) return flags;
    std::wstring text, error;
    if (!currentSession.evaluate(flagsScript, &text, error, 2500)) return flags;
    auto fields = splitOn(text, L'|');
    if (fields.size() < 4 || fields[2] != L"1") return flags;
    flags.valid = true;
    flags.shuffle = fields[0] == L"1";
    flags.loop = _wtoi(fields[1].c_str());
    flags.volume = _wtoi(fields[3].c_str());
    flags.muted = fields.size() > 4 && fields[4] == L"1";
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
    // Tell the page that is already up, too, or the interval it is running
    // would still be enforcing the state from before the click.
    if (currentSession.isOpen()) {
        wchar_t live[192]{};
        // Quiet for a moment afterwards: the site applies the click on its own
        // tick, and correcting against a half-applied state would undo it.
        swprintf_s(live,
                   L"(function(){window.__eimPrefs={shuffle:%d,loop:%d};window.__eimBusy=0;"
                   L"window.__eimBusyUntil=Date.now()+2500;})()",
                   currentSettings.shuffle ? 1 : 0, currentSettings.loop);
        std::wstring result, error;
        std::lock_guard<std::mutex> lock(cdpGate());
        currentSession.evaluate(live, &result, error, 2000);
    }
}

// The page applies a click on its own tick, so the state comes back a moment
// later. Waiting for it to actually move is what keeps the saved value honest:
// persist too early and the document script would see a mismatch and undo it.
PlayerFlags settle(const PlayerFlags& before) {
    const ULONGLONG deadline = GetTickCount64() + 3000;
    for (;;) {
        PlayerFlags flags = readFlags(true);
        if (flags.valid && (flags.shuffle != before.shuffle || flags.loop != before.loop)) return flags;
        if (GetTickCount64() >= deadline) return flags;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
}

} // namespace

PlayerFlags playerFlags() { return readFlags(false); }

bool toggleShuffle(std::wstring& note) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    const PlayerFlags before = readFlags(true);
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) {
            note = L"The pane is not running.";
            return false;
        }
        std::wstring result, error;
        if (!currentSession.evaluate(shuffleScript, &result, error, 4000)) {
            note = L"The pane did not answer.";
            return false;
        }
        if (result == L"none") {
            note = L"This page has no shuffle control.";
            return false;
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    PlayerFlags flags = settle(before);
    if (flags.valid) {
        currentSettings.shuffle = flags.shuffle;
        persistFlags();
        note = flags.shuffle ? L"Shuffle on" : L"Shuffle off";
    } else {
        note = L"Shuffle sent; the player did not report back.";
    }
    return true;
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

void rearmDocumentScript() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    // New documents get the volume through their setup script. The page that is
    // already open gets only its variables: the volume itself was applied above.
    armDocumentScript(true);
}

void trimMemory() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) return;
    std::wstring error;
    if (currentSession.call(L"Memory.simulatePressureNotification", L"{\"level\":\"critical\"}",
                            nullptr, error, 3000))
        trace(L"memory.pressure");
}

bool reloadPlayer(std::wstring& error) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    if (currentPane.alive() && currentPane.visible()) {
        error = L"The player is visible.";
        return false;
    }
    std::lock_guard<std::mutex> lock(cdpGate());
    if (!currentSession.isOpen()) {
        error = L"The pane is not connected.";
        return false;
    }
    // Page.reload is the quiet path: same document URL, same profile, no new
    // history entry and no beforeunload prompt (the document script removes it).
    if (!currentSession.call(L"Page.reload", L"{\"ignoreCache\":false}", nullptr, error, 5000))
        return false;
    trace(L"memory.reload");
    return true;
}

bool cycleLoop(std::wstring& note) {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    const PlayerFlags before = readFlags(true);
    {
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) {
            note = L"The pane is not running.";
            return false;
        }
        std::wstring result, error;
        if (!currentSession.evaluate(loopScript, &result, error, 4000)) {
            note = L"The pane did not answer.";
            return false;
        }
        if (result == L"none") {
            note = L"This page has no repeat control.";
            return false;
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    PlayerFlags flags = settle(before);
    if (flags.valid) {
        currentSettings.loop = flags.loop;
        persistFlags();
        note = flags.loop == 2 ? L"Repeat one" : (flags.loop == 1 ? L"Repeat all" : L"Repeat off");
    } else {
        note = L"Repeat sent; the player did not report back.";
    }
    return true;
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
    // Quiet: without a user gesture Chromium does not treat this as a
    // user-initiated navigation, which is half of why the prompt appeared.
    return currentSession.evaluateQuiet(expression, &result, error, 5000) && result == L"go";
}

std::vector<std::wstring> fields(const std::wstring& value) {
    std::vector<std::wstring> out;
    size_t start = 0;
    for (;;) {
        const size_t at = value.find(L'|', start);
        if (at == std::wstring::npos) {
            out.push_back(value.substr(start));
            return out;
        }
        out.push_back(value.substr(start, at - start));
        start = at + 1;
    }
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
var list=(data&&data.list)||((href.match(/[?&]list=([^&]+)/)||[])[1]||'');
var state=(p&&p.getPlayerState)?p.getPlayerState():99;
var title=((data&&data.title)||'').split('|').join(' ').split(String.fromCharCode(13)).join(' ').split(String.fromCharCode(10)).join(' ').slice(0,120);
var links=document.querySelectorAll('a[href*="v="]');
var rows=0,member=false,first='';
for(var i=0;i<links.length;i++){
  var h=links[i].getAttribute('href')||'';
  if(h.indexOf('list='+want)<0)continue;
  if(!(links[i].offsetWidth||links[i].offsetHeight))continue;
  rows++;
  var m=h.match(/[?&]v=([^&]+)/);
  if(!first&&m)first=m[1];
  if(m&&m[1]===vid)member=true;
}
var playing=state===1;
var clicked=window.__eimClickedFor===want;
var hp=document.querySelector('ytmusic-responsive-header-renderer ytmusic-play-button-renderer,ytmusic-editable-playlist-detail-header-renderer ytmusic-play-button-renderer');
// Already playing the requested list with no playlist control on the page (a
// reloaded watch page): accept it, since there is nothing else to press.
if(!clicked&&playing&&vid&&list===want&&!hp)return 'done|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+member;
// A selection always starts the list itself, even when its last track is
// already playing. The guide rail's play button is a different control and
// only toggles the old queue, so it is never used here.
if(!clicked&&rows>0){
  if(hp&&hp.click){
    window.__eimClickedFor=want;
    window.__eimBeforeVid=vid;
    window.__eimClickAt=Date.now();
    var aria=hp.getAttribute('aria-label')||'';
    (hp.querySelector('button')||hp).click();
    return 'header|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+aria;
  }
  if(first){
    window.__eimClickedFor=want;
    window.__eimBeforeVid=vid;
    for(var j=0;j<links.length;j++){
      var hh=links[j].getAttribute('href')||'';
      if(hh.indexOf('list='+want)>=0&&(links[j].offsetWidth||links[j].offsetHeight)){
        links[j].click();
        return 'row|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+first;
      }
    }
  }
}
var moved=!!(vid&&((window.__eimBeforeVid&&vid!==window.__eimBeforeVid)||(first&&vid===first)));
// One fallback if the header control did not take: press the first row of the
// requested list. Never repeat it, so a slow page cannot be re-triggered.
if(clicked&&!moved&&rows>0&&first&&window.__eimRowTried!==want&&Date.now()-(window.__eimClickAt||0)>2500){
  window.__eimRowTried=want;
  for(var k=0;k<links.length;k++){
    var hk=links[k].getAttribute('href')||'';
    if(hk.indexOf('list='+want)>=0&&(links[k].offsetWidth||links[k].offsetHeight)){
      links[k].click();
      return 'row|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+first;
    }
  }
}
if(playing&&vid&&list===want&&(clicked?moved:(!hp)))
  return 'done|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+member;
if(vid&&list===want&&state===2&&p&&p.playVideo){p.playVideo();return 'resume|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+member;}
return 'wait|'+vid+'|'+list+'|'+rows+'|'+title+'|'+first+'|'+(clicked?1:0);
}catch(e){return 'error|'+String((e&&e.message)||e).split('|').join(' ');}})())JS";
    const std::string want = cdp::jsonString(playlist.id);
    const auto at = script.find("__WANT__");
    if (at != std::string::npos) script.replace(at, 8, want);
    const std::wstring expression(script.begin(), script.end());
    // A cold, software-rendered YouTube Music page can still be building its
    // playlist header after the first document load. Keep pressing for long
    // enough to cover that (the page already says Starting player...), but
    // never wait forever on a page that will not produce a player.
    const unsigned long long deadline = GetTickCount64() + 30000;
    std::wstring firstRow;
    int polls = 0;
    while (GetTickCount64() < deadline) {
        if (superseded(version)) return false;
        std::wstring result, error;
        {
            std::lock_guard<std::mutex> lock(cdpGate());
            if (!currentSession.isOpen()) return false;
            if (!currentSession.evaluate(expression, &result, error, 2500)) {
                trace((L"playlist.evalfail " + error).c_str());
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                continue;
            }
        }
        if (++polls == 1)
            trace((L"playlist.poll " + result.substr(0, 160)).c_str());
        const auto f = fields(result);
        if (!f.empty() && (f[0] == L"header" || f[0] == L"row") && f.size() > 5)
            firstRow = f[5];
        if (!f.empty() && f[0] == L"done") {
            const std::wstring line = L"playlist.playing vid=" + (f.size() > 1 ? f[1] : L"") +
                                      L" list=" + (f.size() > 2 ? f[2] : L"") +
                                      L" first=" + firstRow +
                                      L" rows=" + (f.size() > 3 ? f[3] : L"");
            trace(line.c_str());
            return true;
        }
        if (!f.empty() && f[0] == L"error") {
            trace((L"playlist.error " + (f.size() > 1 ? f[1] : L"")).c_str());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }
    trace(L"playlist.timeout");
    if (detail)
        *detail = L"The playlist page opened but did not start a member track (30 s timeout).";
    return false;
}

void performOpen(const Request& request, int version) {
    trace(L"switch.begin");
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    struct PendingClear {
        ~PendingClear() { playbackPendingFlag = false; }
    } pendingClear;
    std::wstring error;
    // Playback belongs behind the island's page. The pane button and the
    // sign-in rows are the only paths that show the browser.
    if (!ensurePane(request.mute, error, false)) {
        rememberPlaybackError(error.empty() ? L"The player could not start." : error);
        return;
    }
    trace(L"switch.pane");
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
            pane.hide();
            pane.endMediaWarmUp();
        }
        ~WarmGuard() { finish(); }
    } warmGuard{currentPane};
    const bool warmup = currentPane.beginMediaWarmUp();
    if (warmup) std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    // A warm pane may have been left at a different page volume; apply the
    // saved value before pressing play. A cold document receives the same value
    // from the new-document script before its first playback starts.
    if (currentSettings.volume >= 0) {
        int actual = -1;
        std::wstring note;
        setPlayerVolume(currentSettings.volume, actual, note);
    }
    operationStarted = GetTickCount64() + 1;
    struct ClearOperation {
        ~ClearOperation() { operationStarted = 0; }
    } clearOperation;
    const std::wstring url = library::urlFor(request.playlist);
    {
        trace(L"switch.gate");
        std::lock_guard<std::mutex> lock(cdpGate());
        if (!currentSession.isOpen()) {
            rememberPlaybackError(L"The player did not connect.");
            return;
        }
        std::wstring current;
        const bool elsewhere = !currentSession.evaluate(L"document.location.href", &current, error, 3000) ||
                               current != url;
        trace(elsewhere ? L"switch.elsewhere" : L"switch.samepage");
        if (elsewhere) {
            // A document loaded before the pane's script existed can still carry
            // a handler; clearing it is what makes the switch silent either way.
            std::wstring scratch;
            currentSession.evaluateQuiet(
                L"(function(){try{window.onbeforeunload=null;}catch(e){}return 'ok';})()", &scratch,
                error, 2000);
            if (legacyNavigate()) {
                currentSession.navigate(url, error, 15000);
            } else if (!replacePage(url, error)) {
                currentSession.navigate(url, error, 15000);
            }
            trace(L"switch.navigated");
            // Give the new document a chance to install and its page script a
            // first chance to press the list before the driver acts.
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
        }
    }
    if (superseded(version)) return;
    // The document that just loaded may have come back at YouTube's own
    // remembered volume. Settle it before pressing play, so the first track is
    // audible even when the page was effectively silent.
    settlePlayerVolume();
    trace(L"switch.startlist");
    std::wstring playbackDetail;
    const bool playlistStarted = startPlaylist(request.playlist, version, &playbackDetail);
    if (!playlistStarted && !superseded(version)) {
        rememberPlaybackError(playbackDetail.empty()
                                  ? L"The selected playlist did not start. Check that YouTube Music is still signed in."
                                  : playbackDetail);
    }
    if (superseded(version)) return;
    // The player exists once a list has started. Settle the volume again here,
    // so a document that was still loading before the press cannot play its
    // first track silently.
    settlePlayerVolume();
    trace(L"switch.hide");
    warmGuard.finish();
    // The page has just swapped documents; nudge Chromium to release caches from
    // the old one while the pane is behind the island.
    trimMemory();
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
    playbackPendingFlag = true;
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
    playbackPendingFlag = true;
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
    const unsigned long long operationStart = operationStarted.load();
    if (!operationStart || operationStart == 1) return;
    if (GetTickCount64() - operationStart < OperationDeadlineMs) return;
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
