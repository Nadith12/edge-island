// Brave discovery, the app-mode pane process group, and the read-only filter
// list report. This module never modifies Brave: it launches the installed
// executable with its own user-data-dir and reads files Brave already wrote.
#include "music.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "version.lib")

namespace music {

namespace {

std::wstring environment(const wchar_t* name) {
    wchar_t buffer[32768]{};
    DWORD length = GetEnvironmentVariableW(name, buffer, ARRAYSIZE(buffer));
    return length && length < ARRAYSIZE(buffer) ? std::wstring(buffer, length) : std::wstring();
}

std::wstring fileVersion(const std::wstring& path) {
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size) return {};
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info) return {};
    wchar_t text[64]{};
    swprintf_s(text, L"%u.%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
               HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return text;
}

std::wstring appPathFromRegistry(HKEY root) {
    wchar_t value[32768]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\brave.exe", nullptr,
                     RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS)
        return {};
    std::wstring path = value;
    if (path.size() > 1 && path.front() == L'"' && path.back() == L'"') path = path.substr(1, path.size() - 2);
    return path;
}

bool isFile(const std::wstring& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

struct WindowSearch {
    DWORD pid{};
    HWND visible{};
    long long visibleArea{};
    HWND any{};
    long long anyArea{};
};

BOOL CALLBACK findWindow(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<WindowSearch*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != search->pid) return TRUE;
    wchar_t class_name[64]{};
    if (!GetClassNameW(window, class_name, ARRAYSIZE(class_name))) return TRUE;
    if (wcscmp(class_name, L"Chrome_WidgetWin_1") != 0) return TRUE;
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return TRUE;
    long long area = (long long)(rect.right - rect.left) * (rect.bottom - rect.top);
    if (IsWindowVisible(window)) {
        if (area > search->visibleArea) {
            search->visibleArea = area;
            search->visible = window;
        }
    }
    if (area > search->anyArea) {
        search->anyArea = area;
        search->any = window;
    }
    return TRUE;
}

// The command line the running process was actually started with. Chromium's
// --mute-audio is process-wide and cannot be undone at runtime, so the only
// way to know whether a pane can ever be audible is to read its launch line.
std::wstring processCommandLine(DWORD pid) {
    using QueryProcess = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static QueryProcess query = []() -> QueryProcess {
        HMODULE module = GetModuleHandleW(L"ntdll.dll");
        return module ? reinterpret_cast<QueryProcess>(GetProcAddress(module, "NtQueryInformationProcess"))
                      : nullptr;
    }();
    if (!query || !pid) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    struct CommandLine {
        USHORT length;
        USHORT maximum;
        PWSTR buffer;
    };
    constexpr ULONG kProcessCommandLineInformation = 60;
    ULONG size = 0;
    query(process, kProcessCommandLineInformation, nullptr, 0, &size);
    std::wstring result;
    if (size > sizeof(CommandLine) && size < 65536) {
        std::vector<unsigned char> buffer(size + sizeof(wchar_t), 0);
        ULONG needed = 0;
        if (query(process, kProcessCommandLineInformation, buffer.data(), size, &needed) >= 0) {
            auto* text = reinterpret_cast<CommandLine*>(buffer.data());
            if (text->buffer && text->length) result.assign(text->buffer, text->length / sizeof(wchar_t));
        }
    }
    CloseHandle(process);
    return result;
}

// Every descendant of the pane's root process. An attached pane has no job
// handle, so this is how its Chromium children (including the audio service)
// are found for session muting.
std::vector<DWORD> descendantProcesses(DWORD root) {
    std::vector<DWORD> children;
    std::vector<std::pair<DWORD, DWORD>> links;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry{sizeof(PROCESSENTRY32W)};
        if (Process32FirstW(snapshot, &entry)) {
            do {
                links.emplace_back(entry.th32ProcessID, entry.th32ParentProcessID);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }
    std::vector<DWORD> pending{root};
    while (!pending.empty()) {
        const DWORD parent = pending.back();
        pending.pop_back();
        for (const auto& [pid, ppid] : links) {
            if (ppid != parent) continue;
            if (std::find(children.begin(), children.end(), pid) != children.end()) continue;
            children.push_back(pid);
            pending.push_back(pid);
        }
    }
    return children;
}

struct ComponentInfo {
    std::wstring name;
    std::wstring version;
};

// Reads the two scalar fields this report needs out of a small manifest.json.
bool readManifest(const std::wstring& path, ComponentInfo& out) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) return false;
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    auto field = [&](const char* key) -> std::string {
        auto at = text.find(key);
        if (at == std::string::npos) return {};
        at = text.find(':', at);
        if (at == std::string::npos) return {};
        auto open = text.find('"', at);
        if (open == std::string::npos) return {};
        auto close = text.find('"', open + 1);
        if (close == std::string::npos) return {};
        return text.substr(open + 1, close - open - 1);
    };
    auto name = field("\"name\"");
    auto version = field("\"version\"");
    if (name.empty()) return false;
    out.name.assign(name.begin(), name.end());
    out.version.assign(version.begin(), version.end());
    return true;
}

