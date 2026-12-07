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
