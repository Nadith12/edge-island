#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include "instruments.h"
#include "content.h"
#include "toasts.h"
#include "text.h"
#include <pdh.h>
#include <pdhmsg.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <winhttp.h>
#include <wbemidl.h>
#include <shlwapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.UI.Notifications.Management.h>
#include <winrt/Windows.UI.Notifications.h>
#include <winrt/Windows.ApplicationModel.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <set>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.Foundation.h>
#include <shobjidl.h>
#include <appmodel.h>
#include <chrono>
using Microsoft::WRL::ComPtr;
namespace instruments{
namespace{
PDH_HQUERY gpuQuery{};PDH_HCOUNTER gpuCounter{};
ULONGLONG idlePrev{},totalPrev{},inPrev{},outPrev{},sampleTime{};
ULONGLONG ticks(FILETIME f){ULARGE_INTEGER i{};i.LowPart=f.dwLowDateTime;i.HighPart=f.dwHighDateTime;return i.QuadPart;}
std::mutex dataLock;
std::thread sensorWorker;
std::atomic_bool sensorBusy{},sensorProviderMissing{};
std::atomic_int cpuTemperature{-1},gpuTemperature{-1};
ULONGLONG lastSensorRead{};
void refreshTemperatures(){
    if(sensorProviderMissing || (lastSensorRead && GetTickCount64()-lastSensorRead<15000) || sensorBusy.exchange(true))return;
    lastSensorRead=GetTickCount64();if(sensorWorker.joinable())sensorWorker.join();
    sensorWorker=std::thread([]{
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);ComPtr<IWbemLocator> locator;bool found=false;int cpu=-1,gpu=-1;
        if(SUCCEEDED(CoCreateInstance(CLSID_WbemLocator,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&locator)))){
            for(auto space:{L"ROOT\\LibreHardwareMonitor",L"ROOT\\OpenHardwareMonitor"}){
                ComPtr<IWbemServices> service;BSTR ns=SysAllocString(space);
                HRESULT hr=locator->ConnectServer(ns,nullptr,nullptr,nullptr,WBEM_FLAG_CONNECT_USE_MAX_WAIT,nullptr,nullptr,&service);SysFreeString(ns);
                if(FAILED(hr))continue;found=true;
                CoSetProxyBlanket(service.Get(),RPC_C_AUTHN_WINNT,RPC_C_AUTHZ_NONE,nullptr,RPC_C_AUTHN_LEVEL_CALL,RPC_C_IMP_LEVEL_IMPERSONATE,nullptr,EOAC_NONE);
                ComPtr<IEnumWbemClassObject> rows;BSTR lang=SysAllocString(L"WQL"),query=SysAllocString(L"SELECT Name,Value FROM Sensor WHERE SensorType='Temperature'");
                hr=service->ExecQuery(lang,query,WBEM_FLAG_FORWARD_ONLY|WBEM_FLAG_RETURN_IMMEDIATELY,nullptr,&rows);
                SysFreeString(lang);SysFreeString(query);if(FAILED(hr))continue;
                for(int i=0;i<128;++i){ComPtr<IWbemClassObject> row;ULONG n{};if(rows->Next(350,1,row.GetAddressOf(),&n)!=WBEM_S_NO_ERROR || !n)break;
                    VARIANT name{},value{},number{};row->Get(L"Name",0,&name,nullptr,nullptr);row->Get(L"Value",0,&value,nullptr,nullptr);
                    if(name.vt==VT_BSTR && SUCCEEDED(VariantChangeType(&number,&value,0,VT_R8)) && number.dblVal>0 && number.dblVal<160){
                        int degrees=int(std::lround(number.dblVal));
                        if(StrStrIW(name.bstrVal,L"CPU Package") || StrStrIW(name.bstrVal,L"Tctl/Tdie"))cpu=degrees;
                        if(!_wcsicmp(name.bstrVal,L"GPU Core"))gpu=degrees;
                    }VariantClear(&name);VariantClear(&value);VariantClear(&number);
                }break;
            }
        }
        locator.Reset();cpuTemperature=cpu;gpuTemperature=gpu;sensorProviderMissing=!found;sensorBusy=false;CoUninitialize();
    });
}
Weather forecast;std::thread weatherWorker,camWorker;
std::shared_ptr<Gdiplus::Bitmap> photo;std::wstring camMessage;bool camBusy{};unsigned camGeneration{};
Calls audio;std::vector<ComPtr<IMMDevice>> captureDevices;
ULONGLONG meterEnd{};
HWAVEOUT output{};WAVEHDR sound{};std::vector<short> tone;
void releaseTone(){if(output){waveOutReset(output);waveOutUnprepareHeader(output,&sound,sizeof(sound));waveOutClose(output);output=nullptr;}tone.clear();}
std::wstring friendly(IMMDevice* d){ComPtr<IPropertyStore> props;PROPVARIANT v{};std::wstring name;
    if(SUCCEEDED(d->OpenPropertyStore(STGM_READ,&props)) && SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName,&v)) && v.vt==VT_LPWSTR)name=v.pwszVal;
    PropVariantClear(&v);return name;}
