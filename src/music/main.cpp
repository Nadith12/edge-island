// Edge Island Music — stage 1 entry point.
#include "music.h"
#include "panel.h"
#include "text.h"

#include <gdiplus.h>
#include <psapi.h>
#include <shellapi.h>

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

using namespace Gdiplus;

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")

namespace {

constexpr UINT ShowPanel = WM_APP + 9;

FILE* g_log{};

void log(const wchar_t* format, ...) {
    if (!g_log) return;
    va_list args;
    va_start(args, format);
    vfwprintf(g_log, format, args);
    va_end(args);
    fputc('\n', g_log);
    fflush(g_log);
}

std::wstring measurementText(unsigned long long bytes) {
    wchar_t text[64]{};
    swprintf_s(text, L"%.0f MB", double(bytes) / (1024.0 * 1024.0));
    return text;
}

bool mutedByEnvironment() {
    wchar_t value[8]{};
    if (!GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_MUTE", value, ARRAYSIZE(value))) return false;
    return value[0] == L'1';
}

// Measured verification. Runs the same pane the panel runs, but drives it by
// state instead of by ear: memory, window visibility, process counts, the
// media session's position, and how closing actually ended.
int runSelftest(bool mute) {
    std::wstring path = music::appDataDir() + L"\\selftest.txt";
    if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) return 2;

    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    if (settings.profileDir.empty()) settings.profileDir = music::defaultProfileDir();
    settings.paneVisible = true;
    music::saveSettings(settings);

    auto install = music::detectBrave();
    log(L"brave.found=%d", install.found() ? 1 : 0);
    log(L"brave.exe=%ls", install.exe.c_str());
    log(L"brave.version=%ls", install.version.c_str());
    if (!install.found()) {
        log(L"result=brave-missing");
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    music::runtime::install() = install;

    std::wstring error;
    auto started = GetTickCount64();
    if (!music::runtime::ensurePane(mute, error, true)) {
        log(L"pane.error=%ls", error.c_str());
        log(L"result=pane-failed");
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    log(L"pane.start_ms=%llu", GetTickCount64() - started);
    log(L"pane.pid=%lu", music::runtime::pane().pid());
    log(L"pane.port=%d", music::runtime::pane().debugPort());
    log(L"pane.window=%p", (void*)music::runtime::pane().window());
    log(L"pane.profile=%ls", settings.profileDir.c_str());
    log(L"pane.muted=%d", mute ? 1 : 0);

    auto& pane = music::runtime::pane();
    auto& session = music::runtime::session();

    // 1. Empty app window.
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        session.navigate(L"about:blank", note, 8000);
    }
    Sleep(2500);
    unsigned long long empty = pane.privateBytes();
    log(L"mem.empty_private=%ls", measurementText(empty).c_str());
    log(L"mem.empty_bytes=%llu", empty);
    log(L"mem.empty_processes=%d", pane.processCount());

    // 2. Loaded, idle: the music pane itself.
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        session.navigate(L"https://music.youtube.com/", note, 12000);
    }
    Sleep(6000);
    unsigned long long idle = pane.privateBytes();
    log(L"mem.idle_private=%ls", measurementText(idle).c_str());
    log(L"mem.idle_processes=%d", pane.processCount());

    // 3. Playing. A public video, muted, so nothing is audible on this machine.
    // The pane is shown first: starting playback in a hidden window is not what
    // a person does, and Chromium may hold a new player back until it is drawn.
    pane.show(true);
    Sleep(2500);
    const wchar_t* pageProbe =
        L"(function(){var vs=Array.prototype.slice.call(document.querySelectorAll('video'));"
        L"var d=vs.map(function(v){return v.readyState+':'+(v.paused?'paused':'playing')+':'+"
        L"v.currentTime.toFixed(1)+':'+(v.error?v.error.code:'0')+':'+v.videoWidth+'x'+v.videoHeight;});"
        L"return [document.title,document.location.href,String(vs.length),d.join(','),"
        L"document.body?document.body.innerText.replace(/\\s+/g,' ').slice(0,80):''].join('|');})()";
    const wchar_t* startScript =
        L"(function(){var mm=Array.prototype.slice.call(document.querySelectorAll('video'));"
        L"if(!mm.length)return 'novideo';"
        L"if(mm[0].readyState>1&&mm[0].currentTime>0.5)return 'already';"
        L"var b=document.querySelector('#play-pause-button');"
        L"if(b&&b.click){b.click();return 'bar';}"
        L"var p=document.querySelector('#movie_player');"
        L"if(p&&p.playVideo){p.playVideo();return 'player';}"
        L"mm.sort(function(a,b){return b.clientWidth-a.clientWidth;});"
        L"var r=mm[0].play();if(r&&r.catch)r.catch(function(){});return 'video';})()";
    const wchar_t* positionScript =
        L"(function(){var vs=Array.prototype.slice.call(document.querySelectorAll('video'));"
        L"if(!vs.length)return 'novideo';vs.sort(function(a,b){return b.clientWidth-a.clientWidth;});"
        L"var v=vs[0];return (v.paused?'paused':'playing')+' '+v.currentTime.toFixed(1)+' '+v.readyState;})()";
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        const wchar_t* consentScript =
            L"(function(){var b=document.querySelector('button[aria-label*=\"Reject\"],"
            L"button[aria-label*=\"Accept\"],ytd-consent-bump-v2-lightbox button,"
            L"form[action*=\"consent\"] button');"
            L"if(!b)return 'none';var t=b.innerText||'clicked';b.click();return t;})()";
        session.navigate(L"https://music.youtube.com/watch?v=dQw4w9WgXcQ", note, 15000);
        for (int attempt = 0; attempt < 5; ++attempt) {
            std::wstring probe, scratch;
            if (session.evaluate(pageProbe, &probe, scratch, 6000)) log(L"page.t%02d=%ls", attempt, probe.c_str());
            else log(L"page.t%02d=probe-failed %ls", attempt, scratch.c_str());
            Sleep(1500);
        }
        // Google shows its consent page on a fresh profile. Click the least
        // invasive choice so the pane can be used; this is stored in our own
        // profile and is the same click a person would make.
        std::wstring consent, scratch;
        if (session.evaluate(consentScript, &consent, scratch, 6000)) log(L"page.consent=%ls", consent.c_str());
        else log(L"page.consent=probe-failed %ls", scratch.c_str());
        Sleep(2000);
        // One press, then only watch: pressing repeatedly toggles the player
        // on and off and never lets the stream buffer.
        for (int attempt = 0; attempt < 24; ++attempt) {
            std::wstring result, scratch;
            if (attempt == 0 || attempt == 10) {
                if (session.evaluate(startScript, &result, scratch, 6000))
                    log(L"play.start%02d=%ls", attempt, result.c_str());
            }
            Sleep(1000);
            std::wstring probe;
            if (session.evaluate(positionScript, &probe, scratch, 6000) && probe.rfind(L"playing", 0) == 0 &&
                probe.find(L" 0.0 ") == std::wstring::npos) {
                log(L"play.started=%ls", probe.c_str());
                break;
            }
            if (attempt == 23) {
                log(L"play.started=no %ls", probe.c_str());
                std::wstring detail;
                if (session.evaluate(
                        L"(function(){var v=document.querySelector('video');if(!v)return 'novideo';"
                        L"return 'rs='+v.readyState+' ns='+v.networkState+' err='+(v.error?v.error.code:'0')+"
                        L"' src='+(v.currentSrc||'').slice(0,40)+' btn='+(document.querySelector"
                        L"('#play-pause-button')?'yes':'no');})()",
                        &detail, scratch, 6000))
                    log(L"play.detail=%ls", detail.c_str());
            }
        }
    }
    Sleep(3000);
    // Everything below goes through the product's own paths: the now-playing
    // read, the transport buttons and hide/show. paneTrack takes the DevTools
    // gate itself, so nothing here holds it.
    auto first = music::runtime::paneTrack();
    log(L"play.track_has=%d playing=%d title=%ls artist=%ls pos=%.1f dur=%.1f",
        first.has ? 1 : 0, first.playing ? 1 : 0, first.title.c_str(), first.artist.c_str(), first.position,
        first.duration);

