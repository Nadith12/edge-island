#include "apps.h"
#include "os.h"
#include <dwmapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <propkey.h>
#include <propsys.h>
#include <wrl/client.h>
#include <algorithm>
#include <filesystem>
#include <map>
#include <fstream>
#include <iomanip>
#include <sstream>
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
std::shared_ptr<Gdiplus::Bitmap> copyAppIcon(HICON icon) {
    if (!icon) return {};
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER),48,-48,1,32,BI_RGB};
    void* pixels{}; HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP dib = CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,nullptr,0);
    auto old = SelectObject(dc,dib);
    std::shared_ptr<Gdiplus::Bitmap> image;
    if (pixels) {
        ZeroMemory(pixels,48*48*4);
        DrawIconEx(dc,0,0,icon,48,48,0,nullptr,DI_NORMAL);
        GdiFlush();
        auto* p = static_cast<DWORD*>(pixels);
        if (std::none_of(p,p+48*48,[](DWORD v){return (v >> 24) != 0;}))
            for (int i=0;i<48*48;++i) if (p[i]) p[i] |= 0xff000000;
        image=std::make_shared<Gdiplus::Bitmap>(48,48,PixelFormat32bppPARGB);
        Gdiplus::Rect bounds(0,0,48,48);
        Gdiplus::BitmapData data{};
        if(image->LockBits(&bounds,Gdiplus::ImageLockModeWrite,PixelFormat32bppPARGB,&data)==Gdiplus::Ok){
            for(int y=0;y<48;++y) memcpy(static_cast<BYTE*>(data.Scan0)+y*data.Stride,p+y*48,48*4);
            image->UnlockBits(&data);
        }else image.reset();
    }
    SelectObject(dc,old); DeleteObject(dib); DeleteDC(dc);
    return image;
}

namespace {
std::wstring lower(std::wstring s) { if (!s.empty()) CharLowerBuffW(s.data(),DWORD(s.size())); return s; }
std::wstring exe(HWND w) {
    DWORD pid{}; GetWindowThreadProcessId(w,&pid);
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if (!proc) return {};
    wchar_t path[32768]; DWORD n = ARRAYSIZE(path);
    bool ok = QueryFullProcessImageNameW(proc,0,path,&n);
    CloseHandle(proc); return ok ? std::wstring(path,n) : L"";
}
std::wstring aumidForShortcut(const std::wstring& path) {
    Microsoft::WRL::ComPtr<IShellItem2> item;
    PWSTR value{};
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(),nullptr,IID_PPV_ARGS(&item))) &&
        SUCCEEDED(item->GetString(PKEY_AppUserModel_ID,&value)) && value) {
        std::wstring id(value);
        CoTaskMemFree(value);
        return id;
    }
    return {};
}

bool notificationHost(const wchar_t* process) {
    if (!process) return false;
    auto file = std::filesystem::path(process).filename().wstring();
    return !_wcsicmp(file.c_str(),L"ShellExperienceHost.exe") ||
           !_wcsicmp(file.c_str(),L"ShellHost.exe");
}

