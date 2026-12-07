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
    wchar_t prefs[128]{};
    swprintf_s(prefs, L"window.__eimPrefs={shuffle:%d,loop:%d};", currentSettings.shuffle ? 1 : 0,
               currentSettings.loop);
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
              L"var v=document.querySelector('video');"
              L"if(state===1||(v&&v.currentTime>0.5)){started=true;}"
              L"if(started||attempts>28){clearInterval(timer);return;}"
              // A playlist row opens the playlist page, not a watch page. That
              // page has a player with no selected video, so playVideo() alone
              // does nothing; click the first row instead. On a watch page keep
              // pressing the player's own play control.
              L"var href=document.location.href;"
              L"var watching=href.indexOf('/watch')>=0&&href.indexOf('v=')>=0;"
              L"if(watching&&p&&p.playVideo){p.playVideo();return;}"
              // YouTube's playlist page also has a page-level #play-pause-button,
              // but it has no selected video; only YouTube Music gets that
              // button, while YouTube goes on to the playlist row links.
              L"var b=document.querySelector('ytmusic-play-button-renderer,#play-pause-button');"
              L"if(href.indexOf('music.youtube.com')>=0&&b&&b.click){b.click();return;}"
              // YouTube's playlist page now renders rows as yt-lockup-view-model;
              // the old ytd-playlist-video-renderer selector finds nothing there.
              // Its first visible watch link is the Play all link, which starts
              // the first video. Keep the old selectors for pages still on that
              // markup, and pick a visible generic watch link as the fallback.
              L"var n=document.querySelector('ytd-playlist-video-renderer a#thumbnail,a#video-title-link,a#video-title');"
              L"if(!n){var links=document.querySelectorAll('a[href*=\"/watch?v=\"]');"
              L"for(var i=0;i<links.length;i++){if(links[i].offsetWidth||links[i].offsetHeight){n=links[i];break;}}}"
              L"if(n){n.click();return;}"
              L"if(p&&p.playVideo){p.playVideo();return;}"
              L"if(v&&v.play){var r=v.play();if(r&&r.catch)r.catch(function(){});}"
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
constexpr unsigned long long OperationDeadlineMs = 20000;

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
        "{\"source\":" + cdp::jsonString(documentScriptSource()) + ",\"runImmediately\":true}";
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
            if (show) currentPane.show(true); else currentPane.hide();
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
                if (show) currentPane.show(true); else currentPane.hide();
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
                if (show) currentPane.show(true); else currentPane.hide();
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
    if (show) currentPane.show(true); else currentPane.hide();
    refreshFilters();
    return true;
}

bool paneAlive() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    return currentPane.alive();
}

bool paneVisible() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    return currentPane.alive() && currentPane.visible();
}

void showPane() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    currentPane.show(true);
}

void hidePane() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    currentPane.hide();
}

void maintainPane() {
    std::lock_guard<std::recursive_mutex> operation(operationGate);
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
    documentArmed = false;
    documentScriptId.clear();
    currentSession.close();
    currentPane.shutdown(how);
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
    L"var known=(bar&&typeof bar.shuffleOn!=='undefined')||(p&&(p.getShuffle||p.setLoopVideo));"
    L"return s+'|'+l+'|'+(known?'1':'0');})()";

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
    if (fields.size() < 3 || fields[2] != L"1") return flags;
    flags.valid = true;
    flags.shuffle = fields[0] == L"1";
    flags.loop = _wtoi(fields[1].c_str());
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

void performOpen(const Request& request, int version) {
    trace(L"switch.begin");
    std::lock_guard<std::recursive_mutex> operation(operationGate);
    std::wstring error;
    // Playback belongs behind the island's page. The pane button and the
    // sign-in rows are the only paths that show the browser.
    if (!ensurePane(request.mute, error, false)) return;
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
        }
    }
    if (superseded(version)) return;
    trace(L"switch.hide");
    currentPane.hide();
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
    documentArmed = false;
    documentScriptId.clear();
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
