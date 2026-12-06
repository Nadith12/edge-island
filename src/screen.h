#pragma once
#include <windows.h>
#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>

namespace screen {
struct Bounds {int left{},top{},width{},height{};};
struct Display {
    std::wstring device;
    bool primary{};
    Bounds area;
};

// Windows can briefly report a zero virtual desktop while a fullscreen app owns
// the display. Fall back to the primary monitor instead of failing the capture.
inline bool bounds(Bounds& out){
    out.left=GetSystemMetrics(SM_XVIRTUALSCREEN);
    out.top=GetSystemMetrics(SM_YVIRTUALSCREEN);
    out.width=GetSystemMetrics(SM_CXVIRTUALSCREEN);
    out.height=GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if(out.width>=2 && out.height>=2 && out.width<=16384 && out.height<=16384)return true;
    MONITORINFO info{sizeof(info)};
    if(!GetMonitorInfoW(MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY),&info))return false;
    out.left=info.rcMonitor.left;out.top=info.rcMonitor.top;
    out.width=info.rcMonitor.right-info.rcMonitor.left;
    out.height=info.rcMonitor.bottom-info.rcMonitor.top;
    return out.width>=2 && out.height>=2;
}

inline bool bounds(const Display& display,Bounds& out){
    out=display.area;
    return out.width>=2 && out.height>=2;
}

// The GDI device number is the one Windows shows in its display settings.
inline std::wstring displayLabel(const Display& display,int fallback){
    constexpr wchar_t prefix[]=L"\\\\.\\DISPLAY";
    if(display.device.rfind(prefix,0)==0){
        wchar_t* end{};
        long value=std::wcstol(display.device.c_str()+(std::size(prefix)-1),&end,10);
        if(value>0 && value<100)return L"Display "+std::to_wstring(value);
    }
    return L"Display "+std::to_wstring(fallback);
}

// Primary first, then left to right, so the labels stay steady across calls.
inline std::vector<Display> displays(){
    std::vector<Display> list;
    EnumDisplayMonitors(nullptr,nullptr,+[](HMONITOR monitor,HDC,LPRECT,LPARAM data)->BOOL{
        auto& found=*reinterpret_cast<std::vector<Display>*>(data);
        MONITORINFOEXW info{sizeof(MONITORINFOEXW)};
        if(!GetMonitorInfoW(monitor,reinterpret_cast<MONITORINFO*>(&info)))return TRUE;
        Display display;
        display.device=info.szDevice;
        display.primary=(info.dwFlags&MONITORINFOF_PRIMARY)!=0;
        display.area={info.rcMonitor.left,info.rcMonitor.top,
                      info.rcMonitor.right-info.rcMonitor.left,
                      info.rcMonitor.bottom-info.rcMonitor.top};
        found.push_back(std::move(display));
        return TRUE;
    },reinterpret_cast<LPARAM>(&list));
    std::stable_sort(list.begin(),list.end(),[](const Display& a,const Display& b){
        if(a.primary!=b.primary)return a.primary;
        if(a.area.left!=b.area.left)return a.area.left<b.area.left;
        return a.area.top<b.area.top;
    });
    return list;
}
}
