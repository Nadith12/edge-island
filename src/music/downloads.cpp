#include "downloads.h"
#include "../profile.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winhttp.h>
#include <algorithm>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>

namespace music::downloads {
namespace {
namespace fs = std::filesystem;
using namespace winrt::Windows::Data::Json;
using std::wstring;

struct Entry {
    Item item; // File and artwork names relative to the playlist's media directory.
    uintmax_t bytes{};
    int height{};
    wstring error;
    bool unavailable{}, unavailableAtSource{};
};
struct Manifest {
    Playlist list;
    bool video{}, changed{};
    int additions{}, removals{}, eligibleAdditions{}, unlisted{};
    std::time_t snapshot{};
    std::vector<Entry> entries;
};
struct Job {
    Playlist list;
    bool video{}, check{}, recheck{};
    fs::path root, folder;
    std::atomic<bool> paused{}, cancelled{};
    bool interrupted() const { return paused || cancelled; }
};

std::mutex gate;
std::condition_variable wake;
std::thread worker;
std::atomic<bool> stopping{};
bool scanRequested{}, saveRequested{};
std::set<wstring> requestedChecks; // An empty ID requests the entire library.
constexpr wchar_t legacyFailure[] = L"Source unavailable. Check connection or retry.";
constexpr wchar_t trackFailure[] = L"Couldn’t download this track. Check connection or retry.";
constexpr wchar_t hiddenReason[] = L"Unavailable on YouTube. Skipped for offline playback.";
HWND target{};
fs::path selectedRoot;
std::map<wstring,Status> catalog;
std::deque<std::shared_ptr<Job>> jobs;
std::shared_ptr<Job> activeCheck;

void changed() {
    if (target) PostMessageW(target, ChangedMessage, 0, 0);
}

bool validId(const wstring& id) {
    return !id.empty() && id.size() <= 128 &&
        id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == id.npos;
}

wstring cleanName(wstring text) {
    for (auto& c : text)
        if (c < 32 || wcschr(L"<>:\"/\\|?*%",c)) c = L'_';
    if (text.size() > 62) text.resize(62);
    while (!text.empty() && (text.back() == L'.' || text.back() == L' ' || IS_HIGH_SURROGATE(text.back())))
        text.pop_back();
    return text.empty() ? L"Untitled" : text;
}

bool redirect(const fs::path& path, DWORD flags) {
    if (!(flags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    // A locally available OneDrive file can have a reparse tag. Only accept
    // non-redirecting tags. Never follow a symlink or a directory junction.
    winrt::handle file{CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr)};
    FILE_ATTRIBUTE_TAG_INFO tag{};
    return !file || !GetFileInformationByHandleEx(file.get(),FileAttributeTagInfo,&tag,sizeof(tag)) ||
           IsReparseTagNameSurrogate(tag.ReparseTag);
}

bool plainDirectory(const fs::path& path) {
    const DWORD flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_DIRECTORY) && !redirect(path,flags);
}

bool ordinaryFile(const fs::path& path) {
    const DWORD flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE |
        FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) && !redirect(path,flags);
}

bool safeName(const wstring& name) {
    return !name.empty() && name.find_first_of(L":/\\\r\n") == name.npos &&
        name.find(L'\0') == name.npos && name != L"." && name != L"..";
}

bool readableMedia(const fs::path& file) {
    // Reject HTML quota pages, zero-filled files, and the wrong container
    // before advertising a completed copy. libVLC still verifies decodability.
    std::ifstream stream(file,std::ios::binary);
    char bytes[12]{};
    if (!stream.read(bytes,sizeof(bytes))) return false;
    return file.extension()==L".webm" ? !memcmp(bytes,"\x1a\x45\xdf\xa3",4) : !memcmp(bytes+4,"ftyp",4);
}

bool usable(const fs::path& folder, const Entry& entry) {
    const auto& name = entry.item.path;
    if (!safeName(name) || !entry.bytes) return false;
    const auto ext = fs::path(name).extension();
    if (ext != L".webm" && ext != (entry.item.video ? L".mp4" : L".m4a")) return false;
    auto path = folder / L"media" / name;
    std::error_code ec;
    return ordinaryFile(path) && fs::file_size(path,ec) == entry.bytes && !ec && readableMedia(path);
}

bool store(const fs::path& file, const std::string& data) {
    // Write beside the destination so publishing works on a removable volume too.
    static std::atomic<unsigned> sequence{};
    const auto tmp = file.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId()) +
                     L"." + std::to_wstring(++sequence);
    HANDLE handle = CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    bool ok = WriteFile(handle,data.data(),DWORD(data.size()),&written,nullptr) && written == data.size();
    CloseHandle(handle);
    // A concurrent playlist read or a sync client can briefly deny replacement.
    // Keep the old snapshot intact throughout that window.
    for (int attempt=0; ok && attempt<6; ++attempt) {
        if (MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        const auto error = GetLastError();
        if (error!=ERROR_SHARING_VIOLATION && error!=ERROR_ACCESS_DENIED) break;
        Sleep(10u<<attempt);
    }
    DeleteFileW(tmp.c_str());
    return false;
}

JsonObject readObject(const fs::path& path) {
    if (!ordinaryFile(path)) return nullptr;
    std::ifstream file(path,std::ios::binary | std::ios::ate);
    auto length = file.tellg();
    if (length <= 0 || length > 32*1024*1024) return nullptr;
    std::string text(size_t(length),'\0');
    file.seekg(0);
    if (!file.read(text.data(),std::streamsize(text.size()))) return nullptr;
    JsonObject object{nullptr};
    if (!JsonObject::TryParse(winrt::to_hstring(text),object)) return nullptr;
    return object;
}

void put(JsonObject const& object, const wchar_t* key, const wstring& value) {
    object.SetNamedValue(key,JsonValue::CreateStringValue(value));
}

JsonObject header(const Playlist& list, bool video) {
    JsonObject object;
    object.SetNamedValue(L"version",JsonValue::CreateNumberValue(1));
    put(object,L"id",list.id);
    put(object,L"title",list.title);
    put(object,L"origin",list.origin);
    object.SetNamedValue(L"both",JsonValue::CreateBooleanValue(list.both));
    object.SetNamedValue(L"video",JsonValue::CreateBooleanValue(video));
    return object;
}

Playlist readList(JsonObject const& object) {
    Playlist list;
    list.id = object.GetNamedString(L"id",L"");
    list.title = object.GetNamedString(L"title",L"");
    list.origin = object.GetNamedString(L"origin",L"video");
    list.both = object.GetNamedBoolean(L"both",false);
    if (!validId(list.id) || object.GetNamedNumber(L"version",0) != 1) return {};
    return list;
}

Manifest readManifest(const fs::path& path) {
    Manifest m;
    try {
        auto doc = readObject(path);
        if (!doc) return {};
        m.list = readList(doc);
        if (m.list.id.empty()) return {};
        m.video = doc.GetNamedBoolean(L"video");
        m.changed = doc.GetNamedBoolean(L"changed",false);
        m.additions = int(std::clamp(doc.GetNamedNumber(L"added",0),0.,1e7));
        m.eligibleAdditions = int(std::clamp(doc.GetNamedNumber(L"eligibleAdded",m.additions),0.,double(m.additions)));
        m.removals = int(std::clamp(doc.GetNamedNumber(L"removed",0),0.,1e7));
        m.unlisted = int(std::clamp(doc.GetNamedNumber(L"unlisted",0),0.,1e7));
        m.snapshot = std::time_t(std::clamp(doc.GetNamedNumber(L"snapshot",0),0.,1e11));
        const auto entries = doc.GetNamedArray(L"entries");
        for (const auto& value : entries) {
            auto row = value.GetObject();
            Entry e;
            e.item.video = m.video;
            e.item.id = row.GetNamedString(L"id");
            e.item.title = row.GetNamedString(L"title",L"");
            e.item.artist = row.GetNamedString(L"artist",L"");
            e.item.duration = row.GetNamedNumber(L"duration",0);
            e.height = int(std::clamp(row.GetNamedNumber(L"height",0),0.,32768.));
            e.item.path = row.GetNamedString(L"file",L"");
            e.item.art = row.GetNamedString(L"art",L"");
            e.error = row.GetNamedString(L"error",L"");
            e.unavailable = row.GetNamedBoolean(L"unavailable",false) ||
                row.GetNamedString(L"status",L"")==L"unavailable";
            e.unavailableAtSource = e.unavailable && row.GetNamedBoolean(L"unavailableAtSource",false);
            const auto bytes = row.GetNamedNumber(L"bytes",0);
            if (bytes > 0 && bytes < 9e15) e.bytes = uintmax_t(bytes);
            if (!validId(e.item.id) || !safeName(e.item.path)) e.item.path.clear();
            if (!safeName(e.item.art)) e.item.art.clear();
            m.entries.push_back(std::move(e));
        }
    } catch (winrt::hresult_error const&) { return {}; }
    return m;
}

bool exportList(const fs::path& folder, const Manifest& m) {
    std::string data = "#EXTM3U\n";
    for (auto& entry : m.entries) {
        if (!entry.item.path.empty()) data += "media/" + winrt::to_string(entry.item.path) + "\n";
    }
    return store(folder / L"playlist.m3u8",data);
}

bool saveManifest(const fs::path& folder, const Manifest& m, bool pending, const Manifest* playable=nullptr) {
    auto doc = header(m.list,m.video);
    doc.SetNamedValue(L"changed",JsonValue::CreateBooleanValue(m.changed));
    doc.SetNamedValue(L"added",JsonValue::CreateNumberValue(m.additions));
    doc.SetNamedValue(L"eligibleAdded",JsonValue::CreateNumberValue(m.eligibleAdditions));
    doc.SetNamedValue(L"removed",JsonValue::CreateNumberValue(m.removals));
    doc.SetNamedValue(L"unlisted",JsonValue::CreateNumberValue(m.unlisted));
    doc.SetNamedValue(L"snapshot",JsonValue::CreateNumberValue(double(m.snapshot)));
    JsonArray items;
    for (const auto& entry : m.entries) {
        JsonObject row;
        put(row,L"id",entry.item.id);
        put(row,L"title",entry.item.title);
        put(row,L"artist",entry.item.artist);
        put(row,L"file",entry.item.path);
        put(row,L"art",entry.item.art);
        put(row,L"error",entry.error);
        row.SetNamedValue(L"unavailable",JsonValue::CreateBooleanValue(entry.unavailable));
        if (entry.unavailableAtSource) row.SetNamedValue(L"unavailableAtSource",JsonValue::CreateBooleanValue(true));
        put(row,L"status",!entry.item.path.empty() ? L"saved" : entry.unavailable ? L"unavailable" :
            entry.error.empty() ? L"pending" : L"failed");
        row.SetNamedValue(L"position",JsonValue::CreateNumberValue(items.Size()+1));
        row.SetNamedValue(L"height",JsonValue::CreateNumberValue(entry.height));
        row.SetNamedValue(L"duration",JsonValue::CreateNumberValue(entry.item.duration));
        row.SetNamedValue(L"bytes",JsonValue::CreateNumberValue(double(entry.bytes)));
        items.Append(row);
    }
    doc.SetNamedValue(L"entries",items);
    const auto path = folder / (pending ? L"pending.json" : L"playlist.json");
    const auto data = winrt::to_string(doc.Stringify());
    if (!store(path,data)) return false;
    if (pending) return true;
    // A corrupt/missing manifest can be recovered without access to the network.
    store(folder / L"playlist.backup.json",data);
    return exportList(folder,playable ? *playable : m);
}

Manifest stored(const fs::path& folder, const wstring& wanted={}) {
    if (!plainDirectory(folder.parent_path()) || !plainDirectory(folder) || !plainDirectory(folder/L"media")) return {};
    auto m = readManifest(folder/L"playlist.json");
    if (m.entries.empty()) m = readManifest(folder/L"playlist.backup.json");
    if (!wanted.empty() && m.list.id!=wanted) return {};
    return m;
}

Manifest validated(const fs::path& folder, Manifest m) {
    for (auto& entry : m.entries)
        if (!usable(folder,entry)) entry.item.path.clear();
    return m;
}

Manifest saved(const fs::path& folder, const wstring& wanted={}) {
    return validated(folder,stored(folder,wanted));
}

Status describe(const fs::path& folder, const Manifest& m) {
    Status result;
    result.folder = folder.wstring();
    result.playlist = m.list;
    result.video = m.video;
    result.total = int(m.entries.size()) + m.unlisted;
    result.update = m.changed;
    int minHeight{}, maxHeight{};
    for (const auto& entry : m.entries) {
        if (!entry.item.path.empty()) {
            ++result.saved;
            if (entry.height>0) {
                minHeight = minHeight ? std::min(minHeight,entry.height) : entry.height;
                maxHeight = std::max(maxHeight,entry.height);
            }
        }
        else if (entry.unavailable) {
            ++result.unavailable;
            result.issues.push_back({entry.item.title.empty() ? L"Unavailable track" : entry.item.title,
                                     hiddenReason,true});
        } else {
            if (result.detail.empty() && !entry.error.empty()) result.detail = entry.error;
            result.issues.push_back({entry.item.title.empty() ? L"Unavailable track" : entry.item.title,
                                     entry.error.empty() ? L"File missing or unfinished." : entry.error});
        }
    }
    if (m.unlisted) {
        // The site reported more songs than it actually displayed. Do not
        // invent IDs, positions or availability for the unseen remainder.
        result.detail = std::to_wstring(m.unlisted)+L" not listed by YouTube. Retry later.";
        result.issues.push_back({L"Playlist incomplete",result.detail});
    }
    result.complete = result.saved > 0 && !result.missing() && !m.eligibleAdditions;
    if (m.changed) {
        result.detail = m.additions || m.removals
            ? std::to_wstring(m.additions)+L" added, "+std::to_wstring(m.removals)+L" removed"
            : L"Playlist order changed";
    } else if (result.complete) {
        result.detail = L"Saved for offline playback";
        if (minHeight) {
            result.detail += L" · " + std::to_wstring(minHeight) + L"p";
            if (minHeight!=maxHeight) result.detail += L"–"+std::to_wstring(maxHeight)+L"p";
        }
    } else if (result.total && !result.missing()) result.detail=L"No tracks available to save.";
    else if (result.total && result.detail.empty()) result.detail=L"Retry missing tracks.";
    return result;
}

fs::path executable() {
    wchar_t self[32768]{};
    if (!GetModuleFileNameW(nullptr,self,ARRAYSIZE(self))) return {};
    return fs::path(self).parent_path()/L"tools"/L"yt-dlp.exe";
}

void publish(Job& job, Status status) {
    std::lock_guard lock(gate);
    if (job.interrupted() || stopping || selectedRoot != job.root) return;
    catalog[job.list.id] = std::move(status);
    changed();
}

void progress(Job& job, int percent, const wstring& detail) {
    std::lock_guard lock(gate);
    if (job.interrupted() || stopping || selectedRoot != job.root) return;
    auto& s = catalog[job.list.id];
    s.progress = percent;
    s.detail = detail;
    changed();
}

struct Result {
    bool ok{};
    std::string output;
    wstring issue;
    bool unavailable{};
};

// Run directly. Only the anonymous output pipe and a null stdin are inherited.
// A job owns both yt-dlp's bootloader and its child; pausing never touches Brave.
Result run(Job& job, const wstring& options, const fs::path& cwd, int completed = 0, int total = 0) {
    const auto tool = executable();
    if (!ordinaryFile(tool)) return {false,{},L"yt-dlp is missing. Repair Edge Island."};
    const wstring defaults = L" --ignore-config --no-plugin-dirs --no-js-runtimes --no-remote-components"
        L" --no-cache-dir --color never --encoding utf-8 --socket-timeout 15"
        L" --retries 3 --extractor-retries 2 --retry-sleep http:exp=1:8";
    auto command = L"\"" + tool.wstring() + L"\"" + defaults;
    const auto runtime = tool.parent_path()/L"deno.exe";
    if (ordinaryFile(runtime)) command += L" --js-runtimes \"deno:" + runtime.wstring() + L"\"";
    command += L" " + options;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit),nullptr,TRUE};
    HANDLE read{}, write{};
    winrt::handle input{CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&inherit,OPEN_EXISTING,0,nullptr)};
    const Result failed{false,{},L"Could not launch yt-dlp."};
    if (!input || !CreatePipe(&read,&write,&inherit,0)) return failed;
    winrt::handle reader{read}, writer{write}, group{CreateJobObjectW(nullptr,nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!group || !SetInformationJobObject(group.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return failed;
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
    std::vector<unsigned char> storage(bytes);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = input.get();
    start.StartupInfo.hStdOutput = start.StartupInfo.hStdError = write;
    start.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(start.lpAttributeList,1,0,&bytes)) return failed;
    HANDLE allowed[]{input.get(),write};
    PROCESS_INFORMATION spawned{};
    bool started = UpdateProcThreadAttribute(start.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        allowed,sizeof(allowed),nullptr,nullptr) &&
        CreateProcessW(tool.c_str(),command.data(),nullptr,nullptr,TRUE,
            CREATE_NO_WINDOW|CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT,nullptr,cwd.c_str(),&start.StartupInfo,&spawned);
    DeleteProcThreadAttributeList(start.lpAttributeList);
    if (!started) return failed;
    winrt::handle process{spawned.hProcess}, thread{spawned.hThread};
    writer.close();
    if (!AssignProcessToJobObject(group.get(),process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        TerminateProcess(process.get(),1);
        return failed;
    }
    Result result;
    auto lastData = GetTickCount64();
    bool done = false;
    for (;;) {
        if (stopping || job.interrupted() || GetTickCount64()-lastData > 120000) {
            TerminateJobObject(group.get(),1);
            WaitForSingleObject(process.get(),2000);
            return {false,{},L"Download timed out. Retry when connected."};
        }
        DWORD available{};
        if (PeekNamedPipe(read,nullptr,0,nullptr,&available,nullptr) && available) {
            char buffer[16384];
            DWORD n{};
            if (!ReadFile(read,buffer,std::min<DWORD>(available,sizeof(buffer)),&n,nullptr)) return failed;
            lastData = GetTickCount64();
            result.output.append(buffer,n);
            if (result.output.size() > 64*1024*1024) return {false,{},L"Playlist response is too large."};
            if (total) {
                const size_t marker = result.output.rfind("EI_PERCENT:");
                if (marker != std::string::npos) {
                    int pct = std::clamp(atoi(result.output.c_str()+marker+11),0,100);
                    progress(job,(completed*100+pct)/total,L"Downloading " + std::to_wstring(completed+1) +
                             L" of " + std::to_wstring(total));
                    result.output.erase(0,marker+11);
                }
            }
        } else if (done) break;
        else done = WaitForSingleObject(process.get(),50) == WAIT_OBJECT_0;
    }
    DWORD code{};
    result.ok = GetExitCodeProcess(process.get(),&code) && code == 0;
    if (!result.ok) {
        const auto& log = result.output;
        if (log.find("private") != log.npos || log.find("Sign in") != log.npos || log.find("login") != log.npos)
            result.issue = L"Private or sign-in required.";
        else if (log.find("format is not available") != log.npos)
            result.issue = job.video ? L"Video with sound unavailable." : L"Audio unavailable.";
        else if (log.find("disk") != log.npos || log.find("Permission denied") != log.npos || log.find("No space") != log.npos)
            result.issue = L"Check storage and folder access.";
        else if (log.find("Video unavailable. This video is not available") != log.npos ||
                 log.find("This video has been removed") != log.npos ||
                 log.find("This video is no longer available") != log.npos) {
            result.unavailable = true;
            result.issue = hiddenReason;
        } else result.issue = trackFailure;
    }
    return result;
}

// yt-dlp's flat JSON explicitly uses null for many unknown fields. The
// WinRT GetNamedString/Number overloads only default missing properties.
wstring optionalString(const JsonObject& object, const wchar_t* key, const wstring& fallback = {}) {
    auto value = object.GetNamedValue(key,nullptr);
    return value && value.ValueType() == JsonValueType::String ? wstring(value.GetString()) : fallback;
}

double optionalNumber(const JsonObject& object, const wchar_t* key) {
    auto value = object.GetNamedValue(key,nullptr);
    return value && value.ValueType() == JsonValueType::Number ? value.GetNumber() : 0;
}

// A filtered playlist can still report the original playlist_count. Match it
// against the complete ordered list, including duplicate occurrences, before
// treating any omission as an unavailable source. A truncated response alone
// is never evidence that a track is unavailable.
size_t hiddenCount(const std::string& diagnostics) {
    for (const char* phrase : {" unavailable videos are hidden"," unavailable video is hidden"}) {
        const auto end = diagnostics.find(phrase);
        if (end == std::string::npos) continue;
        auto first = end;
        while (first && diagnostics[first-1]>='0' && diagnostics[first-1]<='9') --first;
        if (first<end && end-first<=8) return strtoul(diagnostics.c_str()+first,nullptr,10);
    }
    return 0;
}

JsonObject listing(const std::string& output, size_t& hidden) {
    auto start = output.starts_with("{") ? 0 : output.find("\n{");
    if (start==output.npos) return nullptr;
    if (output[start]=='\n') ++start;
    const auto end = output.find_first_of("\r\n",start);
    hidden = hiddenCount(output.substr(0,start));
    if (!hidden && end!=output.npos) hidden = hiddenCount(output.substr(end));
    return JsonObject::Parse(winrt::to_hstring(output.substr(start,end-start)));
}

bool applyVisibleList(Manifest& full, const JsonObject& filtered, size_t hidden) {
    if (!filtered || optionalString(filtered,L"id")!=full.list.id) return false;
    auto entries = filtered.GetNamedArray(L"entries");
    if (entries.Size()+hidden!=full.entries.size()) return false;
    const auto count = optionalNumber(filtered,L"playlist_count");
    if (count && count!=entries.Size() && count!=full.entries.size()) return false;
    std::vector<wstring> visible;
    std::set<wstring> ids;
    for (const auto& value : entries) {
        if (value.ValueType()!=JsonValueType::Object) return false;
        auto id = optionalString(value.GetObject(),L"id");
        if (!validId(id)) return false;
        ids.insert(id);
        visible.push_back(std::move(id));
    }
    size_t i = 0;
    for (const auto& entry : full.entries) {
        if (!ids.contains(entry.item.id)) continue;
        if (i>=visible.size() || visible[i++]!=entry.item.id) return false;
    }
    if (i!=visible.size()) return false;
    for (auto& entry : full.entries)
        if (!ids.contains(entry.item.id)) entry.unavailable = true;
    return true;
}

bool needsLibrary(const Result& result) {
    const auto& log = result.output;
    return log.find("The playlist does not exist")!=log.npos ||
           log.find("This playlist does not exist")!=log.npos ||
           log.find("Sign in")!=log.npos || log.find("private playlist")!=log.npos ||
           log.find("This playlist is private")!=log.npos;
}

wstring playlistError(const Result& result) {
    // YouTube deliberately gives the same response for a private playlist
    // viewed signed out and a missing playlist. Neither is a track failure.
    const auto& log = result.output;
    if (log.find("The playlist does not exist")!=log.npos ||
        log.find("This playlist does not exist")!=log.npos)
        return L"Playlist private or missing. Downloader is signed out.";
    if (log.find("Sign in")!=log.npos || log.find("private playlist")!=log.npos)
        return L"Playlist needs sign-in. Try playing in Brave.";
    if (log.find("HTTP Error 429")!=log.npos)
        return L"YouTube is limiting requests. Try again later.";
    if (log.find("timed out")!=log.npos || log.find("getaddrinfo failed")!=log.npos)
        return L"Couldn’t reach YouTube to read the playlist.";
    if (result.issue==trackFailure || result.unavailable)
        return L"Couldn’t read this playlist from YouTube.";
    return result.issue;
}

wstring enumerate(Job& job, Manifest& m, bool verifyAvailability) {
    auto playlist = job.list;
    playlist.url.clear(); // Only playlists from the two built-in library origins.
    const auto options = L"--flat-playlist --dump-single-json --yes-playlist -- " + library::urlFor(playlist);
    const bool personal = playlist.id==L"LL" || playlist.id==L"LM" || playlist.id==L"WL" || playlist.id==L"SS";
    auto result = personal ? Result{} : run(job,options,executable().parent_path());
    const bool fromLibrary = !result.ok;
    if (fromLibrary) {
        if (!personal && !needsLibrary(result)) return playlistError(result);
        if (!job.check) progress(job,-1,L"Reading playlist in Brave…");
        wstring error;
        if (!library::readPlaylistRows(playlist,!job.check || job.recheck,
            [&]{return stopping || job.interrupted();},result.output,error))
            return error.empty() ? (personal ? L"Open Brave and sign in to read this playlist." : playlistError(result)) : error;
    }
    try {
        size_t hidden{};
        const auto doc = listing(result.output,hidden);
        if (!doc) return L"Could not read this playlist.";
        if (optionalString(doc,L"id") != playlist.id) return L"Unexpected playlist. Retry.";
        const auto entries = doc.GetNamedArray(L"entries");
        if (!entries.Size()) return L"Playlist empty or private.";
        if (optionalNumber(doc,L"playlist_count") > entries.Size()) return L"Incomplete list. Try again.";
        m.list = playlist;
        m.video = job.video;
        if (fromLibrary) m.unlisted=int(std::clamp(optionalNumber(doc,L"unlisted"),0.,1e7));
        m.snapshot = std::time(nullptr);
        for (const auto& value : entries) {
            Entry entry;
            entry.item.video = job.video;
            if (value.ValueType() == JsonValueType::Object) {
                auto item = value.GetObject();
                entry.item.id = optionalString(item,L"id");
                entry.item.title = optionalString(item,L"title",L"Untitled");
                entry.item.artist = optionalString(item,L"artist",optionalString(item,L"uploader"));
                entry.item.duration = optionalNumber(item,L"duration");
                auto access = optionalString(item,L"availability");
                entry.unavailable = access==L"unavailable";
                if (access == L"private" || access == L"premium_only" || access == L"subscriber_only")
                    entry.error = L"Restricted video.";
            }
            if (!validId(entry.item.id)) entry.error = L"Unavailable entry.";
            m.entries.push_back(std::move(entry));
        }
        if (!fromLibrary && (hidden || verifyAvailability)) {
            if (job.interrupted() || stopping) return L"Cancelled";
            auto filtered = run(job,L"--compat-options no-youtube-unavailable-videos " + options,
                                executable().parent_path());
            if (!filtered.ok) return playlistError(filtered);
            size_t reported{};
            auto visible = listing(filtered.output,reported);
            if ((reported && hidden && reported!=hidden) ||
                !applyVisibleList(m,visible,hidden ? hidden : reported))
                return L"Playlist changed or incomplete. Try again.";
        }
        return {};
    } catch (winrt::hresult_error const&) { return L"Could not read this playlist."; }
}

// A flat listing can include an ID whose individual source explicitly refused
// playback. A routine sync must not erase that evidence. An explicit recheck
// probes only that same ID, without writing media or trying another source.
void retainSourceFailures(Job& job, const Manifest& old, Manifest& next) {
    std::map<wstring,bool> blocked;
    for (const auto& e : old.entries)
        if (e.unavailableAtSource && validId(e.item.id)) blocked.emplace(e.item.id,true);
    if (blocked.empty()) return;
    std::set<wstring> checked;
    for (auto& e : next.entries) {
        auto it = blocked.find(e.item.id);
        if (it==blocked.end()) continue;
        if (!e.unavailable && job.recheck && checked.insert(e.item.id).second) {
            if (stopping || job.interrupted()) return;
            const auto result = run(job,L"--no-warnings --no-playlist --simulate --print id -- https://www.youtube.com/watch?v="+e.item.id,
                                    executable().parent_path());
            if (result.ok && result.output.substr(0,result.output.find_first_of("\r\n"))==winrt::to_string(e.item.id))
                it->second = false;
        }
        if (it->second) e.unavailable = e.unavailableAtSource = true;
    }
}

void compare(Manifest& old, const Manifest& next) {
    old.changed = !std::equal(old.entries.begin(),old.entries.end(),next.entries.begin(),next.entries.end(),
        [](const Entry& a, const Entry& b) { return a.item.id == b.item.id; });
    std::map<wstring,int> oldCounts;
    for (const auto& e : old.entries) ++oldCounts[e.item.id];
    old.additions = old.removals = old.eligibleAdditions = 0;
    std::map<wstring,const Entry*> availability;
    for (const auto& e : next.entries) {
        availability[e.item.id] = &e;
        if (--oldCounts[e.item.id] < 0) {
            ++old.additions;
            if (!e.unavailable) ++old.eligibleAdditions;
        }
    }
    for (auto& [id,count] : oldCounts) if (count>0) old.removals+=count;
    // A metadata refresh does not apply new ordering or touch saved media.
    // It can resolve an older generic failure or make a returned track retryable.
    for (auto& e : old.entries) {
        const auto found = availability.find(e.item.id);
        if (found==availability.end()) continue;
        if (e.unavailable || e.error==legacyFailure) e.error.clear();
        e.unavailable = found->second->unavailable;
        e.unavailableAtSource = found->second->unavailableAtSource;
        if (e.unavailable && e.item.path.empty()) e.error = hiddenReason;
    }
}

fs::path unused(const fs::path& dir, const wstring& stem, const wstring& suffix) {
    fs::path path = dir/(stem+suffix);
    for (int i=2; fs::exists(path); ++i) path = dir/(stem+L" ("+std::to_wstring(i)+L")"+suffix);
    return path;
}

bool ensureDirectory(const fs::path& path) {
    std::error_code ec;
    fs::create_directory(path,ec);
    return !ec && plainDirectory(path);
}

// The island uses GDI+ for artwork, so request a JPEG directly instead of
// asking yt-dlp to convert a source WebP with a separate media tool.
void saveArt(const fs::path& media, Item& item) {
    const auto name = L"cover-" + item.id + L".jpg";
    if (ordinaryFile(media/name)) { item.art = name; return; }
    using Http = std::unique_ptr<void,decltype(&WinHttpCloseHandle)>;
    Http session(WinHttpOpen(L"Edge Island",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,nullptr,nullptr,0),WinHttpCloseHandle);
    if (!session) return;
    WinHttpSetTimeouts(session.get(),1500,1500,1500,2000);
    Http connection(WinHttpConnect(session.get(),L"i.ytimg.com",443,0),WinHttpCloseHandle);
    if (!connection) return;
    const auto path = L"/vi/" + item.id + L"/hqdefault.jpg";
    Http request(WinHttpOpenRequest(connection.get(),L"GET",path.c_str(),nullptr,nullptr,nullptr,WINHTTP_FLAG_SECURE),
                 WinHttpCloseHandle);
    DWORD status{}, size = sizeof(status);
    if (!request || !WinHttpSendRequest(request.get(),nullptr,0,nullptr,0,0,0) ||
        !WinHttpReceiveResponse(request.get(),nullptr) ||
        !WinHttpQueryHeaders(request.get(),WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr,&status,&size,nullptr) || status != 200) return;
    std::string jpg;
    char buffer[8192];
    DWORD n{};
    while (!stopping && jpg.size() < 2*1024*1024 && WinHttpReadData(request.get(),buffer,sizeof(buffer),&n)) {
        if (!n) {
            if (jpg.starts_with("\xff\xd8") && jpg.ends_with("\xff\xd9") && store(media/name,jpg))
                item.art = name;
            break;
        }
        jpg.append(buffer,n);
    }
}

void download(Job& job, Entry& entry, int completed, int total) {
    auto& item = entry.item;
    const auto temp = job.folder / L".transfers";
    const auto media = job.folder / L"media";
    const wstring mode = job.video ? L"video" : L"audio";
    const wstring format = job.video ?
        L"best[ext=mp4][protocol=https]/best[ext=webm][protocol=https]" :
        L"bestaudio[ext=m4a][protocol=https]/bestaudio[ext=webm][protocol=https]";
    const auto prefix = L"ei-" + mode + L"-" + item.id + L".";
    const auto options = L"--no-warnings --no-playlist --fixup never --continue --no-simulate"
        L" --newline --progress --progress-delta 0.25 --progress-template \"download:EI_PERCENT:%(progress._percent_str)s\""
        L" --print \"after_move:EI_HEIGHT:%(height)s\" --print \"after_move:EI_BYTES:%(filesize)s\""
        L" --print \"after_move:EI_SAVED:%(filepath)s\" --windows-filenames -f \"" + format +
        L"\" -o \"" + prefix + L"%(format_id)s.%(ext)s\" -- https://www.youtube.com/watch?v=" + item.id;
    auto result = run(job,options,temp,completed,total);
    if (stopping || job.interrupted()) return;
    if (!result.ok) {
        entry.unavailable = entry.unavailableAtSource = result.unavailable;
        entry.error = result.issue;
        return;
    }
    const auto marker = result.output.rfind("EI_SAVED:");
    if (marker == std::string::npos) { entry.error = L"No playable file returned."; return; }
    auto line = result.output.substr(marker+9);
    line = line.substr(0,line.find_first_of("\r\n"));
    auto name = fs::path(winrt::to_hstring(line).c_str()).filename();
    const auto ext = name.extension();
    if (!name.wstring().starts_with(prefix) || !safeName(name.wstring()) ||
        (ext != L".webm" && ext != (job.video ? L".mp4" : L".m4a")) || !ordinaryFile(temp/name)) {
        entry.error = L"Unexpected file format."; return;
    }
    auto bytes = fs::file_size(temp/name);
    auto number = [&](const std::string& key) -> uintmax_t {
        auto marker = result.output.rfind(key);
        return marker == std::string::npos ? 0 : strtoull(result.output.c_str()+marker+key.size(),nullptr,10);
    };
    auto expected = number("EI_BYTES:");
    if ((expected && bytes!=expected) || !readableMedia(temp/name)) {
        entry.error = L"Damaged media. Retry missing tracks.";
        DeleteFileW((temp/name).c_str());
        return;
    }
    if (job.video) entry.height = int(std::min<uintmax_t>(number("EI_HEIGHT:"),32768));
    const auto stem = cleanName(item.title) + L" [" + item.id + L"]";
    const auto final = unused(media,stem,ext.wstring());
    fs::rename(temp/name,final);
    item.path = final.filename().wstring();
    entry.bytes = bytes;
    saveArt(media,item);
}

bool checkingStopped(Job& job) {
    return stopping || job.interrupted();
}

void transfer(Job& job) {
    const auto parent = job.root / L"Edge Island";
    auto old = job.folder.empty() ? Manifest{} : stored(job.folder,job.list.id);
    if (job.check && (old.entries.empty() || readManifest(job.folder/L"pending.json").list.id==job.list.id)) return;
    auto status = describe(job.folder, validated(job.folder,old));
    status.playlist = job.list;
    status.video = job.video;
    auto fail = [&](const wstring& issue) {
        if (job.check) {
            if (job.recheck) {
                status.detail = L"Couldn’t check availability. Saved tracks unchanged.";
                publish(job,status);
            }
            return;
        }
        status.failed = true;
        status.busy = false;
        status.detail = issue;
        publish(job,status);
    };
    if (!job.check) progress(job,-1,L"Reading playlist…");
    Manifest m;
    const bool verifyAvailability = std::any_of(old.entries.begin(),old.entries.end(),[](const auto& e) {
        return e.unavailable || e.error==legacyFailure;
    });
    auto issue = enumerate(job,m,verifyAvailability);
    if (checkingStopped(job)) return;
    if (!issue.empty()) { fail(issue); return; }

    if (!old.entries.empty()) {
        retainSourceFailures(job,old,m);
        if (checkingStopped(job)) return;
        compare(old,m);
        if (m.unlisted && (old.removals || !old.unlisted || old.video!=m.video)) {
            fail(L"Incomplete listing. Kept the previous copy.");
            return;
        }
        if (!old.changed) old.unlisted=m.unlisted;
        if (job.check) {
            // A temporarily locked or offline file can return. Keep its name
            // in both manifests while omitting it from the playable export.
            auto playable = validated(job.folder,old);
            if (saveManifest(job.folder,old,false,&playable)) publish(job,describe(job.folder,playable));
            else fail(L"Could not save playlist.");
            return;
        }
    }
    if (!ensureDirectory(parent)) { fail(L"Connect your download folder."); return; }
    if (job.folder.empty()) {
        job.folder = unused(parent,cleanName(job.list.title)+L" ["+job.list.id+L"]",L"");
    }
    if (!ensureDirectory(job.folder) || !ensureDirectory(job.folder/L"media") ||
        !ensureDirectory(job.folder/L".transfers")) { fail(L"Check folder access."); return; }
    auto previous = readManifest(job.folder/L"pending.json");
    std::map<wstring,Entry> existing;
    for (const auto* source : {&previous,&old}) {
        if (source->list.id != job.list.id || source->video != job.video) continue;
        for (const auto& entry : source->entries)
            if (usable(job.folder,entry)) existing[entry.item.id] = entry;
    }
    for (auto& entry : m.entries) {
        const auto it = existing.find(entry.item.id);
        if (it != existing.end()) {
            entry.item.path = it->second.item.path;
            entry.item.art = it->second.item.art;
            entry.height = it->second.height;
            entry.bytes = it->second.bytes;
            entry.error.clear();
        }
    }
    // An update can be interrupted without replacing a playable earlier snapshot.
    const bool preserve = status.saved && (old.video != m.video || old.changed);
    std::set<wstring> retainOnSwitch;
    if (preserve) {
        auto playable = validated(job.folder,old);
        if (!saveManifest(job.folder,old,false,&playable)) { fail(L"Could not save playlist."); return; }
        if (old.video!=m.video)
            for (const auto& e : playable.entries) if (!e.item.path.empty()) retainOnSwitch.insert(e.item.id);
    }
    auto wouldLoseCopy = [&](bool pending) {
        if (retainOnSwitch.empty()) return false;
        for (const auto& e : m.entries) if (e.unavailable && e.item.path.empty() && retainOnSwitch.contains(e.item.id)) {
            status = describe(job.folder,validated(job.folder,old));
            if (pending) {
                status.video = job.video;
                status.update = true;
            }
            fail(L"Kept the original format to preserve saved tracks.");
            return true;
        }
        return false;
    };
    if (wouldLoseCopy(previous.list.id==job.list.id)) return;
    auto checkpoint = [&] {
        status = describe(job.folder,m);
        status.busy = true;
        const int eligible = status.total-status.unavailable-m.unlisted;
        status.progress = eligible ? status.saved*100/eligible : 0;
        status.detail = L"Saving " + std::to_wstring(status.saved) + L" of " + std::to_wstring(eligible);
        if (!saveManifest(job.folder,m,preserve)) {
            fail(L"Could not write playlist. Check storage."); return false;
        }
        publish(job,status);
        return true;
    };
    if (!checkpoint()) return;
    const int total = int(m.entries.size());
    for (int i=0; i<total; ++i) {
        if (checkingStopped(job)) return;
        auto& entry = m.entries[i];
        if (!entry.item.path.empty() || entry.unavailable || !entry.error.empty()) continue;
        if (fs::space(job.folder).available < 4*1024*1024) {
            fail(L"Free up disk space, then retry."); return;
        }
        download(job,entry,status.saved,status.total-status.unavailable-m.unlisted);
        if (checkingStopped(job) && entry.item.path.empty()) return;
        for (int j=i+1;j<total;++j)
            if (entry.item.id == m.entries[j].item.id) m.entries[j] = entry;
        if (!checkpoint()) return;
    }
    status = describe(job.folder,m);
    // A format switch cannot replace a playable file with an unavailable
    // placeholder. Keep the original queue until the new format can cover it.
    if (wouldLoseCopy(true)) return;
    const bool finished = status.complete || (m.unlisted && status.saved && status.missing()==m.unlisted);
    if (preserve && finished && !saveManifest(job.folder,m,false)) {
        fail(L"Could not publish playlist. Retry."); return;
    }
    if (finished) {
        DeleteFileW((job.folder/L"pending.json").c_str());
        status.progress = 100;
    } else {
        status.failed = status.missing()>0;
        status.update = preserve;
        if (status.detail.empty()) status.detail = L"Retry missing tracks.";
    }
    publish(job,status);
}

fs::path queueFile() {
    return fs::path(appDataDir())/L"downloads"/L"queue.json";
}

void saveQueue() {
    JsonObject doc;
    JsonArray items;
    {
        std::lock_guard lock(gate);
        put(doc,L"root",selectedRoot.wstring());
        for (auto& j : jobs) {
            if (j->cancelled) continue;
            auto item = header(j->list,j->video);
            item.SetNamedValue(L"paused",JsonValue::CreateBooleanValue(j->paused));
            items.Append(item);
        }
        saveRequested = false;
    }
    doc.SetNamedValue(L"jobs",items);
    auto path = queueFile();
    if (ensureDirectory(path.parent_path())) store(path,winrt::to_string(doc.Stringify()));
}

std::map<wstring,Status> indexFolder(const fs::path& root, const wstring& wanted = {}) {
    std::map<wstring,Status> found;
    const auto base = root/L"Edge Island";
    if (root.empty() || !plainDirectory(base)) return found;
    std::error_code ec;
    for (fs::directory_iterator it(base,ec), end; it != end && !ec && !stopping; it.increment(ec)) {
        const auto& path = it->path();
        if (!plainDirectory(path)) continue;
        auto m = saved(path,wanted);
        if (m.entries.empty()) continue;
        auto status = describe(path,m);
        if (!ordinaryFile(path/L"playlist.m3u8") || status.missing()) exportList(path,m);
        auto pending = readManifest(path/L"pending.json");
        if (pending.list.id == m.list.id) {
            status.video = pending.video;
            status.update = true;
            status.failed = true;
            status.detail = L"Resume unfinished update.";
        }
        found.emplace(m.list.id,std::move(status));
        if (!wanted.empty()) break;
    }
    return found;
}

void enqueue(const Playlist& list, bool video, bool paused) {
    auto& s = catalog[list.id];
    if (s.busy || s.paused) return;
    auto job = std::make_shared<Job>();
    job->list = list;
    job->video = video;
    job->root = selectedRoot;
    job->paused = paused;
    jobs.push_back(job);
    s.playlist = list;
    s.video = video;
    s.busy = !paused;
    s.paused = paused;
    s.failed = false;
    s.progress = -1;
    s.detail = paused ? L"Paused" : L"Queued";
    if (activeCheck) activeCheck->cancelled = true;
    saveRequested = true;
}

void scan(const fs::path& folder, bool restore) {
    auto found = indexFolder(folder);
    auto doc = restore ? readObject(queueFile()) : nullptr;
    std::lock_guard lock(gate);
    if (folder != selectedRoot) return;
    for (auto& [id,status] : found) {
        // 1.5.7 recorded both network failures and hidden videos with the
        // same message. Resolve those rows on the metadata worker, never in
        // the local play path or by guessing from their title or position.
        if (std::any_of(status.issues.begin(),status.issues.end(),[](const auto& issue) {
            return issue.reason==legacyFailure;
        })) requestedChecks.insert(id);
        auto& slot = catalog[id];
        if (slot.busy || slot.paused) slot.folder = status.folder;
        else slot = std::move(status);
    }
    if (doc && doc.GetNamedString(L"root",L"") == folder.wstring() && !folder.empty()) {
        const auto restored = doc.GetNamedArray(L"jobs");
        for (const auto& value : restored) {
            auto row = value.GetObject();
            auto list = readList(row);
            if (!list.id.empty()) enqueue(list,row.GetNamedBoolean(L"video"),row.GetNamedBoolean(L"paused",false));
        }
    }
    changed();
}

void discardFragments(const Job& job) {
    if (job.folder.empty()) return;
    auto dir = job.folder/L".transfers";
    if (!plainDirectory(job.folder.parent_path()) || !plainDirectory(job.folder) || !plainDirectory(dir)) return;
    std::error_code ec;
    for (fs::directory_iterator it(dir,ec),end; it != end && !ec; it.increment(ec)) {
        auto& file = it->path();
        if (file.filename().wstring().starts_with(job.video ? L"ei-video-" : L"ei-audio-") &&
            file.extension() == L".part" && ordinaryFile(file)) DeleteFileW(file.c_str());
    }
}

auto nextJob() {
    return std::find_if(jobs.begin(),jobs.end(),[](const auto& j){return !j->paused || j->cancelled;});
}

void loop() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    bool initial = true;
    std::deque<std::shared_ptr<Job>> checks;
    while (!stopping) {
        std::shared_ptr<Job> job;
        try {
            std::unique_lock lock(gate);
            wake.wait(lock,[&]{
                return stopping || scanRequested || saveRequested || !requestedChecks.empty() || !checks.empty() ||
                       nextJob() != jobs.end();
            });
            if (stopping) break;
            if (scanRequested) {
                checks.clear();
                const auto folder = selectedRoot;
                scanRequested = false;
                lock.unlock();
                scan(folder,std::exchange(initial,false));
                continue;
            }
            if (saveRequested) {
                lock.unlock();
                saveQueue();
                continue;
            }
            if (!requestedChecks.empty()) {
                const bool all = requestedChecks.contains(L"");
                if (all) checks.clear();
                for (auto& [id,status] : catalog) {
                    if (!all && !requestedChecks.contains(id)) continue;
                    if (status.folder.empty() || status.busy || status.paused) continue;
                    if (!all && std::any_of(checks.begin(),checks.end(),[&](const auto& j){return j->list.id==id;}))
                        continue;
                    auto check = std::make_shared<Job>();
                    check->check = true;
                    check->recheck = requestedChecks.contains(id);
                    check->root = selectedRoot;
                    check->list = status.playlist;
                    check->folder = status.folder;
                    check->video = status.video;
                    checks.push_back(check);
                }
                requestedChecks.clear();
            }
            auto next = nextJob();
            if (next != jobs.end()) {
                job = *next;
                job->folder = catalog[job->list.id].folder;
            } else if (!checks.empty()) {
                job = checks.front();
                checks.pop_front();
                const auto& status = catalog[job->list.id];
                if (status.busy || status.paused || status.video != job->video) continue;
                activeCheck = job;
            } else continue;
            lock.unlock();
            if (!job->cancelled) transfer(*job);
            if (job->cancelled && !job->check) discardFragments(*job);
        } catch (...) {
            if (job && !job->check) {
                std::lock_guard lock(gate);
                auto& s = catalog[job->list.id];
                s.failed = true;
                s.detail = L"Check the drive and available space.";
            }
        }
        std::lock_guard lock(gate);
        activeCheck.reset();
        if (!job || job->check || stopping) continue;
        auto& s = catalog[job->list.id];
        if (!job->folder.empty()) s.folder = job->folder.wstring();
        s.busy = false;
        s.paused = job->paused && !job->cancelled;
        if (s.paused) s.detail = L"Paused";
        else {
            std::erase(jobs,job);
            if (job->cancelled) {
                s.progress = -1;
                s.detail = L"Cancelled";
                if (s.folder.empty()) catalog.erase(job->list.id);
            }
        }
        saveRequested = true;
        changed();
    }
    try { saveQueue(); } catch (...) {}
    winrt::uninit_apartment();
}
} // namespace