std::shared_ptr<Gdiplus::Bitmap> shellImage(IShellItemImageFactory* factory,int pixels) {
    HBITMAP shellBitmap{};
    if(SUCCEEDED(factory->GetImage({pixels,pixels},SIIGBF_ICONONLY,&shellBitmap))){
        BITMAP info{};GetObjectW(shellBitmap,sizeof(info),&info);
        if(info.bmBitsPixel==32 && info.bmWidth>0 && info.bmHeight>0){
            auto image=std::make_shared<Gdiplus::Bitmap>(info.bmWidth,info.bmHeight,PixelFormat32bppPARGB);
            Gdiplus::Rect rect(0,0,info.bmWidth,info.bmHeight);Gdiplus::BitmapData data{};
            if(image->LockBits(&rect,Gdiplus::ImageLockModeWrite,PixelFormat32bppPARGB,&data)==Gdiplus::Ok){
                BITMAPINFO bi{};bi.bmiHeader={sizeof(BITMAPINFOHEADER),info.bmWidth,-info.bmHeight,1,32,BI_RGB};
                HDC dc=CreateCompatibleDC(nullptr);
                int rows=GetDIBits(dc,shellBitmap,0,info.bmHeight,data.Scan0,&bi,DIB_RGB_COLORS);
                DeleteDC(dc);image->UnlockBits(&data);
                if(rows==info.bmHeight){DeleteObject(shellBitmap);return image;}
            }
        }
        DeleteObject(shellBitmap);
    }
    return {};
}
}
std::shared_ptr<Gdiplus::Bitmap> launcherIcon(const std::vector<BYTE>& item,int pixels) {
    ComPtr<IShellItemImageFactory> factory;
    if(!item.empty() && SUCCEEDED(SHCreateItemFromIDList(reinterpret_cast<PCIDLIST_ABSOLUTE>(item.data()),
                                                        IID_PPV_ARGS(&factory))))
        if(auto icon=shellImage(factory.Get(),pixels))return icon;
    SHFILEINFOW info{};
    if(item.empty() || !SHGetFileInfoW(reinterpret_cast<LPCWSTR>(item.data()),0,&info,sizeof(info),
                                      SHGFI_PIDL|SHGFI_ICON|SHGFI_LARGEICON))return {};
    auto icon=copyAppIcon(info.hIcon);
    DestroyIcon(info.hIcon);
    return icon;
}
namespace {
std::shared_ptr<Gdiplus::Bitmap> iconFor(std::wstring const& path,HWND window,std::wstring const& shortcut) {
    const auto& target=shortcut.empty()?path:shortcut;
    ComPtr<IShellItemImageFactory> factory;
    if(SUCCEEDED(SHCreateItemFromParsingName(target.c_str(),nullptr,IID_PPV_ARGS(&factory))))
        if(auto image=shellImage(factory.Get(),128))return image;
    HICON icon{};
    HICON extracted{};
    if(!shortcut.empty()){
        ComPtr<IShellLinkW> link; ComPtr<IPersistFile> file; wchar_t source[32768]{}, expanded[32768]{};int index{};
        if(SUCCEEDED(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Load(shortcut.c_str(),STGM_READ)) &&
           SUCCEEDED(link->GetIconLocation(source,ARRAYSIZE(source),&index)) && *source &&
           ExpandEnvironmentStringsW(source,expanded,ARRAYSIZE(expanded))){
            ExtractIconExW(expanded,index,&extracted,nullptr,1);
            icon=extracted;
        }
    }
    if (!icon && window) {
        DWORD_PTR result{};
        SendMessageTimeoutW(window,WM_GETICON,ICON_BIG,0,SMTO_ABORTIFHUNG | SMTO_BLOCK,25,&result);
        icon = reinterpret_cast<HICON>(result);
        if (!icon) icon = reinterpret_cast<HICON>(GetClassLongPtrW(window,GCLP_HICON));
    }
    SHFILEINFOW info{};
    if (!icon && SHGetFileInfoW(path.c_str(),0,&info,sizeof(info),SHGFI_ICON | SHGFI_LARGEICON)) icon = info.hIcon;
    auto image=copyAppIcon(icon);
    if (info.hIcon) DestroyIcon(info.hIcon);
    if (extracted) DestroyIcon(extracted);
    return image;
}
struct WindowInfo { HWND window; std::wstring path, label; };
BOOL CALLBACK collect(HWND w, LPARAM data) {
    if (!IsWindowVisible(w) || !GetWindowTextLengthW(w) || w == GetShellWindow()) return TRUE;
    LONG_PTR style = GetWindowLongPtrW(w,GWL_EXSTYLE);
    if ((style & WS_EX_TOOLWINDOW) || (GetWindow(w,GW_OWNER) && !(style & WS_EX_APPWINDOW))) return TRUE;
    DWORD cloaked{};
    if (SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && cloaked) return TRUE;
    wchar_t cls[128]{}; GetClassNameW(w,cls,128);
    if (wcscmp(cls,L"Progman")==0 || wcscmp(cls,L"WorkerW")==0 || wcscmp(cls,L"Shell_TrayWnd")==0) return TRUE;
    auto path = exe(w); if (path.empty()) return TRUE;
    wchar_t title[512]{}; GetWindowTextW(w,title,512);
    reinterpret_cast<std::vector<WindowInfo>*>(data)->push_back({w,path,title}); return TRUE;
}
}
namespace {
std::vector<DockApp> readExplorerPins(const fs::path& dir, std::error_code& error) {
    std::vector<DockApp> apps;
    if (fs::exists(dir,error)) {
        for (fs::directory_iterator it(dir,error),end; !error && it != end; it.increment(error)) {
            auto p = it->path(); if (lower(p.extension()) != L".lnk") continue;
            ComPtr<IShellLinkW> link; ComPtr<IPersistFile> file; wchar_t target[32768]{};
            if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&link))) &&
                SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Load(p.c_str(),STGM_READ))) {
                link->GetPath(target,ARRAYSIZE(target),nullptr,0);
            } else continue;
            // Explorer's pin points to a shell namespace folder and has no executable path.
            if(!*target && link){
                wchar_t iconPath[MAX_PATH]{}, expanded[MAX_PATH]{};int index{};
                link->GetIconLocation(iconPath,MAX_PATH,&index);
                ExpandEnvironmentStringsW(iconPath,expanded,MAX_PATH);
                if(lower(fs::path(expanded).filename()) == L"explorer.exe") wcscpy_s(target,expanded);
            }
            auto key = lower(*target ? std::wstring(target) : p.wstring());
            apps.push_back({key,p.stem().wstring(),p.wstring(),target,aumidForShortcut(p.wstring()),{},{}});
        }
    }
    std::sort(apps.begin(),apps.end(),[](auto const& a,auto const& b){return a.shortcut < b.shortcut;});
    return apps;
}