    std::wstring note;
    bool paused = music::runtime::transport(music::Transport::Toggle, note);
    Sleep(1500);
    auto afterPause = music::runtime::paneTrack();
    log(L"transport.pause_delivered=%d playing_after=%d note=%ls", paused ? 1 : 0,
        afterPause.playing ? 1 : 0, note.c_str());
    music::runtime::transport(music::Transport::Toggle, note);
    Sleep(2000);
    auto afterResume = music::runtime::paneTrack();
    log(L"transport.resume_playing=%d pos=%.1f", afterResume.playing ? 1 : 0, afterResume.position);
    music::runtime::transport(music::Transport::Next, note);
    Sleep(2500);
    auto afterNext = music::runtime::paneTrack();
    log(L"transport.next_title=%ls playing=%d note=%ls", afterNext.title.c_str(), afterNext.playing ? 1 : 0,
        note.c_str());
    music::runtime::transport(music::Transport::Previous, note);
    Sleep(2500);

    // Hiding must keep the audio pipeline alive.
    pane.hide();
    Sleep(1200);
    auto hiddenFirst = music::runtime::paneTrack();
    log(L"hide.visible=%d alive=%d playing=%d pos=%.1f", pane.visible() ? 1 : 0, pane.alive() ? 1 : 0,
        hiddenFirst.playing ? 1 : 0, hiddenFirst.position);
    Sleep(5000);
    auto hiddenSecond = music::runtime::paneTrack();
    log(L"hide.pos_after_5s=%.1f", hiddenSecond.position);
    log(L"hide.kept_playing=%d",
        (hiddenSecond.playing && hiddenSecond.position > hiddenFirst.position + 0.5) ? 1 : 0);
    log(L"hide.processes=%d", pane.processCount());

    // Measure the playing cost with the pane on screen, at rest.
    pane.show(true);
    Sleep(5000);
    unsigned long long playing = pane.privateBytes();
    log(L"mem.playing_private=%ls", measurementText(playing).c_str());
    log(L"mem.playing_bytes=%llu", playing);
    log(L"mem.playing_processes=%d", pane.processCount());
    auto atMeasure = music::runtime::paneTrack();
    log(L"mem.playing_track=%ls pos=%.1f", atMeasure.title.c_str(), atMeasure.position);

