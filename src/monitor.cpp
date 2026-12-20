#include "monitor.h"
#include <windows.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <wbemidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <mutex>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;

std::wstring lower(std::wstring value) {
    for (wchar_t& c : value) c = wchar_t(towlower(c));
    return value;
}

std::wstring normalizeDeviceId(std::wstring value) {
    value = lower(std::move(value));
    if (value.rfind(L"\\\\?\\", 0) == 0) value.erase(0, 4);
    std::replace(value.begin(), value.end(), L'#', L'\\');
    if (auto brace = value.find(L'{'); brace != std::wstring::npos) value.erase(brace);
    while (!value.empty() && value.back() == L'\\') value.pop_back();
    if (value.size() > 2 && value.compare(value.size() - 2, 2, L"_0") == 0) value.erase(value.size() - 2);
    return value;
}

bool sameDevice(const std::wstring& a, const std::wstring& b) {
    auto left = normalizeDeviceId(a), right = normalizeDeviceId(b);
    if (left.size() < 8 || right.size() < 8) return false;
    // Exact normalized key matching only. Prefix matching could pair a panel
    // with a different panel whose UID shares a stem.
    return left == right;
}

struct Identity {
    bool found{};
    bool internal{};
    std::wstring name;
    std::vector<std::wstring> ids;
};

std::map<std::wstring, Identity> identities;

bool internalTechnology(UINT32 technology) {
    return technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL ||
           technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS ||
           technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED ||
           technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED;
}

HMONITOR liveMonitor(const std::wstring& source);
Identity identify(const std::wstring& source) {
    auto cached = identities.find(source);
    if (cached != identities.end()) return cached->second;
    Identity identity;
    if(!liveMonitor(source))return identity;

    // EnumDisplayDevices gives the display's PnP id, which uses the same
    // DISPLAY\vendor\UID spelling as the root\WMI monitor instances.
    for (DWORD adapterIndex = 0;; ++adapterIndex) {
        DISPLAY_DEVICEW adapter{sizeof(adapter)};
        if (!EnumDisplayDevicesW(nullptr, adapterIndex, &adapter, 0)) break;
        if (_wcsicmp(adapter.DeviceName, source.c_str()) != 0) continue;
        for (DWORD monitorIndex = 0;; ++monitorIndex) {
            DISPLAY_DEVICEW monitor{sizeof(monitor)};
            if (!EnumDisplayDevicesW(adapter.DeviceName, monitorIndex, &monitor, EDD_GET_DEVICE_INTERFACE_NAME)) break;
            if (monitor.DeviceID[0]) identity.ids.emplace_back(monitor.DeviceID);
        }
        break;
    }

    // DisplayConfig identifies the output as internal/external and supplies the
    // EDID friendly name used by Windows' own display settings.
    UINT32 pathCount{}, modeCount{};
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < pathCount; ++i) {
                auto& path = paths[i];
                if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
                sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                sourceName.header.size = sizeof(sourceName);
                sourceName.header.adapterId = path.sourceInfo.adapterId;
                sourceName.header.id = path.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS ||
                    _wcsicmp(sourceName.viewGdiDeviceName, source.c_str()) != 0) continue;
                DISPLAYCONFIG_TARGET_DEVICE_NAME targetName{};
                targetName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
                targetName.header.size = sizeof(targetName);
                targetName.header.adapterId = path.targetInfo.adapterId;
                targetName.header.id = path.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&targetName.header) != ERROR_SUCCESS) continue;
                identity.found = true;
                identity.internal = internalTechnology(UINT32(targetName.outputTechnology));
                if (targetName.monitorDevicePath[0]) identity.ids.emplace_back(targetName.monitorDevicePath);
                std::wstring friendly = targetName.monitorFriendlyDeviceName;
                identity.name = identity.internal ? L"Laptop display" :
                    (friendly.empty() ? L"External display" : friendly);
                break;
            }
        }
    }
    if (!identity.found) {
        // A source can be enumerated before its DisplayConfig target is active.
        // Keep it addressable, but do not claim it is internal.
        identity.found = true;
        identity.name = L"Display";
    }
    identities[source] = identity;
    return identity;
}