int monthFromName(const std::string& text) {
    static const char* names[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                  "jul", "aug", "sep", "oct", "nov", "dec"};
    for (int i = 0; i < 12; ++i) {
        if (text.size() >= 3 &&
            _strnicmp(text.c_str(), names[i], 3) == 0) return i;
    }
    return -1;
}

// "2026-12-07 00:00 UTC" or "07 Dec 2026 03:31 UTC" -> sortable number.
long long stampFromHeader(const std::string& line) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    if (sscanf_s(line.c_str(), "%d-%d-%d %d:%d", &year, &month, &day, &hour, &minute) < 3) {
        char monthName[16]{};
        int matched = sscanf_s(line.c_str(), "%d %15s %d %d:%d", &day, monthName,
                               unsigned(ARRAYSIZE(monthName)), &year, &hour, &minute);
        if (matched < 3)
            matched = sscanf_s(line.c_str(), "%d %15s %d", &day, monthName,
                               unsigned(ARRAYSIZE(monthName)), &year);
        if (matched < 3) return 0;
        int index = monthFromName(monthName);
        if (index < 0) return 0;
        month = index + 1;
    }
    if (year < 2000 || year > 2200 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
    return ((long long)year * 10000 + month * 100 + day) * 10000 + hour * 100 + minute;
}

int compareVersions(const std::wstring& left, const std::wstring& right) {
    size_t li = 0, ri = 0;
    while (li < left.size() || ri < right.size()) {
        long long lv = 0, rv = 0;
        while (li < left.size() && left[li] != L'.') { if (left[li] >= L'0' && left[li] <= L'9') lv = lv * 10 + (left[li] - L'0'); ++li; }
        while (ri < right.size() && right[ri] != L'.') { if (right[ri] >= L'0' && right[ri] <= L'9') rv = rv * 10 + (right[ri] - L'0'); ++ri; }
        if (lv != rv) return lv < rv ? -1 : 1;
        if (li < left.size()) ++li;
        if (ri < right.size()) ++ri;
    }
    return 0;
}

std::wstring describeStamp(long long stamp) {
    if (stamp <= 0) return {};
    long long date = stamp / 10000;
    long long time = stamp % 10000;
    wchar_t buffer[64]{};
    swprintf_s(buffer, L"%lld-%02lld-%02lld %02lld:%02lld", date / 10000, (date / 100) % 100, date % 100,
               time / 100, time % 100);
    return buffer;
}

std::wstring joinPath(const std::wstring& left, const wchar_t* right) {
    if (left.empty()) return right;
    return left + L"\\" + right;
}

} // namespace

std::mutex& cdpGate() {
    static std::mutex gate;
    return gate;
}

namespace {

struct IslandSearch {
    HWND best{};
    HWND music{};
    long long area{};
};

// The island is a WS_POPUP window of class EdgeIsland.Native. The same class is
// also used by the dock and the Controls panel. The top island kept the
// historical title "Edge Island Music" (the retired panel used a different
// window class), so prefer it for the pane's anchor and never return Controls.
BOOL CALLBACK findIsland(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<IslandSearch*>(param);
    wchar_t class_name[64]{};
    if (!GetClassNameW(window, class_name, ARRAYSIZE(class_name))) return TRUE;
    if (wcscmp(class_name, L"EdgeIsland.Native") != 0) return TRUE;
    if (!IsWindowVisible(window)) return TRUE;
    wchar_t title[128]{};
    if (!GetWindowTextW(window, title, ARRAYSIZE(title))) return TRUE;
    if (wcscmp(title, L"Edge Island Controls") == 0) return TRUE;
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return TRUE;
    long long area = (long long)(rect.right - rect.left) * (rect.bottom - rect.top);
    if (!(GetWindowLongPtrW(window, GWL_STYLE) & WS_MINIMIZE)) {
        if (wcscmp(title, L"Edge Island Music") == 0) search->music = window;
        if (area > search->area) {
            search->area = area;
            search->best = window;
        }
    }
    return TRUE;
}

int gapFor(HWND island) {
    UINT dpi = island ? GetDpiForWindow(island) : 96;
    return int(8 * dpi / 96);
}

} // namespace

HWND islandWindow() {
    IslandSearch search;
    EnumWindows(findIsland, reinterpret_cast<LPARAM>(&search));
    return search.music ? search.music : search.best;
}

BraveInstall detectBrave() {
    BraveInstall install;
    std::vector<std::pair<std::wstring, std::wstring>> candidates;
    auto registry = appPathFromRegistry(HKEY_CURRENT_USER);
    if (!registry.empty()) candidates.push_back({registry, L"HKCU App Paths"});
    registry = appPathFromRegistry(HKEY_LOCAL_MACHINE);
    if (!registry.empty()) candidates.push_back({registry, L"HKLM App Paths"});
    auto local = environment(L"LOCALAPPDATA");
    if (!local.empty())
        candidates.push_back({local + L"\\BraveSoftware\\Brave-Browser\\Application\\brave.exe", L"%LOCALAPPDATA%"});
    for (const wchar_t* base : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
        auto root = environment(base);
        if (!root.empty())
            candidates.push_back({root + L"\\BraveSoftware\\Brave-Browser\\Application\\brave.exe", base});
    }
    for (const auto& candidate : candidates) {
        if (!isFile(candidate.first)) continue;
        install.exe = candidate.first;
        install.source = candidate.second;
        install.version = fileVersion(candidate.first);
        break;
    }
    return install;
}

