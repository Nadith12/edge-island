// Playlist libraries from both sites.
//
// YouTube and YouTube Music each have their own library: a music playlist is
// visible in both, but plain YouTube playlists (screencasts, saved videos)
// never appear in YouTube Music and the other way round. So a sync reads both
// pages and records what each one returned, including whether that origin was
// signed in. An empty YouTube read is then reported as "signed out in this
// pane" instead of being merged away into a list that looks complete.
//
// The playlists are the ones the signed-in pages already render: one background
// page is opened once per sync in the pane's own profile (same Google session),
// navigated to each site's library, read, and closed at the end. No Google API
// client, no key, no cookie or token is read or stored.
#include "music.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace music {
namespace library {
namespace {

std::mutex gate;
Store state;
// A sign-in result is a state change. Reads that started before it must not
// publish the old session's auth, lists or signed-out status over it.
std::atomic<unsigned long long> authEpoch{0};

std::wstring cachePath() { return appDataDir() + L"\\playlists.tsv"; }

std::string toUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), int(value.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(need), 0);
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), int(value.size()), out.data(), need, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(const std::string& value) {
    if (value.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, value.data(), int(value.size()), nullptr, 0);
    std::wstring out(size_t(need), 0);
    MultiByteToWideChar(CP_UTF8, 0, value.data(), int(value.size()), out.data(), need);
    return out;
}

std::wstring widen(const std::string& value) { return fromUtf8(value); }

// The page script returns rows separated by U+001E, fields by U+001F. Using
// control characters keeps the whole thing a plain string through DevTools,
// so nothing here has to parse site markup or JSON.
// Limit discovery to the library content. Mini-player and navigation links
// elsewhere in the document can refer to an entirely different playlist.
const wchar_t* extractScript = LR"JS((async () => {
    const wanted = location.origin + location.pathname;
    const findRoot = () => document.querySelector('ytmusic-browse-response:not([hidden]), ytd-browse[page-subtype="playlists"]:not([hidden]), ytd-browse:not([hidden])');
    let root, scroller;
    const rows = new Map();
    const deadline = Date.now() + 20000;
    const countLabel = t => /^[0-9.,]+\s*(videos?|lessons?|episodes?|items?|shorts?|songs?|tracks?)$/i.test(t);
    let previous = '', stable = 0;
    while (Date.now() < deadline && wanted === location.origin + location.pathname) {
        // Sign-in can be confirmed before the grid mounts. YouTube can also
        // replace its initial grid while rendering a signed-in library.
        if (!root?.isConnected || root.hidden) {
            root = findRoot();
            if (!root) {
                await new Promise(resolve => setTimeout(resolve, 250));
                continue;
            }
            rows.clear();
            previous = '';
            stable = 0;
            scroller = root;
            while (scroller.parentElement && !(scroller.scrollHeight > scroller.clientHeight &&
                   /auto|scroll/.test(getComputedStyle(scroller).overflowY))) scroller = scroller.parentElement;
            if (!scroller.parentElement) scroller = document.scrollingElement;
        }
        for (const a of root.querySelectorAll('a[href*="list="], a[href*="/browse/VL"]')) {
            const url = new URL(a.href, location.href);
            if (url.origin !== location.origin) continue;
            const browse = /^\/browse\/VL([A-Za-z0-9_-]+)$/.exec(url.pathname);
            if (!browse && !['/playlist','/watch'].includes(url.pathname)) continue;
            const id = browse ? browse[1] : url.searchParams.get('list');
            if (!id || !/^[A-Za-z0-9_-]+$/.test(id) || id.startsWith('RD')) continue;
            let title = (a.title || a.getAttribute('aria-label') || a.textContent || '').replace(/[\s\x1e\x1f]+/g,' ').trim().replace(/^Playlist:\s*/i,'');
            if (!title || /^view full playlist$/i.test(title)) continue;
            const old = rows.get(id);
            if (!old || (!countLabel(title) && (countLabel(old) || title.length > old.length))) rows.set(id,title);
        }
        const message = root.querySelector('ytmusic-message-renderer, ytd-message-renderer');
        const empty = root.querySelector('yt-music-library-empty-state-renderer, ytmusic-library-empty-state-renderer') ||
                      (message && /^(no playlists|you (?:have no|haven.t (?:saved|created)(?: any)?) playlists)\b/i.test(message.textContent.trim()));
        if (root.querySelector('ytmusic-error-screen, ytd-error-screen-renderer')) return '';
        const continuation = [...root.querySelectorAll('ytmusic-continuation-item-renderer, ytd-continuation-item-renderer, [aria-busy="true"]')].some(e => e.getClientRects().length);
        const signature = rows.size + '|' + scroller.scrollHeight + '|' + scroller.scrollTop;
        stable = signature === previous ? stable + 1 : 0;
        previous = signature;
        const bottom = scroller.scrollHeight - scroller.clientHeight - scroller.scrollTop <= 1;
        if (bottom && !continuation && stable >= 4 && (rows.size || empty)) {
            return 'ok|' + [...rows].map(([id,t]) => t + String.fromCharCode(31) + id).join(String.fromCharCode(30));
        }
        const oldTop = scroller.scrollTop;
        scroller.scrollTop += Math.max(1, scroller.clientHeight * 0.85);
        // Hidden targets can update scrollTop without delivering a scroll frame.
        if (scroller.scrollTop !== oldTop) {
            const target = scroller === document.scrollingElement ? document : scroller;
            target.dispatchEvent(new Event('scroll', {bubbles: target === document}));
        }
        await new Promise(resolve => setTimeout(resolve, 250));
    }
    return '';
})())JS";