struct Apartment {
    HRESULT result{};
    bool uninitialize{};
    Apartment() {
        result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        uninitialize = SUCCEEDED(result);
    }
    ~Apartment() { if (uninitialize) CoUninitialize(); }
    bool available() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

struct Bstr {
    BSTR value{};
    explicit Bstr(const wchar_t* text) : value(SysAllocString(text)) {}
    ~Bstr() { if (value) SysFreeString(value); }
    operator BSTR() const { return value; }
    BSTR* operator&() { return &value; }
};

bool query(IWbemServices* services, const wchar_t* text, ComPtr<IEnumWbemClassObject>& items) {
    Bstr language(L"WQL"), wql(text);
    if (!language.value || !wql.value) return false;
    return SUCCEEDED(services->ExecQuery(language, wql,
        WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, items.GetAddressOf()));
}

bool propertyString(IWbemClassObject* object, const wchar_t* name, std::wstring& result) {
    VARIANT value;
    VariantInit(&value);
    auto status = object->Get(name, 0, &value, nullptr, nullptr);
    if (SUCCEEDED(status) && value.vt == VT_BSTR && value.bstrVal) result = value.bstrVal;
    VariantClear(&value);
    return !result.empty();
}

bool propertyNumber(IWbemClassObject* object, const wchar_t* name, int& result) {
    VARIANT value;
    VariantInit(&value);
    auto status = object->Get(name, 0, &value, nullptr, nullptr);
    bool ok = false;
    if (SUCCEEDED(status)) {
        switch (value.vt) {
        case VT_UI1: result = value.bVal; ok = true; break;
        case VT_I1: result = value.cVal; ok = true; break;
        case VT_UI2: result = value.uiVal; ok = true; break;
        case VT_I2: result = value.iVal; ok = true; break;
        case VT_UI4: result = int(value.ulVal); ok = true; break;
        case VT_I4: result = value.lVal; ok = true; break;
        case VT_BOOL: result = value.boolVal ? 1 : 0; ok = true; break;
        default: break;
        }
    }
    VariantClear(&value);
    return ok;
}

bool openWmi(ComPtr<IWbemServices>& services) {
    ComPtr<IWbemLocator> locator;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(locator.GetAddressOf())))) return false;
    Bstr path(L"ROOT\\WMI");
    if (!path.value || FAILED(locator->ConnectServer(path, nullptr, nullptr, nullptr, 0,
                                                      nullptr, nullptr, services.GetAddressOf())))
        return false;
    if (!services) return false;
    CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    return true;
}

struct WmiReading {
    bool available{};
    int percent{};
    std::wstring instance;
};

WmiReading readWmi(const Identity& identity) {
    WmiReading reading;
    Apartment apartment;
    if (!apartment.available()) return reading;
    ComPtr<IWbemServices> services;
    if (!openWmi(services)) return reading;
    ComPtr<IEnumWbemClassObject> items;
    if (!query(services.Get(), L"SELECT InstanceName,Active,CurrentBrightness FROM WmiMonitorBrightness", items))
        return reading;

    struct Candidate { int percent; std::wstring instance; bool matched; };
    std::vector<Candidate> candidates;
    for (;;) {
        ComPtr<IWbemClassObject> object;
        ULONG returned{};
        if (items->Next(WBEM_INFINITE, 1, object.GetAddressOf(), &returned) != S_OK || !returned) break;
        std::wstring instance;
        int active = 1, current = -1;
        if (propertyString(object.Get(), L"InstanceName", instance) &&
            propertyNumber(object.Get(), L"Active", active) && active &&
            propertyNumber(object.Get(), L"CurrentBrightness", current) &&
            current >= 0 && current <= 100) {
            bool matched = false;
            for (auto& id : identity.ids) {
                if (sameDevice(instance, id)) { matched = true; break; }
            }
            candidates.push_back({current, instance, matched});
        }
    }
    for (auto& candidate : candidates) {
        if (candidate.matched) {
            reading.available = true;
            reading.percent = candidate.percent;
            reading.instance = candidate.instance;
            return reading;
        }
    }
    // A single active internal panel is unambiguous even if a vendor spells
    // its PnP id differently in WMI and DisplayConfig.
    if (identity.internal && candidates.size() == 1) {
        reading.available = true;
        reading.percent = candidates.front().percent;
        reading.instance = candidates.front().instance;
    }
    return reading;
}

