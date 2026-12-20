#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <memory>
#include <map>
#include "monitor.h"
#include "source-volume.h"

constexpr UINT SystemChanged = WM_APP + 1;
constexpr UINT IndicatorsChanged = WM_APP + 2;
enum class Command { Previous, PlayPause, Next, Seek, Refresh, Controls, Volume, Mute, Brightness, Wifi, Bluetooth, Power };
struct Media {
    bool active{}, playing{}, canToggle{}, canPrev{}, canNext{}, canSeek{};
    std::wstring title, artist, source;
    SourceVolume volume;
    double position{}, duration{}, rate{1};
    ULONGLONG updated{};
    std::shared_ptr<std::vector<unsigned char>> art;
};
enum class ConnectionKind { Unknown, Offline, Limited, Ethernet, Wifi, Cellular, Other };
struct Indicators {
    int volume{-1};
    bool muted{};
    SYSTEM_POWER_STATUS battery{255, 255, 255, 0, 0, 0};
    ConnectionKind connection{ConnectionKind::Unknown};
    int signalBars{-1};
    bool operator==(const Indicators& other) const {
        return volume==other.volume && muted==other.muted &&
               connection==other.connection && signalBars==other.signalBars &&
               battery.ACLineStatus==other.battery.ACLineStatus &&
               battery.BatteryFlag==other.battery.BatteryFlag &&
               battery.BatteryLifePercent==other.battery.BatteryLifePercent;
    }
};
struct Controls : Indicators { std::wstring message, brightnessSource;
    int brightness{-1}, wifi{-1}, bluetooth{-1}, power{-1};
    // Last read for every display Controls has queried. This keeps concurrent
    // Controls surfaces on different displays from overwriting one another.
    std::map<std::wstring,int> brightnessByDisplay;
    std::map<std::wstring,BrightnessInfo> brightnessInfo;
    unsigned revision{};
};
struct Snapshot { Media media; Controls controls; };
enum class PowerAction { Sleep, Restart, Shutdown };
bool systemPower(PowerAction action);
void startSystem(HWND receiver);
void stopSystem();
void refreshPowerStatus(bool resume);
Indicators getIndicators();
void sendCommand(Command command, double value = 0);
void setSourceVolume(const std::wstring& source, const SourceVolume& volume, bool muteOnly);
// Select the display whose brightness Controls/Brightness operate on. The
// string is a GDI display source (MONITORINFOEXW::szDevice), never a monitor
// index, so it stays valid when displays are rearranged.
void setBrightnessTarget(const std::wstring& source);
Snapshot getSnapshot();