const wchar_t* diagScript = LR"JS((() => {
    const site = location.origin;
    const allowed = site === 'https://music.youtube.com' || site === 'https://www.youtube.com';
    const logged = allowed ? window.ytcfg?.get?.('LOGGED_IN') : undefined;
    const visible = selector => [...document.querySelectorAll(selector)].some(e => e.getClientRects().length);
    const inside = allowed && visible('#avatar-btn, ytmusic-settings-button img');
    const outside = allowed && visible('a[href*="ServiceLogin"], ytmusic-sign-in-button-renderer');
    const marker = logged === true ? 'in' : logged === false ? 'out' :
                   inside === outside ? 'unknown' : inside ? 'in' : 'out';
    return [site + location.pathname, '', marker, '0', document.readyState].join(String.fromCharCode(31));
})())JS";

std::vector<std::wstring> splitFields(const std::wstring& text, wchar_t separator) {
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

std::vector<Playlist> parse(const std::wstring& text, const std::wstring& origin) {
    std::vector<Playlist> result;
    size_t at = 0;
    while (at <= text.size()) {
        size_t end = text.find(wchar_t(0x1E), at);
        if (end == std::wstring::npos) end = text.size();
        std::wstring row = text.substr(at, end - at);
        size_t split = row.find(wchar_t(0x1F));
        if (split != std::wstring::npos) {
            Playlist playlist;
            playlist.title = row.substr(0, split);
            playlist.id = row.substr(split + 1);
            playlist.origin = origin;
            if (!playlist.title.empty() && !playlist.id.empty()) result.push_back(playlist);
        }
        if (end == text.size()) break;
        at = end + 1;
    }
    return result;
}

struct Page {
    const wchar_t* url;
    const wchar_t* origin;
    const wchar_t* host;
};

// One session-owned hidden target reads both libraries without opening a Brave window.
struct Scrape {
    std::wstring targetId;
    std::wstring sessionId;
};

// A windowless Brave page may never get a compositor frame. Give the library's
// layout callbacks a timer fallback, cancelling whichever delivery loses.
const wchar_t* libraryFrames = LR"JS((() => {
    if (window !== top || !['https://www.youtube.com/playlist','https://music.youtube.com/playlist',
        'https://www.youtube.com/feed/playlists',
        'https://music.youtube.com/library/playlists'].includes(location.origin + location.pathname)) return;
    const request = window.requestAnimationFrame.bind(window);
    const cancel = window.cancelAnimationFrame.bind(window);
    const pending = new Map();
    window.requestAnimationFrame = callback => {
        const id = request(time => {
            clearTimeout(pending.get(id));
            pending.delete(id);
            callback(time);
        });
        pending.set(id, setTimeout(() => {
            cancel(id);
            pending.delete(id);
            callback(performance.now());
        }, 50));
        return id;
    };
    window.cancelAnimationFrame = id => {
        clearTimeout(pending.get(id));
        pending.delete(id);
        cancel(id);
    };
})())JS";