bool setWmiOnce(const std::wstring& instance, int percent) {
    Apartment apartment;
    if (!apartment.available()) return false;
    ComPtr<IWbemServices> services;
    if (!openWmi(services)) return false;
    Bstr className(L"WmiMonitorBrightnessMethods"), methodName(L"WmiSetBrightness");
    if (!className.value || !methodName.value) return false;
    ComPtr<IEnumWbemClassObject> instances;
    std::wstring objectPath;
    if (query(services.Get(), L"SELECT __PATH,InstanceName FROM WmiMonitorBrightnessMethods", instances)) {
        for (;;) {
            ComPtr<IWbemClassObject> instanceObject;
            ULONG returned{};
            if (instances->Next(WBEM_INFINITE, 1, instanceObject.GetAddressOf(), &returned) != S_OK || !returned)
                break;
            std::wstring candidate;
            if (propertyString(instanceObject.Get(), L"InstanceName", candidate) && sameDevice(candidate, instance)) {
                propertyString(instanceObject.Get(), L"__PATH", objectPath);
                break;
            }
        }
    }
    if (objectPath.empty()) {
        // Fall back to the raw key path. The canonical __PATH is preferred because
        // a provider can reject a bare instance key in ExecMethod.
        objectPath = instance;
    }
    ComPtr<IWbemClassObject> methods;
    HRESULT hr = services->GetObject(className, 0, nullptr, methods.GetAddressOf(), nullptr);
    if (FAILED(hr) || !methods) return false;
    ComPtr<IWbemClassObject> signature, input;
    hr = methods->GetMethod(methodName, 0, signature.GetAddressOf(), nullptr);
    if (FAILED(hr) || !signature) return false;
    hr = signature->SpawnInstance(0, input.GetAddressOf());
    if (FAILED(hr) || !input) return false;

    VARIANT timeout; VariantInit(&timeout);
    // WMI maps CIM uint32 parameters to Automation VT_I4, not VT_UI4.
    timeout.vt = VT_I4; timeout.lVal = 0;
    hr = input->Put(L"Timeout", 0, &timeout, 0);
    VariantClear(&timeout);
    if (FAILED(hr)) return false;
    VARIANT brightness; VariantInit(&brightness);
    brightness.vt = VT_UI1; brightness.bVal = BYTE(std::clamp(percent, 0, 100));
    hr = input->Put(L"Brightness", 0, &brightness, 0);
    VariantClear(&brightness);
    if (FAILED(hr)) return false;

    Bstr path(objectPath.c_str());
    if (!path.value) return false;
    ComPtr<IWbemClassObject> output;
    hr = services->ExecMethod(path, methodName, 0, nullptr, input.Get(),
                              output.GetAddressOf(), nullptr);
    return SUCCEEDED(hr);
}

bool setWmi(const std::wstring& instance, int percent) {
    if (instance.empty()) return false;
    // The WMI provider occasionally rejects the first transaction after a
    // resume or a display topology change. A no-op retry is cheap and keeps a
    // working internal panel from being mislabelled as gamma-only.
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (setWmiOnce(instance, percent)) return true;
        Sleep(80);
    }
    return false;
}

struct FindMonitor {
    const wchar_t* source;
    HMONITOR handle{};
};

BOOL CALLBACK matchMonitor(HMONITOR handle, HDC, LPRECT, LPARAM data) {
    auto& find = *reinterpret_cast<FindMonitor*>(data);
    MONITORINFOEXW info{sizeof(MONITORINFOEXW)};
    if (GetMonitorInfoW(handle, reinterpret_cast<MONITORINFO*>(&info)) &&
        !_wcsicmp(find.source, info.szDevice)) {
        find.handle = handle;
        return FALSE;
    }
    return TRUE;
}

HMONITOR liveMonitor(const std::wstring& source){
    FindMonitor find{source.c_str()};
    EnumDisplayMonitors(nullptr,nullptr,matchMonitor,reinterpret_cast<LPARAM>(&find));
    return find.handle;
}

struct Physical {
    std::vector<PHYSICAL_MONITOR> monitors;
    ~Physical() {
        for (auto& monitor : monitors) DestroyPhysicalMonitor(monitor.hPhysicalMonitor);
    }
};

bool openPhysical(const std::wstring& source, Physical& physical) {
    FindMonitor find{source.c_str()};
    EnumDisplayMonitors(nullptr, nullptr, matchMonitor, reinterpret_cast<LPARAM>(&find));
    if (!find.handle) return false;
    DWORD count{};
    // A cloned source exposes multiple physical monitors through one HMONITOR;
    // picking the first would risk writing to the wrong panel.
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(find.handle, &count) || count != 1) return false;
    physical.monitors.resize(count);
    if (!GetPhysicalMonitorsFromHMONITOR(find.handle, count, physical.monitors.data())) {
        physical.monitors.clear();
        return false;
    }
    return true;
}