std::wstring braveDownloadUrl() { return L"https://brave.com/download/"; }

std::wstring appDataDir() {
    // Tests and measurement runs can point the engine at a temporary state
    // directory without touching the installed music.ini or Brave profile.
    wchar_t overridePath[32768]{};
    DWORD overrideLength = GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_APPDATA", overridePath,
                                                    ARRAYSIZE(overridePath));
    if (overrideLength > 0 && overrideLength < ARRAYSIZE(overridePath)) {
        std::wstring result(overridePath, overrideLength);
        std::error_code ec;
        std::filesystem::create_directories(result, ec);
        return result;
    }
    PWSTR base = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base)) && base) {
        result = std::wstring(base) + L"\\EdgeIsland\\music";
        CoTaskMemFree(base);
    }
    if (result.empty()) {
        auto local = environment(L"LOCALAPPDATA");
        if (!local.empty()) result = local + L"\\EdgeIsland\\music";
    }
    std::error_code ec;
    std::filesystem::create_directories(result, ec);
    return result;
}

std::wstring defaultProfileDir() { return joinPath(appDataDir(), L"brave-profile"); }

Settings loadSettings() {
    Settings value;
    value.profileDir = defaultProfileDir();
    const std::wstring ini = joinPath(appDataDir(), L"music.ini");
    wchar_t profile[32768]{};
    if (GetPrivateProfileStringW(L"Music", L"ProfileDir", L"", profile, ARRAYSIZE(profile), ini.c_str()) > 0)
        value.profileDir = profile;
    value.debugPort = GetPrivateProfileIntW(L"Music", L"DebugPort", 0, ini.c_str());
    value.panePid = DWORD(GetPrivateProfileIntW(L"Music", L"PanePid", 0, ini.c_str()));
    value.gpuAccel = GetPrivateProfileIntW(L"Music", L"GpuAccel", 0, ini.c_str()) != 0;
    value.shuffle = GetPrivateProfileIntW(L"Music", L"Shuffle", 0, ini.c_str()) != 0;
    value.loop = GetPrivateProfileIntW(L"Music", L"Loop", 0, ini.c_str());
    const int savedVolume = int(GetPrivateProfileIntW(L"Music", L"Volume", -1, ini.c_str()));
    value.volume = savedVolume >= 0 && savedVolume <= 100 ? savedVolume : -1;
    value.paneRect.left = GetPrivateProfileIntW(L"Music", L"PaneLeft", 0, ini.c_str());
    value.paneRect.top = GetPrivateProfileIntW(L"Music", L"PaneTop", 0, ini.c_str());
    value.paneRect.right = GetPrivateProfileIntW(L"Music", L"PaneRight", 0, ini.c_str());
    value.paneRect.bottom = GetPrivateProfileIntW(L"Music", L"PaneBottom", 0, ini.c_str());
    // A rect that does not overlap any display is a monitor change, not a place
    // to open a window: ignore it rather than putting the pane off-screen.
    if (value.paneRect.right - value.paneRect.left >= 640 && value.paneRect.bottom - value.paneRect.top >= 480) {
        RECT overlap{};
        RECT virtualScreen{-32768, -32768, 32768, 32768};
        if (IntersectRect(&overlap, &value.paneRect, &virtualScreen)) value.hasPaneRect = true;
    }
    if (value.profileDir.empty()) value.profileDir = defaultProfileDir();
    return value;
}

void saveSettings(const Settings& value) {
    const std::wstring ini = joinPath(appDataDir(), L"music.ini");
    WritePrivateProfileStringW(L"Music", L"ProfileDir", value.profileDir.c_str(), ini.c_str());
    wchar_t port[16]{};
    swprintf_s(port, L"%d", value.debugPort);
    WritePrivateProfileStringW(L"Music", L"DebugPort", port, ini.c_str());
    wchar_t panePid[16]{};
    swprintf_s(panePid, L"%lu", value.panePid);
    WritePrivateProfileStringW(L"Music", L"PanePid", panePid, ini.c_str());
    WritePrivateProfileStringW(L"Music", L"GpuAccel", value.gpuAccel ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"Music", L"Shuffle", value.shuffle ? L"1" : L"0", ini.c_str());
    wchar_t loop[8]{};
    swprintf_s(loop, L"%d", value.loop);
    WritePrivateProfileStringW(L"Music", L"Loop", loop, ini.c_str());
    if (value.volume >= 0) {
        wchar_t volume[8]{};
        swprintf_s(volume, L"%d", value.volume);
        WritePrivateProfileStringW(L"Music", L"Volume", volume, ini.c_str());
    } else WritePrivateProfileStringW(L"Music", L"Volume", nullptr, ini.c_str());
    if (value.hasPaneRect) {
        auto write = [&](const wchar_t* key, long number) {
            wchar_t text[16]{};
            _itow_s(number, text, 10);
            WritePrivateProfileStringW(L"Music", key, text, ini.c_str());
        };
        write(L"PaneLeft", value.paneRect.left);
        write(L"PaneTop", value.paneRect.top);
        write(L"PaneRight", value.paneRect.right);
        write(L"PaneBottom", value.paneRect.bottom);
    }
}

