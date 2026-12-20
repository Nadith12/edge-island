#include "system.h"
#include <shellapi.h>
#include <powrprof.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include "monitor.h"
#include "os.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Networking.Connectivity.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

using namespace winrt;
using namespace Windows::Media::Control;
using namespace Windows::Storage::Streams;
using namespace Windows::Devices::Radios;
namespace {
using Manager = GlobalSystemMediaTransportControlsSessionManager;
using Session = GlobalSystemMediaTransportControlsSession;
enum Dirty { Rebind = 1, Track = 2, Playback = 4, OutputChanged = 8, Sound = 16, PowerStatus = 32, NetworkStatus = 64 };
constexpr int MediaChanges = Rebind | Track | Playback;
constexpr int IndicatorChanges = Sound | PowerStatus | NetworkStatus;
std::mutex gate;
std::condition_variable changed;
std::thread worker;
struct Queued { Command command; double value; std::wstring source; };
std::deque<Queued> pending;
struct VolumeRequest { std::wstring source; SourceVolume volume; bool muteOnly; };
std::optional<VolumeRequest> pendingVolume;
std::wstring brightnessTarget;
int dirty{};
bool stopping{};
HWND systemReceiver{};
Snapshot published;

void signal(int flags) {
    { std::lock_guard lock(gate); dirty |= flags; }
    changed.notify_one();
}


com_ptr<IAudioEndpointVolume> audioEndpoint(com_ptr<IMMDeviceEnumerator> enumerator = {}) {
    com_ptr<IMMDevice> device;
    com_ptr<IAudioEndpointVolume> endpoint;
    if ((enumerator || SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(enumerator.put())))) &&
        SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender,eMultimedia,device.put())))
        device->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,endpoint.put_void());
    return endpoint;
}

#include "system-indicators.inl"