bool openScrape(cdp::Session& session, Scrape& scrape, std::wstring& error, bool hidden=true) {
    if (!session.newTarget(L"about:blank", scrape.targetId, error, hidden)) return false;
    if (!session.attach(scrape.targetId, scrape.sessionId, error)) {
        session.closeTarget(scrape.targetId);
        return false;
    }
    // A target without a window has no desktop viewport to lay out the grid.
    if (!session.callIn(scrape.sessionId, L"Emulation.setDeviceMetricsOverride",
                        LR"({"width":1024,"height":768,"deviceScaleFactor":1,"mobile":false})", error, 4000)) {
        session.closeTarget(scrape.targetId);
        return false;
    }
    std::wstring scratch;
    session.callIn(scrape.sessionId, L"Emulation.setFocusEmulationEnabled", L"{\"enabled\":true}", scratch,
                   4000);
    const auto script = L"{\"source\":" + widen(cdp::jsonString(libraryFrames)) + L"}";
    if (!session.callIn(scrape.sessionId, L"Page.enable", L"{}", error, 4000) ||
        !session.callIn(scrape.sessionId, L"Page.addScriptToEvaluateOnNewDocument", script, error, 4000)) {
        session.closeTarget(scrape.targetId);
        return false;
    }
    return true;
}

