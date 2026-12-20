#pragma once
#include <windows.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <cmath>
#include <vector>
#pragma comment(lib,"shcore.lib")

namespace displayMetrics {
// The destination monitor is known before a popup is moved. Its old HWND can
// still have the DPI of a completely different display at this point.
inline UINT dpi(HMONITOR monitor){
    UINT x{},y{};
    if(monitor && SUCCEEDED(GetDpiForMonitor(monitor,MDT_EFFECTIVE_DPI,&x,&y)) && x)return x;
    return std::max(96u,GetDpiForSystem());
}
inline float scale(HMONITOR monitor){return dpi(monitor)/96.f;}
inline float fit(float preferred,const RECT& area,float minWidth,float minHeight){
    const float w=float(area.right-area.left),h=float(area.bottom-area.top);
    if(w<=0 || h<=0)return preferred;
    return std::min({preferred,w/minWidth,h/minHeight});
}

// DisplayConfig retains fractional rates (e.g. 60000/1001) which the legacy
// mode enumeration rounds to a whole number. A hotplug can resize both arrays
// between sizing and reading them.
inline std::vector<DISPLAYCONFIG_PATH_INFO> activePaths(){
    for(int i=0;i<3;++i){
        UINT32 paths{},modes{};
        if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&paths,&modes)!=ERROR_SUCCESS || !paths)break;
        std::vector<DISPLAYCONFIG_PATH_INFO> result(paths);
        std::vector<DISPLAYCONFIG_MODE_INFO> data(modes);
        LONG status=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&paths,result.data(),&modes,data.data(),nullptr);
        if(status==ERROR_INSUFFICIENT_BUFFER)continue;
        if(status!=ERROR_SUCCESS)break;
        result.resize(paths);
        return result;
    }
    return {};
}
inline bool onSource(const DISPLAYCONFIG_PATH_INFO& path,const wchar_t* device){
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
    return (path.flags&DISPLAYCONFIG_PATH_ACTIVE) && DisplayConfigGetDeviceInfo(&source.header)==ERROR_SUCCESS &&
        _wcsicmp(source.viewGdiDeviceName,device)==0;
}
inline double interval(DISPLAYCONFIG_RATIONAL rate,DWORD fallback){
    const double measured=rate.Denominator?double(rate.Numerator)/rate.Denominator:0;
    const double hz=measured>1 && measured<=1000?measured:fallback>1 && fallback<=1000?double(fallback):60.;
    return 1000./hz;
}
inline double interval(const wchar_t* device){
    for(const auto& path:activePaths()){
        if(!onSource(path,device))continue;
        const auto rate=path.targetInfo.refreshRate;
        if(rate.Denominator && rate.Numerator>rate.Denominator)return interval(rate,0);
    }
    DEVMODEW mode{};mode.dmSize=sizeof(mode);
    return interval({},EnumDisplaySettingsW(device,ENUM_CURRENT_SETTINGS,&mode)?mode.dmDisplayFrequency:0);
}
inline double nextFrame(double due,double now,double step){
    if(due<=0)due=now;
    return due+(1+std::floor((now-due)/step))*step;
}
}