bool readDdc(const std::wstring& source, int& percent) {
    Physical physical;
    if (!openPhysical(source, physical)) return false;
    auto monitor = physical.monitors.front().hPhysicalMonitor;
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD low{}, current{}, high{};
        if (GetMonitorBrightness(monitor, &low, &current, &high) && high > low) {
            percent = std::clamp(int(MulDiv(current - low, 100, high - low)), 0, 100);
            return true;
        }
        DWORD vcp{}, maximum{};
        if (GetVCPFeatureAndVCPFeatureReply(monitor, 0x10, nullptr, &vcp, &maximum)) {
            if (maximum > 0) percent = std::clamp(int(MulDiv(vcp, 100, maximum)), 0, 100);
            else percent = int(std::min<DWORD>(vcp, 100));
            return true;
        }
        Sleep(80);
    }
    return false;
}

bool writeDdc(const std::wstring& source, int percent) {
    Physical physical;
    if (!openPhysical(source, physical)) return false;
    auto monitor = physical.monitors.front().hPhysicalMonitor;
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD low{}, current{}, high{};
        if (GetMonitorBrightness(monitor, &low, &current, &high) && high > low) {
            if (SetMonitorBrightness(monitor, DWORD(low + MulDiv(std::clamp(percent, 0, 100), high - low, 100))))
                return true;
        }
        DWORD value{}, maximum{};
        if (GetVCPFeatureAndVCPFeatureReply(monitor, 0x10, nullptr, &value, &maximum)) {
            DWORD target = maximum > 0 ? DWORD(MulDiv(std::clamp(percent, 0, 100), maximum, 100))
                                       : DWORD(std::clamp(percent, 0, 100));
            if (SetVCPFeature(monitor, 0x10, target)) return true;
        }
        Sleep(80);
    }
    return false;
}

struct Gamma {
    HDC dc{};
    WORD original[3][256]{};
    bool saved{};
    bool applied{};
    int percent{100};
    ~Gamma() { if (dc) DeleteDC(dc); }
};

std::map<std::wstring, Gamma> gammaStates;

Gamma* gammaFor(const std::wstring& source) {
    auto found = gammaStates.find(source);
    if (found != gammaStates.end()) {
        if (!found->second.saved) return nullptr;
        return &found->second;
    }
    auto inserted = gammaStates.try_emplace(source);
    auto& state = inserted.first->second;
    state.dc = CreateDCW(L"DISPLAY", source.c_str(), nullptr, nullptr);
    if (!state.dc) { gammaStates.erase(inserted.first); return nullptr; }
    if (!GetDeviceGammaRamp(state.dc, state.original)) {
        gammaStates.erase(inserted.first);
        return nullptr;
    }
    state.saved = true;
    return &state;
}

bool applyGamma(const std::wstring& source, int percent) {
    auto state = gammaFor(source);
    if (!state) return false;
    percent = std::clamp(percent, 0, 100);
    if (percent == 100) {
        if (!SetDeviceGammaRamp(state->dc, state->original)) return false;
        state->percent = 100;
        state->applied = false;
        return true;
    }
    WORD ramp[3][256]{};
    for (int channel = 0; channel < 3; ++channel) {
        for (int i = 0; i < 256; ++i)
            ramp[channel][i] = WORD((unsigned(state->original[channel][i]) * percent + 50) / 100);
    }
    if (!SetDeviceGammaRamp(state->dc, ramp)) return false;
    state->percent = percent;
    state->applied = true;
    return true;
}

int readGamma(const std::wstring& source) {
    auto state = gammaFor(source);
    return state ? state->percent : -1;
}

void restoreGammaSource(const std::wstring& source) {
    auto found = gammaStates.find(source);
    if (found == gammaStates.end()) return;
    auto& state = found->second;
    if (state.dc && state.saved && state.applied) SetDeviceGammaRamp(state.dc, state.original);
    gammaStates.erase(found);
}

struct Cache {
    BrightnessBackend backend{BrightnessBackend::None};
    std::wstring wmiInstance;
    int percent{-1};
    bool dim{};
    int nativeFailures{};
    ULONGLONG nativeRetryAt{};
};

std::map<std::wstring, Cache> cache;
std::mutex brightnessGate;
std::map<std::wstring,HWND> dimmers;