void initialize(HWND receiver) {
    if (worker.joinable()) return;
    target = receiver;
    const auto ini = appDataDir()+L"\\music.ini";
    wchar_t path[32768]{};
    GetPrivateProfileStringW(L"Music",L"DownloadRoot",L"",path,ARRAYSIZE(path),ini.c_str());
    selectedRoot = path;
    if (!selectedRoot.is_absolute()) selectedRoot.clear();
    stopping = false;
    scanRequested = true;
    worker = std::thread(loop);
}

void shutdown() {
    {
        std::lock_guard lock(gate);
        stopping = true;
    }
    wake.notify_all();
    if (worker.joinable()) worker.join();
    std::lock_guard lock(gate);
    jobs.clear();
    catalog.clear();
    activeCheck.reset();
    target = nullptr;
    requestedChecks.clear();
    saveRequested = scanRequested = false;
}

wstring root() {
    std::lock_guard lock(gate);
    return selectedRoot.wstring();
}

bool setRoot(const wstring& folder) {
    const fs::path path(folder);
    if (!path.is_absolute()) return false;
    {
        std::lock_guard lock(gate);
        if (!jobs.empty()) return false;
    }
    const auto base = path/L"Edge Island";
    if (!ensureDirectory(base)) return false;
    auto probe = base / (L".write-test-" + std::to_wstring(GetCurrentProcessId()));
    winrt::handle test{CreateFileW(probe.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                         FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE,nullptr)};
    if (!test) return false;
    std::lock_guard lock(gate);
    if (!jobs.empty()) return false;
    const auto ini = appDataDir()+L"\\music.ini";
    if (!profile::prepare(ini) || !WritePrivateProfileStringW(L"Music",L"DownloadRoot",folder.c_str(),ini.c_str()))
        return false;
    if (activeCheck) activeCheck->cancelled = true;
    selectedRoot = path;
    requestedChecks.clear();
    catalog.clear();
    scanRequested = true;
    wake.notify_one();
    changed();
    return true;
}

