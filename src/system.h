#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <memory>
#include <map>
#include "monitor.h"
#include "source-volume.h"

constexpr UINT SystemChanged = WM_APP + 1;
enum class Command { Previous, PlayPause, Next, Seek, Refresh, Controls, Volume, Mute, Brightness, Wifi, Bluetooth, Power };
struct Media {
    bool active{}, playing{}, canToggle{}, canPrev{}, canNext{}, canSeek{};
    std::wstring title, artist, source;
    SourceVolume volume;
    double position{}, duration{}, rate{1};
    ULONGLONG updated{};
    std::shared_ptr<std::vector<unsigned char>> art;
};
struct Controls { std::wstring message, brightnessSource;
    int volume{-1}, brightness{-1}, wifi{-1}, bluetooth{-1}, power{-1};
    // Last read for every display Controls has queried. This keeps concurrent
    // Controls surfaces on different displays from overwriting one another.
    std::map<std::wstring,int> brightnessByDisplay;
    std::map<std::wstring,BrightnessInfo> brightnessInfo;
    bool muted{};
    SYSTEM_POWER_STATUS battery{255, 255, 255, 0, 0, 0};
    unsigned revision{};
};
struct Snapshot { Media media; Controls controls; };
enum class PowerAction { Sleep, Restart, Shutdown };
bool systemPower(PowerAction action);
void startSystem(HWND receiver);
void stopSystem();
void sendCommand(Command command, double value = 0);
void setSourceVolume(const std::wstring& source, const SourceVolume& volume, bool muteOnly);
// Select the display whose brightness Controls/Brightness operate on. The
// string is a GDI display source (MONITORINFOEXW::szDevice), never a monitor
// index, so it stays valid when displays are rearranged.
void setBrightnessTarget(const std::wstring& source);
Snapshot getSnapshot();