bool chooseBackend(const std::wstring& source, const Identity& identity, Cache& entry) {
    // Some PC firmware identifies an internal panel as an external output.
    // In that case readWmi requires an exact device match.
    {
        WmiReading reading;
        for (int attempt = 0; attempt < (identity.internal?2:1) && !reading.available; ++attempt) {
            reading = readWmi(identity);
            if (!reading.available && identity.internal) Sleep(60);
        }
        if (reading.available) {
            entry.backend = backendFor(true, true);
            entry.wmiInstance = reading.instance;
            entry.percent = reading.percent;
            return true;
        }
    }
    if (int ddc; readDdc(source, ddc)) {
        entry.backend = backendFor(false, true);
        entry.percent = ddc;
        return true;
    }
    if (int gamma = readGamma(source); gamma >= 0) {
        entry.backend = backendFor(false, false);
        entry.percent = gamma;
        entry.dim = true;
        entry.nativeRetryAt = GetTickCount64() + 30000;
        return true;
    }
    entry.backend=BrightnessBackend::Overlay;
    entry.percent=100;
    entry.dim=true;
    entry.nativeRetryAt=GetTickCount64()+30000;
    return true;
}
}

BrightnessInfo readBrightness(const std::wstring& source) {
    std::lock_guard lock(brightnessGate);
    BrightnessInfo info;
    info.source = source;
    if (source.empty()) return info;
    auto identity = identify(source);
    info.name = identity.name;
    info.internal = identity.internal;
    if (!identity.found) return info;

    auto& entry = cache[source];
    auto result=[&]{
        info.percent=entry.percent;
        info.dim=entry.dim;
        info.backend=entry.backend;
        if(entry.backend==BrightnessBackend::Wmi && !identity.internal)info.name=L"Built-in display";
        return info;
    };
    if(entry.backend==BrightnessBackend::None){
        chooseBackend(source,identity,entry);
        return result();
    }

    // Gamma is a fallback, not a permanent verdict. Re-check the native path
    // periodically so a provider that was asleep at launch can recover.
    if (entry.dim && entry.percent==100 && GetTickCount64() >= entry.nativeRetryAt) {
        entry.nativeRetryAt = GetTickCount64() + 30000;
        if (identity.internal) {
            auto native = readWmi(identity);
            if (native.available) {
                restoreGammaSource(source);
                entry.backend = backendFor(true, true);
                entry.wmiInstance = native.instance;
                entry.percent = native.percent;
                entry.dim = false;
                entry.nativeFailures = 0;
            }
        } else {
            int native{};
            if (readDdc(source, native)) {
                restoreGammaSource(source);
                entry.backend = backendFor(false, true);
                entry.percent = native;
                entry.dim = false;
                entry.nativeFailures = 0;
            }
        }
    }

    if (entry.backend == BrightnessBackend::Wmi) {
        WmiReading reading;
        for (int attempt = 0; attempt < 2 && !reading.available; ++attempt) {
            reading = readWmi(identity);
            if (!reading.available) Sleep(60);
        }
        if (reading.available) {
            entry.percent = reading.percent;
            entry.wmiInstance = reading.instance;
            entry.nativeFailures = 0;
        } else if (++entry.nativeFailures < 3) {
            // Keep the native backend through a transient provider failure; the
            // next Controls refresh will retry it instead of permanently
            // downgrading a working panel to gamma.
            return result();
        } else if (int gamma = readGamma(source); gamma >= 0) {
            entry.backend = BrightnessBackend::Gamma;
            entry.percent = gamma;
            entry.dim = true;
            entry.nativeRetryAt = GetTickCount64() + 30000;
        } else {
            entry.backend=BrightnessBackend::Overlay;entry.dim=true;entry.percent=100;
            entry.nativeRetryAt=GetTickCount64()+30000;
        }
    } else if (entry.backend == BrightnessBackend::Ddc) {
        int value{};
        if (readDdc(source, value)) {
            entry.percent = value;
            entry.nativeFailures = 0;
        } else if (++entry.nativeFailures < 3) {
            return result();
        } else if (int gamma = readGamma(source); gamma >= 0) {
            entry.backend = BrightnessBackend::Gamma;
            entry.percent = gamma;
            entry.dim = true;
            entry.nativeRetryAt = GetTickCount64() + 30000;
        } else {
            entry.backend=BrightnessBackend::Overlay;entry.dim=true;entry.percent=100;
            entry.nativeRetryAt=GetTickCount64()+30000;
        }
    } else if (entry.backend == BrightnessBackend::Gamma) {
        entry.percent = readGamma(source);
        entry.dim = true;
    }

    return result();
}