FilterStatus filterStatus(const std::wstring& profileDir) {
    FilterStatus status;
    std::error_code ec;
    if (profileDir.empty() || !std::filesystem::is_directory(profileDir, ec)) {
        status.detail = L"The profile folder does not exist yet.";
        return status;
    }
    long long newest = 0;
    int lists = 0;
    std::wstring newestVersion;
    std::wstring componentName;
    // Brave keeps each component in <profile>\<extension id>\<version>\, with
    // manifest.json and list.txt side by side inside the version folder.
    for (const auto& entry : std::filesystem::directory_iterator(profileDir, ec)) {
        if (ec) break;
        if (!entry.is_directory(ec)) continue;
        std::error_code inner;
        for (const auto& version : std::filesystem::directory_iterator(entry.path(), inner)) {
            if (inner || !version.is_directory(inner)) continue;
            const auto manifest = version.path() / "manifest.json";
            if (!isFile(manifest.wstring())) continue;
            ComponentInfo info;
            if (!readManifest(manifest.wstring(), info)) continue;
            if (info.name.rfind(L"Brave Ad Block Updater", 0) != 0) continue;
            if (newestVersion.empty() || compareVersions(info.version, newestVersion) > 0)
                newestVersion = info.version;
            componentName = L"Brave Ad Block Updater";
            const auto list = version.path() / "list.txt";
            if (!isFile(list.wstring())) continue;
            std::ifstream file(list, std::ios::binary);
            if (!file) continue;
            ++lists;
            std::string line;
            int examined = 0;
            while (std::getline(file, line) && examined < 12) {
                ++examined;
                if (line.rfind("! Last modified:", 0) != 0) continue;
                long long stamp = stampFromHeader(line.substr(16));
                if (stamp > newest) newest = stamp;
                break;
            }
        }
    }
    status.component = componentName;
    status.version = newestVersion;
    status.lists = lists;
    status.newestDate = describeStamp(newest);
    status.ok = lists > 0;
    if (status.ok) {
        wchar_t detail[512]{};
        swprintf_s(detail, L"%d lists installed by Brave's component updater; newest list header %ls.",
                   lists, status.newestDate.c_str());
        status.detail = detail;
    } else {
        status.detail = L"No ad-block lists in this profile yet (Brave installs them on first run).";
    }
    return status;
}

Pane::~Pane() { detach(); }

bool Pane::start(const PaneOptions& options) {
    shutdown(nullptr);
    mediaPrimed_ = false;
    warmupLayered_ = false;
    error_.clear();
    exe_ = options.exe;
    version_ = options.exeVersion;
    profile_ = options.profileDir;
    url_ = options.url.empty() ? L"https://music.youtube.com/" : options.url;
    port_ = options.debugPort;
    mute_ = options.mute;

    std::error_code ec;
    std::filesystem::create_directories(profile_, ec);

    // The job groups the pane's processes for reporting. It deliberately has
    // no kill-on-close limit: the browser must outlive the island, so an
    // explicit shutdown ends it and detach() only drops the handle.
    job_ = CreateJobObjectW(nullptr, nullptr);

    std::wstring command = L"\"" + exe_ + L"\" --app=\"" + url_ + L"\" --user-data-dir=\"" + profile_ + L"\"" +
                           L" --profile-directory=Default --no-first-run --no-default-browser-check" +
                           L" --disable-session-crashed-bubble --hide-crash-restore-bubble --force-dark-mode" +
                           // Measured in stage 2: the GPU process was the single
                           // largest part of the pane (231-473 MB against 21-23 MB
                           // without it) and it kept its buffers while the pane was
                           // hidden. Software rendering dropped no video frames at
                           // 1080p, so it is the default; GpuAccel=1 puts it back.
                           L" --disable-gpu --renderer-process-limit=2 --no-service-autorun" +
                           L" --metrics-recording-only" +
                           L" --disable-features=MediaRouter,Translate,OptimizationHints," +
                           L"AutofillServerCommunication,InterestFeedContentSuggestions";
    if (options.gpuAccel) {
        const std::wstring disabled = L" --disable-gpu";
        auto at = command.find(disabled);
        if (at != std::wstring::npos) command.erase(at, disabled.size());
    }
    if (options.hasRestore) {
        // Put the pane back where it was last closed: same screen, same size.
        command += L" --window-position=" + std::to_wstring(options.restoreRect.left) + L"," +
                   std::to_wstring(options.restoreRect.top) + L" --window-size=" +
                   std::to_wstring(options.restoreRect.right - options.restoreRect.left) + L"," +
                   std::to_wstring(options.restoreRect.bottom - options.restoreRect.top);
    } else {
        command += L" --window-size=" + options.windowSize;
    }
    if (port_ > 0) command += L" --remote-debugging-port=" + std::to_wstring(port_);
    // Verification runs only: the flag silences output without telling the page
    // its media is muted, so Chromium keeps its normal playback path.
    if (mute_) command += L" --mute-audio";
    // Measurement runs append switches here; the normal launch never sets this.
    if (!options.extraArgs.empty()) command += L" " + options.extraArgs;

    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(0);
    if (!CreateProcessW(exe_.c_str(), buffer.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        nullptr, &startup, &process)) {
        error_ = L"Could not start Brave (error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    // A job is what makes "close" end renderers, the GPU process and the
    // utility processes together, and what guarantees no orphan is left if this
    // app is killed. It is best-effort only if the OS refuses to assign.
    if (job_) AssignProcessToJobObject(job_, process.hProcess);
    process_ = process.hProcess;
    pid_ = process.dwProcessId;
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);

    ULONGLONG deadline = GetTickCount64() + 30000;
    while (GetTickCount64() < deadline) {
        if (ensureWindow()) break;
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            error_ = L"Brave exited before its window appeared.";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (!hwnd_) {
        error_ = L"Brave started but its window did not appear within 30 s.";
        return false;
    }
    if (mute_) setMuted(true);
    // Before the first show, so the pane never puts a Brave button in the
    // taskbar even for one frame.
    adopt();
    return true;
}

bool Pane::alive() {
    if (!process_) return false;
    if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) return false;
    return true;
}