std::vector<Status> snapshot() {
    std::lock_guard lock(gate);
    std::vector<Status> result;
    for (const auto& [id,s] : catalog) result.push_back(s);
    return result;
}

std::vector<Item> resolve(const wstring& id, bool& complete) {
    complete = false;
    std::vector<Item> tracks;
    fs::path folder, base;
    {
        std::lock_guard lock(gate);
        base = selectedRoot;
        auto row = catalog.find(id);
        if (row != catalog.end()) folder = row->second.folder;
    }
    if (base.empty() || !validId(id)) return tracks;
    const HRESULT apartment = CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    struct Release { bool owned; ~Release(){ if (owned) CoUninitialize(); } } release{SUCCEEDED(apartment)};
    try {
        Manifest m;
        if (!folder.empty()) m = saved(folder,id);
        if (m.entries.empty()) {
            auto found = indexFolder(base,id);
            if (!found.empty()) {
                folder = found.at(id).folder;
                m = saved(folder,id);
            } else if (folder.empty()) return tracks;
        }
        auto status = describe(folder,m);
        for (auto& e : m.entries) {
            if (e.item.path.empty()) continue;
            e.item.path = (folder/L"media"/e.item.path).wstring();
            if (!e.item.art.empty() && ordinaryFile(folder/L"media"/e.item.art))
                e.item.art = (folder/L"media"/e.item.art).wstring();
            else e.item.art.clear();
            tracks.push_back(std::move(e.item));
        }
        std::lock_guard lock(gate);
        if (base != selectedRoot) return {};
        complete = status.complete;
        auto& s = catalog[id];
        if (!s.busy && !s.paused) {
            if (m.list.id.empty()) {
                s.saved = 0;
                s.unavailable = 0;
                s.complete = false;
                s.detail = L"Connect your download folder.";
            } else {
                if (s.playlist.id.empty() || s.folder!=status.folder) s = status;
                if (!s.failed) {
                    s.detail = status.detail;
                    s.issues = std::move(status.issues);
                }
                s.complete = complete;
                s.saved = status.saved;
                s.total = status.total;
                s.unavailable = status.unavailable;
            }
            changed();
        }
    } catch (...) { return {}; }
    return tracks;
}

void start(const Playlist& list, bool video) {
    std::lock_guard lock(gate);
    if (selectedRoot.empty() || !validId(list.id)) return;
    enqueue(list,video,false);
    wake.notify_one();
    changed();
}

void pause(const wstring& id, bool paused) {
    std::lock_guard lock(gate);
    for (const auto& job : jobs) {
        if (job->list.id != id || job->cancelled) continue;
        job->paused = paused;
        auto& status = catalog[id];
        status.paused = paused;
        status.busy = !paused;
        status.detail = paused ? L"Paused" : L"Queued";
        saveRequested = true;
        wake.notify_one();
        changed();
    }
}

void cancel(const wstring& id) {
    std::lock_guard lock(gate);
    for (const auto& job : jobs) {
        if (job->list.id != id) continue;
        job->cancelled = true;
        wake.notify_one();
    }
}

void checkUpdates(const wstring& id) {
    std::lock_guard lock(gate);
    requestedChecks.insert(id);
    wake.notify_one();
}
} // namespace music::downloads