bool setBrightness(const std::wstring& source, int percent) {
    std::lock_guard lock(brightnessGate);
    percent = std::clamp(percent, 0, 100);
    auto identity = identify(source);
    if (!identity.found || !liveMonitor(source)) return false;
    auto& entry = cache[source];
    if (entry.backend == BrightnessBackend::None && !chooseBackend(source, identity, entry))
        return false;

    if (entry.backend == BrightnessBackend::Wmi) {
        if (setWmi(entry.wmiInstance, percent)) {
            entry.percent = percent;
            entry.nativeFailures = 0;
            return true;
        }
        if (int gamma = readGamma(source); gamma >= 0) {
            entry.backend = BrightnessBackend::Gamma;
            entry.dim = true;
            entry.nativeRetryAt = GetTickCount64() + 30000;
        } else entry.backend=BrightnessBackend::Overlay;
    }
    if (entry.backend == BrightnessBackend::Ddc) {
        if (writeDdc(source, percent)) {
            entry.percent = percent;
            entry.nativeFailures = 0;
            return true;
        }
        if (int gamma = readGamma(source); gamma >= 0) {
            entry.backend = BrightnessBackend::Gamma;
            entry.dim = true;
            entry.nativeRetryAt = GetTickCount64() + 30000;
        } else entry.backend=BrightnessBackend::Overlay;
    }
    if (entry.backend == BrightnessBackend::Gamma) {
        if (percent>=30 && applyGamma(source,percent)){
            entry.percent=percent;
            entry.dim=true;
            return true;
        }
        restoreGammaSource(source);
        entry.backend=BrightnessBackend::Overlay;
    }
    if(entry.backend==BrightnessBackend::Overlay){
        entry.percent = percent;
        entry.dim = true;
        entry.nativeRetryAt=GetTickCount64()+30000;
        return true;
    }
    return false;
}

BrightnessBackend backendFor(bool internal, bool nativeAvailable) {
    if (!nativeAvailable) return BrightnessBackend::Gamma;
    return internal ? BrightnessBackend::Wmi : BrightnessBackend::Ddc;
}

bool syncDisplayDimmer(const BrightnessInfo& info){
    auto current=dimmers.find(info.source);
    if(info.backend!=BrightnessBackend::Overlay || info.percent<0 || info.percent>=100){
        if(current!=dimmers.end()){DestroyWindow(current->second);dimmers.erase(current);}
        return true;
    }
    // A detached screen's GDI name may be reused. Reject stale worker snapshots.
    {
        std::lock_guard lock(brightnessGate);
        auto found=cache.find(info.source);
        if(found==cache.end() || found->second.backend!=BrightnessBackend::Overlay ||
           found->second.percent!=info.percent)return true;
    }
    MONITORINFO display{sizeof(display)};
    if(!GetMonitorInfoW(liveMonitor(info.source),&display))return false;
    const RECT& r=display.rcMonitor;
    auto& window=dimmers[info.source];
    if(!window)window=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,
        L"STATIC",L"",WS_POPUP|SS_BLACKRECT,r.left,r.top,r.right-r.left,r.bottom-r.top,
        nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    // Leave enough light to find the controls at the lowest setting.
    return window && SetLayeredWindowAttributes(window,0,BYTE(MulDiv(100-info.percent,215,100)),LWA_ALPHA) &&
           SetWindowPos(window,HWND_TOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_SHOWWINDOW|SWP_NOACTIVATE);
}
void clearDisplayDimmers(){
    for(auto& item:dimmers)DestroyWindow(item.second);
    dimmers.clear();
}

std::wstring brightnessLabel(int percent, bool dim) {
    if (percent < 0) return L"None";
    auto value = std::to_wstring(std::clamp(percent, 0, 100)) + L"%";
    return dim ? L"Dim " + value : value;
}

static void restoreGamma() {
    for (auto& [source, state] : gammaStates) {
        (void)source;
        if (state.dc && state.saved && state.applied) SetDeviceGammaRamp(state.dc, state.original);
        state.applied = false;
        state.percent = 100;
    }
    gammaStates.clear();
}

void restoreBrightness() {
    std::lock_guard lock(brightnessGate);
    restoreGamma();
}

void resetBrightnessCache() {
    std::lock_guard lock(brightnessGate);
    restoreGamma();
    cache.clear();
    identities.clear();
}

#ifdef EDGE_ISLAND_TEST_HOOKS
bool gammaTestApply(const std::wstring& source, int percent) {
    std::lock_guard lock(brightnessGate);
    return applyGamma(source, std::clamp(percent, 0, 100));
}

void gammaTestRestore() {
    std::lock_guard lock(brightnessGate);
    restoreGamma();
}
#endif