const GUID modes[] = {GUID_POWER_MODE_BEST_EFFICIENCY, GUID_NULL, GUID_POWER_MODE_BEST_PERFORMANCE};
struct Devices {
    Radio wifi{nullptr}, bluetooth{nullptr};
    HMODULE powerLib{LoadLibraryExW(L"powrprof.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32)};
    ~Devices() { if (powerLib) FreeLibrary(powerLib); }
    int power(bool ac, int choice = -1) {
        if (!os::supportsPowerModes()) return -1;
        using Get = DWORD(WINAPI*)(GUID*);
        using Set = DWORD(WINAPI*)(const GUID*);
        if (!powerLib) return -1;
        auto get = reinterpret_cast<Get>(GetProcAddress(powerLib,ac ? "PowerGetUserConfiguredACPowerMode" : "PowerGetUserConfiguredDCPowerMode"));
        auto set = reinterpret_cast<Set>(GetProcAddress(powerLib,ac ? "PowerSetUserConfiguredACPowerMode" : "PowerSetUserConfiguredDCPowerMode"));
        if (choice >= 0 && choice < 3 && (!set || set(&modes[choice]) != ERROR_SUCCESS)) return -1;
        GUID current{};
        if (get && get(&current) == ERROR_SUCCESS)
            for (int i = 0; i < 3; ++i) if (current == modes[i]) return i;
        return -1;
    }
    void refresh(Controls& c, const std::wstring& source) {
        auto revision=c.revision+1;
        auto brightnessByDisplay=std::move(c.brightnessByDisplay);
        auto brightnessInfo=std::move(c.brightnessInfo);
        c = {};
        c.revision=revision;
        c.brightnessSource=source;
        c.brightnessByDisplay=std::move(brightnessByDisplay);
        c.brightnessInfo=std::move(brightnessInfo);
        readSound(c,audioEndpoint().get());
        readPower(c);
        readConnection(c);
        c.power = power(c.battery.ACLineStatus == 1);
        auto brightness=readBrightness(source);
        c.brightness=brightness.percent;
        if(!source.empty()){
            c.brightnessByDisplay[source]=brightness.percent;
            c.brightnessInfo[source]=brightness;
        }
        try {
            wifi = nullptr; bluetooth = nullptr;
            for (auto radio : Radio::GetRadiosAsync().get()) {
                if (radio.Kind() == RadioKind::WiFi) wifi = radio;
                if (radio.Kind() == RadioKind::Bluetooth) bluetooth = radio;
            }
            if (wifi) c.wifi = wifi.State() == RadioState::On;
            if (bluetooth) c.bluetooth = bluetooth.State() == RadioState::On;
        } catch (hresult_error const&) {}
    }
    void action(Command cmd, double value, Controls& c, const std::wstring& source) { c.message.clear();
        bool volumeFailed=false;
        switch (cmd) {
        case Command::Volume: case Command::Mute:
            if (auto endpoint = audioEndpoint()) {
                if (cmd == Command::Volume) {
                    if (FAILED(endpoint->SetMasterVolumeLevelScalar(float(value / 100),nullptr))) {
                        volumeFailed=true;
                        c.message=L"Windows could not change the volume";
                    }
                } else { BOOL muted{}; if (SUCCEEDED(endpoint->GetMute(&muted))) endpoint->SetMute(!muted,nullptr); }
            } else { c.volume=-1; c.message=L"Audio is unavailable"; }
            break;
        case Command::Brightness:
            if(!setBrightness(source,int(value))) c.message=L"Brightness control is unavailable for this display";
            break;
        case Command::Wifi: case Command::Bluetooth: {
            auto radio = cmd == Command::Wifi ? wifi : bluetooth;
            bool done = false;
            try {
                if (radio && Radio::RequestAccessAsync().get() == RadioAccessStatus::Allowed)
                    done = radio.SetStateAsync(radio.State() == RadioState::On ? RadioState::Off : RadioState::On).get() == RadioAccessStatus::Allowed;
            } catch (hresult_error const&) {}
            if(!done) c.message=L"Windows could not change this radio.";
            break;
        }
        case Command::Power: if (power(c.battery.ACLineStatus == 1,int(value)) < 0) c.message=L"Power mode is unavailable."; break;
        default: break;
        }
        auto message=std::move(c.message);refresh(c,source);
        // A refused write must not leave a live-looking control behind. The next
        // Controls refresh can re-enable it if the endpoint has recovered.
        if(volumeFailed)c.volume=-1;
        c.message=message;
    }
};

struct Player {
    Manager manager{nullptr};
    Session session{nullptr};
    Manager::CurrentSessionChanged_revoker changedSession;
    Session::MediaPropertiesChanged_revoker track;
    Session::PlaybackInfoChanged_revoker play;
    Session::TimelinePropertiesChanged_revoker timeline;
    void bind() {
        if (!manager) {
            manager = Manager::RequestAsync().get();
            changedSession = manager.CurrentSessionChanged(auto_revoke,[](auto&&,auto&&){signal(Rebind);});
        }
        track.revoke(); play.revoke(); timeline.revoke();
        session = manager.GetCurrentSession();
        if (session) {
            track = session.MediaPropertiesChanged(auto_revoke,[](auto&&,auto&&){signal(Track | Playback);});
            play = session.PlaybackInfoChanged(auto_revoke,[](auto&&,auto&&){signal(Playback);});
            timeline = session.TimelinePropertiesChanged(auto_revoke,[](auto&&,auto&&){signal(Playback);});
        }
    }
    void read(Media& m, int flags) {
        if (flags & Rebind) { m = {}; bind(); flags |= Track | Playback; }
        if (!session) { m = {}; return; }
        m.active = true; m.source=session.SourceAppUserModelId();
        if (flags & Track) {
            auto meta = session.TryGetMediaPropertiesAsync().get();
            m.title = meta.Title(); m.artist = meta.Artist(); m.art.reset();
            try {
                if (auto thumb = meta.Thumbnail()) {
                    auto stream = thumb.OpenReadAsync().get();
                    if (stream.Size() > 0 && stream.Size() <= 4*1024*1024) {
                        DataReader reader(stream.GetInputStreamAt(0));
                        auto bytes = reader.LoadAsync(static_cast<uint32_t>(stream.Size())).get();
                        auto data = std::make_shared<std::vector<unsigned char>>(bytes);
                        reader.ReadBytes(*data); m.art = std::move(data);
                    }
                }
            } catch (hresult_error const&) {}
        }
        if (flags & Playback) {
            auto p = session.GetPlaybackInfo(); auto c = p.Controls();
            m.playing = p.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
            m.canToggle = c.IsPlayPauseToggleEnabled() || c.IsPlayEnabled() || c.IsPauseEnabled();
            m.canPrev = c.IsPreviousEnabled(); m.canNext = c.IsNextEnabled(); m.canSeek = c.IsPlaybackPositionEnabled();
            auto t = session.GetTimelineProperties();
            m.duration = std::chrono::duration<double>(t.EndTime()-t.StartTime()).count();
            m.position = std::chrono::duration<double>(t.Position()-t.StartTime()).count();
            m.rate = p.PlaybackRate() ? p.PlaybackRate().Value() : 1.0;
            double age = std::chrono::duration<double>(clock::now()-t.LastUpdatedTime()).count();
            if (m.playing && age > 0 && age < 86400) m.position += age*m.rate;
            m.updated = GetTickCount64();
        }
    }
    bool action(Command cmd, double value, Media const& m) {
        if (!session) return false;
        switch (cmd) {
        case Command::Previous: if (m.canPrev) session.TrySkipPreviousAsync().get(); break;
        case Command::Next: if (m.canNext) session.TrySkipNextAsync().get(); break;
        case Command::PlayPause:
            if (m.canToggle) {
                if (m.playing) session.TryPauseAsync().get(); else session.TryPlayAsync().get();
            }
            break;
        case Command::Seek:
            return m.canSeek && session.TryChangePlaybackPositionAsync(
                session.GetTimelineProperties().StartTime().count() + int64_t(value*m.duration*10000000)).get();
        default: break;
        }
        return true;
    }
};
void run() {
    init_apartment(apartment_type::multi_threaded);
    Player player; Devices devices; Snapshot state;
    IndicatorWatch watch;
    source_volume::Mixer mixer;
    auto nextCheck=std::chrono::steady_clock::now();
    for (;;) {
        std::deque<Queued> commands;
        std::optional<VolumeRequest> request;
        std::wstring selectedBrightness;
        int flags;
        {
            std::unique_lock lock(gate);
            changed.wait_until(lock,nextCheck,[]{return stopping || dirty || !pending.empty() || pendingVolume;});
            if (stopping) break;
            flags = std::exchange(dirty,0); commands.swap(pending); selectedBrightness=brightnessTarget;
            request = std::exchange(pendingVolume, std::nullopt);
        }
        // Keep this independent of the media session and the expensive monitor
        // brightness/radio queries. A missed notification heals on the next read.
        const auto now=std::chrono::steady_clock::now();
        if(now>=nextCheck){
            flags|=IndicatorChanges;
            if(!watch.listening())flags|=OutputChanged;
            nextCheck=now+std::chrono::seconds(watch.listening()?15:2);
        }
        if(flags & (IndicatorChanges|OutputChanged))watch.refresh(state.controls,flags);
        flags &= MediaChanges;
        bool refreshVolume = request.has_value();
        bool seekFailed=false;
        for (auto const& queued : commands) {
            auto cmd=queued.command;
            auto value=queued.value;
            auto source=queued.source.empty()?selectedBrightness:queued.source;
            if(cmd==Command::Refresh){flags |= Playback;refreshVolume=true;continue;}
            try {
                if (cmd <= Command::Seek) {
                    bool accepted=player.action(cmd,value,state.media);
                    if(cmd==Command::Seek && !accepted){
                        seekFailed=true;
                        std::lock_guard lock(gate);
                        state.media.canSeek=false;
                        state.controls.message=L"Player could not seek";
                        ++state.controls.revision;
                    }
                    flags |= Playback;
                } else devices.action(cmd,value,state.controls,source);
            } catch (hresult_error const&) {
                flags |= Rebind;
                if(cmd==Command::Seek){seekFailed=true;std::lock_guard lock(gate);state.media.canSeek=false;state.controls.message=L"Player could not seek";++state.controls.revision;}
            }
        }
        try {
            if (flags) player.read(state.media,flags);
            auto& media = state.media;
            if (media.active && (refreshVolume || (flags & (Rebind | Track)))) {
                // A new transport can become current before its Rebind event arrives.
                // A queued write must belong to both the displayed and live source.
                if (request) {
                    auto current = player.manager.GetCurrentSession();
                    if (!current || current.SourceAppUserModelId() != request->source || media.source != request->source) {
                        request.reset();
                        signal(Rebind);
                    }
                }
                media.volume = request ? mixer.sync(media.source, &request->volume, request->muteOnly)
                                       : mixer.sync(media.source);
            }
        } catch (hresult_error const&) { state.media = {}; }
        // The read above can rediscover a seek capability that just refused the
        // write; keep the bar disabled until the next Refresh retries it.
        if(seekFailed){std::lock_guard lock(gate);state.media.canSeek=false;}
        bool notify,indicatorsChanged;
        {
            std::lock_guard lock(gate);
            auto& last=published.media;
            auto& m=state.media;
            // Timeline events may arrive every second. The open card samples the
            // latest timeline itself. Neither resting surface displays seconds.
            notify=last.active!=m.active || last.playing!=m.playing || last.title!=m.title || last.source!=m.source ||
                last.artist!=m.artist || last.art!=m.art || last.canToggle!=m.canToggle ||
                last.canPrev!=m.canPrev || last.canNext!=m.canNext || last.canSeek!=m.canSeek ||
                last.duration!=m.duration || last.volume!=m.volume || published.controls.revision!=state.controls.revision ||
                (!m.playing && last.position!=m.position) || !commands.empty();
            indicatorsChanged=static_cast<const Indicators&>(published.controls)!=state.controls;
            published = state;
            // An older readback must not undo a newer drag or wheel step.
            if (pendingVolume && pendingVolume->source == m.source && pendingVolume->volume.instance == m.volume.instance)
                published.media.volume = pendingVolume->volume;
        }
        if(notify) PostMessage(systemReceiver,SystemChanged,0,0);
        else if(indicatorsChanged) PostMessage(systemReceiver,IndicatorsChanged,0,0);
    }
}
}
void startSystem(HWND receiver) { systemReceiver = receiver; dirty = Rebind; worker = std::thread(run); }
void refreshPowerStatus(bool resume) {signal(resume ? IndicatorChanges|OutputChanged : PowerStatus);}
Indicators getIndicators() {std::lock_guard lock(gate);return published.controls;}
void stopSystem() { { std::lock_guard lock(gate); stopping = true; } changed.notify_one(); if (worker.joinable()) worker.join(); restoreBrightness(); }
void setBrightnessTarget(const std::wstring& source) {
    std::lock_guard lock(gate);
    brightnessTarget=source;
}
void sendCommand(Command cmd,double value) {
    {
        std::lock_guard lock(gate);
        Queued queued{cmd,value};
        if(cmd==Command::Controls || cmd==Command::Brightness)queued.source=brightnessTarget;
        if (!pending.empty() && (cmd == Command::Volume || cmd == Command::Brightness || cmd == Command::Controls) &&
            pending.back().command == cmd && pending.back().source == queued.source)
            pending.back().value = value;
        else pending.push_back(std::move(queued));
    }
    changed.notify_one();
}
Snapshot getSnapshot() { std::lock_guard lock(gate); return published; }
void setSourceVolume(const std::wstring& source, const SourceVolume& volume, bool muteOnly) {
    {
        std::lock_guard lock(gate);
        auto& media = published.media;
        if (!media.active || !volume.available() || media.source != source || media.volume.instance != volume.instance) return;
        if (pendingVolume && pendingVolume->volume.instance == volume.instance && !pendingVolume->muteOnly)
            muteOnly = false;
        pendingVolume = VolumeRequest{source, volume, muteOnly};
        media.volume = volume;
    }
    changed.notify_one();
}
bool systemPower(PowerAction action) {
    // Interactive users normally hold SeShutdownPrivilege; enable it before the call.
    HANDLE token{};
    if (OpenProcessToken(GetCurrentProcess(),TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY,&token)) {
        LUID id{};
        if (LookupPrivilegeValueW(nullptr,SE_SHUTDOWN_NAME,&id)) {
            TOKEN_PRIVILEGES privileges{};
            privileges.PrivilegeCount=1; privileges.Privileges[0].Luid=id; privileges.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(token,FALSE,&privileges,sizeof(privileges),nullptr,nullptr);
        }
        CloseHandle(token);
    }
    if (action==PowerAction::Sleep) return SetSuspendState(FALSE,FALSE,FALSE)!=0;
    UINT flags=EWX_FORCEIFHUNG|(action==PowerAction::Restart?EWX_REBOOT:(EWX_SHUTDOWN|EWX_POWEROFF));
    return ExitWindowsEx(flags,SHTDN_REASON_MAJOR_APPLICATION|SHTDN_REASON_MINOR_OTHER|SHTDN_REASON_FLAG_PLANNED)!=0;
}