    // 4. beforeunload: install one, then close the way the panel closes.
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring result, scratch;
        session.evaluate(L"(window.addEventListener('beforeunload',function(e){e.preventDefault();"
                         L"e.returnValue='';return '';}),'armed')",
                         &result, scratch, 6000);
        log(L"unload.armed=%ls", result.c_str());
    }
    // Brave's component updater installs the ad-block filter lists itself, in
    // the background. Wait for that to happen and measure how long it took.
    auto filterStart = GetTickCount64();
    for (int attempt = 0; attempt < 60; ++attempt) {
        music::runtime::refreshFilters();
        if (music::runtime::filters().lists > 0) break;
        Sleep(1000);
    }
    log(L"filters.wait_ms=%llu", GetTickCount64() - filterStart);
    {
        std::error_code ec;
        int components = 0, withManifest = 0, withList = 0;
        for (const auto& entry : std::filesystem::directory_iterator(settings.profileDir, ec)) {
            if (!entry.is_directory(ec)) continue;
            ++components;
            if (std::filesystem::exists(entry.path() / "manifest.json", ec)) ++withManifest;
            for (const auto& child : std::filesystem::directory_iterator(entry.path(), ec)) {
                if (std::filesystem::exists(child.path() / "list.txt", ec)) ++withList;
            }
        }
        log(L"filters.profile_components=%d manifests=%d lists=%d", components, withManifest, withList);
    }
    log(L"filters.version=%ls", music::runtime::filters().version.c_str());
    log(L"filters.newest=%ls", music::runtime::filters().newestDate.c_str());
    log(L"filters.lists=%d", music::runtime::filters().lists);
    log(L"filters.detail=%ls", music::runtime::filters().detail.c_str());

    // Playlist sync: two background pages in the pane's own profile. Signed out
    // it must report that honestly instead of inventing lists.
    {
        std::wstring detail;
        bool ok = false;
        {
            std::lock_guard<std::mutex> gate(music::cdpGate());
            ok = music::library::syncFromPane(music::runtime::session(), detail);
        }
        auto store = music::library::snapshot();
        log(L"library.ok=%d lists=%d signed_out=%d status=%ls", ok ? 1 : 0, int(store.lists.size()),
            store.signedOut ? 1 : 0, store.status.c_str());
    }

    auto closeStart = GetTickCount64();
    int before = pane.processCount();
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        session.navigate(L"about:blank", note, 6000);
    }
    log(L"unload.dialogs=%d", session.dialogsDismissed());
    session.close();
    std::wstring how;
    pane.shutdown(&how);
    log(L"close.ms=%llu", GetTickCount64() - closeStart);
    log(L"close.processes_before=%d", before);
    log(L"close.processes_after=%d", pane.processCount());
    log(L"close.how=%ls", how.c_str());
    log(L"close.alive=%d", pane.alive() ? 1 : 0);

    PROCESS_MEMORY_COUNTERS_EX own{};
    own.cb = sizeof(own);
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&own), sizeof(own));
    log(L"mem.own_private=%ls", measurementText(own.PrivateUsage).c_str());

    log(L"result=ok");
    fclose(g_log);
    g_log = nullptr;
    return 0;
}

} // namespace

// Development probe: open one page in the pane, wait, run one expression and
// write the answer and the page's own text to probe.txt. Used to verify what a
// player page actually reports instead of guessing at selectors.
int runProbe(const std::wstring& url, const std::wstring& script, int waitMs, const std::wstring& preUrl) {
    std::wstring path = music::appDataDir() + L"\\probe.txt";
    if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) return 2;
    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    if (settings.profileDir.empty()) settings.profileDir = music::defaultProfileDir();
    music::runtime::install() = music::detectBrave();
    std::wstring error;
    if (!music::runtime::ensurePane(true, error, true)) {
        log(L"pane.error=%ls", error.c_str());
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    auto& session = music::runtime::session();
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        if (!preUrl.empty()) {
            session.navigate(preUrl, note, 15000);
            Sleep(9000);
            session.navigate(url, note, 15000);
        } else {
            session.navigate(url, note, 15000);
        }
    }
    Sleep(DWORD(waitMs));
    {
        HWND window = music::runtime::pane().window();
        RECT rect{};
        if (window) GetWindowRect(window, &rect);
        log(L"window.visible=%d iconic=%d rect=%ld,%ld,%ld,%ld",
            window && IsWindowVisible(window) ? 1 : 0, window && IsIconic(window) ? 1 : 0, rect.left, rect.top,
            rect.right, rect.bottom);
    }
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring value, scratch;
        if (session.evaluate(L"(function(){return [document.title,document.location.href,"
                             L"(document.body?document.body.innerText:'').replace(/\\s+/g,' ').slice(0,400)]"
                             L".join(' ||| ');})()",
                             &value, scratch, 8000))
            log(L"page=%ls", value.c_str());
        else
            log(L"page.error=%ls", scratch.c_str());
        if (!script.empty()) {
            if (session.evaluate(script, &value, scratch, 8000)) log(L"eval=%ls", value.c_str());
            else log(L"eval.error=%ls", scratch.c_str());
        }
    }
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        session.navigate(L"about:blank", note, 6000);
        session.close();
    }
    std::wstring how;
    music::runtime::pane().shutdown(&how);
    log(L"close=%ls", how.c_str());
    fclose(g_log);
    g_log = nullptr;
    return 0;
}

std::wstring environmentText(const wchar_t* name) {
    std::vector<wchar_t> buffer(32768);
    DWORD length = GetEnvironmentVariableW(name, buffer.data(), DWORD(buffer.size()));
    return length && length < buffer.size() ? std::wstring(buffer.data(), length) : std::wstring();
}