bool writePins(const fs::path& storage, const std::vector<DockApp>& pins) {
    std::error_code error;
    fs::create_directories(storage.parent_path(),error);
    if (error) return false;
    std::wostringstream output;
    output << L"EdgeIsland.TaskbarPins.1\n";
    for (const auto& app : pins)
        output << std::quoted(app.key) << L' ' << std::quoted(app.label) << L' ' << std::quoted(app.shortcut)
               << L' ' << std::quoted(app.exe) << L' ' << std::quoted(app.aumid) << L'\n';
    const auto text = output.str();
    const auto staged = fs::path(storage.wstring() + L".tmp");
    std::ofstream file(staged, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(text.data()), std::streamsize(text.size() * sizeof(wchar_t)));
    file.close();
    return file && MoveFileExW(staged.c_str(), storage.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool readPins(const fs::path& storage, std::vector<DockApp>& pins) {
    std::ifstream file(storage, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > 4 * 1024 * 1024 || size % std::streamoff(sizeof(wchar_t))) return false;
    std::wstring text(size_t(size) / sizeof(wchar_t), L'\0');
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(text.data()), size)) return false;
    std::wistringstream input(text);
    std::wstring header;
    if (!std::getline(input, header) || header != L"EdgeIsland.TaskbarPins.1") return false;
    std::vector<DockApp> loaded;
    while (input >> std::ws && !input.eof()) {
        DockApp app;
        if (!(input >> std::quoted(app.key) >> std::quoted(app.label) >> std::quoted(app.shortcut) >>
              std::quoted(app.exe) >> std::quoted(app.aumid)) || app.key.empty()) return false;
        app.pinned = true;
        loaded.push_back(std::move(app));
    }
    pins = std::move(loaded);
    return true;
}
}

fs::path windowsTaskbarShortcuts() {
    PWSTR roaming{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&roaming))) return {};
    auto dir = fs::path(roaming)/L"Microsoft/Internet Explorer/Quick Launch/User Pinned/TaskBar";
    CoTaskMemFree(roaming);
    return dir;
}

bool initializeDockPins(const fs::path& storage, const fs::path& shortcuts, std::vector<DockApp>& pins) {
    std::error_code error;
    if (fs::exists(storage,error)) return readPins(storage,pins);
    if (error || shortcuts.empty()) return false;
    auto imported = readExplorerPins(shortcuts,error);
    if (error) return false;
    const auto folder = storage.parent_path() / L"Imported taskbar shortcuts";
    if (!imported.empty()) fs::create_directories(folder,error);
    if (error) return false;
    std::vector<DockApp> unique;
    for (auto& app : imported) {
        if (std::any_of(unique.begin(),unique.end(),[&](const DockApp& pin){return pin.key==app.key;})) continue;
        const auto copy = folder / fs::path(app.shortcut).filename();
        fs::copy_file(app.shortcut,copy,fs::copy_options::overwrite_existing,error);
        if (error) return false;
        app.shortcut = copy.wstring();
        app.pinned = true;
        unique.push_back(std::move(app));
    }
    if (!writePins(storage,unique)) return false;
    pins = std::move(unique);
    return true;
}

