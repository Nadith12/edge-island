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
const wchar_t* countScript = L"(function(){return String(document.querySelectorAll('a[href*=\"list=\"]').length);})()";

// One playlist has several anchors (thumbnail, title, menu). The thumbnail's
// label is a count ("1,886 videos") on YouTube's playlists grid, so every
// candidate is collected and the best one wins: a real title beats a count.
const wchar_t* extractScript =
    L"(function(){var seen={},order=[],rows=[];"
    L"var counted=function(t){return /^[0-9.,]+\\s*(videos?|lessons?|episodes?|items?|shorts?|songs?|tracks?)$/i.test(t);};"
    L"var links=document.querySelectorAll('a[href*=\"list=\"]');"
    L"for(var i=0;i<links.length;i++){var a=links[i];"
    L"var href=a.getAttribute('href')||'';"
    L"var m=/[?&]list=([A-Za-z0-9_-]+)/.exec(href);if(!m)continue;"
    L"var id=m[1];if(id.indexOf('RD')===0)continue;"
    L"var t=(a.getAttribute('title')||a.getAttribute('aria-label')||a.textContent||'');"
    L"t=t.replace(/\\s+/g,' ').trim();t=t.replace(/^Playlist:\\s*/i,'');"
    L"if(!t||counted(t)||/^view full playlist$/i.test(t)){"
    L"var box=a.closest('ytd-grid-playlist-renderer,ytd-playlist-renderer,ytd-rich-item-renderer');"
    L"if(box){var h=box.querySelector('#video-title,a#video-title,.yt-formatted-string#text');"
    L"if(h){var ht=(h.getAttribute('title')||h.textContent||'').replace(/\\s+/g,' ').trim();"
    L"if(ht)t=ht;}}}"
    L"if(!t)continue;if(t.length>90)t=t.slice(0,90);"
    L"if(!seen[id]){seen[id]=1;order.push(id);rows.push(t);continue;}"
    L"var at=order.indexOf(id),old=rows[at];"
    L"if((counted(old)&&!counted(t))||(!counted(t)&&!counted(old)&&t.length>old.length))rows[at]=t;}"
    L"var out=[];for(var j=0;j<order.length;j++)out.push(rows[j]+String.fromCharCode(31)+order[j]);"
    L"return out.join(String.fromCharCode(30));})()";

// One evaluation that answers "which page is this and is it signed in". The
// site's own ytcfg reports the signed-in state; the top bar is the fallback for
// pages that do not expose it. Both are the page's own answer, not an inference.
const wchar_t* diagScript =
    L"(function(){var yc=(window.ytcfg&&window.ytcfg.get)?window.ytcfg.get('LOGGED_IN'):null;"
    L"var inside=document.querySelector('#avatar-btn,ytmusic-settings-button,"
    L"ytd-topbar-menu-button-renderer #avatar-btn');"
    L"var outside=document.querySelector('a[href*=\"ServiceLogin\"],"
    L"ytmusic-sign-in-button-renderer,a[href*=\"accounts.google.com/ServiceLogin\"]');"
    L"var marker=yc===true?'in':(yc===false?'out':(inside?'in':(outside?'out':'unknown')));"
    L"var links=document.querySelectorAll('a[href*=\"list=\"]').length;"
    L"var avatar=(inside?'1':'0')+(outside?'1':'0')+(yc===null?'?':String(yc));"
    L"return [document.location.href,document.title,marker,String(links),document.readyState,avatar]"
    L".join(String.fromCharCode(31));})()";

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

// One background page for the whole sync: creating a page in an app-mode
// browser creates a window, so both libraries are read by navigating the same
// one and it is closed once at the end.
struct Scrape {
    std::wstring targetId;
    std::wstring sessionId;
    bool open{};
};

// Moves the scrape window past the right edge of every monitor and keeps it in
// the normal state. A minimized window makes its page hidden, and a hidden page
// is exactly the case that produced an empty read.
void park(cdp::Session& session, const std::wstring& targetId) {
    std::string windowResult;
    std::wstring scratch;
    std::wstring params = L"{\"targetId\":\"" + targetId + L"\"}";
    if (!session.call(L"Browser.getWindowForTarget", params, &windowResult, scratch, 4000)) return;
    auto at = windowResult.find("\"windowId\":");
    if (at == std::string::npos) return;
    long long id = atoll(windowResult.c_str() + at + 11);
    const int parked = GetSystemMetrics(SM_CXVIRTUALSCREEN) + GetSystemMetrics(SM_XVIRTUALSCREEN) + 64;
    std::wstring bounds = L"{\"windowId\":" + std::to_wstring(id) + L",\"bounds\":{\"left\":" +
                          std::to_wstring(parked) + L",\"top\":0,\"width\":1024,\"height\":768,\"windowState\":\"normal\"}}";
    session.call(L"Browser.setWindowBounds", bounds, nullptr, scratch, 4000);
}

