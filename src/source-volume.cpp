#include "source-volume.h"
#include <windows.h>
#include <appmodel.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <propkey.h>
#include <shlobj.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>

namespace source_volume {
namespace {
using winrt::com_ptr;

std::wstring linkedExecutable(const std::wstring& source) {
    com_ptr<IShellItem2> item;
    PWSTR target{};
    if (FAILED(SHCreateItemInKnownFolder(FOLDERID_AppsFolder, 0, source.c_str(), IID_PPV_ARGS(item.put()))) ||
        FAILED(item->GetString(PKEY_Link_TargetParsingPath, &target)) || !target) return {};
    std::wstring path(target);
    CoTaskMemFree(target);
    return path;
}

Match processMatch(DWORD pid, const std::wstring& source, const std::wstring& target) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return Match::None;
    wchar_t path[32768], appId[APPLICATION_USER_MODEL_ID_MAX_LENGTH + 1];
    DWORD length = ARRAYSIZE(path);
    UINT32 chars = ARRAYSIZE(appId);
    bool hasPath = QueryFullProcessImageNameW(process, 0, path, &length) != FALSE;
    bool hasId = GetApplicationUserModelId(process, &chars, appId) == ERROR_SUCCESS;
    CloseHandle(process);
    return match(source, target, hasId ? appId : L"", hasPath ? path : L"");
}

struct Candidate {
    com_ptr<IAudioSessionControl> control;
    Match strength{Match::None};
    bool active{}, ambiguous{};

    void consider(const com_ptr<IAudioSessionControl>& next, Match match, bool playing) {
        if (match == Match::None || match < strength) return;
        if (match == strength && active == playing) {
            ambiguous = true;
        } else if (match > strength || playing) {
            control = next;
            strength = match;
            active = playing;
            ambiguous = false;
        }
    }
};

// A media app can use a non-default output. Prefer its one active session,
// or its one idle session while paused. Never guess between equal matches.
com_ptr<IAudioSessionControl> findSession(const std::wstring& source, const std::wstring& target) {
    com_ptr<IMMDeviceEnumerator> devices;
    com_ptr<IMMDeviceCollection> outputs;
    UINT count{};
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(devices.put()))) ||
        FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, outputs.put())) ||
        FAILED(outputs->GetCount(&count))) return {};
    Candidate best;
    for (UINT i = 0; i < count; ++i) {
        com_ptr<IMMDevice> device;
        com_ptr<IAudioSessionManager2> manager;
        com_ptr<IAudioSessionEnumerator> sessions;
        int size{};
        if (FAILED(outputs->Item(i, device.put())) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.put_void())) ||
            FAILED(manager->GetSessionEnumerator(sessions.put())) || FAILED(sessions->GetCount(&size))) continue;
        for (int j = 0; j < size; ++j) {
            com_ptr<IAudioSessionControl> control;
            AudioSessionState state{};
            if (FAILED(sessions->GetSession(j, control.put())) || FAILED(control->GetState(&state)) ||
                state == AudioSessionStateExpired) continue;
            auto identity = control.try_as<IAudioSessionControl2>();
            DWORD pid{};
            if (!identity || identity->IsSystemSoundsSession() != S_FALSE ||
                FAILED(identity->GetProcessId(&pid)) || !pid) continue;
            best.consider(control, processMatch(pid, source, target), state == AudioSessionStateActive);
        }
    }
    if (best.ambiguous) return {};
    return best.control;
}
}

Match match(const std::wstring& source, const std::wstring& shortcutTarget,
            const std::wstring& appId, const std::wstring& image) {
    if (source.empty()) return Match::None;
    if (!_wcsicmp(source.c_str(), appId.c_str())) return Match::Exact;
    if (image.empty()) return Match::None;
    if (source.find(L'!') != source.npos && !appId.empty()) return Match::None;
    if (!_wcsicmp(source.c_str(), image.c_str()) || !_wcsicmp(shortcutTarget.c_str(), image.c_str())) return Match::Exact;
    const auto file = image.substr(image.find_last_of(L"\\/") + 1);
    if (!_wcsicmp(source.c_str(), file.c_str())) return Match::Name;
    const auto stem = file.substr(0, file.find_last_of(L'.'));
    if (!_wcsicmp(source.c_str(), stem.c_str())) return Match::Name;

    // Chromium web apps and profiles append a site/profile to the browser ID,
    // e.g. Brave.music.youtube.com_/.braveprofile.Default. Require a boundary.
    const auto product = source.substr(0, source.find(L'.'));
    for (auto browser : {L"chrome", L"brave", L"msedge", L"vivaldi", L"opera", L"firefox"}) {
        if (!_wcsicmp(product.c_str(), browser) && !_wcsicmp(stem.c_str(), browser)) return Match::Name;
    }
    if (!_wcsicmp(source.c_str(), L"308046B0AF4A39CB") && !_wcsicmp(file.c_str(), L"firefox.exe")) return Match::Name;
    if (!_wcsicmp(source.c_str(), L"Microsoft.WindowsMediaPlayer") && !_wcsicmp(file.c_str(), L"wmplayer.exe")) return Match::Name;
    if (!_wcsicmp(source.c_str(), L"VideoLAN.VLC") && !_wcsicmp(file.c_str(), L"vlc.exe")) return Match::Name;
    return Match::None;
}

SourceVolume Mixer::sync(const std::wstring& source, const SourceVolume* request, bool muteOnly) {
    if (source.empty()) return {};
    if (source != lastSource) {
        shortcutTarget = linkedExecutable(source);
        lastSource = source;
    }
    auto control = findSession(source, shortcutTarget);
    if (!control) return {};
    auto identity = control.try_as<IAudioSessionControl2>();
    auto volume = control.try_as<ISimpleAudioVolume>();
    PWSTR id{};
    if (!identity || !volume || FAILED(identity->GetSessionInstanceIdentifier(&id)) || !id) return {};
    SourceVolume result;
    result.instance = id;
    CoTaskMemFree(id);
    float level{};
    BOOL muted{};
    if (FAILED(volume->GetMasterVolume(&level)) || FAILED(volume->GetMute(&muted))) return {};
    if (request && request->available() && request->instance == result.instance) {
        const int desired = std::clamp(request->level, 0, 100);
        if (!muteOnly && desired != std::lround(level * 100) &&
            FAILED(volume->SetMasterVolume(desired / 100.f, nullptr))) return {};
        if (request->muted != !!muted && FAILED(volume->SetMute(request->muted, nullptr))) return {};
        if (FAILED(volume->GetMasterVolume(&level)) || FAILED(volume->GetMute(&muted))) return {};
    }
    result.level = int(std::lround(level * 100));
    result.muted = !!muted;
    return result;
}
}