std::string get(const wchar_t* host,const std::wstring& path){
    HINTERNET session=WinHttpOpen(L"Edge Island/1.0",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,nullptr,nullptr,0);
    if(!session)return {};WinHttpSetTimeouts(session,3500,3500,3500,5000);
    HINTERNET connection=WinHttpConnect(session,host,443,0),request=connection?WinHttpOpenRequest(connection,L"GET",path.c_str(),nullptr,nullptr,nullptr,WINHTTP_FLAG_SECURE):nullptr;
    std::string result;
    if(request && WinHttpSendRequest(request,nullptr,0,nullptr,0,0,0) && WinHttpReceiveResponse(request,nullptr)){
        char buf[4096];DWORD n{};while(result.size()<128*1024 && WinHttpReadData(request,buf,sizeof(buf),&n) && n)result.append(buf,n);
    }if(request)WinHttpCloseHandle(request);if(connection)WinHttpCloseHandle(connection);WinHttpCloseHandle(session);return result;
}
std::wstring encode(const std::wstring& city){auto utf8=winrt::to_string(city);std::wstring out;const wchar_t* hex=L"0123456789ABCDEF";
    for(unsigned char c:utf8){if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9'))out+=wchar_t(c);else{out+=L'%';out+=hex[c>>4];out+=hex[c&15];}}return out;}
}
Stats sample(bool wantGPU){
    Stats s;FILETIME idle,k,u;GetSystemTimes(&idle,&k,&u);auto id=ticks(idle),total=ticks(k)+ticks(u);
    if(totalPrev && total>totalPrev)s.cpu=int(100.-100.*(id-idlePrev)/(total-totalPrev));idlePrev=id;totalPrev=total;
    MEMORYSTATUSEX m{sizeof(m)};GlobalMemoryStatusEx(&m);s.ram=m.dwMemoryLoad;
    MIB_IF_TABLE2* table{};ULONGLONG incoming=0,outgoing=0,now=GetTickCount64();
    if(GetIfTable2(&table)==NO_ERROR){for(ULONG i=0;i<table->NumEntries;++i){auto& row=table->Table[i];
        if(row.OperStatus!=IfOperStatusUp || (row.Type!=IF_TYPE_IEEE80211 && row.Type!=IF_TYPE_ETHERNET_CSMACD))continue;
        if(s.network.empty() || row.Type==IF_TYPE_IEEE80211)s.network=row.Alias;
        incoming+=row.InOctets;outgoing+=row.OutOctets;
    }FreeMibTable(table);}
    if(sampleTime && now>sampleTime && incoming>=inPrev && outgoing>=outPrev){s.down=(incoming-inPrev)*1000./(now-sampleTime);s.up=(outgoing-outPrev)*1000./(now-sampleTime);}
    inPrev=incoming;outPrev=outgoing;sampleTime=now;
    if(wantGPU){
        refreshTemperatures();s.cpuTemp=cpuTemperature;s.gpuTemp=gpuTemperature;
        if(!gpuQuery && PdhOpenQueryW(nullptr,0,&gpuQuery)==ERROR_SUCCESS)
            PdhAddEnglishCounterW(gpuQuery,L"\\GPU Engine(*engtype_3D)\\Utilization Percentage",0,&gpuCounter);
        if(gpuCounter && PdhCollectQueryData(gpuQuery)==ERROR_SUCCESS){
            DWORD bytes{},count{};PdhGetFormattedCounterArrayW(gpuCounter,PDH_FMT_DOUBLE,&bytes,&count,nullptr);
            if(bytes && bytes<8*1024*1024){std::vector<BYTE> storage(bytes);auto arr=(PDH_FMT_COUNTERVALUE_ITEM_W*)storage.data();
                if(PdhGetFormattedCounterArrayW(gpuCounter,PDH_FMT_DOUBLE,&bytes,&count,arr)==ERROR_SUCCESS){
                    std::map<std::wstring,double> engines;for(DWORD i=0;i<count;++i){if(arr[i].FmtValue.CStatus>1)continue;
                        std::wstring name=arr[i].szName;auto pos=name.find(L"luid_");engines[pos==name.npos?name:name.substr(pos)]+=arr[i].FmtValue.doubleValue;}
                    for(auto& entry:engines)s.gpu=std::max(s.gpu,int(std::clamp(entry.second,0.,100.)));
                }
            }
        }
    }return s;
}
void idleStats(){if(gpuQuery)PdhCloseQuery(gpuQuery);gpuQuery=nullptr;gpuCounter=nullptr;totalPrev=sampleTime=0;}
Weather weather(){std::lock_guard lock(dataLock);return forecast;}
void fetchWeather(HWND w,const std::wstring& city){
    if(city.empty() || weather().busy)return;if(weatherWorker.joinable())weatherWorker.join();
    {std::lock_guard lock(dataLock);forecast.busy=true;}
    weatherWorker=std::thread([w,city]{
        using namespace winrt::Windows::Data::Json;winrt::init_apartment();Weather result;result.city=city;result.description=L"Weather unavailable";
        try{auto geo=JsonObject::Parse(winrt::to_hstring(get(L"geocoding-api.open-meteo.com",L"/v1/search?count=1&name="+encode(city))));
            auto place=geo.GetNamedArray(L"results").GetObjectAt(0);auto lat=place.GetNamedNumber(L"latitude"),lon=place.GetNamedNumber(L"longitude");
            auto doc=JsonObject::Parse(winrt::to_hstring(get(L"api.open-meteo.com",L"/v1/forecast?latitude="+std::to_wstring(lat)+L"&longitude="+std::to_wstring(lon)+L"&current=temperature_2m,weather_code&daily=temperature_2m_max,temperature_2m_min&forecast_days=1&timezone=auto")));
            auto current=doc.GetNamedObject(L"current"),daily=doc.GetNamedObject(L"daily");result.degrees=int(std::lround(current.GetNamedNumber(L"temperature_2m")));
            int code=int(current.GetNamedNumber(L"weather_code"));result.description=code==0?L"Clear":code<=3?L"Cloudy":code<=48?L"Fog":code<=67?L"Rain":code<=77?L"Snow":code<=82?L"Showers":code<=86?L"Snow":L"Storm";
            result.range=L"H "+std::to_wstring(int(std::lround(daily.GetNamedArray(L"temperature_2m_max").GetNumberAt(0))))+L"°  L "+std::to_wstring(int(std::lround(daily.GetNamedArray(L"temperature_2m_min").GetNumberAt(0))))+L"°";
            result.city=place.GetNamedString(L"name");result.available=true;
        }catch(...){}
        {std::lock_guard lock(dataLock);forecast=std::move(result);}PostMessageW(w,content::Changed,0,0);winrt::uninit_apartment();
    });
}
std::wstring noticeStatus(){return toasts::status();}
std::wstring suppressionStatus(){return toasts::suppressionStatus();}
void connectNotices(HWND w,bool){toasts::start(w);}
std::vector<SystemNotice> takeNotices(){
    std::vector<SystemNotice> result;
    for(auto& event:toasts::take()){
        SystemNotice item;
        item.action=notices::windowsToast(event.bodyProtocol,event.appName);
        item.action.card={event.order,event.fileTime,event.title,event.body};
        item.title=std::move(event.title);
        item.body=std::move(event.body);
        result.push_back(std::move(item));
    }
    return result;
}
std::vector<toasts::App> toastApps(){return toasts::apps();}
void setToastFilter(bool silence,const std::set<std::wstring>& allowed){toasts::setFilter(silence,allowed);}
void enumerateAudio(){
    audio.speakers.clear();audio.mics.clear();captureDevices.clear();
    for(UINT i=0;i<waveOutGetNumDevs();++i){WAVEOUTCAPSW caps{};waveOutGetDevCapsW(i,&caps,sizeof(caps));audio.speakers.push_back(caps.szPname);}
    ComPtr<IMMDeviceEnumerator> en;ComPtr<IMMDeviceCollection> list;
    if(SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&en))) && SUCCEEDED(en->EnumAudioEndpoints(eCapture,DEVICE_STATE_ACTIVE,&list))){
        UINT n{};list->GetCount(&n);for(UINT i=0;i<n;++i){ComPtr<IMMDevice> d;if(SUCCEEDED(list->Item(i,&d))){audio.mics.push_back(friendly(d.Get()));captureDevices.push_back(d);}}
    }
    audio.mic=std::min(audio.mic,std::max(0,int(audio.mics.size())-1));audio.speaker=std::min(audio.speaker,std::max(0,int(audio.speakers.size())-1));
}
Calls calls(){
    audio.testing=GetTickCount64()<meterEnd;audio.level=0;
    if(!captureDevices.empty()){auto dev=captureDevices[audio.mic];ComPtr<IAudioEndpointVolume> volume;
        if(SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,(void**)volume.GetAddressOf()))){BOOL mute{};volume->GetMute(&mute);audio.muted=!!mute;}
        if(audio.testing){ComPtr<IAudioMeterInformation> meter;if(SUCCEEDED(dev->Activate(__uuidof(IAudioMeterInformation),CLSCTX_ALL,nullptr,(void**)meter.GetAddressOf())))meter->GetPeakValue(&audio.level);}
    }return audio;
}
void cycleAudio(bool mic){if(mic && !audio.mics.empty())audio.mic=(audio.mic+1)%audio.mics.size();if(!mic && !audio.speakers.empty())audio.speaker=(audio.speaker+1)%audio.speakers.size();}
void muteMic(){if(captureDevices.empty())return;ComPtr<IAudioEndpointVolume> volume;
    if(SUCCEEDED(captureDevices[audio.mic]->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,(void**)volume.GetAddressOf()))){BOOL muted{};volume->GetMute(&muted);volume->SetMute(!muted,nullptr);}}