bool openScrape(cdp::Session& session, Scrape& scrape, std::wstring& error) {
    if (!session.newTarget(L"about:blank", scrape.targetId, error)) return false;
    if (!session.attach(scrape.targetId, scrape.sessionId, error)) {
        session.closeTarget(scrape.targetId);
        return false;
    }
    // The scrape page is hidden, and a hidden page is a page YouTube's main
    // site may never render: its playlists page came back as an empty document
    // (no title, no links) while YouTube Music's rendered in the same window.
    // A focused, non-minimized page that is only parked off every monitor keeps
    // both sites rendering, and nobody sees it.
    std::wstring scratch;
    session.callIn(scrape.sessionId, L"Emulation.setFocusEmulationEnabled", L"{\"enabled\":true}", scratch,
                   4000);
    park(session, scrape.targetId);
    session.callIn(scrape.sessionId, L"Page.enable", L"{}", scratch, 4000);
    scrape.open = true;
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
    for (int attempt = 0; attempt < 40; ++attempt) {
        std::wstring line;
        std::wstring scratch;
        if (session.evaluateIn(scrape.sessionId, diagScript, &line, scratch, 5000)) {
            auto fields = splitFields(line, wchar_t(0x1F));
            if (fields.size() >= 5) {
                out.url = fields[0];
                out.title = fields[1];
                out.marker = fields[2];
                out.links = _wtoi(fields[3].c_str());
                if (fields[4] == L"complete" && (out.links > 0 || out.marker != L"unknown")) {
                    ready = true;
                    break;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    std::wstring text;
    std::wstring scratch;
    if (!session.evaluateIn(scrape.sessionId, extractScript, &text, scratch, 12000)) {
        out.note = L"the playlist links could not be read";
        return false;
    }
    rows = parse(text, page.origin);
    out.lists = int(rows.size());
    out.ok = true;
    if (out.marker == L"out") {
        out.note = L"signed out in this pane";
    } else if (!ready) {
        // Never report a page that did not render as "signed in, no playlists":
        // that is the reading that made an empty YouTube side look complete.
        out.note = L"the page did not render; the read timed out";
        out.ok = false;
    } else if (out.lists == 0) {
        out.note = L"signed in, no playlists";
    } else {
        out.note = L"read";
    }
    return true;
}

} // namespace

Store& store() { return state; }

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

std::wstring authMarker(cdp::Session& session) {
    std::wstring text;
    std::wstring error;
    if (!session.evaluate(diagScript, &text, error, 3000)) return L"unknown";
    const auto fields = splitFields(text, wchar_t(0x1F));
    if (fields.size() < 3) return L"unknown";
    return fields[2];
}

void load() {
    std::ifstream file(std::filesystem::path(cachePath()), std::ios::binary);
    if (!file) return;
    std::lock_guard<std::mutex> lock(gate);
    state.lists.clear();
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
        if (!playlist.id.empty()) state.lists.push_back(playlist);
    }
    state.everSynced = !state.lists.empty();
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
    std::ofstream file(std::filesystem::path(cachePath()), std::ios::binary | std::ios::trunc);
    if (!file) return;
    for (const auto& playlist : copy.lists)
        file << toUtf8(playlist.title) << '\t' << toUtf8(playlist.id) << '\t' << toUtf8(playlist.origin) << '\n';
}

bool syncFromPane(cdp::Session& session, std::wstring& detail) {
    unsigned long long startedEpoch = 0;
    {
        std::lock_guard<std::mutex> lock(gate);
        if (state.busy) return false;
        state.busy = true;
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
    const bool videoNeedsSignIn = video && (video->marker == L"out" || !video->ok);

    std::lock_guard<std::mutex> lock(gate);
    state.busy = false;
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
    if (ok) {
        state.lists = merged;
        state.everSynced = true;
        state.syncedAt = stamp;
        if (state.lists.empty()) {
            state.status = state.auth == AuthState::SignedOut
                               ? L"YouTube Music is signed out; sign in, then sync again."
                               : L"No playlists on this account yet.";
        } else if (videoNeedsSignIn) {
            wchar_t line[160]{};
            swprintf_s(line, L"%d playlists · YouTube is not signed in here", int(state.lists.size()));
            state.status = line;
        } else {
            wchar_t line[128]{};
            swprintf_s(line, L"%d playlists", int(state.lists.size()));
            state.status = line;
        }
    } else {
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
