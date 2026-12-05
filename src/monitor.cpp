#include "monitor.h"
#include <windows.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <algorithm>
#include <vector>
#include <map>

namespace {
struct Display { std::wstring source,path,name; bool primary{}; };
std::vector<Display> externalDisplays(){
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG status;
    do {
        UINT32 n{},m{};
        if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&n,&m)!=ERROR_SUCCESS) return {};
        paths.resize(n);modes.resize(m);
        status=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&n,paths.data(),&m,modes.data(),nullptr);
        if(status==ERROR_SUCCESS) paths.resize(n);
    }while(status==ERROR_INSUFFICIENT_BUFFER);
    if(status!=ERROR_SUCCESS) return {};
    std::map<std::wstring,int> sourceCount;
    std::vector<Display> displays;
    for(const auto& path:paths){
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
        if(DisplayConfigGetDeviceInfo(&source.header)!=ERROR_SUCCESS) continue;
        ++sourceCount[source.viewGdiDeviceName];
        switch(path.targetInfo.outputTechnology){
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HD15:case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI:
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI:case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EXTERNAL:case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_USB_TUNNEL:break;
        default:continue;
        }
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header={DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,sizeof(target),path.targetInfo.adapterId,path.targetInfo.id};
        if(DisplayConfigGetDeviceInfo(&target.header)!=ERROR_SUCCESS || !*target.monitorDevicePath) continue;
        MONITORINFOEXW primary{};primary.cbSize=sizeof(primary);
        GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&primary);
        displays.push_back({source.viewGdiDeviceName,target.monitorDevicePath,target.monitorFriendlyDeviceName,
                            _wcsicmp(primary.szDevice,source.viewGdiDeviceName)==0});
    }
    // A clone source has no reliable one-to-one mapping to a physical DDC handle.
    std::erase_if(displays,[&](const auto& d){return sourceCount[d.source]!=1;});
    std::stable_sort(displays.begin(),displays.end(),[](const auto& a,const auto& b){return a.primary>b.primary;});
    return displays;
}
struct FindMonitor { const wchar_t* source;HMONITOR handle{}; };
BOOL CALLBACK match(HMONITOR h,HDC,LPRECT,LPARAM arg){
    auto& find=*reinterpret_cast<FindMonitor*>(arg);
    MONITORINFOEXW info{};info.cbSize=sizeof(info);
    if(GetMonitorInfoW(h,&info) && !_wcsicmp(find.source,info.szDevice)){find.handle=h;return FALSE;}
    return TRUE;
}
int brightness(const Display& display,int requested){
    FindMonitor find{display.source.c_str()};
    EnumDisplayMonitors(nullptr,nullptr,match,reinterpret_cast<LPARAM>(&find));
    DWORD count{};PHYSICAL_MONITOR physical{};
    if(!find.handle || !GetNumberOfPhysicalMonitorsFromHMONITOR(find.handle,&count) || count!=1 ||
       !GetPhysicalMonitorsFromHMONITOR(find.handle,1,&physical)) return -1;
    auto h=physical.hPhysicalMonitor;
    DWORD low{},current{},high{};
    bool vcp=false,ok=GetMonitorBrightness(h,&low,&current,&high)!=FALSE;
    if(!ok){vcp=true;low=0;ok=GetVCPFeatureAndVCPFeatureReply(h,0x10,nullptr,&current,&high)!=FALSE;}
    int result=-1;
    if(ok && high>low && current>=low && current<=high){
        result=MulDiv(current-low,100,high-low);
        if(requested>=0){
            DWORD value=low+MulDiv(std::clamp(requested,0,100),high-low,100);
            if(!(vcp?SetVCPFeature(h,0x10,value):SetMonitorBrightness(h,value))) result=-1;
        }
    }
    DestroyPhysicalMonitor(h);return result;
}
}
ExternalBrightness readExternalBrightness(){
    ExternalBrightness first;
    for(auto& display:externalDisplays()){
        ExternalBrightness info{display.path,display.name,brightness(display,-1)};
        if(info.percent>=0) return info;
        if(first.targetPath.empty()) first=info;
    }
    return first;
}
bool setExternalBrightness(const std::wstring& path,int value){
    for(auto& display:externalDisplays()) if(path==display.path) return brightness(display,value)>=0;
    return false;
}