// Support tool: attaches to the pane that is already running, on the port the
// installed app saved, and reads both libraries without launching, navigating
// or closing anything the listener can see or hear. It records what each origin
// actually answered: the page it ended up on, whether that page says it is
// signed in, how many playlist links existed and how many were read. YouTube and
// YouTube Music keep separate libraries, so this is how "my list looks complete
// but YouTube's playlists are missing" is settled with evidence.
int runDiag() {
    std::wstring path = music::appDataDir() + L"\\diag.txt";
    if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) return 2;
    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    music::runtime::install() = music::detectBrave();
    log(L"diag.brave=%ls", music::runtime::install().version.c_str());
    log(L"diag.port=%d", settings.debugPort);
    log(L"diag.profile=%ls", settings.profileDir.c_str());

    music::cdp::Session attached;
    music::cdp::Session* session = nullptr;
    std::wstring error;
    bool started = false;
    if (attached.open(settings.debugPort, error)) {
        log(L"diag.attach=the running pane");
        session = &attached;
    } else {
        // Nothing is listening: the panel is closed. Read the same profile by
        // starting the pane silently for the length of this check, then close
        // it again, so the diagnosis never leaves a browser behind.
        log(L"diag.attach=no-pane (%ls)", error.c_str());
        if (!music::runtime::ensurePane(true, error, false)) {
            log(L"diag.start=failed %ls", error.c_str());
            log(L"result=no-pane");
            fclose(g_log);
            g_log = nullptr;
            return 1;
        }
        started = true;
        session = &music::runtime::session();
    }
    bool ok = false;
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        ok = music::library::syncFromPane(*session, error);
    }
    if (started) {
        std::wstring how;
        music::runtime::stopPane(&how);
        log(L"diag.pane_closed=%ls", how.c_str());
    } else {
        attached.close();
    }

    auto store = music::library::snapshot();
    log(L"diag.sync=%d", ok ? 1 : 0);
    log(L"diag.status=%ls", store.status.c_str());
    for (const auto& read : store.reads) {
        log(L"origin=%ls host=%ls ok=%d marker=%ls links=%d lists=%d", read.origin.c_str(),
            read.host.c_str(), read.ok ? 1 : 0, read.marker.c_str(), read.links, read.lists);
        log(L"  url=%ls", read.url.c_str());
        log(L"  title=%ls", read.title.c_str());
        log(L"  note=%ls", read.note.c_str());
    }
    log(L"diag.lists=%d", int(store.lists.size()));
    for (size_t i = 0; i < store.lists.size() && i < 40; ++i) {
        const auto& item = store.lists[i];
        log(L"list.%02d=%ls | %ls | both=%d", int(i), item.title.c_str(), item.origin.c_str(),
            item.both ? 1 : 0);
    }
    log(L"result=ok");
    fclose(g_log);
    g_log = nullptr;
    return 0;
}

namespace {

struct WindowTally {
    DWORD pid{};
    int count{};
};

BOOL CALLBACK tallyWindow(HWND window, LPARAM param) {
    auto* tally = reinterpret_cast<WindowTally*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid == tally->pid) ++tally->count;
    return TRUE;
}

} // namespace

