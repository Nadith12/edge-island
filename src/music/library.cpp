// Playlist libraries from both sites.
//
// The playlists are the ones the signed-in pages already render: a background
// page opens each site's library in the pane's own profile (same Google
// session), the visible playlist links are read, and the page is closed. No
// Google API client, no key, no cookie or token is read or stored.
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
    int need = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), int(value.size()), nullptr, 0);
    std::wstring out(size_t(need), 0);
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), int(value.size()), out.data(), need);
    return out;
}

// The page script returns rows separated by U+001E, fields by U+001F. Using
// control characters keeps the whole thing a plain string through DevTools,
// so nothing here has to parse site markup or JSON.
const wchar_t* countScript = L"(function(){return String(document.querySelectorAll('a[href*=\"list=\"]').length);})()";

const wchar_t* extractScript =
    L"(function(){var rows=[],seen={};"
    L"var links=document.querySelectorAll('a[href*=\"list=\"]');"
    L"for(var i=0;i<links.length;i++){var a=links[i];"
    L"var href=a.getAttribute('href')||'';"
    L"var m=/[?&]list=([A-Za-z0-9_-]+)/.exec(href);if(!m)continue;"
    L"var id=m[1];if(id.indexOf('RD')===0)continue;if(seen[id])continue;"
    L"var t=(a.getAttribute('aria-label')||a.textContent||'');"
    L"t=t.replace(/\\s+/g,' ').trim();t=t.replace(/^Playlist:\\s*/i,'');"
    L"if(!t)continue;if(t.length>90)t=t.slice(0,90);"
    L"seen[id]=1;rows.push(t+String.fromCharCode(31)+id);}"
    L"return rows.join(String.fromCharCode(30));})()";

const wchar_t* signedOutScript =
    L"(function(){var s=document.querySelector("
    L"'a[href*=\"ServiceLogin\"],a[href*=\"accounts.google.com/ServiceLogin\"],"
    L"ytmusic-sign-in-button-renderer,ytd-button-renderer a[href*=\"accounts.google.com\"]');"
    L"return s?'out':'in';})()";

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
};

bool readOne(cdp::Session& session, const Page& page, std::vector<Playlist>& out, bool& signedOut,
             std::wstring& error) {
    std::wstring targetId;
    if (!session.newTarget(page.url, targetId, error)) return false;
    std::wstring sessionId;
    if (!session.attach(targetId, sessionId, error)) {
        session.closeTarget(targetId);
        return false;
    }
    // Keep the scrape window out of the way; app mode gives each target its own
    // window, so a minimised one costs nothing visually.
    std::string windowResult;
    std::wstring scratch;
    std::wstring windowParams = L"{\"targetId\":\"" + targetId + L"\"}";
    if (session.call(L"Browser.getWindowForTarget", windowParams, &windowResult, scratch, 4000)) {
        // windowResult is a small object; pull "windowId" out by hand.
        auto at = windowResult.find("\"windowId\":");
        if (at != std::string::npos) {
            long long id = atoll(windowResult.c_str() + at + 11);
            std::wstring params = L"{\"windowId\":" + std::to_wstring(id) +
                                  L",\"bounds\":{\"windowState\":\"minimized\"}}";
            session.call(L"Browser.setWindowBounds", params, nullptr, scratch, 4000);
        }
    }

    bool ready = false;
    for (int attempt = 0; attempt < 24 && !ready; ++attempt) {
        std::wstring count;
        if (session.evaluateIn(sessionId, countScript, &count, scratch, 4000)) ready = count != L"0";
        if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    std::wstring text;
    bool ok = session.evaluateIn(sessionId, extractScript, &text, error, 12000);
    if (!ready) {
        std::wstring marker;
        if (session.evaluateIn(sessionId, signedOutScript, &marker, scratch, 4000) && marker == L"out")
            signedOut = true;
    }
    session.closeTarget(targetId);
    if (!ok) return false;
    for (auto& playlist : parse(text, page.origin)) out.push_back(playlist);
    return true;
}

} // namespace

Store& store() { return state; }

Store snapshot() {
    std::lock_guard<std::mutex> lock(gate);
    return state;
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
    {
        std::lock_guard<std::mutex> lock(gate);
        if (state.busy) return false;
        state.busy = true;
        state.status = L"Reading both libraries…";
        state.signedOut = false;
    }
    static const Page pages[] = {
        {L"https://music.youtube.com/library/playlists", L"music"},
        {L"https://www.youtube.com/feed/playlists", L"video"},
    };
    std::vector<Playlist> found;
    bool signedOut = false;
    std::wstring error;
    bool ok = true;
    for (const auto& page : pages) {
        if (!readOne(session, page, found, signedOut, error)) {
            ok = false;
            break;
        }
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

    std::lock_guard<std::mutex> lock(gate);
    state.busy = false;
    if (ok) {
        state.lists = merged;
        state.everSynced = true;
        state.signedOut = signedOut && merged.empty();
        state.syncedAt = stamp;
        if (state.lists.empty()) {
            state.status = state.signedOut ? L"Brave is signed out; sign in, then sync again."
                                           : L"No playlists on this account yet.";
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
    if (playlist.origin == L"video") return L"https://www.youtube.com/playlist?list=" + playlist.id;
    return L"https://music.youtube.com/playlist?list=" + playlist.id;
}

} // namespace library
} // namespace music
