#include "system.h"
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include "monitor.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Devices.Radios.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

using namespace winrt;
using namespace Windows::Media::Control;
using namespace Windows::Storage::Streams;
using namespace Windows::Devices::Radios;
namespace {
using Manager = GlobalSystemMediaTransportControlsSessionManager;
using Session = GlobalSystemMediaTransportControlsSession;
enum Dirty { Rebind = 1, Track = 2, Playback = 4 };
std::mutex gate;
std::condition_variable changed;
std::thread worker;
std::deque<std::pair<Command,double>> pending;
int dirty{};
bool stopping{};
HWND target{};
Snapshot published;

void signal(int flags) {
    { std::lock_guard lock(gate); dirty |= flags; }
    changed.notify_one();
}


com_ptr<IAudioEndpointVolume> audioEndpoint() {
    com_ptr<IMMDeviceEnumerator> enumerator;
    com_ptr<IMMDevice> device;
    com_ptr<IAudioEndpointVolume> endpoint;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(enumerator.put()))) &&
        SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender,eMultimedia,device.put())))
        device->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,endpoint.put_void());
    return endpoint;
}

const GUID modes[] = {GUID_POWER_MODE_BEST_EFFICIENCY, GUID_NULL, GUID_POWER_MODE_BEST_PERFORMANCE};
struct Devices {
    ExternalBrightness brightness;
    Radio wifi{nullptr}, bluetooth{nullptr};
    HMODULE powerLib{LoadLibraryExW(L"powrprof.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32)};
    ~Devices() { if (powerLib) FreeLibrary(powerLib); }
    int power(bool ac, int choice = -1) {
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
    void refresh(Controls& c) {
        auto revision=c.revision+1;
        c = {};
        c.revision=revision;
        if (auto volume = audioEndpoint()) {
            float value{}; BOOL muted{};
            if (SUCCEEDED(volume->GetMasterVolumeLevelScalar(&value))) c.volume = int(std::lround(value*100));
            if (SUCCEEDED(volume->GetMute(&muted))) c.muted = !!muted;
        }
        GetSystemPowerStatus(&c.battery);
        c.power = power(c.battery.ACLineStatus == 1);
        brightness = readExternalBrightness(); c.brightness = brightness.percent;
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
    void action(Command cmd, double value, Controls& c) { c.message.clear();
        switch (cmd) {
        case Command::Volume: case Command::Mute:
            if (auto endpoint = audioEndpoint()) {
                if (cmd == Command::Volume) endpoint->SetMasterVolumeLevelScalar(float(value / 100),nullptr);
                else { BOOL muted{}; if (SUCCEEDED(endpoint->GetMute(&muted))) endpoint->SetMute(!muted,nullptr); }
            } else { c.volume=-1; }
            break;
        case Command::Brightness: setExternalBrightness(brightness.targetPath,int(value)); break;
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
        auto message=std::move(c.message);refresh(c);c.message=message;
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
    void action(Command cmd, double value, Media const& m) {
        if (!session) return;
        switch (cmd) {
        case Command::Previous: if (m.canPrev) session.TrySkipPreviousAsync().get(); break;
        case Command::Next: if (m.canNext) session.TrySkipNextAsync().get(); break;
        case Command::PlayPause:
            if (m.canToggle) {
                if (m.playing) session.TryPauseAsync().get(); else session.TryPlayAsync().get();
            }
            break;
        case Command::Seek: if (m.canSeek) session.TryChangePlaybackPositionAsync(
            session.GetTimelineProperties().StartTime().count() + int64_t(value*m.duration*10000000)).get(); break;
        default: break;
        }
    }
};
void run() {
    init_apartment(apartment_type::multi_threaded);
    Player player; Devices devices; Snapshot state;
    for (;;) {
        std::deque<std::pair<Command,double>> commands;
        int flags;
        {
            std::unique_lock lock(gate);
            changed.wait(lock,[]{return stopping || dirty || !pending.empty();});
            if (stopping) break;
            flags = std::exchange(dirty,0); commands.swap(pending);
        }
        for (auto [cmd,value] : commands) {
            try {
                if (cmd <= Command::Seek) { player.action(cmd,value,state.media); flags |= Playback; }
                else devices.action(cmd,value,state.controls);
            } catch (hresult_error const&) { flags |= Rebind; }
        }
        try { if (flags) player.read(state.media,flags); } catch (hresult_error const&) { state.media = {}; }
        bool notify;
        {
            std::lock_guard lock(gate);
            auto& last=published.media;
            auto& m=state.media;
            // Timeline events may arrive every second. The open card samples the
            // latest timeline itself. Neither resting surface displays seconds.
            notify=last.active!=m.active || last.playing!=m.playing || last.title!=m.title || last.source!=m.source ||
                last.artist!=m.artist || last.art!=m.art || last.canToggle!=m.canToggle ||
                last.canPrev!=m.canPrev || last.canNext!=m.canNext || last.canSeek!=m.canSeek ||
                last.duration!=m.duration || published.controls.revision!=state.controls.revision ||
                (!m.playing && last.position!=m.position) || !commands.empty();
            published = state;
        }
        if(notify) PostMessage(target,SystemChanged,0,0);
    }
}
}
void startSystem(HWND receiver) { target = receiver; dirty = Rebind; worker = std::thread(run); }
void stopSystem() { { std::lock_guard lock(gate); stopping = true; } changed.notify_one(); if (worker.joinable()) worker.join(); }
void sendCommand(Command cmd,double value) {
    {
        std::lock_guard lock(gate);
        if (!pending.empty() && (cmd == Command::Volume || cmd == Command::Brightness || cmd == Command::Controls) && pending.back().first == cmd)
            pending.back().second = value;
        else pending.emplace_back(cmd,value);
    }
    changed.notify_one();
}
Snapshot getSnapshot() { std::lock_guard lock(gate); return published; }