// The browsing-session growth curve he measured (400 MB at the start, 900 MB
// after some playlists, 600 MB after a restart), measured on the product's own
// switch path: N switches in one pane, sampling the counts that duplication
// would move - processes, windows, page targets, history entries - and the
// per-type memory after each one. A count that climbs is a leak; flat is the
// requirement, not a lower cap.
int runSwitchBench(bool mute, int rounds) {
    if (rounds <= 0) rounds = 12;
    std::wstring path = music::appDataDir() + L"\\switch.txt";
    if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) return 2;

    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    const std::wstring profileOverride = environmentText(L"EDGEISLAND_MUSIC_PROFILE");
    if (!profileOverride.empty()) settings.profileDir = profileOverride;
    settings.paneVisible = true;
    auto install = music::detectBrave();
    music::runtime::install() = install;
    if (!install.found()) {
        log(L"result=brave-missing");
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    log(L"switch.rounds=%d", rounds);
    log(L"switch.profile=%ls", settings.profileDir.c_str());
    log(L"switch.muted=%d", mute ? 1 : 0);

    std::wstring error;
    if (!music::runtime::ensurePane(true, error, true)) {
        log(L"pane.error=%ls", error.c_str());
        log(L"result=pane-failed");
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    auto& pane = music::runtime::pane();
    auto& session = music::runtime::session();
    const unsigned long pid = pane.pid();
    log(L"pane.pid=%lu", pid);

    const bool gcTest = [] {
        wchar_t value[4]{};
        DWORD length = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_GC", value, ARRAYSIZE(value));
        return length && length < ARRAYSIZE(value) && value[0] == L'1';
    }();

    unsigned long long peakPrivate = 0, floorPrivate = 0, steadyHigh = 0, steadyLow = 0;

    auto sample = [&](const wchar_t* label, int round) {
        unsigned long long total = pane.privateBytes();
        unsigned long long renderer = 0, browser = 0, gpu = 0, utility = 0;
        for (const auto& part : pane.memoryDetail()) {
            if (part.name == L"browser") browser += part.privateBytes;
            else if (part.name == L"renderer") renderer += part.privateBytes;
            else if (part.name.rfind(L"gpu", 0) == 0) gpu += part.privateBytes;
            else utility += part.privateBytes;
        }
        WindowTally tally;
        tally.pid = pane.pid();
        EnumWindows(tallyWindow, reinterpret_cast<LPARAM>(&tally));
        // One process group, identified: if a browser or renderer were replaced
        // the count alone could stay the same, so the set itself is hashed.
        std::vector<DWORD> pids = pane.processes();
        std::sort(pids.begin(), pids.end());
        unsigned long long pidHash = 1469598103934665603ull;
        for (DWORD pid : pids) pidHash = (pidHash ^ pid) * 1099511628211ull;
        int pages = 0, history = 0, playing = 0;
        double heap = 0;
        {
            std::lock_guard<std::mutex> gate(music::cdpGate());
            if (session.isOpen() && gcTest) {
                // Measurement hook: is the retained memory releasable garbage or
                // a real leak? Only this run sets EDGEISLAND_MUSIC_GC.
                std::wstring scratch;
                session.call(L"HeapProfiler.collectGarbage", L"{}", nullptr, scratch, 8000);
            }
            if (session.isOpen()) {
                pages = int(session.pageTargets().size());
                std::wstring value, scratch;
                if (session.evaluate(L"String(history.length)", &value, scratch, 3000))
                    history = _wtoi(value.c_str());
                if (session.evaluate(L"String(performance.memory?performance.memory.usedJSHeapSize:0)", &value,
                                     scratch, 3000))
                    heap = _wtof(value.c_str()) / (1024.0 * 1024.0);
                if (session.evaluate(L"(function(){var v=document.querySelector('video');"
                                     L"return v&&!v.paused&&v.currentTime>0.5?'1':'0';})()",
                                     &value, scratch, 3000))
                    playing = _wtoi(value.c_str());
            }
        }
        const music::runtime::PlayerFlags pf = music::runtime::playerFlags();
        log(L"%ls.round=%02d private_mb=%.0f renderer_mb=%.0f browser_mb=%.0f utility_mb=%.0f gpu_mb=%.0f "
            L"processes=%d windows=%d pages=%d history=%d heap_mb=%.0f playing=%d dialogs=%d pids=%016llx "
            L"flags=%d%d",
            label, round, double(total) / (1024.0 * 1024.0), double(renderer) / (1024.0 * 1024.0),
            double(browser) / (1024.0 * 1024.0), double(utility) / (1024.0 * 1024.0),
            double(gpu) / (1024.0 * 1024.0), pane.processCount(), tally.count, pages, history, heap, playing,
            session.dialogsDismissed(), pidHash, pf.valid && pf.shuffle ? 1 : 9, pf.valid ? pf.loop : 9);
        if (total > peakPrivate) peakPrivate = total;
        if (round == 0 || total < floorPrivate) floorPrivate = total;
        if (round >= 2 && total > steadyHigh) steadyHigh = total;
        if (round >= 2 && (steadyLow == 0 || total < steadyLow)) steadyLow = total;
    };

    Sleep(4000);
    sample(L"switch", 0);

    // Public pages on the same site the panel switches to: each one is a full
    // document load of the player, which is what a playlist click does.
    static const wchar_t* ids[] = {L"dQw4w9WgXcQ", L"kJQP7kiw5Fk", L"9bZkp7q19f0",
                                   L"RgKAFK5djSk", L"OPf0YbXqDm0", L"60ItHLz5WEA"};
    const int count = ARRAYSIZE(ids);
    for (int round = 1; round <= rounds; ++round) {
        music::Playlist playlist;
        playlist.origin = L"music";
        playlist.id = ids[(round - 1) % count];
        playlist.title = L"bench";
        playlist.url = L"https://music.youtube.com/watch?v=" + playlist.id + L"&list=RDAMVM" + playlist.id;
        const ULONGLONG opened = GetTickCount64();
        music::runtime::openPlaylist(playlist, mute);
        log(L"switch.open_ms=%llu round=%02d", GetTickCount64() - opened, round);
        Sleep(6500);
        sample(L"switch", round);
    }

    log(L"switch.ceiling_mb=%.0f floor_mb=%.0f steady_high_mb=%.0f steady_low_mb=%.0f",
        double(peakPrivate) / (1024.0 * 1024.0), double(floorPrivate) / (1024.0 * 1024.0),
        double(steadyHigh) / (1024.0 * 1024.0), double(steadyLow) / (1024.0 * 1024.0));

    pane.hide();
    Sleep(1500);
    sample(L"hidden", rounds);
    pane.show(true);
    Sleep(1500);
    sample(L"shown", rounds);

    // One pane: a second ensure (what a second Show or a second click does) must
    // not start another browser.
    music::runtime::ensurePane(mute, error, true);
    log(L"pane.second_start_same_pid=%d pid=%lu", pane.pid() == pid ? 1 : 0, pane.pid());

    HWND window = pane.window();
    HWND island = music::islandWindow();
    LONG_PTR style = window ? GetWindowLongPtrW(window, GWL_EXSTYLE) : 0;
    log(L"surface.toolwindow=%d appwindow=%d topmost=%d owner=%p", pane.toolWindow() ? 1 : 0,
        (style & WS_EX_APPWINDOW) ? 1 : 0, (style & WS_EX_TOPMOST) ? 1 : 0, (void*)pane.owner());
    RECT paneRect{}, islandRect{};
    if (window) GetWindowRect(window, &paneRect);
    if (island) GetWindowRect(island, &islandRect);
    log(L"surface.island=%p rect=%ld,%ld,%ld,%ld", (void*)island, islandRect.left, islandRect.top,
        islandRect.right, islandRect.bottom);
    log(L"surface.pane_rect=%ld,%ld,%ld,%ld", paneRect.left, paneRect.top, paneRect.right, paneRect.bottom);
    log(L"surface.below_island=%d", island && paneRect.top >= islandRect.bottom ? 1 : 0);

    auto closeStart = GetTickCount64();
    std::wstring how;
    pane.shutdown(&how);
    log(L"close.ms=%llu", GetTickCount64() - closeStart);
    log(L"close.how=%ls", how.c_str());
    log(L"close.leftover=%d", pane.processCount());
    log(L"result=ok");
    fclose(g_log);
    g_log = nullptr;
    return 0;
}

// Shuffle and repeat, driven the way the panel drives them and verified by the
// page's own state: read, toggle, read again, and check that music.ini now says
// what the player says. Runs muted on the measurement profile.
int runFlagsBench(bool mute) {
    std::wstring path = music::appDataDir() + L"\\flags.txt";
    if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) return 2;
    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    const std::wstring profileOverride = environmentText(L"EDGEISLAND_MUSIC_PROFILE");
    if (!profileOverride.empty()) settings.profileDir = profileOverride;
    music::runtime::install() = music::detectBrave();
    log(L"flags.profile=%ls", settings.profileDir.c_str());

    std::wstring error;
    if (!music::runtime::ensurePane(true, error, true)) {
        log(L"pane.error=%ls", error.c_str());
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        music::runtime::session().navigate(L"https://music.youtube.com/watch?v=dQw4w9WgXcQ&list=RDAMVMdQw4w9WgXcQ",
                                          note, 15000);
    }
    // Long enough for the page to start playing, which is when the saved
    // shuffle/repeat state gets applied.
    Sleep(17000);

    auto dump = [&](const wchar_t* tag) {
        auto flags = music::runtime::playerFlags();
        log(L"%ls valid=%d shuffle=%d loop=%d", tag, flags.valid ? 1 : 0, flags.shuffle ? 1 : 0, flags.loop);
    };

    dump(L"flags.before");
    std::wstring note;
    bool ok = music::runtime::toggleShuffle(note);
    log(L"flags.shuffle_call ok=%d note=%ls", ok ? 1 : 0, note.c_str());
    Sleep(1200);
    dump(L"flags.after_shuffle");

    for (int step = 1; step <= 3; ++step) {
        ok = music::runtime::cycleLoop(note);
        log(L"flags.loop_call step=%d ok=%d note=%ls", step, ok ? 1 : 0, note.c_str());
        Sleep(1200);
        wchar_t tag[32]{};
        swprintf_s(tag, L"flags.after_loop_%d", step);
        dump(tag);
    }

    // What the file says now: it has to be the state the player reported.
    music::Settings saved = music::loadSettings();
    log(L"flags.ini shuffle=%d loop=%d", saved.shuffle ? 1 : 0, saved.loop);

    std::wstring how;
    music::runtime::pane().shutdown(&how);
    log(L"close.how=%ls", how.c_str());
    log(L"close.leftover=%d", music::runtime::pane().processCount());
    log(L"result=ok");
    fclose(g_log);
    g_log = nullptr;
    return 0;
}