bool Pane::attachExisting(DWORD pid, int port, const std::wstring& profile) {
    if (!pid) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
        CloseHandle(process);
        return false;
    }
    wchar_t image[MAX_PATH]{};
    DWORD length = MAX_PATH;
    if (!QueryFullProcessImageNameW(process, 0, image, &length) || length < 9 ||
        _wcsicmp(image + length - 9, L"brave.exe") != 0) {
        CloseHandle(process);
        return false;
    }
    // A fresh Pane has no handles. Never call shutdown() here: the running
    // browser is the thing this function is trying to keep.
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    process_ = process;
    pid_ = pid;
    port_ = port;
    profile_ = profile;
    exe_ = image;
    version_.clear();
    hwnd_ = nullptr;
    mute_ = false;
    mediaPrimed_ = false;
    warmupLayered_ = false;
    error_.clear();
    if (!ensureWindow()) {
        CloseHandle(process_);
        process_ = nullptr;
        pid_ = 0;
        port_ = 0;
        return false;
    }
    // A pane inherited from a previous island must keep the no-taskbar,
    // no-Alt+Tab surface even before the first show/warm-up.
    adopt();
    return true;
}

void Pane::detach() {
    // Closing these handles does not end the browser: the job has no
    // kill-on-close limit and the process handle is only a handle.
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    pid_ = 0;
    hwnd_ = nullptr;
    port_ = 0;
}

bool Pane::ensureWindow() {
    if (hwnd_ && IsWindow(hwnd_)) return true;
    hwnd_ = nullptr;
    if (!pid_) return false;
    WindowSearch search;
    search.pid = pid_;
    EnumWindows(findWindow, reinterpret_cast<LPARAM>(&search));
    hwnd_ = search.visible ? search.visible : search.any;
    return hwnd_ != nullptr;
}

HWND Pane::window() {
    ensureWindow();
    return hwnd_;
}

bool Pane::visible() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    return window && IsWindowVisible(window);
}

bool Pane::toolWindow() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    return (style & WS_EX_TOOLWINDOW) != 0 && (style & WS_EX_APPWINDOW) == 0;
}

HWND Pane::owner() const {
    HWND window = const_cast<Pane*>(this)->ensureWindow() ? hwnd_ : nullptr;
    return window ? GetWindow(window, GW_OWNER) : nullptr;
}

// A surface of the island, not a launched app: a tool window carries no
// taskbar button and no Alt+Tab entry, it takes the island's topmost
// relationship so it does not fall behind ordinary windows, and it sits
// directly under the island. Deliberately not a hard owned window: Windows
// destroys a window when its owner is destroyed, and the island is restarted
// independently of what is playing, so ownership would cut a track.
void Pane::adopt() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return;
    HWND island = islandWindow();
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    LONG_PTR wanted = (style | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW;
    // The WS_EX_TOPMOST bit is a mirror, not a switch: topmost is set with
    // SetWindowPos, so the pane keeps the island's z-order band only that way.
    const bool topmost = island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST);
    if (topmost)
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    else if (style & WS_EX_TOPMOST)
        SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (wanted != style) {
        const bool shown = IsWindowVisible(window) != 0;
        SetWindowLongPtrW(window, GWL_EXSTYLE, wanted);
        // The shell re-evaluates a window's taskbar button when it is shown.
        if (shown) {
            ShowWindow(window, SW_HIDE);
            ShowWindow(window, SW_SHOWNOACTIVATE);
        }
    }
    if (!island) return;
    RECT islandRect{};
    GetWindowRect(island, &islandRect);
    const int islandWidth = islandRect.right - islandRect.left;
    const int islandHeight = islandRect.bottom - islandRect.top;
    // A collapsed or 1x1 island has no meaningful place to hang a panel from.
    if (islandWidth < 200 || islandHeight < 32) return;
    RECT pane{};
    GetWindowRect(window, &pane);
    int height = pane.bottom - pane.top;
    int width = int((std::max)(long long(pane.right - pane.left), long long(islandWidth)));
    MONITORINFO info{sizeof(MONITORINFO)};
    GetMonitorInfoW(MonitorFromWindow(island, MONITOR_DEFAULTTONEAREST), &info);
    width = (std::min)(width, int(info.rcWork.right - info.rcWork.left));
    const int minHeight = 480;
    int x = islandRect.left;
    int y = islandRect.bottom + gapFor(island);
    if (x + width > info.rcWork.right) x = info.rcWork.right - width;
    if (x < info.rcWork.left) x = info.rcWork.left;
    // Directly under the island; when the island sits at the bottom of the
    // screen (a dock), the panel goes directly above it instead of being
    // clamped somewhere unrelated. A pane restored from a previous run can
    // carry a tiny window rect (an old hidden/iconic state); give the sign-in
    // surface a usable height rather than inheriting that strip, and cap it to
    // the space actually available on this monitor.
    if (y + minHeight > info.rcWork.bottom) {
        const int above = islandRect.top - minHeight - gapFor(island);
        y = above >= info.rcWork.top ? above : info.rcWork.bottom - minHeight;
    }
    if (y < info.rcWork.top) y = info.rcWork.top;
    const int available = info.rcWork.bottom - y;
    if (available > 0) height = height < minHeight ? available : (std::min)(height, available);
    if (pane.left == x && pane.top == y && pane.right - pane.left == width && pane.bottom - pane.top == height) return;
    SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Called from the panel's timer: the browser can reset its window styles on a
