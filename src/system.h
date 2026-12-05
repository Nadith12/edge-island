#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <memory>

constexpr UINT SystemChanged = WM_APP + 1;
enum class Command { Previous, PlayPause, Next, Seek, Controls, Volume, Mute, Brightness, Wifi, Bluetooth, Power };
struct Media {
    bool active{}, playing{}, canToggle{}, canPrev{}, canNext{}, canSeek{};
    std::wstring title, artist, source;
    double position{}, duration{}, rate{1};
    ULONGLONG updated{};
    std::shared_ptr<std::vector<unsigned char>> art;
};
struct Controls { std::wstring message;
    int volume{-1}, brightness{-1}, wifi{-1}, bluetooth{-1}, power{-1};
    bool muted{};
    SYSTEM_POWER_STATUS battery{255, 255, 255, 0, 0, 0};
    unsigned revision{};
};
struct Snapshot { Media media; Controls controls; };
void startSystem(HWND receiver);
void stopSystem();
void sendCommand(Command command, double value = 0);
Snapshot getSnapshot();