void testAudio(bool mic){
    if(mic){meterEnd=GetTickCount64()+5000;return;}if(audio.speakers.empty())return;releaseTone();
    WAVEFORMATEX f{WAVE_FORMAT_PCM,1,44100,88200,2,16,0};tone.resize(15435);
    for(size_t i=0;i<tone.size();++i){double fade=std::min({1.,i/800.,(tone.size()-i)/1500.});tone[i]=short(3200*fade*sin(6.2831853*660*i/44100));}
    if(waveOutOpen(&output,audio.speaker,&f,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR){output=nullptr;return;}
    sound={};sound.lpData=(char*)tone.data();sound.dwBufferLength=DWORD(tone.size()*2);waveOutPrepareHeader(output,&sound,sizeof(sound));waveOutWrite(output,&sound,sizeof(sound));
}
void cameraCheck(HWND w){
    {std::lock_guard lock(dataLock);if(camBusy)return;camBusy=true;camMessage=L"Opening camera…";}
    if(camWorker.joinable())camWorker.join();unsigned generation=camGeneration;
    camWorker=std::thread([w,generation]{
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);std::shared_ptr<Gdiplus::Bitmap> image;std::wstring info=L"Camera unavailable";
        if(SUCCEEDED(MFStartup(MF_VERSION))){
            ComPtr<IMFAttributes> attributes;IMFActivate** devices{};UINT32 count{};
            if(SUCCEEDED(MFCreateAttributes(&attributes,2))){attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
                if(SUCCEEDED(MFEnumDeviceSources(attributes.Get(),&devices,&count)) && count){
                    ComPtr<IMFMediaSource> source;ComPtr<IMFSourceReader> reader;ComPtr<IMFMediaType> type;
                    attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,TRUE);
                    if(SUCCEEDED(devices[0]->ActivateObject(IID_PPV_ARGS(&source))) && SUCCEEDED(MFCreateSourceReaderFromMediaSource(source.Get(),attributes.Get(),&reader)) && SUCCEEDED(MFCreateMediaType(&type))){
                        type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);type->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32);
                        if(SUCCEEDED(reader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),nullptr,type.Get()))){
                            ComPtr<IMFMediaType> actual;UINT32 width{},height{};
                            if(SUCCEEDED(reader->GetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),&actual)))MFGetAttributeSize(actual.Get(),MF_MT_FRAME_SIZE,&width,&height);
                            for(int i=0;width && height && i<8 && !image;++i){ComPtr<IMFSample> sample;DWORD flags{};
                                if(FAILED(reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),0,nullptr,&flags,nullptr,&sample)) || (flags&MF_SOURCE_READERF_ENDOFSTREAM))break;
                                if(!sample)continue;ComPtr<IMFMediaBuffer> buffer;if(FAILED(sample->ConvertToContiguousBuffer(&buffer)))break;
                                BYTE* bits{};DWORD n{};if(SUCCEEDED(buffer->Lock(&bits,nullptr,&n))){
                                    if(uint64_t(width)*height*4<=n){Gdiplus::Bitmap src(width,height,width*4,PixelFormat32bppRGB,bits);
                                        image=std::make_shared<Gdiplus::Bitmap>(240,135,PixelFormat32bppRGB);Gdiplus::Graphics g(image.get());g.DrawImage(&src,0,0,240,135);info=L"Camera snapshot";}
                                    buffer->Unlock();
                                }
                            }
                        }
                    }
                    reader.Reset();if(source)source->Shutdown();devices[0]->ShutdownObject();
                }
            }
            for(UINT32 i=0;i<count;++i)devices[i]->Release();CoTaskMemFree(devices);MFShutdown();
        }
        {std::lock_guard lock(dataLock);camBusy=false;if(generation==camGeneration){photo=std::move(image);camMessage=info;}}
        PostMessageW(w,content::Changed,0,0);CoUninitialize();
    });
}
void clearCamera(){std::lock_guard lock(dataLock);++camGeneration;photo.reset();camMessage.clear();}
std::shared_ptr<Gdiplus::Bitmap> cameraImage(){std::lock_guard lock(dataLock);return photo;}
std::wstring cameraStatus(){std::lock_guard lock(dataLock);return camMessage;}
void stop(){toasts::stop();if(sensorWorker.joinable())sensorWorker.join();if(weatherWorker.joinable())weatherWorker.join();if(camWorker.joinable())camWorker.join();photo.reset();captureDevices.clear();releaseTone();idleStats();}
}

