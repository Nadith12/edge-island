// Owned by the system worker. OS callbacks only wake that worker, so changing
// audio devices never reads COM properties or repaints inside a callback.
bool readSound(Indicators& status, IAudioEndpointVolume* endpoint){
    float level{};
    BOOL muted{};
    const bool available=endpoint && SUCCEEDED(endpoint->GetMasterVolumeLevelScalar(&level)) &&
                         SUCCEEDED(endpoint->GetMute(&muted));
    status.volume=available?std::clamp(int(std::lround(level*100)),0,100):-1;
    status.muted=available && muted;
    return available;
}
void readPower(Indicators& status){
    SYSTEM_POWER_STATUS reading{};
    status.battery=GetSystemPowerStatus(&reading)?reading:Indicators{}.battery;
}
using Windows::Networking::Connectivity::NetworkInformation;
using Windows::Networking::Connectivity::NetworkConnectivityLevel;
void readConnection(Indicators& status){
    status.connection=ConnectionKind::Unknown;
    status.signalBars=-1;
    try {
        const auto profile=NetworkInformation::GetInternetConnectionProfile();
        const auto level=profile?profile.GetNetworkConnectivityLevel():NetworkConnectivityLevel::None;
        if(level==NetworkConnectivityLevel::None)status.connection=ConnectionKind::Offline;
        else if(level!=NetworkConnectivityLevel::InternetAccess)status.connection=ConnectionKind::Limited;
        else if(profile.IsWlanConnectionProfile() || profile.IsWwanConnectionProfile()){
            status.connection=profile.IsWlanConnectionProfile()?ConnectionKind::Wifi:ConnectionKind::Cellular;
            if(auto bars=profile.GetSignalBars())status.signalBars=std::clamp(int(bars.Value()),0,5);
        }else{
            const auto adapter=profile.NetworkAdapter();
            status.connection=adapter && adapter.IanaInterfaceType()==6?ConnectionKind::Ethernet:ConnectionKind::Other;
        }
    }catch(hresult_error const&){}
}

struct OutputListener : implements<OutputListener, IAudioEndpointVolumeCallback, IMMNotificationClient> {
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA) noexcept override {
        signal(Sound);return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow,ERole role,LPCWSTR) noexcept override {
        if(flow==eRender && role==eMultimedia)signal(OutputChanged);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR,DWORD) noexcept override {signal(OutputChanged);return S_OK;}
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) noexcept override {return S_OK;}
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) noexcept override {return S_OK;}
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR,const PROPERTYKEY) noexcept override {return S_OK;}
};

struct IndicatorWatch {
    com_ptr<OutputListener> listener=make_self<OutputListener>();
    com_ptr<IMMDeviceEnumerator> devices;
    com_ptr<IAudioEndpointVolume> endpoint;
    NetworkInformation::NetworkStatusChanged_revoker connection;
    HPOWERNOTIFY charge=RegisterPowerSettingNotification(systemReceiver,&GUID_BATTERY_PERCENTAGE_REMAINING,0);
    HPOWERNOTIFY supply=RegisterPowerSettingNotification(systemReceiver,&GUID_ACDC_POWER_SOURCE,0);
    IndicatorWatch(){
        try {
            connection=NetworkInformation::NetworkStatusChanged(auto_revoke,[](auto&&){signal(NetworkStatus);});
        }catch(hresult_error const&){}
    }
    bool listening() const {return devices && endpoint;}
    void detach(){
        if(endpoint)endpoint->UnregisterControlChangeNotify(listener.get());
        endpoint=nullptr;
    }
    void bind(){
        detach();
        if(!devices && SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(devices.put())))){
            if(FAILED(devices->RegisterEndpointNotificationCallback(listener.get())))devices=nullptr;
        }
        endpoint=audioEndpoint(devices);
        if(endpoint && FAILED(endpoint->RegisterControlChangeNotify(listener.get())))endpoint=nullptr;
    }
    void refresh(Indicators& status,int flags){
        if(flags & (OutputChanged|Sound)){
            if(flags & OutputChanged)bind();
            if(!readSound(status,endpoint.get())){
                // A driver can expose a readable endpoint without supporting events.
                detach();
                readSound(status,audioEndpoint().get());
            }
        }
        if(flags & PowerStatus)readPower(status);
        if(flags & NetworkStatus)readConnection(status);
    }
    ~IndicatorWatch(){
        detach();
        if(devices)devices->UnregisterEndpointNotificationCallback(listener.get());
        if(charge)UnregisterPowerSettingNotification(charge);
        if(supply)UnregisterPowerSettingNotification(supply);
    }
};