bool toggleDockPin(const fs::path& storage, std::vector<DockApp>& pins, const DockApp& app) {
    auto next = pins;
    const auto found = std::find_if(next.begin(),next.end(),[&](const DockApp& pin){return pin.key==app.key;});
    if (found != next.end()) next.erase(found);
    else {
        if (app.key.empty() || (app.exe.empty() && app.shortcut.empty() && app.aumid.empty())) return false;
        auto pin = app;
        pin.windows.clear();
        pin.pinned = true;
        if (pin.shortcut.empty() && !pin.exe.empty()) pin.label = fs::path(pin.exe).stem().wstring();
        next.push_back(std::move(pin));
    }
    if (!writePins(storage,next)) return false;
    pins = std::move(next);
    return true;
}

std::vector<DockApp> listApps(const std::vector<DockApp>& previous, const std::vector<DockApp>& pins) {
    auto apps = pins;
    std::vector<WindowInfo> windows;
    EnumWindows(collect,reinterpret_cast<LPARAM>(&windows));
    for (auto& w : windows) {
        auto key = lower(w.path);
        auto app = std::find_if(apps.begin(),apps.end(),[&](auto& a){return a.key == key;});
        if (app == apps.end()) apps.push_back({key,w.label,L"",w.path,L"",{w.window},{}});
        else app->windows.push_back(w.window);
    }
    auto rank = [&](auto const& a) {
        auto old = std::find_if(previous.begin(),previous.end(),[&](auto& b){return b.key == a.key;});
        return old-previous.begin();
    };
    std::stable_sort(apps.begin(),apps.end(),[&](auto& a,auto& b){
        if (a.pinned || b.pinned) return a.pinned && !b.pinned;
        return rank(a) < rank(b);
    });
    for (auto& app : apps) {
        auto old = std::find_if(previous.begin(),previous.end(),[&](auto& a){return a.key == app.key;});
        if (old != previous.end()) app.icon = old->icon;
        if (!app.icon) app.icon = iconFor(app.key,
            app.shortcut.empty() && !app.windows.empty() ? app.windows.front() : nullptr,app.shortcut);
    }
    return apps;
}
bool openApp(DockApp const& app,HWND active) {
    if (app.windows.empty()) {
        // There is no live window to focus. A launcher target must either start or
        // report a real failure; returning the shell result lets the click handler
        // say so instead of looking pressed for no reason.
        if (!app.shortcut.empty() &&
            (INT_PTR)ShellExecuteW(nullptr,L"open",app.shortcut.c_str(),nullptr,nullptr,SW_SHOWNORMAL)>32) return true;
        if (!app.aumid.empty()) {
            const auto target = L"shell:AppsFolder\\" + app.aumid;
            if ((INT_PTR)ShellExecuteW(nullptr,L"open",target.c_str(),nullptr,nullptr,SW_SHOWNORMAL)>32) return true;
        }
        return !app.exe.empty() && (INT_PTR)ShellExecuteW(nullptr,L"open",app.exe.c_str(),nullptr,nullptr,SW_SHOWNORMAL)>32;
    }
    auto current = std::find(app.windows.begin(),app.windows.end(),active);
    HWND w = app.windows.front();
    if (current != app.windows.end()) {
        if (app.windows.size()==1) { ShowWindowAsync(w,SW_MINIMIZE); return true; }
        w = app.windows[(current-app.windows.begin()+1)%app.windows.size()];
    }
    if (IsIconic(w)) ShowWindowAsync(w,SW_RESTORE);
    SetForegroundWindow(w);
    return true;
}
void shellKeys(WORD modifier,WORD key) {
    INPUT inputs[4]{}; UINT n=0;
    auto add = [&](WORD v,bool up){ auto& i = inputs[n++]; i.type=INPUT_KEYBOARD; i.ki.wVk=v; i.ki.dwFlags=up ? KEYEVENTF_KEYUP : 0; };
    if (modifier) add(modifier,false);
    add(key,false); add(key,true);
    if (modifier) add(modifier,true);
    SendInput(n,inputs,sizeof(INPUT));
}