// theme change or a restore, and a taskbar button appearing later is exactly
// what this must not do. Never repositions while open.
void Pane::maintain() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return;
    HWND island = islandWindow();
    if (island && (GetWindowLongPtrW(island, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
        !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST))
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    LONG_PTR wanted = (style | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW;
    if (wanted == style) return;
    const bool shown = IsWindowVisible(window) != 0;
    SetWindowLongPtrW(window, GWL_EXSTYLE, wanted);
    if (shown) {
        ShowWindow(window, SW_HIDE);
        ShowWindow(window, SW_SHOWNOACTIVATE);
    }
}

bool Pane::beginMediaWarmUp() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    adopt();
    // Already visible (a person opened the pane) or already shown once in this
    // pane's life: Chromium has initialized the media pipeline, and there is no
    // reason to make it transparent again.
    if (IsWindowVisible(window) || mediaPrimed_) return false;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    SetWindowLongPtrW(window, GWL_EXSTYLE, style | WS_EX_LAYERED);
    // 1/255 alpha is effectively invisible, but Windows still treats the app
    // window as shown, which is what starts the media pipeline.
    SetLayeredWindowAttributes(window, 0, 1, LWA_ALPHA);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    warmupLayered_ = true;
    mediaPrimed_ = true;
    return true;
}

void Pane::endMediaWarmUp() {
    if (!warmupLayered_) return;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (window) {
        // Hide before dropping the layer so the fully opaque player can never
        // flash on screen for a frame.
        ShowWindow(window, SW_HIDE);
        LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
    }
    warmupLayered_ = false;
}

bool Pane::show(bool foreground) {
    endMediaWarmUp();
    mediaPrimed_ = true;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    adopt();
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    ShowWindow(window, SW_SHOW);
    if (foreground) {
        SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(window);
    }
    return true;
}

bool Pane::showForSignIn() {
    if (!show(true)) return false;
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return false;
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) return false;
    const int workWidth = info.rcWork.right - info.rcWork.left;
    const int workHeight = info.rcWork.bottom - info.rcWork.top;
    const int wantedWidth = (std::min)(workWidth, (std::max)(int(rect.right - rect.left), 1000));
    const int wantedHeight = (std::min)(workHeight, (std::max)(int(rect.bottom - rect.top), 760));
    // A restored pane can be a narrow strip or sit half off-screen after the
    // island moves. Keep a form-sized window for the credential step and centre
    // it on the monitor the island is using.
    const bool readable = rect.right - rect.left >= 900 && rect.bottom - rect.top >= 700;
    const bool onScreen = rect.left >= info.rcWork.left && rect.top >= info.rcWork.top &&
                          rect.right <= info.rcWork.right && rect.bottom <= info.rcWork.bottom;
    if (!readable || !onScreen) {
        const int x = info.rcWork.left + (workWidth - wantedWidth) / 2;
        const int y = info.rcWork.top + (workHeight - wantedHeight) / 2;
        SetWindowPos(window, HWND_TOP, x, y, wantedWidth, wantedHeight, SWP_SHOWWINDOW);
    }
    return true;
}

bool Pane::mutedLaunch() {
    const std::wstring command = processCommandLine(pid_);
    const std::wstring flag = L"--mute-audio";
    for (size_t at = command.find(flag); at != std::wstring::npos; at = command.find(flag, at + 1)) {
        const bool start = at == 0 || command[at - 1] == L' ' || command[at - 1] == L'"';
        const size_t end = at + flag.size();
        const bool stop = end == command.size() || command[end] == L' ' || command[end] == L'"';
        if (start && stop) return true;
    }
    return false;
}