// Reads one library page in the shared scrape page and fills in what that
// origin actually answered: final URL, title, signed-in marker, how many
// playlist links existed, and how many distinct playlists those were.
bool readOrigin(cdp::Session& session, const Scrape& scrape, const Page& page, OriginRead& out,
                std::vector<Playlist>& rows, std::wstring& error) {
    out.origin = page.origin;
    out.host = page.host;
    rows.clear();

    std::wstring params = L"{\"url\":" + widen(cdp::jsonString(page.url)) + L"}";
    if (!session.callIn(scrape.sessionId, L"Page.navigate", params, error, 15000)) {
        out.note = L"the page did not load";
        return false;
    }

    // Wait for the page's own answer rather than for a link count: a signed-out
    // page has no playlist links and never will, and waiting for one is what
    // turned "not signed in" into a silent zero.
    bool ready = false;
    const auto deadline = GetTickCount64() + 16000;
    while (GetTickCount64() < deadline) {
        std::wstring line;
        std::wstring scratch;
        if (session.evaluateIn(scrape.sessionId, diagScript, &line, scratch, 5000)) {
            auto fields = splitFields(line, wchar_t(0x1F));
            if (fields.size() >= 5 && fields[4] == L"complete" &&
                (fields[0].starts_with(L"https://accounts.google.com/v3/signin/") ||
                 fields[0] == L"https://accounts.google.com/ServiceLogin")) {
                out.marker = L"out";
                ready = true;
                break;
            }
            if (fields.size() >= 5 && fields[0] == page.url) {
                out.url = fields[0];
                out.title = fields[1];
                out.marker = fields[2];
                out.links = _wtoi(fields[3].c_str());
                if (fields[4] == L"complete" && out.marker != L"unknown") {
                    ready = true;
                    break;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    if (!ready) {
        out.marker = L"unknown";
        out.note = error = L"The library page did not confirm its sign-in state.";
        return false;
    }
    if (out.marker == L"out") {
        out.ok = true;
        out.note = L"signed out in this pane";
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(gate);
        state.readingUntil = GetTickCount64() + 27000;
    }
    std::wstring text;
    if (!session.evaluateIn(scrape.sessionId, extractScript, &text, error, 23000) ||
        !text.starts_with(L"ok|")) {
        out.note = error = L"The library did not finish loading.";
        return false;
    }
    rows = parse(text.substr(3), page.origin);
    out.lists = int(rows.size());
    out.ok = true;
    out.note = rows.empty() ? L"signed in, no playlists" : L"read";
    return true;
}

} // namespace

Store& store() { return state; }

// Read only the rendered playlist shelf. Never follow recommendations, export
// browser state or pass anything except public watch IDs to the media worker.
bool readPlaylistRows(const Playlist& list, bool allowLaunch, const std::function<bool()>& cancelled,
                      std::string& json, std::wstring& error) {
    if (cancelled() || (!allowLaunch && !runtime::paneAlivePublished())) return false;
    cdp::Session session;
    // The newer YouTube card layout loads the next page only when Brave
    // renders its bottom marker. A windowless page can stall after 100 rows.
    bool hidden = list.id!=L"LL";
    Scrape scrape;
    auto connect=[&] {
        return runtime::openLibrarySession(session,false,error) && openScrape(session,scrape,error,hidden);
    };
    if (!connect()) {
        if (cancelled() || !runtime::paneAlivePublished()) return false;
        session.close();
        scrape={};
        Sleep(400);
        if (cancelled() || !connect()) return false;
    }
    struct Close {
        cdp::Session& session;
        Scrape& page;
        ~Close() { if (!page.targetId.empty()) session.closeTarget(page.targetId); }
    } close{session,scrape};
    const bool musicFirst = list.id==L"LM" || list.id==L"SS" || (list.origin==L"music" && !list.both);
    std::string partial;
    for (bool music : {musicFirst,!musicFirst}) {
        if (cancelled()) return false;
        // These automatic lists are site-specific. Never substitute Liked
        // Videos for Liked Music, even when their contents overlap.
        if ((!music && list.id==L"LM") || (music && (list.id==L"WL" || list.id==L"LL"))) continue;
        const auto url = std::wstring(music ? L"https://music.youtube.com" : L"https://www.youtube.com") +
                         L"/playlist?list=" + list.id;
        const auto quoted = widen(cdp::jsonString(url));
        const auto navigate=[&] {
            return session.callIn(scrape.sessionId,L"Page.navigate",L"{\"url\":"+quoted+L"}",error,8000);
        };
        if (!navigate()) continue;
        const auto script = LR"JS((wanted=>{
            const url=new URL(wanted), id=url.searchParams.get('list');
            if(location.origin!==url.origin || location.pathname!='/playlist' ||
               new URL(location.href).searchParams.get('list')!==id) return '';
            const music=location.hostname==='music.youtube.com';
            const shelf=document.querySelector(music ?
                'ytmusic-playlist-shelf-renderer' : 'ytd-playlist-video-list-renderer');
            // Liked videos and some newer playlists use YouTube's card list.
            // Restrict those links to the requested list in the main column.
            const root=shelf || (!music && document.querySelector('ytd-browse:not([hidden]) #primary yt-section-list-renderer'));
            if(!root) return document.querySelector('ytd-alert-renderer,ytmusic-message-renderer,ytmusic-error-screen') ? 'absent' : '';
            const rows=[...root.querySelectorAll(!shelf ? 'yt-lockup-view-model' :
                music ? 'ytmusic-responsive-list-item-renderer' : 'ytd-playlist-video-renderer')];
            if(!rows.length) return '';
            const scroller=document.scrollingElement;
            const top=scroller.scrollTop;
            const next=root.querySelector('ytd-continuation-item-renderer,yt-continuation-item-renderer,ytmusic-continuation-item-renderer,yt-continuation-item-view-model');
            rows[rows.length-1].scrollIntoView({block:'center'});
            if(scroller.scrollTop!==top) {
                document.dispatchEvent(new Event('scroll',{bubbles:true}));
                window.dispatchEvent(new Event('resize'));
            }
            const signature=rows.length+'|'+root.scrollHeight;
            if(window.__eiRowCount!==signature) {
                window.__eiRowCount=signature; window.__eiStable=Date.now(); return 'loading';
            }
            const loading=next?.getClientRects().length || root.querySelector('[aria-busy="true"]')?.getClientRects().length;
            if(loading && Date.now()-window.__eiStable>=3500 && Date.now()-window.__eiStable<10000) return 'render';
            if(Date.now()-window.__eiStable<(loading?10000:1400)) return '';
            const header=document.querySelector(music ? 'ytmusic-responsive-header-renderer,ytmusic-detail-header-renderer'
                : 'ytd-playlist-header-renderer,yt-page-header-renderer');
            const count=header?.innerText.match(/\b(\d{1,3}(?:,\d{3})*|\d+)\s+(?:videos?|songs?|tracks?)\b/i);
            const total=count ? Number(count[1].replaceAll(',','')) : rows.length;
            if(total>rows.length && Date.now()-window.__eiStable<4500) return '';
            const entries=[];
            for(const row of rows) {
                const link=row.querySelector('a.ytLockupMetadataViewModelTitle') ||
                    row.querySelector('a#video-title[href],.title a[href*="watch?"],a[href*="/watch?"],a[href*="/shorts/"]');
                if(!link) continue;
                const watch=new URL(link.href,location.href);
                if(!shelf && watch.searchParams.get('list')!==id) continue;
                if(!['www.youtube.com','music.youtube.com'].includes(watch.hostname)) return 'incomplete';
                const video=watch.pathname==='/watch' ? watch.searchParams.get('v') :
                    watch.pathname.match(/^\/shorts\/([\w-]+)/)?.[1];
                if(!video || !/^[\w-]{11}$/.test(video)) return 'incomplete';
                const title=row.querySelector('#video-title,.title')?.textContent.trim() || link.textContent.trim();
                const artist=row.querySelector('ytd-channel-name a,.secondary-flex-columns a,a[href^="/@"],a[href^="/channel/"]')?.textContent.trim();
                entries.push({id:video,title:title||video,artist:artist||''});
            }
            if(!entries.length) return 'incomplete';
            const unlisted=Math.max(total,rows.length)-entries.length;
            return (unlisted?'partial:':'')+JSON.stringify({id,playlist_count:entries.length,unlisted,entries});
        })()JS" + quoted + L")";
        auto deadline=GetTickCount64()+18000;
        const auto limit=GetTickCount64()+180000;
        while (!cancelled() && GetTickCount64()<deadline) {
            std::wstring value;
            if (session.evaluateIn(scrape.sessionId,script,&value,error,3000) && !value.empty()) {
                if (value.front()==L'{') { json=toUtf8(value); return true; }
                if (value==L"loading") deadline=std::min(limit,GetTickCount64()+18000);
                else if (value==L"render") {
                    if (hidden) {
                        session.closeTarget(scrape.targetId);
                        scrape={};
                        hidden=false;
                        if (!openScrape(session,scrape,error,false) || !navigate()) return false;
                        deadline=std::min(limit,GetTickCount64()+18000);
                    }
                }
                else {
                    if (value.starts_with(L"partial:") && partial.empty()) partial=toUtf8(value.substr(8));
                    break;
                }
            }
            if (!session.isOpen()) return false;
            Sleep(300);
        }
    }
    if (!partial.empty() && !cancelled()) { json=std::move(partial); return true; }
    error=L"Playlist missing or incomplete. Check sign-in in Brave.";
    return false;
}