bool notificationFlyoutWindow(HWND window) {
    if (!window) return false;
    RECT rect{};
    // A shell CoreWindow host can be larger than its visible flyout (transparent
    // margins). Prefer the installed window region, then fall back to the outer
    // rect for hosts that have no region. All coordinates are made screen-space.
    HRGN region = CreateRectRgn(0,0,0,0);
    int regionType = region ? GetWindowRgn(window,region) : ERROR;
    if (regionType != ERROR) {
        if (regionType == NULLREGION) { if (region) DeleteObject(region); return false; }
        RECT box{}, outer{};
        if (GetRgnBox(region,&box) != ERROR && GetWindowRect(window,&outer)) {
            // Region coordinates are relative to the window origin.
            rect = {outer.left+box.left,outer.top+box.top,outer.left+box.right,outer.top+box.bottom};
        }
    }
    if (region) DeleteObject(region);
    if (rect.right <= rect.left || rect.bottom <= rect.top) {
        if (!GetWindowRect(window,&rect)) return false;
    }
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&mi)) return false;
    int width = rect.right - rect.left;
    int height = rect.bottom - rect.top;
    int workWidth = mi.rcWork.right - mi.rcWork.left;
    UINT dpi = GetDpiForWindow(window); if (!dpi) dpi = 96;
    int minWidth = MulDiv(220,dpi,96), minHeight = MulDiv(200,dpi,96);
    return rect.right >= mi.rcWork.right - 2 && width >= minWidth &&
           height >= minHeight && workWidth > 0 && width < workWidth * 3 / 4;
}

bool notificationCentreVisible() {
    HWND front = GetForegroundWindow();
    if (!front) return false;
    wchar_t cls[128]{}; GetClassNameW(front,cls,128);
    // Both Windows 10 Action Center and Windows 11 Notification Center are
    // right-edge flyouts. A right-edge shape disambiguates the shell's other
    // XAML windows, and avoids relying on an English window title: localised
    // 22H2/23H2 titles used to look closed even when the flyout was open.
    bool rightFlyout = notificationFlyoutWindow(front);
    bool known = false;
    for (const wchar_t* expected : os::notificationCentreClasses()) {
        if (_wcsicmp(cls, expected)) continue;
        known = true;
        if (!_wcsicmp(expected, L"XamlExplorerHostIslandWindow")) {
            // That class also hosts the widgets board. A title match or the
            // right-edge shape is enough; widgets are not a right-edge flyout.
            wchar_t title[160]{}; GetWindowTextW(front,title,160);
            if (!wcsstr(title,L"Notification") && !rightFlyout) return false;
        } else if (!rightFlyout) {
            // A classic CoreWindow from ShellExperienceHost can be another shell
            // surface. Only accept the right-edge Action Center flyout.
            return false;
        }
        break;
    }
    if (!known) return false;
    DWORD pid{}; GetWindowThreadProcessId(front,&pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if (!process) return false;
    wchar_t path[32768]{}; DWORD size = 32768;
    bool named = QueryFullProcessImageNameW(process,0,path,&size)!=0;
    CloseHandle(process);
    return named && notificationHost(path);
}

NoticeRoute openNotificationCentre() {
    // Windows 10 uses Win+A for Action Center; Windows 11 uses Win+N for
    // Notification Center. If it is already open, the same key closes it.
    bool wasOpen = notificationCentreVisible();
    bool wanted = !wasOpen;
    shellKeys(VK_LWIN,os::notificationShortcut());
    for (int i=0;i<16;++i) {
        Sleep(30);
        if (notificationCentreVisible()==wanted) return NoticeRoute::Shortcut;
    }
    // A slow shell can open after the poll's budget. Re-check before the fallback,
    // or the URI would toggle an already-open flyout back shut.
    if (notificationCentreVisible()==wanted) return NoticeRoute::Shortcut;
    // The documented shortcut was refused (a filter or a shell policy). The URI
    // is the graceful second route on Windows 10 1809+ and Windows 11.
    if ((INT_PTR)ShellExecuteW(nullptr,L"open",L"ms-actioncenter:",nullptr,nullptr,SW_SHOWNORMAL)>32) {
        for (int i=0;i<12;++i) {
            Sleep(30);
            if (notificationCentreVisible()) return NoticeRoute::Uri;
        }
    }
    return NoticeRoute::None;
}