// One configuration, measured the same way every time: load, play a playlist in
// the normal pane, show what the per-process split is, hide, show the split
// again, close. Everything goes through the product's own runtime.
int runBench(bool mute) {
    std::wstring path = music::appDataDir() + L"\\bench.txt";
    if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) return 2;

    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    if (settings.profileDir.empty()) settings.profileDir = music::defaultProfileDir();
    const std::wstring profileOverride = environmentText(L"EDGEISLAND_MUSIC_PROFILE");
    if (!profileOverride.empty()) settings.profileDir = profileOverride;
    settings.paneVisible = true;
    // Deliberately not saved: a benchmark must not write its own profile path
    // over the one the installed app uses.

    const std::wstring flags = environmentText(L"EDGEISLAND_MUSIC_FLAGS");
    const std::wstring window = environmentText(L"EDGEISLAND_MUSIC_WINDOW");
    log(L"bench.flags=%ls", flags.c_str());
    log(L"bench.window=%ls", window.empty() ? L"1280,900" : window.c_str());
    log(L"bench.profile=%ls", settings.profileDir.c_str());

    auto install = music::detectBrave();
    music::runtime::install() = install;
    log(L"brave.version=%ls", install.version.c_str());
    if (!install.found()) {
        log(L"result=brave-missing");
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }

    std::wstring error;
    auto started = GetTickCount64();
    if (!music::runtime::ensurePane(mute, error, true)) {
        log(L"pane.error=%ls", error.c_str());
        log(L"result=pane-failed");
        fclose(g_log);
        g_log = nullptr;
        return 1;
    }
    log(L"pane.start_ms=%llu", GetTickCount64() - started);

    auto& pane = music::runtime::pane();
    auto& session = music::runtime::session();
    auto logRect = [&](const wchar_t* tag) {
        RECT rect{};
        if (HWND window = pane.window()) GetWindowRect(window, &rect);
        log(L"%ls=%ld,%ld,%ld,%ld", tag, rect.left, rect.top, rect.right, rect.bottom);
    };
    logRect(L"pane.start_rect");

    auto snapshot = [&](const wchar_t* tag) {
        unsigned long long total = pane.privateBytes();
        log(L"mem.%ls_private=%ls", tag, measurementText(total).c_str());
        log(L"mem.%ls_bytes=%llu", tag, total);
        log(L"mem.%ls_processes=%d", tag, pane.processCount());
        int index = 0;
        for (const auto& part : pane.memoryDetail()) {
            log(L"part.%ls.%02d=%ls %.1f MB pid=%lu", tag, index++, part.name.c_str(),
                double(part.privateBytes) / (1024.0 * 1024.0), part.pid);
        }
    };

    // 1. Empty window.
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note;
        session.navigate(L"about:blank", note, 8000);
    }
    Sleep(2500);
    snapshot(L"empty");

    // 2. A playlist, in the normal pane. A radio list is a real queue: it keeps
    // playing past the first track, which is what "playing a playlist" means.
    const wchar_t* qualityScript =
        L"(function(){var p=document.querySelector('#movie_player');if(!p)return 'noplayer';"
        L"if(!p.getPlaybackQuality)return 'noquality';var q='%ls';"
        L"if(p.setPlaybackQualityRange){p.setPlaybackQualityRange(q,q);}"
        L"if(p.setPlaybackQuality){p.setPlaybackQuality(q);}"
        L"return String(p.getPlaybackQuality?p.getPlaybackQuality():'?');})()";
    const wchar_t* startScript =
        L"(function(){var v=document.querySelector('video');"
        L"if(v&&v.readyState>1&&v.currentTime>0.5&&!v.paused)return 'already';"
        L"var b=document.querySelector('ytmusic-play-button-renderer,#play-pause-button');"
        L"if(b){b.click();return 'bar';}"
        L"var p=document.querySelector('#movie_player');"
        L"if(p&&p.playVideo){p.playVideo();return 'player';}return 'none';})()";
    const wchar_t* stateScript =
        L"(function(){var p=document.querySelector('#movie_player');var vs=[];"
        L"for(var i=0;i<document.querySelectorAll('video').length;i++)vs.push(document.querySelectorAll('video')[i]);"
        L"if(!vs.length)return 'novideo';vs.sort(function(a,b){return b.clientWidth-a.clientWidth;});"
        L"var v=vs[0];var s=(p&&p.getPlayerState)?p.getPlayerState():99;"
        L"var o={q:(p&&p.getPlaybackQuality)?p.getPlaybackQuality():'?',"
        L"t:document.title.slice(0,60),w:v.videoWidth+'x'+v.videoHeight,"
        L"rs:v.readyState};"
        L"try{var n=(p&&p.getStatsForNerds)?p.getStatsForNerds():null;"
        L"if(n){o.ac=n.audio_codecs||n.audio_codec||'?';o.ab=n.audio_bitrate||'?';"
        L"o.vc=n.video_codecs||'?';o.res=n.resolution||'?';}}catch(e){o.err=e.message;}"
        L"var qq=v.getVideoPlaybackQuality?v.getVideoPlaybackQuality():null;"
        L"var frames=qq?(qq.droppedVideoFrames+'/'+qq.totalVideoFrames):'?';"
        // The audio stream is a separate resource; its mime, codec and bitrate
        // are the evidence that a video-side change never touched the sound.
        L"var au='?';var res=performance.getEntriesByType('resource');"
        L"for(var i=0;i<res.length;i++){var u=res[i].name;if(u.indexOf('mime=audio')<0)continue;"
        L"var m=u.match(/mime=([^&]*)/),b=u.match(/bitrate=([0-9]+)/),c=u.match(/codecs=([^&]*)/);"
        L"au=(m?m[1]:'?')+'/'+(b?b[1]:'?')+'/'+(c?c[1]:'?');break;}"
        L"return 'state='+s+' pos='+v.currentTime.toFixed(1)+' dur='+v.duration.toFixed(0)+"
        L"' '+(v.paused?'paused':'playing')+' q='+o.q+' '+o.w+' rs='+o.rs+' dropped='+frames+"
        L"' ac='+(o.ac||'?')+' abr='+(o.ab||'?')+' vc='+(o.vc||'?')+' res='+(o.res||'?')+"
        L"' audio='+au+' title='+o.t;})()";

    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring note, consent, scratch;
        session.navigate(L"https://music.youtube.com/watch?v=dQw4w9WgXcQ&list=RDAMVMdQw4w9WgXcQ", note, 15000);
        for (int attempt = 0; attempt < 4; ++attempt) {
            session.evaluate(
                L"(function(){var b=document.querySelector('button[aria-label*=\"Reject\"],"
                L"button[aria-label*=\"Accept\"],ytd-consent-bump-v2-lightbox button');"
                L"if(!b)return 'none';b.click();return 'clicked';})()",
                &consent, scratch, 4000);
            Sleep(1200);
        }
        log(L"bench.consent=%ls", consent.c_str());
        // One press, then watch.
        for (int attempt = 0; attempt < 26; ++attempt) {
            std::wstring result, state;
            if (attempt == 0 || attempt == 8) {
                if (session.evaluate(startScript, &result, scratch, 6000)) log(L"bench.start%02d=%ls", attempt, result.c_str());
            }
            Sleep(1000);
            if (session.evaluate(stateScript, &state, scratch, 6000) && state.find(L"state=1") != std::wstring::npos) {
                log(L"bench.playing_at=%d s", attempt);
                break;
            }
            if (attempt == 25) log(L"bench.playing_at=never %ls", state.c_str());
        }
    }

    // 3. Playing, pane visible: the state that was 827-871 MB.
    Sleep(12000);
    {
        std::lock_guard<std::mutex> gate(music::cdpGate());
        std::wstring state, scratch;
        if (session.evaluate(stateScript, &state, scratch, 6000)) log(L"state.playing=%ls", state.c_str());
    }
    snapshot(L"playing");

    // 4. Optional: cap the video stream's quality and measure again. The audio
    // track is a separate stream, so this is the test of whether the decoder is
    // what the memory is going to.
    const std::wstring quality = environmentText(L"EDGEISLAND_MUSIC_QUALITY");
    if (!quality.empty()) {
        std::wstring script(qualityScript);
        for (size_t at = script.find(L"%ls"); at != std::wstring::npos; at = script.find(L"%ls", at + quality.size()))
            script.replace(at, 3, quality);
        {
            std::lock_guard<std::mutex> gate(music::cdpGate());
            std::wstring result, scratch, state;
            if (session.evaluate(script, &result, scratch, 6000)) log(L"quality.applied=%ls", result.c_str());
            Sleep(9000);
            if (session.evaluate(stateScript, &state, scratch, 6000)) log(L"state.capped=%ls", state.c_str());
        }
        snapshot(L"capped");
    }

    // 5. Hidden, still playing: what does hiding actually release?
    pane.hide();
    Sleep(1200);
    auto hiddenBefore = music::runtime::paneTrack();
    const unsigned long long cpuBefore = pane.cpuTime();
    const unsigned long long cpuStart = GetTickCount64();
    Sleep(12000);
    const unsigned long long cpuAfter = pane.cpuTime();
    const unsigned long long cpuElapsed = GetTickCount64() - cpuStart;
    log(L"cpu.hidden_ms=%llu cpu.hidden_ticks=%llu cpu.hidden_percent=%.1f", cpuElapsed,
        cpuAfter - cpuBefore,
        cpuElapsed ? double(cpuAfter - cpuBefore) / 10000.0 / double(cpuElapsed) * 100.0 : 0.0);
    auto hiddenAfter = music::runtime::paneTrack();
    log(L"hide.playing=%d pos_before=%.1f pos_after=%.1f still_playing=%d", hiddenBefore.playing ? 1 : 0,
        hiddenBefore.position, hiddenAfter.position,
        (hiddenAfter.playing && hiddenAfter.position > hiddenBefore.position + 0.5) ? 1 : 0);
    snapshot(L"hidden");

    // 6. Shown again, to prove bringing it back does not cost more than before.
    pane.show(true);
    Sleep(6000);
    snapshot(L"shown");

    // 6b. Move the pane somewhere unmistakable, so the next run's start_rect
    // proves the geometry was remembered rather than re-defaulted.
    if (HWND window = pane.window()) {
        SetWindowPos(window, nullptr, 200, 150, 1000, 750, SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(1200);
        logRect(L"pane.moved_rect");
    }

    // 7. Close.
    auto closeStart = GetTickCount64();
    std::wstring how;
    pane.shutdown(&how);
    log(L"close.ms=%llu", GetTickCount64() - closeStart);
    log(L"close.how=%ls", how.c_str());
    log(L"close.leftover=%d", pane.processCount());
    log(L"result=ok");
    fclose(g_log);
    g_log = nullptr;
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    GdiplusStartupInput gdiplus{};
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gdiplus, nullptr);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool selftest = false;
    bool bench = false;
    bool probe = false;
    bool diag = false;
    bool flagsBench = false;
    int switchRounds = 0;
    bool quit = false;
    bool mute = mutedByEnvironment();
    std::wstring probeUrl = L"https://music.youtube.com/";
    std::wstring probeScript;
    std::wstring probePre;
    int probeWait = 6000;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--selftest") == 0) selftest = true;
            else if (_wcsicmp(argv[i], L"--bench") == 0) bench = true;
            else if (_wcsicmp(argv[i], L"--mute") == 0) mute = true;
            else if (_wcsicmp(argv[i], L"--quit") == 0) quit = true;
            else if (_wcsicmp(argv[i], L"--diag") == 0) diag = true;
            else if (_wcsicmp(argv[i], L"--bench-flags") == 0) flagsBench = true;
            else if (_wcsicmp(argv[i], L"--bench-switch") == 0) switchRounds = (i + 1 < argc) ? _wtoi(argv[++i]) : 12;
            else if (_wcsicmp(argv[i], L"--probe") == 0) {
                probe = true;
                if (i + 1 < argc) probeUrl = argv[++i];
            } else if (_wcsicmp(argv[i], L"--eval") == 0) {
                if (i + 1 < argc) probeScript = argv[++i];
            } else if (_wcsicmp(argv[i], L"--wait") == 0) {
                if (i + 1 < argc) probeWait = _wtoi(argv[++i]);
            } else if (_wcsicmp(argv[i], L"--pre") == 0) {
                if (i + 1 < argc) probePre = argv[++i];
            }
        }
        LocalFree(argv);
    }

    if (probe) {
        int result = runProbe(probeUrl, probeScript, probeWait, probePre);
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return result;
    }

    if (diag) {
        int result = runDiag();
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return result;
    }

    if (flagsBench) {
        int result = runFlagsBench(mute);
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return result;
    }

    if (switchRounds != 0) {
        int result = runSwitchBench(mute, switchRounds);
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return result;
    }

    if (bench) {
        int result = runBench(mute);
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return result;
    }

    if (selftest) {
        int result = runSelftest(mute);
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return result;
    }

    if (quit) {
        if (HWND existing = FindWindowW(L"EdgeIslandMusicPanel", nullptr)) PostMessageW(existing, WM_APP + 10, 0, 0);
        text::shutdown();
        GdiplusShutdown(token);
        CoUninitialize();
        return 0;
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"EdgeIslandMusic.SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(L"EdgeIslandMusicPanel", nullptr)) {
            PostMessageW(existing, ShowPanel, 0, 0);
            SetForegroundWindow(existing);
        }
        return 0;
    }

    auto& settings = music::runtime::settings();
    settings = music::loadSettings();
    if (settings.profileDir.empty()) settings.profileDir = music::defaultProfileDir();
    music::runtime::install() = music::detectBrave();
    music::runtime::refreshFilters();
    music::library::load();

    if (!music::panel::create(instance, mute)) return 1;
    // StartHidden keeps the panel in the tray at launch; a Music click still
    // brings it back, because that path shows the window rather than the setting.
    music::panel::show(settings.panelShown && !settings.startHidden);

    if (settings.paneVisible && music::runtime::install().found()) {
        // Start the pane without blocking the message loop.
        std::thread([]() {
            std::wstring error;
            music::runtime::ensurePane(false, error, true);
            if (HWND window = FindWindowW(L"EdgeIslandMusicPanel", nullptr))
                PostMessageW(window, WM_APP + 2, 0, 0);
        }).detach();
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    music::panel::destroy();
    std::wstring how;
    music::runtime::stopPane(&how);
    text::shutdown();
    GdiplusShutdown(token);
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return 0;
}