Store snapshot() {
    std::lock_guard<std::mutex> lock(gate);
    return state;
}

void setAuth(AuthState value) {
    std::lock_guard<std::mutex> lock(gate);
    state.auth = value;
    // The live marker just proved a new state; whatever was cached or being
    // read belongs to the previous state until the next sync finishes.
    state.everSynced = false;
    ++authEpoch;
}

std::wstring authMarker(cdp::Session& session, bool video) {
    std::wstring text;
    std::wstring error;
    if (!session.evaluate(diagScript, &text, error, 3000)) return L"unknown";
    const auto fields = splitFields(text, wchar_t(0x1F));
    if (fields.size() < 3 || !fields[0].starts_with(video ? L"https://www.youtube.com/" : L"https://music.youtube.com/")) return L"unknown";
    return fields[2];
}

void load() {
    std::ifstream file(std::filesystem::path(cachePath()), std::ios::binary);
    if (!file) return;
    std::lock_guard<std::mutex> lock(gate);
    std::vector<Playlist> loaded;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // title \t id \t origin
        auto first = line.find('\t');
        if (first == std::string::npos) continue;
        auto second = line.find('\t', first + 1);
        if (second == std::string::npos) continue;
        Playlist playlist;
        playlist.title = fromUtf8(line.substr(0, first));
        playlist.id = fromUtf8(line.substr(first + 1, second - first - 1));
        playlist.origin = fromUtf8(line.substr(second + 1));
        playlist.both = playlist.origin == L"both";
        if (playlist.both) playlist.origin = L"music";
        if (!playlist.id.empty()) loaded.push_back(std::move(playlist));
    }
    state.setLists(std::move(loaded));
    state.everSynced = !state.lists().empty();
    // A cached list is not proof that this launch still has a signed-in
    // session. The page must check the live marker before showing the list.
    state.auth = AuthState::Unknown;
    if (state.everSynced) state.status = L"Saved from the last sync.";
}