bool Pane::setMuted(bool mute) {
    // Both layers: the launch flag silences the output, and this silences the
    // process' own audio session in case the flag is ever dropped. An attached
    // pane may predate this island process, so the launch flag is not a gate.
    std::vector<DWORD> pids = processes();
    if (pid_) {
        // Chromium's audio service is a child process; without the job handle
        // an attached pane would otherwise mute only the browser process.
        for (DWORD child : descendantProcesses(pid_)) {
            if (std::find(pids.begin(), pids.end(), child) == pids.end()) pids.push_back(child);
        }
    }
    return muteProcessAudio(pids, mute);
}

bool muteProcessAudio(const std::vector<DWORD>& pids, bool mute) {
    if (pids.empty()) return false;
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                               IID_PPV_ARGS(&enumerator))) ||
        !enumerator)
        return false;
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) return false;
    ComPtr<IAudioSessionManager2> manager;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(manager.GetAddressOf()))) ||
        !manager)
        return false;
    ComPtr<IAudioSessionEnumerator> sessions;
    if (FAILED(manager->GetSessionEnumerator(&sessions)) || !sessions) return false;
    int count = 0;
    if (FAILED(sessions->GetCount(&count))) return false;
    bool touched = false;
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> control;
        if (FAILED(sessions->GetSession(i, &control)) || !control) continue;
        ComPtr<IAudioSessionControl2> control2;
        if (FAILED(control.As(&control2)) || !control2) continue;
        DWORD pid = 0;
        if (FAILED(control2->GetProcessId(&pid))) continue;
        if (std::find(pids.begin(), pids.end(), pid) == pids.end()) continue;
        ComPtr<ISimpleAudioVolume> volume;
        if (FAILED(control.As(&volume)) || !volume) continue;
        if (SUCCEEDED(volume->SetMute(mute ? TRUE : FALSE, nullptr))) touched = true;
    }
    return touched;
}

bool Pane::hide() {
    HWND window = ensureWindow() ? hwnd_ : nullptr;
    if (!window) return false;
    // Hiding keeps the renderer and the audio pipeline alive: that is what lets
    // playback continue at the measured idle cost. Never use TerminateProcess
    // here, and never close the window.
    ShowWindow(window, SW_HIDE);
    return true;
}

std::vector<DWORD> Pane::processes() {
    std::vector<DWORD> result;
    if (!job_) {
        if (pid_ && alive()) result.push_back(pid_);
        return result;
    }
    JOBOBJECT_BASIC_PROCESS_ID_LIST list{};
    DWORD returned = 0;
    const DWORD size = DWORD(sizeof(list) + sizeof(ULONG_PTR) * 512);
    std::vector<unsigned char> buffer(size, 0);
    auto* ids = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer.data());
    if (!QueryInformationJobObject(job_, JobObjectBasicProcessIdList, ids, size, &returned)) return result;
    for (DWORD i = 0; i < ids->NumberOfProcessIdsInList && i < 512; ++i) {
        if (ids->ProcessIdList[i]) result.push_back(DWORD(ids->ProcessIdList[i]));
    }
    return result;
}

int Pane::processCount() { return int(processes().size()); }

unsigned long long Pane::privateBytes() {
    unsigned long long total = 0;
    for (DWORD pid : processes()) {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) continue;
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                    sizeof(counters)))
            total += counters.PrivateUsage;
        CloseHandle(process);
    }
    return total;
}

namespace {

// Reads a child's own command line so a process can be named by the switch
// Chromium launched it with. Best effort: any failure leaves the name empty and
// the report falls back to the image name.
std::wstring commandLineOf(HANDLE process) {
#if defined(_M_X64)
    using QueryFn = NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static QueryFn query = reinterpret_cast<QueryFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    if (!query) return {};
    struct ProcessInfo {
        PVOID reserved1;
        PVOID peb;
        PVOID reserved2[2];
        ULONG_PTR pid;
        PVOID reserved3;
    } info{};
    ULONG length = 0;
    if (query(process, 0, &info, sizeof(info), &length) != 0 || !info.peb) return {};
    ULONG_PTR parameters = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<BYTE*>(info.peb) + 0x20, &parameters, sizeof(parameters),
                           nullptr) ||
        !parameters)
        return {};
    struct CommandLineField {
        USHORT length;
        USHORT maximum;
        ULONG_PTR buffer;
    } field{};
    if (!ReadProcessMemory(process, reinterpret_cast<BYTE*>(parameters) + 0x70, &field, sizeof(field), nullptr) ||
        !field.buffer || !field.length)
        return {};
    std::wstring text(field.length / sizeof(wchar_t), L'\0');
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(field.buffer), text.data(), field.length, nullptr))
        return {};
    return text;
#else
    (void)process;
    return {};
#endif
}