void save() {
    Store copy;
    {
        std::lock_guard<std::mutex> lock(gate);
        copy = state;
    }
    const std::wstring path = cachePath(), pending = path + L".tmp";
    std::ofstream file(std::filesystem::path(pending), std::ios::binary | std::ios::trunc);
    if (!file) return;
    for (const auto& playlist : copy.lists())
        file << toUtf8(playlist.title) << '\t' << toUtf8(playlist.id) << '\t' << (playlist.both ? "both" : toUtf8(playlist.origin)) << '\n';
    file.close();
    if (file) MoveFileExW(pending.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool syncFromPane(cdp::Session& session, std::wstring& detail) {
    unsigned long long startedEpoch = 0;
    {
        std::lock_guard<std::mutex> lock(gate);
        if (state.busy) return false;
        state.busy = true;
        state.readingUntil = 0;
        state.status = L"Reading both libraries…";
        // Capture the auth epoch while holding the same lock as setAuth, so a
        // sign-in cannot change the session between "busy" and "which state is
        // this read allowed to publish?".
        startedEpoch = authEpoch.load();
    }
    static const Page pages[] = {
        {L"https://music.youtube.com/library/playlists", L"music", L"music.youtube.com"},
        {L"https://www.youtube.com/feed/playlists", L"video", L"www.youtube.com"},
    };
    std::vector<Playlist> found;
    std::vector<OriginRead> reads;
    std::wstring error;
    bool ok = true;

    Scrape scrape;
    if (!openScrape(session, scrape, error)) {
        ok = false;
    } else {
        for (const auto& page : pages) {
            OriginRead read;
            std::vector<Playlist> rows;
            if (!readOrigin(session, scrape, page, read, rows, error)) {
                if (read.note.empty()) read.note = error;
                reads.push_back(read);
                ok = false;
                break;
            }
            reads.push_back(read);
            for (auto& playlist : rows) found.push_back(playlist);
        }
        // One page, closed once: a per-page tap left a page behind after every
        // sync, and an app-mode page is a window.
        session.closeTarget(scrape.targetId);
    }

    std::vector<Playlist> merged;
    for (auto& playlist : found) {
        auto existing = std::find_if(merged.begin(), merged.end(),
                                     [&](const Playlist& other) { return other.id == playlist.id; });
        if (existing == merged.end()) {
            merged.push_back(playlist);
        } else {
            existing->both = true;
            if (existing->origin != L"music" && playlist.origin == L"music") existing->origin = L"music";
        }
    }
    std::sort(merged.begin(), merged.end(),
              [](const Playlist& left, const Playlist& right) { return left.title < right.title; });

    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t stamp[16]{};
    swprintf_s(stamp, L"%02d:%02d", now.wHour, now.wMinute);

    const OriginRead* video = nullptr;
    const OriginRead* musicRead = nullptr;
    for (const auto& read : reads) {
        if (read.origin == L"video") video = &read;
        if (read.origin == L"music") musicRead = &read;
    }
    const bool videoNeedsSignIn = video && video->marker == L"out";

    std::lock_guard<std::mutex> lock(gate);
    state.busy = false;
    state.readingUntil = 0;
    if (authEpoch.load() != startedEpoch) {
        // A sign-in completed while this read was on the old page. Drop its
        // auth/list result; beginSync's queued pass will read the new session.
        state.status = L"Sign-in changed while reading; syncing again.";
        detail = state.status;
        return false;
    }
    state.reads = reads;
    // The music page's marker is useful even when the second origin failed:
    // it is what turns the first-run card from Checking into Sign in (or into
    // Signed in, not read yet). Never infer this from an empty list.
    if (musicRead && musicRead->marker == L"in") state.auth = AuthState::SignedIn;
    else if (musicRead && musicRead->marker == L"out") state.auth = AuthState::SignedOut;
    else state.auth = AuthState::Unknown;
    if (ok && state.auth == AuthState::SignedOut) {
        state.status = L"YouTube Music is signed out.";
    } else if (!ok && state.everSynced && !state.lists().empty()) {
        // A failed second origin must not shrink the visible library to the
        // first origin alone. Keep the last complete snapshot until retry.
        state.status = L"Sync incomplete. Showing the last saved library.";
    } else if (musicRead && musicRead->ok && state.auth == AuthState::SignedIn) {
        state.setLists(std::move(merged));
        state.everSynced = true;
        state.syncedAt = stamp;
        if (!ok) {
            state.status = L"YouTube Music loaded. The YouTube library could not be read.";
        } else if (state.lists().empty()) {
            state.status = L"No playlists on this account yet.";
        } else if (videoNeedsSignIn) {
            wchar_t line[160]{};
            swprintf_s(line, L"%d playlists · YouTube is not signed in here", int(state.lists().size()));
            state.status = line;
        } else {
            wchar_t line[128]{};
            swprintf_s(line, L"%d playlists", int(state.lists().size()));
            state.status = line;
        }
    } else {
        state.everSynced = false;
        state.status = L"Sync failed: " + error;
    }
    detail = state.status;
    return ok;
}

std::wstring urlFor(const Playlist& playlist) {
    if (!playlist.url.empty()) return playlist.url;
    if (playlist.origin == L"video") return L"https://www.youtube.com/playlist?list=" + playlist.id;
    return L"https://music.youtube.com/playlist?list=" + playlist.id;
}

} // namespace library
} // namespace music