std::wstring labelFor(const std::wstring& commandLine, const std::wstring& image) {
    if (commandLine.empty()) return image.empty() ? L"?" : image;
    auto valueOf = [&](const wchar_t* key) -> std::wstring {
        size_t at = commandLine.find(key);
        if (at == std::wstring::npos) return {};
        at += wcslen(key);
        size_t end = commandLine.find(L' ', at);
        return commandLine.substr(at, end == std::wstring::npos ? std::wstring::npos : end - at);
    };
    std::wstring type = valueOf(L"--type=");
    if (type.empty()) return L"browser";
    if (type == L"renderer") return L"renderer";
    if (type == L"gpu-process") return L"gpu-process";
    if (type == L"utility") {
        std::wstring sub = valueOf(L"--utility-sub-type=");
        if (sub.empty()) return L"utility";
        auto dot = sub.find_last_of(L'.');
        if (dot != std::wstring::npos) sub = sub.substr(dot + 1);
        return L"utility:" + sub;
    }
    return type;
}

} // namespace

unsigned long long Pane::cpuTime() {
    unsigned long long total = 0;
    for (DWORD pid : processes()) {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) continue;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
            auto ticks = [](const FILETIME& value) {
                return (static_cast<unsigned long long>(value.dwHighDateTime) << 32) |
                       static_cast<unsigned long long>(value.dwLowDateTime);
            };
            total += ticks(kernel) + ticks(user);
        }
        CloseHandle(process);
    }
    return total;
}

std::vector<ProcessMemory> Pane::memoryDetail() {
    std::vector<ProcessMemory> result;
    for (DWORD pid : processes()) {
        // VM_READ is what lets the command-line read below name the process by
        // its Chromium --type switch; without it every part reports "brave.exe".
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!process) continue;
        ProcessMemory item;
        item.pid = pid;
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
            item.privateBytes = counters.PrivateUsage;
        wchar_t path[1024]{};
        DWORD size = ARRAYSIZE(path);
        std::wstring image;
        if (QueryFullProcessImageNameW(process, 0, path, &size)) {
            image.assign(path, size);
            auto at = image.find_last_of(L'\\');
            if (at != std::wstring::npos) image = image.substr(at + 1);
        }
        item.name = labelFor(commandLineOf(process), image);
        CloseHandle(process);
        result.push_back(item);
    }
    std::sort(result.begin(), result.end(),
              [](const ProcessMemory& a, const ProcessMemory& b) { return a.privateBytes > b.privateBytes; });
    return result;
}

void Pane::shutdown(std::wstring* how) {
    std::wstring report;
    bool graceful = false;
    bool ended = false;
    // A measurement run uses its own profile and must never write the installed
    // app's settings; the pane geometry in particular, since that is where the
    // person's pane reopens.
    const bool measurement = [] {
        wchar_t value[8]{};
        return GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE", value, ARRAYSIZE(value)) > 0;
    }();
    Settings saved = measurement ? Settings{} : loadSettings();
    bool savedChanged = false;
    if (process_) {
        HWND window = ensureWindow() ? hwnd_ : nullptr;
        if (window) {
            // Remember where it was, so the next start reopens on the same
            // screen at the same size. Done here rather than in the caller so
            // every close path (tray Quit, the panel's Close button, a script)
            // remembers it.
            RECT rect{};
            if (!measurement && GetWindowRect(window, &rect) && rect.right > rect.left + 640 &&
                rect.bottom > rect.top + 480) {
                saved.paneRect = rect;
                saved.hasPaneRect = true;
                savedChanged = true;
            }
            // Hide first so the pane cannot flash a white frame on its way out.
            ShowWindow(window, SW_HIDE);
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
        if (WaitForSingleObject(process_, 2600) == WAIT_OBJECT_0) {
            graceful = true;
            ended = true;
            report = L"the browser closed by itself";
        } else {
            report = L"the browser did not exit in 2.6 s; the process group was ended";
        }
    }
    if (job_) {
        // Even after a graceful exit, ending the job guarantees no renderer or
        // GPU process is left behind, which is the measured requirement.
        TerminateJobObject(job_, 0);
    } else if (process_) {
        // Termination is a separate, on-demand right: an adopted pane should
        // still be usable read-only when its ACL does not allow killing it.
        HANDLE terminate = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid_);
        if (terminate) {
            TerminateProcess(terminate, 0);
            ended = WaitForSingleObject(terminate, 5000) == WAIT_OBJECT_0;
            CloseHandle(terminate);
        }
        // An attached pane has no job handle, so its renderer and audio service
        // would otherwise hold the profile open and block the replacement.
        std::vector<HANDLE> children;
        for (DWORD child : descendantProcesses(pid_)) {
            HANDLE handle = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, child);
            if (!handle) continue;
            TerminateProcess(handle, 0);
            children.push_back(handle);
        }
        // Wait for the whole tree before a replacement opens the same profile.
        for (HANDLE handle : children) {
            WaitForSingleObject(handle, 2000);
            CloseHandle(handle);
        }
    }
    if (process_) {
        if (WaitForSingleObject(process_, 3000) == WAIT_OBJECT_0) ended = true;
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    if (!measurement && ended && pid_ && saved.panePid == pid_) {
        // An explicit close is the one path that should forget the pane, and
        // only once its process is really gone; otherwise the next launch still
        // needs the pid to attach or retry instead of starting a locked profile.
        saved.panePid = 0;
        saved.debugPort = 0;
        savedChanged = true;
    }
    if (savedChanged) saveSettings(saved);
    pid_ = 0;
    hwnd_ = nullptr;
    if (how) *how = graceful ? report + L" (no prompt)" : report;
}

} // namespace music
