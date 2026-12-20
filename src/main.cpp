#include "apps.h"
#include "appmenu.h"
#include "system.h"
#include "paint.h"
#include "popup.h"
#include "docklayout.h"
#include "display-metrics.h"
#include "status-icons.h"
#include "island-motion.h"
#include "launcher.h"
#include "content.h"
#include "os.h"
#include "editor.h"
#include "trim.h"
#include "instruments.h"
#include "screen.h"
#include "profile.h"
#include "preview.h"
#include "version.h"
#include "music/page.h"
#include "music/local-player.h"
#include <dwmapi.h>
#include <shellscalingapi.h>
#pragma comment(lib,"shcore.lib")
#include <appmodel.h>
#include <ctime>
#include <chrono>
#include "taskbar.h"
#include "startup.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <wtsapi32.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <filesystem>
#include <array>
#include <set>
#include <fstream>
#include <thread>
#include <cwchar>
#include <cstdlib>
#include <exception>

using namespace paint;
namespace {
enum Action { None, Start, OpenIsland, Music, Toggle, Previous, Next, Seek, Tray, Quick, Clock, Bell, Desktop,
              Volume, Brightness, BrightnessBar, Wifi, Bluetooth, Night, Focus, Mute, Battery, Mode0, Mode1, Mode2,
              Options, HoverOption, WaveOption, TimeOption, ReplaceOption, StartupOption, IslandAllOption, SilenceOption, TaskbarOption, ScreenshotFolderOption, VideoFolderOption, AllowedAppsOption, ClosePanel, Quit, More,
              ControlsTab, Network, Files, Clipboard, Phone, Audio, AppFirst=100, ToastAllowFirst=4500 };
enum class Surface { Dock, Island, Panel };
enum class DockPhase { Idle, Collapse, Drop, Rise, Expand };
struct Hit { RectF rect; int action; };
struct IslandLayer {
    std::vector<Ink> pixels;
    int stride{};
    void resize(int w,int h){stride=w;pixels.resize(size_t(w)*h);}
    const Ink* row(int y) const {
        return y>=0 && stride && size_t(y)*stride<pixels.size()?pixels.data()+size_t(y)*stride:nullptr;
    }
};
struct IslandFrames {
    islandMotion::Transition motion;
    IslandLayer page,previous,blend;
    std::vector<Hit> hits;
    float scale{};
    int tab=-1;
    bool pending{},dirty{};
};
struct View {
    Surface kind;
    HWND hwnd{};
    HMONITOR monitor{};
    MONITORINFOEXW screen{sizeof(MONITORINFOEXW)};
    std::wstring device;
    int limit{1};
    float width{}, height{}, scale{1}, progress{}, from{}, goal{}, pointer{-1000};
    float slide{1.f}, morph{1.f}, phaseFrom{1.f};
    bool started{};
    ULONGLONG freeSince{};
    double phaseAt{}, waveAt{}, nextFrame{}, frameMs{1000./60};
    bool pointerDirty{};
    DockPhase phase{DockPhase::Idle};
    bool tracking{}, visible{}, slideGoal{true}, autoHidden{}, fullscreen{};
    bool frameReady{};
    // Screen rectangle the last frame was painted at; the preview anchors to it.
    RECT frame{};
    bool hint{}, reveal{}, topHoverPending{}, openedFromEdge{}, playerPanePinned{}, waitForEdgeLeave{};
    int pressed{}, hot{};
    int playerFocus{}, wheelRemainder{}, playlistCount{}, rollerSlots{};
    music::Playlist downloadPlaylist;
    bool choosingFormat{};
    int downloadIssue{-1};
    std::array<music::Playlist,5> drawnPlaylists{};
    int drawnSelection{};
    std::wstring pressedPlaylistId;
    int moveFrom{-1},moveTo{-1};
    float moveY{};
    std::wstring moveTarget;
    float rollerTop{}, rollerHeight{}, thumbTop{}, thumbHeight{}, thumbGrip{};
    int sliderPreview{-1}, brightness{-1};
    int pageIndex{};
    bool controlsPage{};
    std::vector<Hit> hits;
    IslandFrames frames;
    explicit View(Surface k):kind(k){}
    void hit(int action,float x,float y,float w,float h){ hits.push_back({RectF(x,y,w,h),action}); }
    int at(float x,float y) const {
        for(auto i=hits.rbegin();i!=hits.rend();++i) if(i->rect.Contains(x,y)) return i->action;
        return None;
    }
} dock(Surface::Dock),island(Surface::Island),panel(Surface::Panel);
std::vector<std::unique_ptr<View>> extraDocks,extraIslands;
View* activeIsland=&island;
bool syncingDocks{},syncingIslands{};
constexpr UINT_PTR Collapse=2, Minute=3, AppsChanged=4, Elapsed=5, HoverOpen=6, LayoutChanged=8, TopHover=9;
constexpr DWORD TopHoverDelay=800;

constexpr UINT ForegroundChanged=WM_APP+3, TrayMessage=WM_APP+4, StartKey=WM_APP+5, StartKeyFailed=WM_APP+6, StartKeyReset=WM_APP+7;
UINT shellMessage{}, taskbarCreated{};
HINSTANCE instance{};
HWINEVENTHOOK foregroundHook{};
struct StartKeyState {
    WORD pending{};
    WORD blockedSecond{};
    bool chord{};
};
StartKeyState startKeys;
std::thread startKeyThread;
HANDLE startKeyReady{};
DWORD startKeyThreadId{};
HWND front{};
HANDLE crashSignal{};
int recoveryAttempt{};
bool guarding{};
ULONGLONG guardRetryAt{};
constexpr UINT_PTR EdgeWatch=31, BannerTimeout=32, DockAutoHide=33, DockWatch=35;
constexpr DWORD ClipDelay=250,ClipRetryDelay=120;
int clipRetries{};
std::deque<content::Notice> bannerQueue;
bool bannerShowing{};
View* bannerOwner=&island;
// Transient one-line feedback used by the island cards and the floating panels.
std::wstring feedback;
ULONGLONG messageUntil{};
// A banner click's explanation belongs to the island card, not to the next
// queued banner; keep queued banners out of the way until the line expires.
bool bannerFeedback{};
bool bannerShown(const View& v){
    return bannerShowing && bannerOwner==&v &&
           (!bannerFeedback || GetTickCount64()>=messageUntil);
}
std::shared_ptr<Bitmap> backdrop;
bool isSettings{},menuOpen{},fullscreen{},startMenuOpen{};
View* startDock{};
bool primaryStartOpen(){return startMenuOpen && startDock==&dock;}
bool secondaryStartOpen(){return startMenuOpen && startDock && startDock!=&dock;}
constexpr int DockCollapseMs=245, DockDropMs=180, DockRiseMs=145, DockExpandMs=215;
constexpr float DockDropDiameter=34.f, DockHeight=56.f;
constexpr float StartIconX=35.f;

double frameTime(){
    using namespace std::chrono;
    return duration<double,std::milli>(steady_clock::now().time_since_epoch()).count();
}
float dockSmooth(float t){return t*t*(3.f-2.f*t);}
bool controlsTab{},replacement=true;
constexpr float islandControlsY=13.f;
// Collapsed and fully open island widths; the open span is also the only part of the top edge that opens it.
constexpr float islandOpenWidth=islandMotion::width;
constexpr float islandHintWidth=islandMotion::handleWidth, islandHintHeight=islandMotion::handleHeight;
bool hoverOpen=true, wave=true, clock24=false, startWithWindows{}, startupPreference{}, islandOnAllDisplays{};
bool firstRun{};
bool silenceWindowsToasts{};
std::set<std::wstring> allowedToastApps;
std::wstring ini;
constexpr wchar_t StartupRunKey[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t StartupApprovedKey[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t StartupValue[]=L"Edge Island";
std::vector<DockApp> apps;
Snapshot state;
std::shared_ptr<std::vector<unsigned char>> lastArt;
std::shared_ptr<Bitmap> cover, sourceIcon;
std::wstring sourceId;
struct PlayerArtwork {
    std::wstring title, artist, videoId;
    std::shared_ptr<Bitmap> cover, backdrop;
    std::weak_ptr<Bitmap> previousCover;
    std::wstring file;

    bool matches(const music::Track& track) const {
        return track.has && title == track.title && artist == track.artist &&
               (videoId.empty() || track.videoId.empty() || videoId == track.videoId);
    }
};
PlayerArtwork playerArtwork;
MONITORINFOEXW monitor{sizeof(MONITORINFOEXW)};
int centerX(const View& v){return (v.screen.rcWork.left+v.screen.rcWork.right)/2;}
float monitorScale(HMONITOR handle){return displayMetrics::scale(handle);}
NOTIFYICONDATAW trayIcon{sizeof(NOTIFYICONDATAW)};
HICON trayIconHandle{};
bool trayIconOwned{};

HICON loadTrayIcon(){
    wchar_t path[32768]{};
    DWORD length=GetModuleFileNameW(nullptr,path,ARRAYSIZE(path));
    if(length){
        auto icon=std::filesystem::path(path).parent_path()/L"EdgeIsland.ico";
        HICON loaded=(HICON)LoadImageW(nullptr,icon.c_str(),IMAGE_ICON,
                                       GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),LR_LOADFROMFILE);
        if(loaded){trayIconOwned=true;return loaded;}
    }
    return LoadIconW(nullptr,IDI_APPLICATION);
}
void render(View& v,double animationTime=0);
void hideDockNow(View& v);
void showDock(View& v,bool show);
void renderDocks();
void syncDocks();
void startStartKeyHook();
void stopStartKeyHook();
void refreshFront();
void showExtraDocks(bool show);
void animate(View& v,float goal,bool changePage=false);
void showPanel(bool settings,View& source);
void dismiss();
void hideIslandHint(View& v);
void hideIslandHints();
void renderIslands();
void playlistMenu(View&,const music::Playlist&,POINT);
void syncIslands();
bool anyIslandOpen();
void focusIsland(View& v);
View* islandAtPoint(POINT pt);
View* islandForDevice(const std::wstring& device);
void closeStartMenu();
void openStartMenu(View& source);
void invoke(View& v,int action,float x,float y);

bool openUri(const wchar_t* path){
    return (INT_PTR)ShellExecuteW(nullptr,L"open",path,nullptr,nullptr,SW_SHOWNORMAL)>32;
}
// Every Music entry point (the bell/clock menu's Music row, the island's cover
// tile and the Network tab) lands on the island's Network page, which is the
// player's only surface. There is no second player window to find or start.
void openPlayerPage(View& source);
std::wstring percent(int v){ return v<0 ? L"—" : std::to_wstring(v)+L"%"; }
std::wstring timeText(bool date=false){
    SYSTEMTIME now{}; GetLocalTime(&now); wchar_t buffer[80]{};
    if(date) GetDateFormatEx(LOCALE_NAME_USER_DEFAULT,DATE_SHORTDATE,&now,nullptr,buffer,80,nullptr);
    else GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,0,&now,clock24 ? L"HH:mm" : L"h:mm tt",buffer,80);
    return buffer;
}
// Measure the widest normal clock and date once per clock format. A fixed
// sample keeps the dock width from jumping when a minute loses a digit, while
// still deriving the box from the real Segoe UI glyphs rather than a guess.
docklayout::Metrics dockMetrics(){
    static bool ready=false,mode=false;
    static docklayout::Metrics cached{};
    if(ready && mode==clock24)return cached;
    SYSTEMTIME now{}; GetLocalTime(&now);
    SYSTEMTIME timeSample=now; timeSample.wHour=clock24?23:12; timeSample.wMinute=59; timeSample.wSecond=0; timeSample.wMilliseconds=0;
    SYSTEMTIME dateSample=now; dateSample.wMonth=12; dateSample.wDay=28;
    wchar_t time[80]{},date[80]{};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,0,&timeSample,clock24?L"HH:mm":L"h:mm tt",time,80);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT,DATE_SHORTDATE,&dateSample,nullptr,date,80,nullptr);
    cached=docklayout::measure(time,date);
    auto current=docklayout::measure(timeText(),timeText(true));
    cached.clockWidth=std::max(cached.clockWidth,current.clockWidth);
    ready=true; mode=clock24;
    return cached;
}
bool packagedApp(){
    UINT32 length{};
    auto result=GetCurrentPackageFullName(&length,nullptr);
    return result==ERROR_SUCCESS || result==ERROR_INSUFFICIENT_BUFFER;
}
std::wstring startupValue(){
    DWORD bytes{};
    if(RegGetValueW(HKEY_CURRENT_USER,StartupRunKey,StartupValue,RRF_RT_REG_SZ,nullptr,nullptr,&bytes)!=ERROR_SUCCESS || bytes<2) return {};
    std::wstring value(bytes/2,0);
    if(RegGetValueW(HKEY_CURRENT_USER,StartupRunKey,StartupValue,RRF_RT_REG_SZ,nullptr,value.data(),&bytes)!=ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.c_str(),value.size()));return value;
}
std::wstring startupCommand(){
    // Shell activation needs the registered package, so a removed installation cannot
    // keep starting from a stale executable path. A portable copy starts by path.
    if(packagedApp()){
        wchar_t family[256]{};UINT32 length=ARRAYSIZE(family);
        if(GetCurrentPackageFamilyName(&length,family)==ERROR_SUCCESS)
            return L"explorer.exe \"shell:AppsFolder\\"+std::wstring(family)+L"!Desktop\"";
    }
    wchar_t path[32768]{};
    if(!GetModuleFileNameW(nullptr,path,ARRAYSIZE(path))) return {};
    return L"\""+std::wstring(path)+L"\"";
}
bool startupApproved(){
    // Windows' Startup Apps switch keeps the Run value and records its state here.
    DWORD approval[3]{};DWORD bytes=sizeof(approval);
    if(RegGetValueW(HKEY_CURRENT_USER,StartupApprovedKey,StartupValue,RRF_RT_REG_BINARY,nullptr,approval,&bytes)!=ERROR_SUCCESS ||
       bytes<sizeof(DWORD))return true;
    return (approval[0]&1)==0;
}
bool earlyStartEnabled(){
    const auto command=startupCommand();
    return !command.empty() && !_wcsicmp(startupValue().c_str(),command.c_str()) && startupApproved();
}
void configureEarlyStart(bool enabled){
    if(packagedApp() || ini.empty())return;
    const auto path=std::filesystem::path(ini).parent_path().parent_path()/L"Programs"/L"Edge Island"/L"EdgeIsland.exe";
    const auto command=L"\""+path.wstring()+L"\"";
    if(!_wcsicmp(startupCommand().c_str(),command.c_str()))
        startup::configureLogon(path.wstring(),enabled);
}
bool writeStartupEntry(bool clearApproval){
    auto command=startupCommand();if(command.empty())return false;
    auto size=DWORD((command.size()+1)*sizeof(wchar_t));
    if(RegSetKeyValueW(HKEY_CURRENT_USER,StartupRunKey,StartupValue,REG_SZ,command.c_str(),size)!=ERROR_SUCCESS)return false;
    if(clearApproval){
        auto status=RegDeleteKeyValueW(HKEY_CURRENT_USER,StartupApprovedKey,StartupValue);
        if(status!=ERROR_SUCCESS && status!=ERROR_FILE_NOT_FOUND){
            RegDeleteKeyValueW(HKEY_CURRENT_USER,StartupRunKey,StartupValue);
            return false;
        }
    }
    return true;
}
bool removeStartupEntry(){
    auto run=RegDeleteKeyValueW(HKEY_CURRENT_USER,StartupRunKey,StartupValue);
    if(run!=ERROR_SUCCESS && run!=ERROR_FILE_NOT_FOUND)return false;
    // Once the Run value is gone the entry cannot start; a stale approval is harmless
    // and enabling again clears it. Do not clear approval while the Run value remains,
    // or a failed disable could re-enable a previously disabled entry.
    RegDeleteKeyValueW(HKEY_CURRENT_USER,StartupApprovedKey,StartupValue);
    return true;
}
void reconcileStartup(){
    // Only the installed copy owns the automatic entry. A portable build must not
    // add, replace or remove it; its toggle changes the entry only when asked.
    if(packagedApp() && !ini.empty()){
        if(startupPreference){
            auto current=startupValue(),wanted=startupCommand();
            if(current.empty())writeStartupEntry(true);
            else if(_wcsicmp(current.c_str(),wanted.c_str()))writeStartupEntry(false);
        }else removeStartupEntry();
    }
    startWithWindows=!startupValue().empty() && startupApproved();
}
void loadPreferences(){
    wchar_t screenshots[32768]{},videos[32768]{};
    GetPrivateProfileStringW(L"Capture",L"ScreenshotFolder",L"",screenshots,32768,ini.c_str());
    GetPrivateProfileStringW(L"Capture",L"VideoFolder",L"",videos,32768,ini.c_str());
    content::setSaveFolders(std::filesystem::path(screenshots),std::filesystem::path(videos));
    hoverOpen=GetPrivateProfileIntW(L"Appearance",L"TopEdgeHover",1,ini.c_str())!=0;
    wave=GetPrivateProfileIntW(L"Appearance",L"Magnify",1,ini.c_str())!=0;
    clock24=GetPrivateProfileIntW(L"Appearance",L"Clock24",0,ini.c_str())!=0;
    replacement=GetPrivateProfileIntW(L"Appearance",L"ReplaceTaskbar",1,ini.c_str())!=0;
    startupPreference=GetPrivateProfileIntW(L"Appearance",L"StartWithWindows",packagedApp()?1:0,ini.c_str())!=0;
    islandOnAllDisplays=GetPrivateProfileIntW(L"Appearance",L"IslandAllDisplays",0,ini.c_str())!=0;
    silenceWindowsToasts=GetPrivateProfileIntW(L"Notifications",L"SilenceWindows",0,ini.c_str())!=0;
    wchar_t allowed[32768]{};
    GetPrivateProfileStringW(L"Notifications",L"Allow",L"",allowed,32768,ini.c_str());
    allowedToastApps.clear();
    for(wchar_t* part=allowed;*part;){
        wchar_t* end=wcschr(part,L';');if(end)*end=0;
        if(*part)allowedToastApps.insert(part);
        if(!end)break;part=end+1;
    }
    instruments::setToastFilter(silenceWindowsToasts,allowedToastApps);
    startWithWindows=startupPreference;
}
void readPrefs(){
    PWSTR base{}; if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&base))) return;
    ini=(std::filesystem::path(base)/L"EdgeIsland"/L"settings.ini").wstring(); CoTaskMemFree(base);
    firstRun=GetFileAttributesW(ini.c_str())==INVALID_FILE_ATTRIBUTES;
    loadPreferences();
}
// Defined with the island cards, where the pulse timer id and feedback live.
void reportSettingsSaveFailure();
bool writePreference(const wchar_t* section,const wchar_t* key,const wchar_t* value){
    if(!profile::prepare(ini) || !WritePrivateProfileStringW(section,key,value,ini.c_str())){
        reportSettingsSaveFailure();return false;
    }
    return true;
}
bool savePref(const wchar_t* key,bool value){
    return writePreference(L"Appearance",key,value?L"1":L"0");
}
bool savePrefString(const wchar_t* key,const std::wstring& value){
    return writePreference(L"Capture",key,value.c_str());
}
void saveToastPreferences(){
    if(!profile::prepare(ini)){reportSettingsSaveFailure();return;}
    bool ok=WritePrivateProfileStringW(L"Notifications",L"SilenceWindows",silenceWindowsToasts?L"1":L"0",ini.c_str())!=0;
    std::wstring allowed;
    for(const auto& app:allowedToastApps){if(!allowed.empty())allowed+=L';';allowed+=app;}
    ok=WritePrivateProfileStringW(L"Notifications",L"Allow",allowed.c_str(),ini.c_str())!=0 && ok;
    if(!ok)reportSettingsSaveFailure();
    instruments::setToastFilter(silenceWindowsToasts,allowedToastApps);
}
std::wstring folderLabel(const std::filesystem::path& folder){
    if(folder.empty())return {};
    auto parent=folder.parent_path().filename().wstring();
    auto leaf=folder.filename().wstring();
    return parent.empty()?folder.wstring():parent+L"\\"+leaf;
}
int dockLimitFor(const View& v){
    // One owner for both the primary and secondary docks. Reserve the measured
    // right cluster, the 62 px lead, magnification room and 8 px breathing space;
    // if apps overflow the remaining slots, reserve one for the More button.
    float chrome=62.f+docklayout::systemSpan(dockMetrics())+(wave?18.f:0.f)+8.f;
    int slots=std::max(0,int(((v.screen.rcWork.right-v.screen.rcWork.left)/v.scale-chrome)/44.f));
    if(int(apps.size())>slots)--slots;
    return std::clamp(slots,0,10);
}
void assignDisplay(View& v,HMONITOR handle,const MONITORINFOEXW& info,float scale,double interval){
    if(v.frameMs!=interval || v.device!=info.szDevice)v.nextFrame=0;
    v.monitor=handle;v.screen=info;v.device=info.szDevice;v.frameMs=interval;
    // Each surface uses the chosen screen's own logical scale. Only compact
    // a layout if its minimum size would run off a small or rotated screen.
    if(v.kind==Surface::Dock){
        const float minimum=62.f+docklayout::systemSpan(dockMetrics())+88.f+(wave?18.f:0.f);
        v.scale=displayMetrics::fit(scale,info.rcWork,minimum,DockHeight);
        v.limit=dockLimitFor(v);
    }else if(v.kind==Surface::Island){
        v.scale=displayMetrics::fit(scale,info.rcWork,islandOpenWidth,550);
    }else v.scale=displayMetrics::fit(scale,info.rcWork,isSettings?306.f:383.f,isSettings?520.f:245.f);
}
void assignDisplay(View& v,HMONITOR handle,const MONITORINFOEXW& info){
    assignDisplay(v,handle,info,monitorScale(handle),displayMetrics::interval(info.szDevice));
}
void geometry(){
    dock.monitor=MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY);
    GetMonitorInfoW(dock.monitor,&monitor);
    // On a primary-display swap the old HWND may still be on the previous
    // display until UpdateLayeredWindow positions it.
    const float scale=monitorScale(dock.monitor);
    const double interval=displayMetrics::interval(monitor.szDevice);
    assignDisplay(dock,dock.monitor,monitor,scale,interval);
    assignDisplay(island,dock.monitor,monitor,scale,interval);
}
void drawCover(Canvas& c,float x,float y,float size,float alpha=1.f,Bitmap* image=cover.get()){
    if(alpha<=.004f) return;
    auto tone=[&](Ink color){unsigned a=unsigned(std::clamp(alpha,0.f,1.f)*255.f+.5f);return (color&0x00ffffffu)|(a<<24);};
    c.box(x,y,size,size,std::min(12.f,size*.25f),tone(0xff29292c));
    if(image){
        auto saved=c.g.Save(); GraphicsPath p; roundPath(p,x,y,size,size,std::min(12.f,size*.25f));
        c.g.SetClip(&p,CombineModeIntersect);
        if(alpha>=.996f)c.g.DrawImage(image,x,y,size,size);
        else{
            ColorMatrix matrix{}; matrix.m[0][0]=matrix.m[1][1]=matrix.m[2][2]=matrix.m[3][3]=alpha; matrix.m[4][4]=1;
            ImageAttributes attributes; attributes.SetColorMatrix(&matrix);
            c.g.DrawImage(image,RectF(x,y,size,size),0,0,float(image->GetWidth()),float(image->GetHeight()),UnitPixel,&attributes);
        }
        c.g.Restore(saved);
    }else c.glyph(0xe8d6,x,y,size,size,size*.47f,tone(white));
}
void makeArtwork(Bitmap& original,std::shared_ptr<Bitmap>& resultCover,std::shared_ptr<Bitmap>& resultBackdrop);
void loadCover(){
    if(sourceId!=state.media.source){
        sourceIcon.reset();sourceId=state.media.source;
        Microsoft::WRL::ComPtr<IShellItem> item;PIDLIST_ABSOLUTE id{};
        if(!sourceId.empty() && SUCCEEDED(SHCreateItemInKnownFolder(FOLDERID_AppsFolder,0,sourceId.c_str(),IID_PPV_ARGS(&item))) &&
           SUCCEEDED(SHGetIDListFromObject(item.Get(),&id))){
            SHFILEINFOW fi{};if(SHGetFileInfoW(reinterpret_cast<LPCWSTR>(id),0,&fi,sizeof(fi),SHGFI_PIDL|SHGFI_ICON|SHGFI_SMALLICON)){
                sourceIcon=copyAppIcon(fi.hIcon);DestroyIcon(fi.hIcon);
            }CoTaskMemFree(id);
        }
    }
    if(lastArt==state.media.art) return;
    lastArt=state.media.art; cover.reset(); backdrop.reset();
    if(!lastArt || lastArt->empty()) return;
    Microsoft::WRL::ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(lastArt->data(),UINT(lastArt->size())));
    if(!stream) return;
    Bitmap original(stream.Get());
    makeArtwork(original,cover,backdrop);
}
void makeArtwork(Bitmap& original,std::shared_ptr<Bitmap>& resultCover,std::shared_ptr<Bitmap>& resultBackdrop){
    if(original.GetLastStatus()!=Ok || !original.GetWidth() || !original.GetHeight()) return;
    int side=int(std::min(original.GetWidth(),original.GetHeight()));
    int sx=(int(original.GetWidth())-side)/2, sy=(int(original.GetHeight())-side)/2;
    int res=std::min(side,384);
    resultCover=std::make_shared<Bitmap>(res,res,PixelFormat32bppPARGB);
    {
        Graphics art(resultCover.get());art.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        art.DrawImage(&original,Rect(0,0,res,res),sx,sy,side,side,UnitPixel);
    }
    // Sample the cover once per track, then Gaussian-blur both axes with extended edges.
    constexpr int bw=104,bh=42,radius=13;
    Bitmap sample(bw,bh,PixelFormat32bppARGB);
    {Graphics g(&sample);g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
     int cropH=std::max(1,side*2/3);g.DrawImage(&original,Rect(0,0,bw,bh),sx,sy+(side-cropH)/2,side,cropH,UnitPixel);}
    struct Rgb{float r{},g{},b{};};
    std::vector<Rgb> a(bw*bh),b(bw*bh);float weights[2*radius+1]{},sum{};
    for(int i=-radius;i<=radius;++i){weights[i+radius]=std::exp(-float(i*i)/56.f);sum+=weights[i+radius];}
    for(float& weight:weights)weight/=sum;
    for(int y=0;y<bh;++y)for(int x=0;x<bw;++x){Color v;sample.GetPixel(x,y,&v);
        a[y*bw+x]={float(v.GetR()),float(v.GetG()),float(v.GetB())};}
    for(int pass=0;pass<2;++pass){for(int y=0;y<bh;++y)for(int x=0;x<bw;++x){Rgb v{};
        for(int k=-radius;k<=radius;++k){auto p=pass?a[std::clamp(y+k,0,bh-1)*bw+x]:a[y*bw+std::clamp(x+k,0,bw-1)];
            float weight=weights[k+radius];v.r+=p.r*weight;v.g+=p.g*weight;v.b+=p.b*weight;}
        b[y*bw+x]=v;}a.swap(b);}
    Bitmap blurred(bw,bh,PixelFormat32bppPARGB);
    for(int y=0;y<bh;++y)for(int x=0;x<bw;++x){auto v=a[y*bw+x];float gain=.70f-.39f*y/(bh-1);
        blurred.SetPixel(x,y,Color(255,BYTE(v.r*gain),BYTE(v.g*gain),BYTE(v.b*gain)));}
    // Smooth the small blur once per track, instead of filtering it across
    // the entire supersampled island on every hover or tab change.
    resultBackdrop=std::make_shared<Bitmap>(bw*4,bh*4,PixelFormat32bppPARGB);
    Graphics g(resultBackdrop.get());
    g.SetInterpolationMode(InterpolationModeBilinear);
    ImageAttributes reflected;reflected.SetWrapMode(WrapModeTileFlipXY);
    g.DrawImage(&blurred,Rect(0,0,bw*4,bh*4),0,0,bw,bh,UnitPixel,&reflected);
}
void drawBackdrop(Canvas& c,Bitmap* art,RectF bounds){
    auto saved=c.g.Save();
    c.g.SetInterpolationMode(InterpolationModeNearestNeighbor);
    c.g.DrawImage(art,bounds);
    c.g.Restore(saved);
}
void updatePlayerArtwork(const music::Track& track,const std::wstring& file={}){
    // Windows can withdraw or switch its media session on pause. Keep one
    // matching artwork pair for the built-in player while its track survives.
    if(!track.has) return;
    if(!file.empty()){
        if(playerArtwork.matches(track) && playerArtwork.file==file)return;
        playerArtwork={track.title,track.artist,track.videoId,{},{},{},file};
        Bitmap original(file.c_str());
        makeArtwork(original,playerArtwork.cover,playerArtwork.backdrop);
        return;
    }
    const bool sameTrack=playerArtwork.matches(track);
    const bool sameMetadata=playerArtwork.title==track.title && playerArtwork.artist==track.artist;
    if(!sameTrack){
        auto previous=playerArtwork.cover ? playerArtwork.cover : playerArtwork.previousCover.lock();
        playerArtwork={track.title,track.artist,track.videoId,{},{},{}};
        if(sameMetadata) playerArtwork.previousCover=previous;
    }
    if(!track.videoId.empty()) playerArtwork.videoId=track.videoId;
    if(cover && backdrop && cover!=playerArtwork.previousCover.lock() &&
       state.media.active && state.media.title==track.title &&
       (track.artist.empty() || state.media.artist.empty() || state.media.artist==track.artist)){
        playerArtwork.cover=cover;
        playerArtwork.backdrop=backdrop;
    }
}
void refreshPlayerArtwork(){
    const auto player=music::ui::state();
    updatePlayerArtwork(player.track,player.localArt);
}
int visibleApps(const View& v){return std::min(int(apps.size()),v.limit);}
float dockWidth(const View& v){return 62.f+docklayout::systemSpan(dockMetrics())+44.f*(visibleApps(v)+(int(apps.size())>v.limit))+v.progress*(wave ? 18.f : 0.f);}
RECT hitScreenRect(const View& v,int action){
    for(auto& hit:v.hits)
        if(hit.action==action)
            return {LONG(std::lround(v.frame.left+hit.rect.X*v.scale)),
                    LONG(std::lround(v.frame.top+hit.rect.Y*v.scale)),
                    LONG(std::lround(v.frame.left+(hit.rect.X+hit.rect.Width)*v.scale)),
                    LONG(std::lround(v.frame.top+(hit.rect.Y+hit.rect.Height)*v.scale))};
    return {};
}
LONG trayAnchorX(const View& view,LONG windowLeft,float pointerX){
    RECT hit=hitScreenRect(view,Tray);
    if(!IsRectEmpty(&hit))return hit.left+(hit.right-hit.left)/2;
    return windowLeft+LONG(std::lround(pointerX*view.scale));
}
// The dock button under the pointer owns the live preview. Leaving the button
// cancels a pending delay; an open popup keeps its own travel grace.
void trackDockPreview(View& v){
    if(v.kind!=Surface::Dock || !v.visible || v.morph<.999f || menuOpen || startMenuOpen){
        preview::left();return;
    }
    int index=v.hot-AppFirst;
    if(index<0 || index>=visibleApps(v) || apps[size_t(index)].windows.empty()){
        preview::left();return;
    }
    RECT anchor=hitScreenRect(v,v.hot);
    if(IsRectEmpty(&anchor)){preview::left();return;}
    auto& app=apps[size_t(index)];
    preview::hover(v.hwnd,app.key,app.label,app.icon,app.windows,anchor,v.scale);
}
void drawDock(Canvas& c,View& v,float morph){
    float w=v.width,h=v.height;
    float p=v.progress*morph;
    float x=10, middle=std::clamp(v.pointer,44.f,w-44), center=w*.5f;
    auto inward=[&](float at){return center+(at-center)*morph;};
    // Finish fading before adjacent icons converge on the same pixels.
    auto alphaAt=[&](float at){
        float d=std::min(1.f,std::abs(at-center)/center);
        return dockSmooth(std::clamp((morph-.62f+.15f*d)/.37f,0.f,1.f));
    };
    auto tone=[&](Ink color,float a){unsigned alpha=unsigned(std::clamp(a,0.f,1.f)*255.f+.5f);return (color&0x00ffffffu)|(alpha<<24);};
    auto place=[&](float at,float width){return inward(at+width*.5f)-width*.5f;};
    auto image=[&](Bitmap* bmp,float left,float top,float size,float a){
        if(!bmp || a<=.004f) return;
        if(a>=.996f){ c.g.DrawImage(bmp,left,top,size,size); return; }
        ColorMatrix matrix{}; matrix.m[0][0]=matrix.m[1][1]=matrix.m[2][2]=matrix.m[3][3]=a; matrix.m[4][4]=1;
        ImageAttributes attributes; attributes.SetColorMatrix(&matrix);
        c.g.DrawImage(bmp,RectF(left,top,size,size),0,0,float(bmp->GetWidth()),float(bmp->GetHeight()),UnitPixel,&attributes);
    };
    // Use one continuous outline. The flared feet curl inward as the two
    // ends meet, becoming the lower quadrants of the falling circle.
    const float open=dockSmooth(std::min(1.f,morph*2.f));
    const float radius=DockDropDiameter*.5f;
    const float bottom=h-5.f*(1-open);
    const float top=bottom-DockDropDiameter-(43.f-DockDropDiameter)*open;
    const float left=center-radius-(center-radius-10)*morph, right=w-left;
    const float corner=radius+(14.f-radius)*open;
    const float foot=radius-(radius+10)*open;
    const float depth=radius+(10-radius)*open;
    auto edge=[&](float xx){float d=(xx-middle)/85.f;return top-8*p*std::exp(-d*d);};
    GraphicsPath shape;
    constexpr float k=.55228475f;
    float arcLeft=left+corner,arcRight=right-corner;
    shape.StartFigure();
    shape.AddBezier(left+foot,bottom,left+foot*(1-k),bottom,left,bottom-depth*(1-k),left,bottom-depth);
    shape.AddLine(left,bottom-depth,left,edge(left)+corner);
    shape.AddBezier(left,edge(left)+corner,left,edge(left)+corner*(1-k),arcLeft-corner*k,edge(arcLeft),arcLeft,edge(arcLeft));
    if(p>.001f){
        for(float xx=arcLeft;xx<arcRight;xx+=3)shape.AddLine(xx,edge(xx),std::min(arcRight,xx+3),edge(std::min(arcRight,xx+3)));
    }else shape.AddLine(arcLeft,top,arcRight,top);
    shape.AddBezier(arcRight,edge(arcRight),arcRight+corner*k,edge(arcRight),right,edge(right)+corner*(1-k),right,edge(right)+corner);
    shape.AddLine(right,edge(right)+corner,right,bottom-depth);
    shape.AddBezier(right,bottom-depth,right,bottom-depth*(1-k),right-foot*(1-k),bottom,right-foot,bottom);
    shape.CloseFigure();
    SolidBrush bg{Color(shellBackground)};
    c.g.FillPath(&bg,&shape);
    if(open>0){Pen border(Color((unsigned(255*open)<<24)|(line&0xffffff)),1);c.g.DrawPath(&border,&shape);}
    if(morph<=.47f){v.hits.clear();return;}
    float cy=h-23;
    float startX=StartIconX,startDist=(v.pointer-startX)/53;
    float startZoom=wave?std::exp(-startDist*startDist)*p:0;
    float factor=1+startZoom*(10.f/24),logo=7.5f*factor;
    float startAlpha=alphaAt(startX),startCenter=inward(startX);
    for(int row=0;row<2;++row) for(int col=0;col<2;++col)
        c.box(startCenter+(-8.5f+col*9.5f)*factor,cy+(-8.5f+row*9.5f)*factor-3*startZoom,logo,logo,1.1f*factor,tone(white,startAlpha));
    v.hit(Start,10,0,43+6*startZoom,h); x=56+6*startZoom;
    for(int i=0;i<visibleApps(v);++i){
        float layout=x+21;
        float dist=(v.pointer-layout)/53; float zoom=wave ? std::exp(-dist*dist)*p : 0;
        float size=24+10*zoom; layout+=3*zoom;
        float iconCenter=inward(layout),a=alphaAt(layout);
        if(apps[i].icon) image(apps[i].icon.get(),iconCenter-size*.5f,cy-size*.5f-3*zoom,size,a);
        else c.glyph(0xe737,iconCenter-14,cy-14,28,28,21,tone(white,a));
        bool active=std::find(apps[i].windows.begin(),apps[i].windows.end(),front)!=apps[i].windows.end();
        if(!apps[i].windows.empty()) c.box(iconCenter-(active?8:3),h-4,active?16.f:6.f,3,1.5f,tone(active?white:0xff9d9d9d,a));
        v.hit(AppFirst+i,x,0,44+6*zoom,h); x+=44+6*zoom;
    }
    if(int(apps.size())>v.limit){
        float a=alphaAt(x+21);
        c.glyph(0xe712,place(x+21,42),cy-13,42,26,17,tone(white,a));
        v.hit(More,x,0,42,h); x+=44;
    }
    // Anchor the measured system controls to the right so they never drift
    // during magnification. Every hit box is the content plus DockHitPad;
    // adjacent groups keep a visible DockGap and stay HitGap apart.
    auto system=docklayout::layout(w,dockMetrics());
    float hitY=std::max(0.f,h-44),hitH=std::min(44.f,h);
    c.stroke(inward(system.separatorX),cy-10,inward(system.separatorX),cy+11,tone(line,alphaAt(system.separatorX)));
    float musicCenter=system.musicContent.center();
    drawCover(c,inward(musicCenter)-14,cy-14,28,alphaAt(musicCenter));
    v.hit(Music,system.music.x,hitY,system.music.w,hitH);
    float playCenter=system.playContent.center(),playAlpha=alphaAt(playCenter);
    if(state.media.playing){
        float pc=inward(playCenter);
        c.box(pc-4.1f,cy-5,3.1f,10,.6f,tone(white,playAlpha));
        c.box(pc+1.f,cy-5,3.1f,10,.6f,tone(white,playAlpha));
    }else{
        float pc=inward(playCenter);
        PointF points[]={{pc-4.5f,cy-6},{pc+4.5f,cy},{pc-4.5f,cy+6}};SolidBrush ink{Color(tone(white,playAlpha))};c.g.FillPolygon(&ink,points,3);
    }
    v.hit(Toggle,system.play.x,hitY,system.play.w,hitH);
    c.glyph(0xe70e,place(system.trayContent.x,system.trayContent.w),cy-12,system.trayContent.w,24,10,tone(white,alphaAt(system.trayContent.center())));
    v.hit(Tray,system.tray.x,hitY,system.tray.w,hitH);
    for(int i=0;i<3;++i){
        auto icon=system.quickIcons[i];
        const float a=alphaAt(icon.center()),cx=inward(icon.center());
        const auto& s=state.controls;
        if(i==0)statusIcons::network(c,s,cx,cy,tone(white,a));
        else if(i==1)c.glyph(statusIcons::speaker(s.volume,s.muted),cx-icon.w/2,cy-11,icon.w,22.f,14.f,
                            tone(s.volume<0?muted:white,a));
        else statusIcons::battery(c,s.battery,cx,cy,tone(white,a),tone(shellBackground,a));
    }
    v.hit(Quick,system.quick.x,hitY,system.quick.w,hitH);
    {
        float clockCenter=system.clockContent.center(),a=alphaAt(clockCenter);
        c.text(timeText(),place(system.clockContent.x,system.clockContent.w),cy-16,system.clockContent.w,19,13,tone(white,a),true,true);
        c.text(timeText(true),place(system.clockContent.x,system.clockContent.w),cy+1,system.clockContent.w,16,11,tone(white,a),false,true);
    }
    v.hit(Clock,system.clock.x,hitY,system.clock.w,hitH);
    c.glyph(0xea8f,place(system.bellContent.x,system.bellContent.w),cy-12,system.bellContent.w,system.bellContent.w,15,tone(white,alphaAt(system.bellContent.center())));
    v.hit(Bell,system.bell.x,hitY,system.bell.w,hitH);
    c.stroke(inward(system.desktopContent.center()),cy-10,inward(system.desktopContent.center()),cy+11,tone(line,alphaAt(system.desktopContent.center())));
    v.hit(Desktop,system.desktop.x,hitY,system.desktop.w,hitH);
    if(morph<.999f || v.slide<.999f) v.hits.clear();
}
std::wstring elapsed(double sec){
    int n=int(std::clamp(sec,0.,359999.)); wchar_t s[20]; swprintf_s(s,L"%d:%02d",n/60,n%60);return s;
}
bool warmActive();bool focusActive();
const BrightnessInfo* brightnessInfoForView(const View& v){
    auto found=state.controls.brightnessInfo.find(v.device);
    return found==state.controls.brightnessInfo.end()?nullptr:&found->second;
}
std::wstring displayNameForView(const View& v){
    if(auto info=brightnessInfoForView(v); info && !info->name.empty())return info->name;
    constexpr wchar_t prefix[]=L"\\\\.\\DISPLAY";
    if(v.device.rfind(prefix,0)==0){
        wchar_t* end{};
        long value=std::wcstol(v.device.c_str()+(std::size(prefix)-1),&end,10);
        if(value>0 && value<100)return L"Display "+std::to_wstring(value);
    }
    return L"Display";
}
bool displayDimForView(const View& v){
    if(auto info=brightnessInfoForView(v))return info->dim;
    return false;
}
int brightnessForView(const View& v){
    auto& s=state.controls;
    // The display being configured uses its fresh per-view reading; opening
    // Controls resets it, so a cached value cannot be presented as current.
    if(v.device==s.brightnessSource)return v.brightness;
    auto found=s.brightnessByDisplay.find(v.device);
    if(found!=s.brightnessByDisplay.end())return found->second;
    if(v.brightness>=0)return v.brightness;
    return -1;
}
int brightnessSliderValue(float y,bool fromTop){
    return int(std::lround(std::clamp((130.f+(fromTop?islandControlsY:0)-y)/120.f,0.f,1.f)*100.f));
}
int brightnessBarValue(float x,float width){
    return int(std::lround(std::clamp((x-21.f)/std::max(1.f,width-42.f),0.f,1.f)*100.f));
}
void drawControls(Canvas& c,View& v,float dx,float dy){
    auto transform=c.g.Save();c.g.TranslateTransform(dx,dy);
    auto& s=state.controls;
    int shownBrightness=brightnessForView(v);
    auto slider=[&](float x,int value,wchar_t symbol,int action){
        float y=10,barH=120; GraphicsPath shape; roundPath(shape,x,y,56,barH,17);
        if(action==Brightness && value<0){
            // Do not draw a full-height slider that cannot move. This is a
            // disabled state, not a live control with an empty track.
            c.box(x,y,56,44,12,0xff161616);
            c.glyph(symbol,x+8,y+7,20,22,13,0xff626266);
            c.text(brightnessInfoForView(v)?L"None":L"…",x+27,y+7,27,22,9.2f,muted,false,true);
            return;
        }
        c.box(x,y,56,barH,17,tile);
        float filled=barH*std::max(0,value)/100;
        auto saved=c.g.Save(); c.g.SetClip(&shape,CombineModeIntersect);
        c.box(x,y+barH-filled,56,filled,0,white); c.g.Restore(saved);
        c.text(action==Brightness?brightnessLabel(value,displayDimForView(v)):percent(value),x+2,y+5,52,19,9.8f,filled>107?black:white,true,true);
        c.glyph(symbol,x,y+88,56,29,18,filled>20?black:white); if(value>=0) v.hit(action,x+dx,y+dy,56,barH);
    };
    slider(12,v.pressed==Brightness && v.sliderPreview>=0 && shownBrightness>=0?v.sliderPreview:shownBrightness,0xe706,Brightness);
    const int level=v.pressed==Volume && v.sliderPreview>=0 && s.volume>=0?v.sliderPreview:s.volume;
    slider(76,level,statusIcons::speaker(level,s.muted),Volume);
    const bool panelFeedback=v.kind==Surface::Panel && !feedback.empty() && GetTickCount64()<messageUntil;
    c.text(panelFeedback?feedback:displayNameForView(v),12,127,367,10,8.5f,panelFeedback?0xffcba8ff:muted,false,true);
    auto control=[&](int i,const wchar_t* title,std::wstring sub,wchar_t symbol,bool on,int action,Ink iconBg=0xff373737){
        float x=140.f+(i%3)*82,y=10.f+(i/3)*64;
        c.box(x,y,75,56,16,on?(action==Night?0xff50381e:blue):tile);
        c.box(x+7,y+6,23,23,12,on?(action==Night?0xffff9b16:accent):iconBg);
        if(action==Battery)statusIcons::battery(c,s.battery,x+18.5f,y+17.5f,white,iconBg);
        else c.glyph(symbol,x+7,y+6,23,23,13);
        c.text(title,x+9,y+27,65,15,11.5f,white,true);
        c.text(sub,x+9,y+39,65,15,11.1f,on?0xff97b9da:muted);
        v.hit(action,x+dx,y+dy,75,56);
    };
    auto status=[](int value){return value<0?L"Settings":value?L"On":L"Off";};
    control(0,L"Wi-Fi",status(s.wifi),0xe701,s.wifi==1,Wifi);
    control(1,L"Bluetooth",status(s.bluetooth),0xe702,s.bluetooth==1,Bluetooth);
    control(2,L"Night light",warmActive()?L"On":L"Off",0xe708,warmActive(),Night);
    control(3,L"Focus",focusActive()?L"On":L"Off",0xee79,focusActive(),Focus);
    control(4,L"Mute",s.volume<0?L"Settings":s.muted?L"Muted":L"Sound on",statusIcons::speaker(s.volume,s.muted),false,Mute);
    const int battery=statusIcons::percent(s.battery);
    auto label=battery>=0 ? percent(battery) : L"Power";
    control(5,label.c_str(),statusIcons::powerLabel(s.battery),0,false,Battery,0xff104321);
    c.box(12,138,367,33,12,tile);
    if(os::supportsPowerModes()){
        const wchar_t* modes[]={L"Battery",L"Balanced",L"Performance"};
        for(int i=0;i<3;++i){
            float x=15.f+i*121;
            if(s.power==i) c.box(x,141,116,26,10,white);
            c.text(modes[i],x,140,116,28,11.3f,s.power==i?black:muted,true,true);
            v.hit(Mode0+i,x+dx,138+dy,120,33);
        }
    }else{
        // Power modes are a Windows 11 API. Show one honest line instead of
        // three buttons that can only fail when clicked.
        c.text(L"Power mode needs Windows 11",21,138,349,33,10.5f,muted,false,true);
    }
    c.g.Restore(transform);
}
#include "cards.inl"
#include "card-actions.inl"
bool warmActive(){return nightWindow!=nullptr;}bool focusActive(){return deadline!=0;}
void drawBanner(Canvas& c,const content::Notice& n,float y){
    auto &v=*activeIsland;float x=(v.width-400)/2;
    if(y>0)c.box(x+12,y,376,54,17,tile);
    if(n.logo)c.g.DrawImage(n.logo.get(),x+25,y+13,35.f,35.f);
    else {c.box(x+25,y+13,35,35,18,0xff353539);c.glyph(0xea8f,x+25,y+13,35,35,17);}
    c.text(n.title,x+74,y+8,288,25,16,white,true);
    c.text(n.detail,x+74,y+32,292,21,13,muted);
    for(int i=0;i<3;++i)c.box(x+373,y+18+i*7,3,3,1.5f,muted);
    // The banner body opens the notification; the dots still lead to the full list.
    v.hit(NoticeBannerOpen,x+8,y,352,58);
    v.hit(Bell,x+365,y+8,22,42);
}
// The island's tab row is the public statement of the page order. The player
// lives in the existing Network slot; the harness asserts this array directly
// so a later rename or reorder cannot quietly move it.
struct IslandTab { wchar_t icon; int action; };
constexpr IslandTab islandTabs[]={{0xe8d6,Music},{0xe774,Network},{0xea8f,Bell},{0xe8b7,Files},{0xe77f,Clipboard},
                                  {0xf0e2,Start},{0xe9e9,ControlsTab},{0xe712,Tray},{0xe7f6,Audio},{0xe713,Options}};
void drawIsland(Canvas& c){
    auto& v=*activeIsland; float w=v.width,h=v.height;
    if(v.hint){
        c.box(0,0,w,h,std::min(3.f,h*.5f),shellBackground);
        // A six-pixel dark strip is invisible on most wallpapers. Give the
        // hover target a small, quiet handle so a secondary display's strip can
        // be discovered before the 800 ms reveal. The strip is also the click
        // path when automatic hover is turned off.
        c.box(w*.5f-28,0,56,2,1,0xff6e6e73);
        v.hit(OpenIsland,0,0,w,h);
        return;
    }
    // Layout once at rest. The final outline is applied after all children
    // have painted, including artwork with its own nested clip.
    c.g.Clear(Color(shellBackground));
    if(!v.goal){
        if(bannerShown(v) && !bannerQueue.empty())drawBanner(c,bannerQueue.front(),0);
        return;
    }
    if(page==Page::Music && backdrop){
        drawBackdrop(c,backdrop.get(),RectF(0,0,w,166));
    }
    for(int i=0;i<int(std::size(islandTabs));++i){
        float x=(w-224)/2+i*22.f+(i==9?4.f:0.f);
        bool active=i==int(page);
        if(i==9)c.stroke(x-3,3,x-3,14,line);
        c.glyph(islandTabs[i].icon,x,0,22,17,13,active?white:0xff8e8e93);
        if(i==7 && content::recording())c.box(x+15,1,6,6,3,0xfff34a56);
        v.hit(TabFirst+i,x,0,22,20);
    }
    if(controlsTab)drawControls(c,v,(w-383)/2,islandControlsY);
    else drawCard(c);
    if(bannerShown(v) && !bannerQueue.empty())drawBanner(c,bannerQueue.front(),fullHeight()-3);
}
void drawPanel(Canvas& c){
    auto& v=panel; float w=v.width,h=v.height;
    c.box(0,0,w,h,18,line); c.box(1,1,w-2,h-2,17,shellBackground);
    if(isSettings){
        c.text(L"Island settings",20,11,170,30,18,white,true);
        c.text(EDGE_ISLAND_VERSION,174,19,82,20,9.5f,muted,false,true);
        c.glyph(0xe711,w-44,10,31,30,14,muted); v.hit(ClosePanel,w-48,6,40,38);
        auto rows=settingsRows();
        for(int i=0;i<7;++i){
            auto& row=rows[i];float y=46.f+i*33;
            c.text(row.label,21,y,220,29,13); c.box(w-61,y+6,38,19,10,row.value?white:line);
            c.box(w-58+(row.value?18:0),y+9,13,13,7,row.value?black:muted);
            v.hit(HoverOption+i,12,y,w-24,31);
        }
        auto folderRow=[&](const wchar_t* label,const content::Path& folder,int action,float y){
            c.box(12,y,w-24,32,10,tile);
            c.text(label,21,y+1,104,30,12);
            c.text(folderLabel(folder),126,y+1,w-126-70,30,10,muted);
            c.text(L"Change",w-66,y+1,48,30,9,muted);
            v.hit(action,12,y,w-24,32);
        };
        int shownBrightness=brightnessForView(v);
        if(v.pressed==BrightnessBar && v.sliderPreview>=0 && shownBrightness>=0)shownBrightness=v.sliderPreview;
        c.text(L"Brightness",21,280,76,20,12,white);
        c.text(displayNameForView(v),99,280,w-99-85,20,9.5f,muted);
        c.text(brightnessLabel(shownBrightness,displayDimForView(v)),w-101,280,80,20,10,muted,false,true);
        c.box(21,306,w-42,12,6,tile);
        if(shownBrightness>=0){
            c.box(21,306,(w-42)*shownBrightness/100,12,6,white);
            v.hit(BrightnessBar,12,294,w-24,34);
        }
        c.stroke(18,328,w-18,328,line);
        folderRow(L"Screenshots",content::screenshotFolder(),ScreenshotFolderOption,334);
        folderRow(L"Videos",content::videoFolder(),VideoFolderOption,370);
        c.stroke(18,410,w-18,410,line);
        c.text(L"Allowed apps",21,416,200,28,13);c.text(L"Choose",w-66,416,50,28,9,muted);
        v.hit(AllowedAppsOption,12,414,w-24,31);
        const bool showingFeedback=!feedback.empty() && GetTickCount64()<messageUntil;
        c.text(text::truncate(showingFeedback?feedback:instruments::suppressionStatus(),w-42,9,false),21,446,w-42,18,9,showingFeedback?0xffcba8ff:muted);
        c.stroke(18,468,w-18,468,line);
        c.glyph(0xe790,17,476,25,25,15); c.text(L"Windows taskbar settings",51,474,224,28,13);
        c.glyph(0xe8a7,w-43,477,24,22,12,muted); v.hit(TaskbarOption,12,471,w-24,36);
        return;
    }
    drawControls(c,v,0,0);
}
// The island layer is opaque. Average each 2x2 block directly so that
// supersampled text stays sharp without a second full GDI+ filter pass.
void resolveIslandLayer(const Ink* src,Ink* dst,SIZE size){
    const int stride=size.cx*2;
    for(int y=0;y<size.cy;++y,src+=stride*2){
        for(int x=0;x<stride;x+=2){
            const Ink a=src[x],b=src[x+1],c=src[x+stride],d=src[x+stride+1];
            constexpr Ink rb=0x00ff00ff,g=0xff00;
            *dst++=0xff000000 | ((((a&rb)+(b&rb)+(c&rb)+(d&rb)+0x20002)>>2)&rb)
                              | ((((a&g)+(b&g)+(c&g)+(d&g)+0x200)>>2)&g);
        }
    }
}
void paintSurface(View& v,SIZE size,BYTE* pixels,float offsetY=0){
    float s=v.scale;

        Bitmap image(size.cx,size.cy,size.cx*4,PixelFormat32bppPARGB,static_cast<BYTE*>(pixels));
        // During motion use native-resolution antialiasing. Supersampling
        // every transparent pixel of a moving dock costs several ms at 1x.
        const bool movingDock=v.kind==Surface::Dock &&
            (v.phase!=DockPhase::Idle || v.morph==0 || v.progress>0 || v.started);
        const bool islandPage=v.kind==Surface::Island && !v.hint;
        // At higher DPIs the card already has enough device pixels for native
        // antialiasing. Avoid delaying its first frame with a fourfold raster.
        int samples=s<(islandPage?1.25f:1.75f) && !movingDock?2:1;
        std::unique_ptr<Bitmap> hi;
        std::vector<Ink> layer;
        if(samples==2 && islandPage){
            layer.resize(size_t(size.cx)*size.cy*4);
            hi=std::make_unique<Bitmap>(size.cx*2,size.cy*2,size.cx*8,PixelFormat32bppPARGB,reinterpret_cast<BYTE*>(layer.data()));
        }else if(samples>1)hi=std::make_unique<Bitmap>(size.cx*samples,size.cy*samples,PixelFormat32bppPARGB);
        if(hi && hi->GetLastStatus()!=Ok){hi.reset();samples=1;}
        {
        Graphics g(hi?hi.get():&image);g.Clear(Color(0));g.SetPageUnit(UnitPixel);g.ScaleTransform(s*samples,s*samples);
        if(offsetY)g.TranslateTransform(0,offsetY/s);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetCompositingQuality(islandPage?CompositingQualityHighSpeed:CompositingQualityHighQuality);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetInterpolationMode(islandPage?InterpolationModeBilinear:movingDock?InterpolationModeHighQualityBilinear:InterpolationModeHighQualityBicubic);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        Canvas c{g}; v.hits.clear();
        View* savedActive=activeIsland;
        if(v.kind==Surface::Island)activeIsland=&v;
        if(v.kind==Surface::Dock) drawDock(c,v,v.morph);
        else if(v.kind==Surface::Island) drawIsland(c); else drawPanel(c);
        activeIsland=savedActive;
        }
        if(hi && islandPage)resolveIslandLayer(layer.data(),reinterpret_cast<Ink*>(pixels),size);
        else if(hi){Graphics output(&image);output.SetCompositingMode(CompositingModeSourceCopy);output.SetPixelOffsetMode(PixelOffsetModeHalf);
            output.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            output.DrawImage(hi.get(),Rect(0,0,size.cx,size.cy),0,0,size.cx*samples,size.cy*samples,UnitPixel);}
    }
#include "island-frames.inl"
void showEdgeOverlay(HWND window){
    // WS_EX_TOPMOST can remain set after an overlay falls below another app.
    // Reassert its z-order on reveal while leaving keyboard focus alone.
    SetWindowPos(window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW);
}
LONG settingsPanelTop(const View* owner,LONG height){
    const auto& work=panel.screen.rcWork;
    const float anchor=!owner?460.f:owner->frames.pending && owner->frames.tab<0?islandHintHeight:owner->height;
    const LONG wanted=work.top+LONG(std::ceil(anchor*(owner?owner->scale:panel.scale)))+5;
    return std::clamp(wanted,work.top+5,std::max(work.top+5,work.bottom-height-5));
}
void render(View& v,double animationTime){
    if(!v.hwnd || !v.visible) return;
    if(v.kind==Surface::Island && v.fullscreen) return;
    if(v.kind==Surface::Dock && v.fullscreen && startDock!=&v)return;
    Page savedPage=page;bool savedControls=controlsTab;
    if(v.kind==Surface::Island){page=Page(v.pageIndex);controlsTab=v.controlsPage;}
    auto restorePage=[&]{page=savedPage;controlsTab=savedControls;};
    if(v.kind==Surface::Dock){ v.width=dockWidth(v); v.height=DockHeight; }
    if(v.kind==Surface::Island){
        if(v.hint){
            v.width=islandHintWidth;v.height=islandHintHeight;
        }else if(v.goal || v.started || bannerShown(v)){
            if(!prepareIslandFrame(v,animationTime)){restorePage();return;}
        }
        if(!v.goal && !v.started && !bannerShown(v) && !v.hint){
            if(IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
            v.frames={};
            v.hits.clear();restorePage();return;
        }
    }
    if(v.kind==Surface::Panel){ v.width=isSettings?306.f:383.f; v.height=isSettings?510.f:182.f; }
    auto s=v.scale;
    SIZE size{LONG(std::ceil(v.width*s)),std::max(1L,LONG(std::ceil(v.height*s)))};
    auto& screen=v.screen.rcMonitor;
    auto& work=v.screen.rcWork;
    int cx=centerX(v);
    int bottom=replacement?screen.bottom:work.bottom;
    int left=cx-size.cx/2;
    if(v.kind==Surface::Dock)left=docklayout::leftFor(size.cx,work);
    POINT dst{left,bottom-size.cy};
    if(v.kind==Surface::Island) dst.y=work.top;
    if(v.kind==Surface::Panel){
        auto* ownerIsland=islandForDevice(panel.device);
        if(ownerIsland&&ownerIsland->device!=panel.device)ownerIsland=nullptr;
        dst.x=isSettings?cx-size.cx/2:std::clamp(int(cx+dock.width*s/2-size.cx),int(work.left),std::max(int(work.left),int(work.right-size.cx)));
        dst.y=isSettings?settingsPanelTop(ownerIsland,size.cy):bottom-int(49*s)-size.cy-6;
    }
    float offsetY=0;
    if(v.kind==Surface::Dock && v.slide<1){
        // Move the HWND by whole pixels and draw the fractional remainder
        // inside it so even the very first, slowest frames move smoothly.
        const float travel=screen.bottom-bottom+size.cy-(DockHeight-DockDropDiameter-5.f)*s;
        const float fall=(1.f-v.slide)*travel;
        dst.y+=LONG(fall);
        offsetY=fall-LONG(fall);
    }
    HDC dc=CreateCompatibleDC(nullptr); BITMAPINFO bi{};
    bi.bmiHeader={sizeof(BITMAPINFOHEADER),size.cx,-size.cy,1,32,BI_RGB};
    void* pixels{}; HBITMAP dib=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,nullptr,0);
    if(!pixels){ v.frameReady=false;DeleteDC(dc); restorePage(); return; }
    auto old=SelectObject(dc,dib);
    if(v.kind==Surface::Island && !v.hint)paintIslandFrame(v,size,static_cast<BYTE*>(pixels));
    else paintSurface(v,size,static_cast<BYTE*>(pixels),offsetY);
    POINT src{}; BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    v.frame={dst.x,dst.y,dst.x+size.cx,dst.y+size.cy};
    v.frameReady=UpdateLayeredWindow(v.hwnd,nullptr,&dst,&size,dc,&src,0,&blend,ULW_ALPHA)!=FALSE;
    SelectObject(dc,old); DeleteObject(dib); DeleteDC(dc);
    if(v.kind==Surface::Island && !IsWindowVisible(v.hwnd))showEdgeOverlay(v.hwnd);
    restorePage();
}
void renderDocks(){
    render(dock);
    for(auto& d:extraDocks) render(*d);
}
void renderIslands(){
    render(island);
    for(auto& i:extraIslands)render(*i);
}
void showExtraDocks(bool show){
    if(!show && startMenuOpen && startDock!=&dock)closeStartMenu();
    for(auto& d:extraDocks){
        if(!d->hwnd)continue;
        d->visible=true;
        if(show){
            d->slide=1.f;d->morph=1.f;d->slideGoal=true;d->phase=DockPhase::Idle;
            render(*d);
            if(!d->fullscreen && !IsWindowVisible(d->hwnd))showEdgeOverlay(d->hwnd);
            SetTimer(d->hwnd,DockWatch,50,nullptr);
        }else{
            KillTimer(d->hwnd,DockAutoHide);KillTimer(d->hwnd,DockWatch);
            d->autoHidden=false;d->slide=0;d->morph=0;d->slideGoal=false;d->phase=DockPhase::Idle;
            d->progress=0;d->goal=0;d->started=0;
            if(IsWindowVisible(d->hwnd))ShowWindow(d->hwnd,SW_HIDE);
        }
    }
}
bool docksReady(size_t displays){
    return dock.frameReady && displays==extraDocks.size()+1 &&
        std::all_of(extraDocks.begin(),extraDocks.end(),[](const auto& view){return view->frameReady;});
}
void syncDocks(){
    if(syncingDocks)return;
    syncingDocks=true;
    struct Entry {HMONITOR handle;MONITORINFOEXW info;};
    std::vector<Entry> monitors;
    bool enumerated=EnumDisplayMonitors(nullptr,nullptr,+[](HMONITOR handle,HDC,LPRECT,LPARAM data)->BOOL{
        MONITORINFOEXW info{sizeof(MONITORINFOEXW)};
        if(!GetMonitorInfoW(handle,reinterpret_cast<MONITORINFO*>(&info)))return FALSE;
        reinterpret_cast<std::vector<Entry>*>(data)->push_back({handle,info});
        return TRUE;
    },reinterpret_cast<LPARAM>(&monitors));
    for(auto it=extraDocks.begin();it!=extraDocks.end();){
        auto found=std::find_if(monitors.begin(),monitors.end(),[&](const Entry& m){
            return !(m.info.dwFlags&MONITORINFOF_PRIMARY) && m.info.szDevice==(*it)->device;
        });
        if(found==monitors.end()){
            if(startDock==(*it).get()) closeStartMenu();
            if((*it)->hwnd) DestroyWindow((*it)->hwnd);
            it=extraDocks.erase(it);
            continue;
        }
        auto& d=**it;
        assignDisplay(d,found->handle,found->info);
        ++it;
    }
    for(auto& m:monitors){
        if(m.info.dwFlags&MONITORINFOF_PRIMARY)continue;
        bool exists=std::any_of(extraDocks.begin(),extraDocks.end(),[&](auto& d){return d->device==m.info.szDevice;});
        if(exists)continue;
        auto d=std::make_unique<View>(Surface::Dock);
        assignDisplay(*d,m.handle,m.info);
        d->visible=true;d->progress=0.f;d->goal=0.f;
        DWORD ex=WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE;
        if(!CreateWindowExW(ex,L"EdgeIsland.Native",L"Edge Island Taskbar",WS_POPUP,0,0,1,1,nullptr,nullptr,instance,d.get()))continue;
        extraDocks.push_back(std::move(d));
        SetTimer(extraDocks.back()->hwnd,DockWatch,50,nullptr);
    }
    showExtraDocks(replacement);
    if(replacement && dock.hwnd && (!enumerated || !docksReady(monitors.size()))){
        restoreTaskbars();guarding=false;replacement=false;
        stopStartKeyHook();showExtraDocks(false);
        content::notice(L"Windows taskbar kept visible",L"Edge Island could not draw a dock on every display.");
    }
    syncingDocks=false;
    refreshFront();
}
bool anyIslandOpen(){
    if(island.goal==1)return true;
    for(auto& i:extraIslands)if(i->goal==1)return true;
    return false;
}
View* controlsIsland(){
    if(island.goal==1 && island.pageIndex==int(Page::Controls))return &island;
    for(auto& i:extraIslands)
        if(i->goal==1 && i->pageIndex==int(Page::Controls))return i.get();
    return nullptr;
}
void syncElapsed(){
    KillTimer(island.hwnd,Elapsed);
    auto showingMusic=[](const View& v){return v.goal==1 && v.pageIndex==int(Page::Music);};
    if(!state.media.active)return;
    if(showingMusic(island) || std::any_of(extraIslands.begin(),extraIslands.end(),
        [&](const auto& v){return showingMusic(*v);}))SetTimer(island.hwnd,Elapsed,1000,nullptr);
}
void syncIslands(){
    if(syncingIslands)return;
    syncingIslands=true;
    struct Entry {HMONITOR handle;MONITORINFOEXW info;};
    std::vector<Entry> monitors;
    EnumDisplayMonitors(nullptr,nullptr,+[](HMONITOR handle,HDC,LPRECT,LPARAM data)->BOOL{
        MONITORINFOEXW info{sizeof(MONITORINFOEXW)};
        if(GetMonitorInfoW(handle,reinterpret_cast<MONITORINFO*>(&info)))
            reinterpret_cast<std::vector<Entry>*>(data)->push_back({handle,info});
        return TRUE;
    },reinterpret_cast<LPARAM>(&monitors));
    auto destroyExtra=[&](std::unique_ptr<View>& view,bool displayGone){
        if(activeIsland==view.get()){activeIsland=&island;focusIsland(island);}
        if(bannerOwner==view.get())bannerOwner=&island;
        // A settings panel is how the user turns this feature back on; keep it when
        // only the setting removed the island. A physically removed display still
        // has to close its panel.
        if(panel.visible && panel.device==view->device && (displayGone || !isSettings))dismiss();
        if(view->hwnd)DestroyWindow(view->hwnd);
    };
    for(auto it=extraIslands.begin();it!=extraIslands.end();){
        auto found=std::find_if(monitors.begin(),monitors.end(),[&](const Entry& m){
            return !(m.info.dwFlags&MONITORINFOF_PRIMARY) && m.info.szDevice==(*it)->device;
        });
        if(!islandOnAllDisplays || found==monitors.end()){
            destroyExtra(*it,found==monitors.end());
            it=extraIslands.erase(it);
            continue;
        }
        auto& view=**it;
        assignDisplay(view,found->handle,found->info);
        ++it;
    }
    if(panel.visible && !panel.device.empty()){
        auto target=std::find_if(monitors.begin(),monitors.end(),[&](const Entry& m){
            return m.info.szDevice==panel.device;
        });
        if(target==monitors.end())dismiss();
        else{
            assignDisplay(panel,target->handle,target->info);
        }
    }
    if(islandOnAllDisplays){
        for(auto& m:monitors){
            if(m.info.dwFlags&MONITORINFOF_PRIMARY)continue;
            bool exists=std::any_of(extraIslands.begin(),extraIslands.end(),[&](auto& i){return i->device==m.info.szDevice;});
            if(exists)continue;
            auto view=std::make_unique<View>(Surface::Island);
            assignDisplay(*view,m.handle,m.info);
            view->visible=true;view->progress=0;view->goal=0;
            // Activation is decided by WM_MOUSEACTIVATE for the Music page, not
            // by a permanent no-activate style on secondary islands.
            DWORD ex=WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_TOPMOST;
            if(!CreateWindowExW(ex,L"EdgeIsland.Native",L"Edge Island Music",WS_POPUP,0,0,1,1,nullptr,nullptr,instance,view.get()))continue;
            extraIslands.push_back(std::move(view));
        }
    }
    syncingIslands=false;
    renderIslands();
    refreshFront();
}
void animate(View& v,float goal,bool changePage){
    if(!changePage && v.goal==goal && (v.progress==goal || v.started)) return;
    if(v.kind==Surface::Island && goal==0){
        if(v.playerPanePinned)music::ui::hidePaneForIsland(v.hwnd);
        v.playerPanePinned=false;
        v.openedFromEdge=false;
    }
    v.from=v.progress; v.goal=goal; v.started=1;
    if(v.kind==Surface::Dock)v.waveAt=frameTime();
    else{
        v.frames.pending=true;
        v.nextFrame=0;
        v.hint=false;
    }
}
void dismiss(){
    if(!panel.visible) return;
    if(panel.hwnd && GetCapture()==panel.hwnd)ReleaseCapture();
    panel.pressed=0;panel.sliderPreview=-1;panel.hot=0;panel.pointer=-1000;panel.hits.clear();
    panel.visible=false; ShowWindow(panel.hwnd,SW_HIDE);
    View* owner=islandForDevice(panel.device);
    if(owner && owner->device==panel.device && !owner->tracking) SetTimer(owner->hwnd,Collapse,240,nullptr);
}
void showPanel(bool settings,View& source){
    preview::dismiss();
    if(panel.visible && isSettings==settings){dismiss();return;}
    hideIslandHints();
    if(settings) reconcileStartup();
    View* ownerIsland=islandForDevice(source.device);
    if(ownerIsland&&ownerIsland->device!=source.device)ownerIsland=nullptr;
    isSettings=settings;
    assignDisplay(panel,source.monitor,source.screen,monitorScale(source.monitor),source.frameMs);
    panel.brightness=-1;panel.pressed=0;panel.sliderPreview=-1;panel.pointer=-1000;panel.hot=0;
    panel.visible=true;
    // The settings panel owns brightness for its display too, not just Quick controls.
    setBrightnessTarget(panel.device);sendCommand(Command::Controls);
    if(settings&&ownerIsland) animate(*ownerIsland,1);
    render(panel); ShowWindow(panel.hwnd,SW_SHOW); SetForegroundWindow(panel.hwnd);
}
void applyPreference(int action){
    switch(action){
    case HoverOption:
        hoverOpen=!hoverOpen;savePref(L"TopEdgeHover",hoverOpen);
        if(!hoverOpen)hideIslandHints();
        break;
    case WaveOption: wave=!wave; savePref(L"Magnify",wave); geometry(); syncDocks(); animate(dock,wave && dock.tracking?1.f:0.f); break;
    case TimeOption: clock24=!clock24; savePref(L"Clock24",clock24); geometry(); syncDocks(); break;
    case IslandAllOption:
        islandOnAllDisplays=!islandOnAllDisplays;savePref(L"IslandAllDisplays",islandOnAllDisplays);
        syncIslands();break;
    case SilenceOption:
        silenceWindowsToasts=!silenceWindowsToasts;saveToastPreferences();break;
    case StartupOption:{
        bool next=!startWithWindows;
        if(next?writeStartupEntry(true):removeStartupEntry()){
            startWithWindows=startupPreference=next;savePref(L"StartWithWindows",next);
            configureEarlyStart(next);
        }else cardFeedback(L"Windows blocked the sign-in setting");
        break;}
    }
    renderDocks(); renderIslands(); render(panel);
}
// WM_CONTEXTMENU carries screen coordinates while every other mouse message
// carries client coordinates. Only the pair (-1,-1) is the keyboard sentinel;
// a single -1 is a real coordinate on a monitor left of or above the primary.
bool keyboardContext(LPARAM lp){
    return GET_X_LPARAM(lp)==-1 && GET_Y_LPARAM(lp)==-1;
}
POINT contextClientPoint(HWND hwnd,LPARAM lp){
    POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
    if(!keyboardContext(lp))ScreenToClient(hwnd,&p);
    return p;
}
// Every surface's right-click resolves here. There is deliberately no island
// menu: an unclaimed surface returns None and the click ends there.
enum class ContextTarget { None, PowerUserMenu, AppMenu, NotificationMenu, ClearCaptureSlot };
ContextTarget contextTarget(Surface kind,int action,size_t appIndex,size_t appCount,bool captureSlot){
    if(kind==Surface::Dock){
        if(action==Start)return ContextTarget::PowerUserMenu;
        if(action>=AppFirst && appIndex<appCount)return ContextTarget::AppMenu;
        if(action==Bell || action==Clock)return ContextTarget::NotificationMenu;
        return ContextTarget::None;
    }
    if(kind==Surface::Island && captureSlot)return ContextTarget::ClearCaptureSlot;
    return ContextTarget::None;
}

// These two are not Action values; reusing 1/2 would collide with Start and
// Music and make the Music row open Windows settings.
constexpr int NotificationsPage=2001, WindowsNotificationSettings=2002;

// The tray icon opens this same menu, which is Exit's second home.
HMENU buildNotificationMenu(){
    HMENU m=CreatePopupMenu();
    AppendMenuW(m,MF_STRING,Options,L"Island settings");
    AppendMenuW(m,MF_STRING,Quick,L"Quick controls");
    AppendMenuW(m,MF_STRING,Music,L"Music");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,NotificationsPage,L"Edge Island notifications");
    AppendMenuW(m,MF_STRING,WindowsNotificationSettings,L"Windows notification settings");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,Quit,L"Exit Edge Island");
    return m;
}
// The page commands need an island on the display the menu was opened from;
// fall back to the primary island so the entry is never dead.
View* notificationMenuIsland(View& source){
    if(View* local=islandForDevice(source.device))return local;
    return island.hwnd?&island:nullptr;
}
// One tested mapping from every menu row to the action it performs.
enum class NotificationCommand { None, IslandSettings, QuickControls, Music, Notices, WindowsSettings, Exit };
NotificationCommand notificationCommand(int id){
    if(id==Options)return NotificationCommand::IslandSettings;
    if(id==Quick)return NotificationCommand::QuickControls;
    if(id==Music)return NotificationCommand::Music;
    if(id==NotificationsPage)return NotificationCommand::Notices;
    if(id==WindowsNotificationSettings)return NotificationCommand::WindowsSettings;
    if(id==Quit)return NotificationCommand::Exit;
    return NotificationCommand::None;
}
void showNotificationMenu(View& source){
    preview::dismiss();
    HMENU m=buildNotificationMenu();
    POINT p{};GetCursorPos(&p);SetForegroundWindow(source.hwnd);menuOpen=true;
    int id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,source.hwnd,nullptr);
    menuOpen=false;DestroyMenu(m);
    switch(notificationCommand(id)){
    case NotificationCommand::IslandSettings:invoke(source,Options,0,0);break;
    case NotificationCommand::QuickControls:invoke(source,Quick,0,0);break;
    case NotificationCommand::Music:
        if(View* target=notificationMenuIsland(source))invoke(*target,int(TabFirst)+int(Page::Network),0,0);
        break;
    case NotificationCommand::Notices:
        if(View* target=notificationMenuIsland(source))invoke(*target,int(TabFirst)+int(Page::Notices),0,0);
        break;
    case NotificationCommand::WindowsSettings:
        if(!openUri(L"ms-settings:notifications"))
            content::notice(L"Windows Settings didn't open",L"The notifications settings page is unavailable on this PC.");
        break;
    case NotificationCommand::Exit:invoke(source,Quit,0,0);break;
    case NotificationCommand::None:break;
    }
}
void showToastAllowMenu(){
    preview::dismiss();
    auto known=instruments::toastApps();
    if(known.empty()){cardFeedback(L"No app notifications seen yet");return;}
    HMENU m=CreatePopupMenu();
    for(int i=0;i<int(known.size());++i){
        bool allowed=allowedToastApps.count(known[i].id)!=0;
        AppendMenuW(m,MF_STRING|(allowed?MF_CHECKED:0),ToastAllowFirst+i,known[i].label.c_str());
    }
    POINT p{};GetCursorPos(&p);SetForegroundWindow(dock.hwnd);menuOpen=true;
    int id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,dock.hwnd,nullptr);
    menuOpen=false;DestroyMenu(m);
    if(id>=ToastAllowFirst && size_t(id-ToastAllowFirst)<known.size()){
        auto& app=known[id-ToastAllowFirst];
        if(!allowedToastApps.erase(app.id))allowedToastApps.insert(app.id);
        saveToastPreferences();render(panel);renderIslands();
    }
}
std::vector<DockApp> dockPins;
std::filesystem::path dockPinStorage;
bool dockPinsReady{};
void changeDockPin(const DockApp& app){
    if(!dockPinsReady || !toggleDockPin(dockPinStorage,dockPins,app)){
        content::notice(L"Taskbar pins could not be saved",L"Edge Island could not update its taskbar pins.");
        return;
    }
    apps=listApps(apps,dockPins);
    geometry();syncDocks();syncIslands();renderDocks();
}

POINT dockAppMenuAnchor(const View& source,size_t appIndex){
    // Use the resting slot, which is independent of pointer magnification.
    return {source.frame.left+LONG(std::lround((77.f+44.f*float(appIndex))*source.scale)),source.frame.top};
}

// Explorer locates Win+X from the stock taskbar. Give Windows the painted
// Start position when creating our own popup, before the first frame.
enum class PowerItem : UINT {
    Apps=1, Mobility, Options, Events, System, Devices, Network, Disks, Management,
    Terminal, Admin, Tasks, Settings, Explorer, Search, Run, SignOut, Sleep,
    Shutdown, Restart, Desktop
};

POINT powerMenuAnchor(const View& v){
    return {v.frame.left+LONG(std::lround(StartIconX*v.scale)),
            v.frame.top-LONG(std::lround(5*v.scale))};
}

HMENU buildPowerMenu(){
    using I=PowerItem;
    HMENU menu=CreatePopupMenu(), power=CreatePopupMenu();
    if(!menu || !power){
        if(menu)DestroyMenu(menu);
        if(power)DestroyMenu(power);
        return nullptr;
    }
    auto add=[&](I id,const wchar_t* title){AppendMenuW(menu,MF_STRING,UINT(id),title);};
    add(I::Apps,L"Installed apps");
    add(I::Mobility,L"Mo&bility Center");
    add(I::Options,L"Power &Options");
    add(I::Events,L"Event &Viewer");
    add(I::System,L"S&ystem");
    add(I::Devices,L"Device &Manager");
    add(I::Network,L"Net&work Connections");
    add(I::Disks,L"Dis&k Management");
    add(I::Management,L"Computer Mana&gement");
    add(I::Terminal,L"Term&inal");
    add(I::Admin,L"Terminal (&Admin)");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    add(I::Tasks,L"&Task Manager");
    add(I::Settings,L"Setti&ngs");
    add(I::Explorer,L"File &Explorer");
    add(I::Search,L"&Search");
    add(I::Run,L"&Run");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(power,MF_STRING,UINT(I::SignOut),L"Sign &out");
    AppendMenuW(power,MF_STRING,UINT(I::Sleep),L"&Sleep");
    AppendMenuW(power,MF_STRING,UINT(I::Shutdown),L"Sh&ut down");
    AppendMenuW(power,MF_STRING,UINT(I::Restart),L"&Restart");
    AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(power),L"Sh&ut down or sign out");
    add(I::Desktop,L"&Desktop");
    return menu;
}

bool runPowerItem(PowerItem id){
    using I=PowerItem;
    auto tool=[](const wchar_t* name,bool admin=false){
        wchar_t dir[MAX_PATH]{};
        UINT size=GetSystemDirectoryW(dir,MAX_PATH);
        if(!size || size>=MAX_PATH)return false;
        auto path=std::filesystem::path(dir)/name;
        return INT_PTR(ShellExecuteW(nullptr,admin?L"runas":L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL))>32;
    };
    switch(id){
    case I::Apps:return openUri(L"ms-settings:appsfeatures");
    case I::Mobility:return tool(L"mblctr.exe");
    case I::Options:return openUri(L"ms-settings:powersleep");
    case I::Events:return tool(L"eventvwr.msc");
    case I::System:return openUri(L"ms-settings:about");
    case I::Devices:return tool(L"devmgmt.msc");
    case I::Network:return openUri(L"ms-settings:network-status");
    case I::Disks:return tool(L"diskmgmt.msc");
    case I::Management:return tool(L"compmgmt.msc");
    case I::Terminal:case I::Admin:{
        const bool admin=id==I::Admin;
        PWSTR local{};
        if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local)))return false;
        auto terminal=std::filesystem::path(local)/L"Microsoft\\WindowsApps\\wt.exe";
        CoTaskMemFree(local);
        if(GetFileAttributesW(terminal.c_str())==INVALID_FILE_ATTRIBUTES)
            return tool(L"WindowsPowerShell\\v1.0\\powershell.exe",admin);
        auto result=INT_PTR(ShellExecuteW(nullptr,admin?L"runas":L"open",terminal.c_str(),nullptr,nullptr,SW_SHOWNORMAL));
        return result>32 || GetLastError()==ERROR_CANCELLED;
    }
    case I::Tasks:return tool(L"taskmgr.exe");
    case I::Settings:return openUri(L"ms-settings:");
    case I::Explorer:shellKeys(VK_LWIN,'E');return true;
    case I::Search:shellKeys(VK_LWIN,'S');return true;
    case I::Run:shellKeys(VK_LWIN,'R');return true;
    case I::Desktop:shellKeys(VK_LWIN,'D');return true;
    case I::SignOut:return ExitWindowsEx(EWX_LOGOFF,0)!=FALSE;
    case I::Sleep:return systemPower(PowerAction::Sleep);
    case I::Shutdown:return systemPower(PowerAction::Shutdown);
    case I::Restart:return systemPower(PowerAction::Restart);
    }
    return false;
}

HWND powerMenuOwner{};
void openPowerMenu(const View& v){
    HMENU menu=buildPowerMenu();
    if(!menu)return;
    HWND owner=v.hwnd;
    HWND previous=GetForegroundWindow();
    POINT anchor=powerMenuAnchor(v);
    powerMenuOwner=owner;
    SetForegroundWindow(owner);
    UINT id=TrackPopupMenu(menu,TPM_CENTERALIGN|TPM_BOTTOMALIGN|TPM_RETURNCMD|TPM_RIGHTBUTTON,
                           anchor.x,anchor.y,0,owner,nullptr);
    DestroyMenu(menu);
    powerMenuOwner=nullptr;
    if(previous && previous!=owner && GetForegroundWindow()==owner && IsWindow(previous))
        SetForegroundWindow(previous);
    if(id && !runPowerItem(PowerItem(id)))
        content::notice(L"Start menu",L"Windows couldn't complete that command.");
}

void trayMenuApps(View& source){
    preview::dismiss();
    const auto menuApps=apps;
    HMENU m=CreatePopupMenu(); for(int i=visibleApps(source);i<int(menuApps.size());++i) AppendMenuW(m,MF_STRING,AppFirst+i,menuApps[i].label.c_str());
    const int visible=visibleApps(source), count=int(menuApps.size());
    HMENU pins=CreatePopupMenu();
    for(int i=visible;i<count;++i){
        std::wstring name=(menuApps[i].pinned?L"Unpin ":L"Pin ")+menuApps[i].label;
        for(size_t j=0;(j=name.find(L'&',j))!=name.npos;j+=2)name.insert(j,1,L'&');
        AppendMenuW(pins,MF_STRING,AppFirst+count+i,name.c_str());
    }
    AppendMenuW(m,MF_POPUP,UINT_PTR(pins),L"Manage Edge Island pins");
    POINT p; GetCursorPos(&p); HWND active=front; SetForegroundWindow(source.hwnd); menuOpen=true;
    int id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,source.hwnd,nullptr);
    menuOpen=false; DestroyMenu(m);
    if(id>=AppFirst+count && id<AppFirst+2*count){changeDockPin(menuApps[id-AppFirst-count]);return;}
    if(id>=AppFirst && size_t(id-AppFirst)<menuApps.size()){
        const auto& app=menuApps[id-AppFirst];
        if(!openApp(app,active))content::notice(L"App could not start",app.label+L" could not be opened.");
    }
}
void openPlayerPage(View& source){
    // A dock-only display (a secondary taskbar with no island of its own) still
    // opens the one player page on the main island, exactly like the bell menu.
    View* target=notificationMenuIsland(source);
    if(!target)target=&island;
    focusIsland(*target);
    selectPage(Page::Network);
}
void transportFeedback(View& v,const std::wstring& message){
    // A dock click that cannot act still has to answer visibly. Open that
    // display's island when there is one; otherwise use the shared notice
    // surface so a secondary dock's transport buttons never look dead.
    if(v.kind==Surface::Dock){
        View* target=islandForDevice(v.device);
        if(!target || target->fullscreen){content::notice(message);return;}
        focusIsland(*target);target->hint=false;target->reveal=false;animate(*target,1);
    }
    cardFeedback(message);
}
void invoke(View& v,int action,float x,float y){
    preview::dismiss();
    bool dockHasIsland=true;
    if(v.kind==Surface::Island)focusIsland(v);
    else if(v.kind==Surface::Dock){
        View* target=islandForDevice(v.device);
        dockHasIsland=target!=nullptr;
        if(target)focusIsland(*target);
    }
    // Bell now belongs to Windows' notification centre on a dock, so it must also
    // work on a secondary display that has no island of its own.
    bool islandPageAction=(action>=TabFirst && action<TabFirst+int(Page::Count)) ||
        action==Music || action==ControlsTab;
    if(v.kind==Surface::Dock && !dockHasIsland && islandPageAction && action!=Music)return;
    if(action>=TabFirst && action<TabFirst+int(Page::Count)){selectPage(Page(action-TabFirst));return;}
    if(action>=Palette){cardAction(action);return;}
    if(action>=AppFirst){
        if(size_t(action-AppFirst)<apps.size()){
            auto& app=apps[action-AppFirst];
            if(!openApp(app,GetForegroundWindow()))content::notice(L"App could not start",app.label+L" could not be opened.");
        }
        return;
    }
    RECT bounds{};GetWindowRect(v.hwnd,&bounds);
    bool fromTop=v.kind==Surface::Island;
    POINT anchor{(bounds.left+bounds.right)/2,fromTop?bounds.bottom+4:bounds.bottom-LONG(48*v.scale)};
    switch(action){
    case Start:
        if(v.kind==Surface::Dock){openStartMenu(v);break;}
        dismiss();closeTrayOverflow();showLauncher(v.hwnd,anchor,fromTop,apps);break;
    // The cover tile opens the player's one page, not a second player window.
    case Music:openPlayerPage(v);break;
    case ControlsTab:
        if(v.kind==Surface::Island)focusIsland(v);
        selectPage(Page::Controls);break;
    case OpenIsland:
        if(v.kind==Surface::Island){v.reveal=true;v.openedFromEdge=false;selectPage(Page(v.pageIndex));}
        break;
    case Toggle:
        if(state.media.active){
            if(state.media.canToggle)sendCommand(Command::PlayPause);
            else transportFeedback(v,L"This app does not offer play/pause");
        }else if(v.kind==Surface::Island)cardFeedback(L"No media is playing");
        else if(v.kind==Surface::Dock && !dockHasIsland)openPlayerPage(v);
        else selectPage(Page::Music);
        break;
    case Previous:
        if(state.media.active){
            if(state.media.canPrev)sendCommand(Command::Previous);
            else transportFeedback(v,L"Previous is not available");
        }else transportFeedback(v,L"No media is playing");
        break;
    case Next:
        if(state.media.active){
            if(state.media.canNext)sendCommand(Command::Next);
            else transportFeedback(v,L"Next is not available");
        }else transportFeedback(v,L"No media is playing");
        break;
    case Tray:
        closeLauncher();dismiss();
        anchor.x=trayAnchorX(v,bounds.left,x);
        showTrayOverflow(dock.hwnd,v.hwnd,anchor,fromTop,v.scale,recoveryAttempt);
        break;
    case Bell:
        // The dock's bell is Windows' notification centre, like the real taskbar.
        // Shift-click and the right-click menu keep Edge Island's own notices
        // discoverable without hiding them behind muscle memory.
        // GetAsyncKeyState, not GetKeyState: this window never takes focus, so
        // the thread's cached key state can be stale and wrongly route a plain
        // click to Notices instead of the centre.
        if(v.kind==Surface::Dock && !(GetAsyncKeyState(VK_SHIFT)&0x8000)){
            if(openNotificationCentre()==NoticeRoute::None)
                content::notice(L"Notification centre didn't open",L"Windows refused the shortcut and ms-actioncenter");
        }else selectPage(Page::Notices);
        break;
    case Clock:
        if(openNotificationCentre()==NoticeRoute::None)
            content::notice(L"Notification centre didn't open",L"Windows refused the shortcut and ms-actioncenter");
        break;
    case Desktop:shellKeys(VK_LWIN,'D');break;
    case Options:showPanel(true,v);break;
    case Quick:showPanel(false,v);break;
    case More:trayMenuApps(v);break;
    case Brightness:case BrightnessBar:case Volume:
        if(action==Brightness || action==BrightnessBar)setBrightnessTarget(v.device);
        sendCommand(action==Volume?Command::Volume:Command::Brightness,
            action==BrightnessBar?brightnessBarValue(x,v.width):brightnessSliderValue(y,fromTop));
        break;
    case Mute:sendCommand(Command::Mute);break;
    case Wifi:sendCommand(Command::Wifi);break;
    case Bluetooth:sendCommand(Command::Bluetooth);break;
    case Night:cardAction(NightToggle);break;
    case Focus:cardAction(FocusToggle);break;
    case Battery:cardAction(BatteryInfo);break;
    case Mode0:case Mode1:case Mode2:sendCommand(Command::Power,action-Mode0);break;
    case ClosePanel:dismiss();break;
    case HoverOption:case WaveOption:case TimeOption:case StartupOption:case IslandAllOption:case SilenceOption:applyPreference(action);break;
    case AllowedAppsOption:showToastAllowMenu();break;
    case ReplaceOption:{
        bool disabling=replacement;
        if(replacement){
            if(startMenuOpen && startDock!=&dock)closeStartMenu();
            restoreTaskbars();replacement=false;guarding=false;stopStartKeyHook();
        }else{
            prepareTrayOverflow();replacement=true;syncDocks();
            replacement=replacement && replaceTaskbars(recoveryAttempt);guarding=replacement;
            if(guarding)startStartKeyHook();
        }
        guardRetryAt=0;
        if(!disabling && !replacement)cardFeedback(L"Windows taskbar could not be hidden");
        else if(savePref(L"ReplaceTaskbar",replacement))
            cardFeedback(replacement?L"Windows taskbar replaced":L"Windows taskbar restored");
        showExtraDocks(replacement);
        SetTimer(dock.hwnd,LayoutChanged,420,nullptr);renderIslands();render(panel);break;
    }
    case TaskbarOption:
        if(!openUri(L"ms-settings:taskbar"))cardFeedback(L"Windows Settings could not open");
        break;
    case ScreenshotFolderOption:chooseCaptureFolder(true,v.hwnd);break;
    case VideoFolderOption:chooseCaptureFolder(false,v.hwnd);break;
    case Quit:PostQuitMessage(0);break;
    }
}
bool ownForeground(){
    HWND w=GetForegroundWindow(); if(!w) return false;
    wchar_t cls[100]{}; GetClassNameW(w,cls,100);
    return !wcsncmp(cls,L"EdgeIsland.",11);
}
int dockBottom(const View& v){auto& m=v.screen.rcMonitor;auto& w=v.screen.rcWork;return replacement?m.bottom:w.bottom;}
bool atDockEdge(const View& v,POINT pt){
    // Anywhere across the fully open taskbar's width on the bottom edge brings it back.
    int bottom=dockBottom(v), center=centerX(v);
    float taskbar=dockWidth(v)+(wave ? 18.f*(1.f-v.progress) : 0.f);
    int width=int(std::ceil(taskbar*v.scale));
    return pt.y>=bottom-2 && pt.y<=bottom && pt.x>=center-width/2 && pt.x<center+width/2;
}
bool overDockForKeep(const View& v,POINT pt){
    if(atDockEdge(v,pt)) return true;
    if(!v.slideGoal || !v.hwnd) return false;
    RECT r{}; return GetWindowRect(v.hwnd,&r) && PtInRect(&r,pt);
}
void resetDockInteraction(View& v){
    v.tracking=false;v.pressed=0;v.hot=0;v.pointer=-1000;
    v.pointerDirty=false;
    if(v.progress || v.started){v.progress=v.goal=0;v.started=0;}
}
void finishDockHide(View& v){
    if(GetCapture()==v.hwnd)ReleaseCapture();
    if(IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
    v.phase=DockPhase::Idle;
    v.slide=0;v.morph=0;
    resetDockInteraction(v);
}
void hideDockNow(View& v){
    v.slideGoal=false;
    finishDockHide(v);
}
float dockEase(float t){return 1-std::pow(1-t,3.f);}
void setDockPhase(View& v,DockPhase phase){
    v.phase=phase;
    v.phaseFrom=(phase==DockPhase::Collapse || phase==DockPhase::Expand)?v.morph:v.slide;
    v.phaseAt=frameTime();
}
void beginDockShow(View& v){
    if(v.slide<.999f){v.morph=0;setDockPhase(v,DockPhase::Rise);}
    else if(v.morph<.999f)setDockPhase(v,DockPhase::Expand);
    else v.phase=DockPhase::Idle;
}
void beginDockHide(View& v){
    if(v.slide<.999f){v.morph=0;setDockPhase(v,DockPhase::Drop);}
    else if(v.morph>.001f)setDockPhase(v,DockPhase::Collapse);
    else setDockPhase(v,DockPhase::Drop);
}
void showDock(View& v,bool show){
    if(!v.hwnd || (&v!=&dock && !replacement))return;
    bool visible=IsWindowVisible(v.hwnd);
    bool stable=show ? (v.slide>=.999f && v.morph>=.999f) : (v.slide<=.001f && v.morph<=.001f);
    bool moving=show ? (v.phase==DockPhase::Rise || v.phase==DockPhase::Expand)
                     : (v.phase==DockPhase::Collapse || v.phase==DockPhase::Drop);
    // A collapsing dock stays visible until the drop clears the screen.
    // Repeated auto-hide polls must not restart its clock.
    if(show==v.slideGoal && ((moving && visible) || (stable && show==visible))){
        if(!show && stable)finishDockHide(v);
        return;
    }
    if(show && !visible){
        v.slide=0;v.morph=0;v.phase=DockPhase::Idle;
        render(v);
        showEdgeOverlay(v.hwnd);
    }
    if(!show && !visible){
        v.slideGoal=false;v.slide=0;v.morph=0;v.phase=DockPhase::Idle;
        return;
    }
    if(!show && v.slide<=.001f && v.morph<=.001f){
        v.slideGoal=false;v.phase=DockPhase::Idle;
        finishDockHide(v);
        return;
    }
    v.slideGoal=show;
    if(show)beginDockShow(v);else beginDockHide(v);
}
void setDockAutoHide(View& v,bool on){
    if(&v!=&dock && !replacement){
        KillTimer(v.hwnd,DockAutoHide);
        v.autoHidden=false;
        if(IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
        v.slide=0;v.morph=0;v.slideGoal=false;v.phase=DockPhase::Idle;
        return;
    }
    if(!on){
        v.autoHidden=false;
        KillTimer(v.hwnd,DockAutoHide);
        if(&v==&dock && secondaryStartOpen()){
            if(v.fullscreen)hideDockNow(v);
            return;
        }
        showDock(v,true);
        return;
    }
    if(v.autoHidden)return;
    v.autoHidden=true;
    POINT pt{};GetCursorPos(&pt);
    bool keep=(startDock==&v)||powerMenuOwner==v.hwnd||trayOverflowActive(v.hwnd)||(!v.fullscreen && overDockForKeep(v,pt));
    showDock(v,keep);
    v.freeSince=GetTickCount64();
    if(&v==&dock)SetTimer(v.hwnd,DockAutoHide,50,nullptr);
}
void closeStartMenu(){
    closeLauncher();
    startMenuOpen=false;
    startDock=nullptr;
    if(fullscreen)hideDockNow(dock);
}
void revealDock(View& v){
    if(!v.hwnd || (&v!=&dock && !replacement))return;
    v.phase=DockPhase::Idle;
    v.slideGoal=true;
    v.slide=1.f;v.morph=1.f;
    render(v);
    showEdgeOverlay(v.hwnd);
}
void advanceDock(View& v,double now){
    float t=0;
    switch(v.phase){
    case DockPhase::Collapse:
        t=std::min(1.f,float(now-v.phaseAt)/float(DockCollapseMs));
        v.slide=1;
        v.morph=v.phaseFrom*(1-dockSmooth(t));
        if(t>=1){
            v.morph=0;
            if(v.slideGoal)setDockPhase(v,DockPhase::Expand);else setDockPhase(v,DockPhase::Drop);
        }
        break;
    case DockPhase::Drop:
        t=std::min(1.f,float(now-v.phaseAt)/float(DockDropMs));
        v.morph=0;
        v.slide=v.phaseFrom*(1-t*t);
        if(t>=1){
            v.slide=0;
            if(v.slideGoal)setDockPhase(v,DockPhase::Rise);
            else{v.phase=DockPhase::Idle;finishDockHide(v);}
        }
        break;
    case DockPhase::Rise:
        t=std::min(1.f,float(now-v.phaseAt)/float(DockRiseMs));
        v.morph=0;
        v.slide=v.phaseFrom+(1-v.phaseFrom)*dockEase(t);
        if(t>=1){
            v.slide=1;
            if(v.slideGoal)setDockPhase(v,DockPhase::Expand);else setDockPhase(v,DockPhase::Drop);
        }
        break;
    case DockPhase::Expand:
        t=std::min(1.f,float(now-v.phaseAt)/float(DockExpandMs));
        v.slide=1;
        v.morph=v.phaseFrom+(1-v.phaseFrom)*dockSmooth(t);
        if(t>=1){
            v.morph=1;
            if(v.slideGoal){v.phase=DockPhase::Idle;}
            else setDockPhase(v,DockPhase::Collapse);
        }
        break;
    case DockPhase::Idle:
        break;
    }
}

// Schedule only active docks. Keep deadlines on the monitor's cadence even
// when a paint is slow, skipping missed frames instead of replaying them.
double tickDock(View& v,double now){
    if(!v.hwnd || (!v.started && !v.pointerDirty && v.phase==DockPhase::Idle))return 0;
    if(now<v.nextFrame)return v.nextFrame;
    v.nextFrame=displayMetrics::nextFrame(v.nextFrame,now,v.frameMs);
    v.pointerDirty=false;
    if(v.started){
        float t=std::clamp(float((now-v.waveAt)/185.),0.f,1.f);
        v.progress=v.from+(v.goal-v.from)*dockEase(t);
        if(t>=1){v.progress=v.goal;v.started=0;}
    }
    if(v.phase!=DockPhase::Idle)advanceDock(v,now);
    if(IsWindowVisible(v.hwnd))render(v);
    return (v.started || v.phase!=DockPhase::Idle) ? v.nextFrame : 0;
}

double tickIsland(View& v,double now){
    if(!v.started || !v.hwnd || !v.visible || v.fullscreen)return 0;
    if(now<v.nextFrame)return v.nextFrame;
    v.nextFrame=displayMetrics::nextFrame(v.nextFrame,now,v.frameMs);
    render(v,now);
    if(panel.visible && isSettings && panel.device==v.device && panel.frameReady){
        // Only the anchor changed. Keep the panel's existing layered bitmap.
        const LONG top=settingsPanelTop(&v,panel.frame.bottom-panel.frame.top);
        if(top!=panel.frame.top && SetWindowPos(panel.hwnd,nullptr,panel.frame.left,top,0,0,
                SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE))
            OffsetRect(&panel.frame,0,top-panel.frame.top);
    }
    return v.started?v.nextFrame:0;
}
void runMessageLoop(){
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE|SYNCHRONIZE);
    MSG msg{};
    for(;;){
        double now=frameTime(), due=tickDock(dock,now);
        auto schedule=[&](double next){
            if(next && (!due || next<due))due=next;
        };
        for(auto& d:extraDocks)schedule(tickDock(*d,now));
        schedule(tickIsland(island,now));
        for(auto& i:extraIslands)schedule(tickIsland(*i,now));
        if(!due){
            if(GetMessageW(&msg,nullptr,0,0)<=0)break;
        }else if(!PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){
            double remaining=due-frameTime();
            if(remaining<=0)continue;
            LARGE_INTEGER delay{};delay.QuadPart=-std::max<LONGLONG>(1,LONGLONG(remaining*10000));
            bool armed=timer && SetWaitableTimer(timer,&delay,0,nullptr,nullptr,FALSE);
            MsgWaitForMultipleObjectsEx(armed?1:0,armed?&timer:nullptr,
                armed?INFINITE:DWORD(std::ceil(remaining)),QS_ALLINPUT,MWMO_INPUTAVAILABLE);
            continue;
        }
        if(msg.message==WM_QUIT)break;
        TranslateMessage(&msg);DispatchMessageW(&msg);
    }
    if(timer)CloseHandle(timer);
}
void autoHideDock(View& v){
    if(&v!=&dock && !replacement){hideDockNow(v);return;}
    if(powerMenuOwner==v.hwnd || trayOverflowActive(v.hwnd)){
        v.freeSince=GetTickCount64();
        if(!v.slideGoal)showDock(v,true);
        return;
    }
    POINT pt{};if(!GetCursorPos(&pt))return;
    if(&v!=&dock){
        HWND fg=GetForegroundWindow();
        wchar_t cls[100]{};if(fg)GetClassNameW(fg,cls,100);
        bool desktop=!fg || fg==GetShellWindow() || !wcscmp(cls,L"WorkerW") || !wcscmp(cls,L"Progman");
        bool ours=!desktop && !wcsncmp(cls,L"EdgeIsland.",11);
        bool covered=false;
        if(fg && !desktop && !ours && !IsZoomed(fg)){
            RECT r{};GetWindowRect(fg,&r);auto& b=v.screen.rcMonitor;
            covered=r.left<=b.left && r.right>=b.right && r.top<=b.top && r.bottom>=b.bottom;
        }
        bool on=fg && !desktop && !ours && MonitorFromWindow(fg,MONITOR_DEFAULTTONEAREST)==v.monitor;
        v.fullscreen=covered;
        if(covered && startDock!=&v){hideDockNow(v);return;}
        if(!on && !covered){
            v.autoHidden=false;
            v.freeSince=GetTickCount64();
            showDock(v,true);
            return;
        }
        v.autoHidden=true;
        if(!IsWindowVisible(v.hwnd)){
            if(startDock==&v || atDockEdge(v,pt)){
                v.freeSince=GetTickCount64();
                showDock(v,true);
            }
            return;
        }
        bool keep=(startDock==&v) || overDockForKeep(v,pt) || menuOpen || ownForeground();
        if(keep){v.freeSince=GetTickCount64();if(!v.slideGoal)showDock(v,true);}
        else if(GetTickCount64()-v.freeSince>420)showDock(v,false);
        return;
    }
    if(v.fullscreen && startDock!=&v){hideDockNow(v);return;}
    if(!IsWindowVisible(v.hwnd)){
        if(startDock==&v || atDockEdge(v,pt)){
            v.freeSince=GetTickCount64();
            showDock(v,true);
        }
        return;
    }
    bool keep=(startDock==&v) || overDockForKeep(v,pt) || menuOpen || ownForeground();
    if(keep){v.freeSince=GetTickCount64();if(!v.slideGoal)showDock(v,true);}
    else if(GetTickCount64()-v.freeSince>420)showDock(v,false);
}
bool coversPrimary(HWND fg,const wchar_t* cls){
    if(!fg || !cls || !wcsncmp(cls,L"EdgeIsland.",11) || IsZoomed(fg))return false;
    if(fg==GetShellWindow() || !wcscmp(cls,L"WorkerW") || !wcscmp(cls,L"Progman"))return false;
    RECT r{};if(!GetWindowRect(fg,&r))return false;
    auto& b=monitor.rcMonitor;
    return r.left<=b.left && r.right>=b.right && r.top<=b.top && r.bottom>=b.bottom;
}
bool foregroundCoversPrimary(){
    HWND fg=GetForegroundWindow();if(!fg)return false;
    wchar_t cls[100]{};GetClassNameW(fg,cls,100);
    return coversPrimary(fg,cls);
}
void closeIslandView(View& v){
    // The island's open state must not outlive its window: a hidden island that
    // still believes it is open refuses every later top-edge hover, and stale
    // tracking would skip the next TrackMouseEvent and never see the leave.
    if(v.hwnd && GetCapture()==v.hwnd)ReleaseCapture();
    v.tracking=false;v.pressed=0;v.hot=0;v.pointer=-1000;v.sliderPreview=-1;
    if(v.topHoverPending){v.topHoverPending=false;KillTimer(v.hwnd,TopHover);}
    if(v.playerPanePinned)music::ui::hidePaneForIsland(v.hwnd);
    v.hint=false;v.reveal=false;v.openedFromEdge=false;v.playerPanePinned=false;v.waitForEdgeLeave=false;
    v.started=0;v.goal=v.progress=0;
    v.frames={};
    v.hits.clear();
    if(v.kind==Surface::Island && IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
}
void hideIslandForFullscreen(View& v){
    closeIslandView(v);
    if(IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
}
void watchPrimaryCoverage(){
    HWND fg=GetForegroundWindow();if(!fg)return;
    wchar_t cls[100]{};GetClassNameW(fg,cls,100);
    bool ours=!wcsncmp(cls,L"EdgeIsland.",11);
    bool desktop=fg==GetShellWindow() || !wcscmp(cls,L"WorkerW") || !wcscmp(cls,L"Progman");
    // Poll the same rule that refreshFront applies. A dropped foreground event used
    // to leave the island suppressed by a stale full-screen flag forever, while the
    // taskbar recovered on its own timer.
    bool covered=coversPrimary(fg,cls);
    if(covered!=fullscreen){
        fullscreen=covered;island.fullscreen=covered;
        if(covered){hideIslandForFullscreen(island);if(panel.device==island.device)dismiss();}
        else if(island.progress>0 || bannerShown(island) || island.hint || island.reveal)render(island);
    }
    // Repair per-display suppression even if the foreground event was missed.
    for(auto& i:extraIslands){
        bool displayCovered=false;
        if(!ours && !desktop && !IsZoomed(fg)){
            RECT r{};if(GetWindowRect(fg,&r)){
                auto& b=i->screen.rcMonitor;
                displayCovered=r.left<=b.left && r.right>=b.right && r.top<=b.top && r.bottom>=b.bottom;
            }
        }
        if(displayCovered!=i->fullscreen){
            i->fullscreen=displayCovered;
            if(displayCovered){hideIslandForFullscreen(*i);if(panel.device==i->device)dismiss();}
            else render(*i);
        }
    }
    if(ours)return;
    if(desktop){dock.fullscreen=false;setDockAutoHide(dock,false);return;}
    if(IsZoomed(fg)){dock.fullscreen=false;return;}
    dock.fullscreen=covered;
    if(covered && startDock!=&dock){
        if(!dock.autoHidden){
            dock.autoHidden=true;
            SetTimer(dock.hwnd,DockAutoHide,50,nullptr);
        }
        hideDockNow(dock);
    }
}
void openStartMenu(View& source){
    preview::dismiss();
    // A second press of the Windows key or the dock's Start button closes it again.
    if(launcherOpen()){ closeStartMenu(); return; }
    // Re-read the current foreground before a secondary launcher can pin another dock.
    if(source.hwnd!=dock.hwnd)refreshFront();
    dismiss(); closeTrayOverflow();
    startMenuOpen=true;
    startDock=&source;
    // A secondary launcher must not pin the primary dock over a full-screen app.
    if(source.hwnd!=dock.hwnd && dock.fullscreen)hideDockNow(dock);
    // Start always brings its own dock fully on screen, including a secondary one.
    revealDock(source);
    // Keep the launcher clear of the visible dock instead of letting it overlap the bar.
    int bottom=dockBottom(source);
    int top=bottom-int(std::ceil(DockHeight*source.scale));
    POINT anchor{centerX(source),top-int(std::ceil(8.f*source.scale))};
    showLauncher(source.hwnd,anchor,false,apps);
    // A failed launcher creation must not pin the dock on screen.
    if(!launcherOpen()){ startMenuOpen=false; startDock=nullptr; if(source.fullscreen) hideDockNow(source); }
}
void refreshFront(){
    HWND current=GetForegroundWindow(); if(!current) return;
    wchar_t cls[100]{}; GetClassNameW(current,cls,100);
    if(!wcsncmp(cls,L"EdgeIsland.",11)){
        // One of our own windows is in front, so the user cannot be inside a
        // full-screen app. Clear a stale suppression instead of trusting the hook.
        for(auto& i:extraIslands)if(i->fullscreen){i->fullscreen=false;render(*i);}
        if(fullscreen){
            fullscreen=false;island.fullscreen=false;
            dock.fullscreen=false;
            renderIslands();
        }
        // A closing launcher still owns the foreground briefly; use the last real app
        // so Start over a full-screen window cannot leave the primary dock pinned.
        if(wcscmp(cls,L"EdgeIsland.Launcher") || launcherOpen() || !front)return;
        current=front;
        GetClassNameW(current,cls,100);
        if(!wcsncmp(cls,L"EdgeIsland.",11))return;
    }
    front=current;
    RECT r{}; GetWindowRect(current,&r);
    bool desktop= current==GetShellWindow() || wcscmp(cls,L"WorkerW")==0 || wcscmp(cls,L"Progman")==0;
    auto covers=[&](const MONITORINFOEXW& s){
        auto& b=s.rcMonitor;
        return r.left<=b.left && r.right>=b.right && r.top<=b.top && r.bottom>=b.bottom;
    };
    bool full= !IsZoomed(current) && !desktop && covers(monitor);
    dock.fullscreen=full;island.fullscreen=full;
    if(full!=fullscreen){
        fullscreen=full;
        // Full screen gets the display immediately; Start keeps the dock up until its launcher closes.
        if(!primaryStartOpen()){ if(!full && desktop && !secondaryStartOpen()) showDock(dock,true); else hideDockNow(dock); }
        if(full)hideIslandForFullscreen(island);
        else{
            bool islandShown=island.progress>0 || bannerShown(island) || island.hint || island.reveal;
            if(islandShown) showEdgeOverlay(island.hwnd);
            else ShowWindow(island.hwnd,SW_HIDE);
        }
        if(full && panel.device==island.device) dismiss(); syncElapsed(); if(!full) renderIslands();
    }
    // Full-screen state is per display. A full-screen app on the primary must not
    // suppress the island on a secondary, and vice versa.
    for(auto& i:extraIslands){
        bool covered=!IsZoomed(current) && !desktop && covers(i->screen);
        if(covered!=i->fullscreen){
            i->fullscreen=covered;
            if(covered)hideIslandForFullscreen(*i);
            else render(*i);
        }
    }
    // An app owns the screen: tuck each dock away until the pointer finds its bottom edge.
    setDockAutoHide(dock,!desktop);
    if(!replacement){
        showExtraDocks(false);
    }else{
        for(auto& d:extraDocks){
            bool on=MonitorFromWindow(current,MONITOR_DEFAULTTONEAREST)==d->monitor;
            d->fullscreen=!IsZoomed(current) && !desktop && covers(d->screen);
            setDockAutoHide(*d,(on || d->fullscreen) && !desktop);
            if(d->fullscreen && startDock!=d.get()) hideDockNow(*d);
        }
    }
    render(dock);
}
void CALLBACK onForeground(HWINEVENTHOOK,DWORD,HWND window,LONG,LONG,DWORD,DWORD){
    if(dock.hwnd) PostMessageW(dock.hwnd,ForegroundChanged,reinterpret_cast<WPARAM>(window),0);
}
enum class StartKeyAction { Pass, Hold, ReplayChord, Open };
StartKeyAction routeStartKey(StartKeyState& keys, WORD key, bool down, bool otherModifier){
    const bool win=key==VK_LWIN || key==VK_RWIN;
    if(key==keys.blockedSecond){
        if(!down)keys.blockedSecond=0;
        return StartKeyAction::Hold;
    }
    if(win && key==keys.pending){
        if(down)return StartKeyAction::Hold;
        const bool chord=keys.chord;
        keys.pending=0;
        keys.chord=false;
        return chord?StartKeyAction::Hold:StartKeyAction::Open;
    }
    if(down && keys.pending && !keys.chord){
        keys.chord=true;
        return StartKeyAction::ReplayChord;
    }
    if(win && down && !keys.pending && !otherModifier){
        keys.pending=key;
        return StartKeyAction::Hold;
    }
    return StartKeyAction::Pass;
}
LRESULT CALLBACK onStartKey(int code,WPARAM message,LPARAM data){
    if(code!=HC_ACTION)return CallNextHookEx(nullptr,code,message,data);
    const auto& info=*reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
    if(info.flags & LLKHF_INJECTED)return CallNextHookEx(nullptr,code,message,data);
    const bool down=message==WM_KEYDOWN || message==WM_SYSKEYDOWN;
    const WORD key=WORD(info.vkCode);
    bool otherModifier=false;
    if(down && !startKeys.pending && (key==VK_LWIN || key==VK_RWIN)){
        for(int modifier : {VK_CONTROL,VK_MENU,VK_SHIFT,VK_LWIN,VK_RWIN})
            otherModifier|=(GetAsyncKeyState(modifier)&0x8000)!=0;
    }
    switch(routeStartKey(startKeys,key,down,otherModifier)){
    case StartKeyAction::Hold:
        return 1;
    case StartKeyAction::Open:
        if(dock.hwnd)PostMessageW(dock.hwnd,StartKey,0,0);
        return 1;
    case StartKeyAction::ReplayChord:{
        // Only shortcuts need replay. Keeping a lone Win tap out of the
        // input stream entirely avoids relying on an injected menu mask.
        INPUT input[2]{};
        input[0].type=INPUT_KEYBOARD;
        input[0].ki.wVk=startKeys.pending;
        input[0].ki.dwFlags=KEYEVENTF_EXTENDEDKEY;
        input[1].type=INPUT_KEYBOARD;
        input[1].ki.wVk=key;
        input[1].ki.wScan=WORD(info.scanCode);
        if(info.flags&LLKHF_EXTENDED)input[1].ki.dwFlags=KEYEVENTF_EXTENDEDKEY;
        const UINT inserted=SendInput(ARRAYSIZE(input),input,sizeof(INPUT));
        if(inserted) startKeys={};
        if(inserted==ARRAYSIZE(input))return 1;
        if(!inserted && (key==VK_LWIN || key==VK_RWIN)){
            startKeys.blockedSecond=key;
            return 1;
        }
        break;
    }
    case StartKeyAction::Pass:
        break;
    }
    return CallNextHookEx(nullptr,code,message,data);
}
void runStartKey(){
    MSG msg{};
    // Create this thread's message queue before the main thread can post to it.
    PeekMessageW(&msg,nullptr,WM_USER,WM_USER,PM_NOREMOVE);
    startKeyThreadId=GetCurrentThreadId();
    HHOOK hook=SetWindowsHookExW(WH_KEYBOARD_LL,onStartKey,instance,0);
    SetEvent(startKeyReady);
    if(!hook && dock.hwnd)PostMessageW(dock.hwnd,StartKeyFailed,0,0);
    while(GetMessageW(&msg,nullptr,0,0)>0){
        if(msg.message==StartKeyReset){startKeys={};}
    }
    if(hook)UnhookWindowsHookEx(hook);
}
void startStartKeyHook(){
    if(startKeyThread.joinable())return;
    startKeyReady=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(!startKeyReady)return;
    startKeys={};
    try{startKeyThread=std::thread(runStartKey);}
    catch(...){CloseHandle(startKeyReady);startKeyReady=nullptr;return;}
    // Do not continue until the hook thread's queue and thread id are ready.
    WaitForSingleObject(startKeyReady,INFINITE);
}
void stopStartKeyHook(){
    if(startKeyThreadId){PostThreadMessageW(startKeyThreadId,WM_QUIT,0,0);startKeyThreadId=0;}
    if(startKeyThread.joinable())startKeyThread.join();
    if(startKeyReady){CloseHandle(startKeyReady);startKeyReady=nullptr;}
}
bool topCenter(const View& v,POINT pt){
    // Use the display's work area so a top-docked taskbar or a notch reserve does
    // not turn the trigger into a strip hidden underneath it. The four-pixel
    // band leaves room for a display whose virtual top is offset by a few pixels.
    int opened=int(std::ceil(islandOpenWidth*v.scale));
    int left=centerX(v)-opened/2;
    int top=v.screen.rcWork.top;
    return pt.y>=top && pt.y<=top+3 && pt.x>=left && pt.x<left+opened;
}
bool hintBand(const View& v,POINT pt){
    int width=int(std::ceil(islandHintWidth*v.scale));
    int top=v.screen.rcWork.top;
    int bottom=top+int(std::ceil(islandHintHeight*v.scale));
    int left=centerX(v)-width/2;
    return pt.y>=top && pt.y<bottom && pt.x>=left && pt.x<left+width;
}
bool topHoverTarget(const View& v,POINT pt){return topCenter(v,pt) || (v.hint && hintBand(v,pt));}
View* islandAtPoint(POINT pt){
    // A point exactly on a monitor's top boundary can still be rejected by
    // MonitorFromPoint. The monitor rectangles are authoritative for a top-edge
    // hover, so test them first and only use the monitor handle as a fallback.
    if(PtInRect(&island.screen.rcMonitor,pt))return &island;
    for(auto& i:extraIslands)if(PtInRect(&i->screen.rcMonitor,pt))return i.get();
    HMONITOR handle=MonitorFromPoint(pt,MONITOR_DEFAULTTONEAREST);
    if(!handle)return nullptr;
    if(island.monitor==handle)return &island;
    for(auto& i:extraIslands)if(i->monitor==handle)return i.get();
    return nullptr;
}
View* islandForDevice(const std::wstring& device){
    if(island.device==device)return &island;
    for(auto& i:extraIslands)if(i->device==device)return i.get();
    return nullptr;
}
void hideIslandHint(View& v){
    // Clear the pending hold even if the strip has already been painted away;
    // otherwise a later TopHover timer could still expand a page the user left.
    if(v.topHoverPending){v.topHoverPending=false;KillTimer(v.hwnd,TopHover);}
    if(!v.hint)return;
    v.hint=false;
    if(!v.progress && !bannerShown(v)){
        if(IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
        v.hits.clear();
    }else render(v);
}
void hideIslandHints(){
    hideIslandHint(island);
    for(auto& i:extraIslands)hideIslandHint(*i);
}
void checkTopEdge(POINT pt){
    // Revalidate the cached primary coverage on the edge tick as well; the foreground
    // hook is best-effort, and a stale true here disables top hover completely.
    if(fullscreen && !foregroundCoversPrimary()){fullscreen=false;island.fullscreen=false;}
    if(modalCard || menuOpen){
        hideIslandHints();return;
    }
    if(bannerShowing && bannerQueue.empty()){bannerShowing=false;KillTimer(island.hwnd,BannerTimeout);}
    View* target=islandAtPoint(pt);
    auto examine=[&](View& v){
        if(v.fullscreen){hideIslandHint(v);return;}
        if(v.playerPanePinned){
            if(music::ui::paneKeepsIslandOpen())return;
            v.playerPanePinned=false;
            if(v.goal && !v.tracking)SetTimer(v.hwnd,Collapse,200,nullptr);
        }
        bool onThisDisplay=target==&v;
        if(v.waitForEdgeLeave){
            if(onThisDisplay && topHoverTarget(v,pt))return;
            v.waitForEdgeLeave=false;
        }
        if(!onThisDisplay){hideIslandHint(v);return;}
        // A notice owns its display's strip until its banner finishes.
        if(bannerShown(v) && !v.goal)return;
        // A hidden island must not keep stale open/hint state; recover it when
        // the pointer next visits its display.
        if(!v.started && !IsWindowVisible(v.hwnd) && (v.goal || v.hint || v.topHoverPending)){
            v.started=0;v.goal=v.progress=0;v.hint=v.reveal=false;
            v.frames={};
        }
        if(!topHoverTarget(v,pt)){
            if(v.topHoverPending){v.topHoverPending=false;KillTimer(v.hwnd,TopHover);}
            hideIslandHint(v);
            if(v.goal && !v.tracking && !v.pressed && !typingCity && !startingDrag && !(panel.visible && isSettings)){
                RECT bounds{};GetWindowRect(v.hwnd,&bounds);
                // Do not cancel while the reveal animation is still growing the
                // window out from under the pointer; only close a fully opened island.
                if(v.openedFromEdge && !v.started && v.progress>=.99f && !PtInRect(&bounds,pt)){v.openedFromEdge=false;animate(v,0);}
            }
            return;
        }
        if(v.started && !v.goal){
            if(hoverOpen){animate(v,1);v.openedFromEdge=true;}
            return;
        }
        if(!hoverOpen){
            // Turning automatic hover off must not make the other island pages
            // unreachable: approaching the top still reveals the quiet strip,
            // and clicking it opens the island immediately.
            if(!v.goal && !v.hint){v.hint=true;v.reveal=false;render(v);}
            return;
        }
        if(v.goal)return;
        if(!v.topHoverPending){
            v.topHoverPending=true;v.hint=true;v.reveal=false;
            render(v);SetTimer(v.hwnd,TopHover,TopHoverDelay,nullptr);
        }
    };
    examine(island);
    for(auto& i:extraIslands)examine(*i);
}
void movePlaylistThumb(View& v,float y){
    if(v.playlistCount<=v.rollerSlots || v.rollerHeight<=v.thumbHeight)return;
    const float fraction=std::clamp((y-v.thumbGrip-v.rollerTop)/(v.rollerHeight-v.thumbHeight),0.f,1.f);
    const int target=int(std::lround(fraction*(v.playlistCount-1)));
    if(music::ui::scroll(target-music::ui::state().selected))render(v);
}

void playlistMenu(View& v,const music::Playlist& row,POINT point){
    using music::ui::PlaylistEdit;
    const auto id=row.id;
    const auto player=music::ui::state();
    const auto& rows=player.library.lists();
    auto found=std::find_if(rows.begin(),rows.end(),[&](const auto& p){return p.id==id;});
    if(found==rows.end())return;
    const int index=int(found-rows.begin());
    const bool pinned=index<player.pinnedCount;
    HMENU menu=CreatePopupMenu();
    if(!menu)return;
    enum { Pin=1,Up,Down,Archive,ViewArchive };
    if(!player.showingArchive){
        AppendMenuW(menu,MF_STRING,Pin,pinned?L"Unpin playlist":L"Pin to top");
        const int first=pinned?0:player.pinnedCount;
        const int last=pinned?player.pinnedCount:int(rows.size());
        AppendMenuW(menu,MF_STRING|(index==first?MF_GRAYED:0),Up,L"Move up");
        AppendMenuW(menu,MF_STRING|(index+1==last?MF_GRAYED:0),Down,L"Move down");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    }
    AppendMenuW(menu,MF_STRING,Archive,player.showingArchive?L"Restore playlist":L"Archive playlist");
    if(player.archivedCount)AppendMenuW(menu,MF_STRING,ViewArchive,player.showingArchive?L"Back to playlists":L"View archive");
    menuOpen=true;
    const int choice=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,point.x,point.y,0,v.hwnd,nullptr);
    DestroyMenu(menu);menuOpen=false;
    if(choice==Pin)music::ui::editPlaylist(id,pinned?PlaylistEdit::Unpin:PlaylistEdit::Pin);
    if(choice==Archive)music::ui::editPlaylist(id,player.showingArchive?PlaylistEdit::Restore:PlaylistEdit::Archive);
    if(choice==ViewArchive)music::ui::toggleArchive();
    if(choice==Up || choice==Down){
        const int target=index+(choice==Up?-1:1);
        if(target>=0 && target<int(rows.size()))music::ui::editPlaylist(id,PlaylistEdit::Move,rows[target].id);
    }
    v.hot=v.playerFocus=0;settleMusicDragHover();renderIslands();
}

void cancelPlaylistMove(View& v){
    KillTimer(v.hwnd,PlaylistScrollTimer);
    v.moveFrom=v.moveTo=-1;
    v.moveTarget.clear();
    v.pressedPlaylistId.clear();
    v.pressed=0;
    if(GetCapture()==v.hwnd)ReleaseCapture();
    settleMusicDragHover();render(v);
}

void previewPlaylistMove(View& v,float y,bool timer=false){
    if(!playlistHandle(v.pressed) || v.pressedPlaylistId.empty())return;
    const auto p=music::ui::state();
    const auto& rows=p.library.lists();
    if(p.showingArchive || v.pageIndex!=int(Page::Network) || !v.playlistCount ||
       int(rows.size())!=v.playlistCount){cancelPlaylistMove(v);return;}
    if(v.moveFrom<0){
        if(std::abs(y-pressPoint.y/v.scale)<4.f)return;
        const auto from=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.id==v.pressedPlaylistId;});
        if(from==rows.end()){cancelPlaylistMove(v);return;}
        v.moveFrom=int(from-rows.begin());
        v.hot=0;
        KillTimer(v.hwnd,Collapse);
    }
    if(v.moveFrom>=int(rows.size()) || rows[v.moveFrom].id!=v.pressedPlaylistId){cancelPlaylistMove(v);return;}
    const bool pinned=v.moveFrom<p.pinnedCount;
    const int first=pinned?0:p.pinnedCount, last=(pinned?p.pinnedCount:int(rows.size()))-1;
    v.moveY=y;
    int slot=0;
    float nearest=FLT_MAX;
    for(const auto& h:v.hits)if(h.action>=PlayerRowFirst){
        const float d=std::abs(y-h.rect.Y-h.rect.Height*.5f);
        if(d<nearest){nearest=d;slot=h.action-PlayerRowFirst-v.drawnSelection;}
    }
    const int direction=y<v.rollerTop+12?-1:y>v.rollerTop+v.rollerHeight-12?1:0;
    int target=std::clamp(p.selected+slot,first,last);
    if(direction && target+direction>=first && target+direction<=last){
        if(timer && music::ui::scroll(direction))target+=direction;
        if(!timer)SetTimer(v.hwnd,PlaylistScrollTimer,195,nullptr);
    }else KillTimer(v.hwnd,PlaylistScrollTimer);
    if(target!=v.moveTo){
        v.moveTo=target;v.moveTarget=rows[target].id;
        render(v);
    }
    SetCursor(LoadCursor(nullptr,IDC_SIZENS));
}

bool playerKey(View& v,WPARAM key){
    const auto player=music::ui::state();
    std::vector<int> actions;
    for(const auto& h:v.hits){
        if((h.action<PlayerPrevious && h.action!=PlayerArchive) || h.action==PlayerScrollbar)continue;
        if(downloadAction(h.action) && h.action!=PlayerDownloadFirst+2)continue;
        const int action=h.action>=PlayerRowFirst?PlayerRowFirst:h.action;
        if(std::find(actions.begin(),actions.end(),action)==actions.end())actions.push_back(action);
    }
    if(actions.empty())return false;
    const auto focus=std::find(actions.begin(),actions.end(),v.playerFocus);
    if(key==VK_TAB){
        const bool backwards=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        int index=focus==actions.end()?(backwards?0:-1):int(focus-actions.begin());
        const int size=int(actions.size());
        v.playerFocus=actions[(index+(backwards?-1:1)+size)%size];
    }else if((!v.playerFocus || v.playerFocus==PlayerRowFirst || downloadAction(v.playerFocus)) && v.playlistCount>0){
        if(key==VK_RETURN || key==VK_SPACE){
            if(downloadAction(v.playerFocus)){cardAction(v.playerFocus);return true;}
            music::ui::playIndex(player.selected);
        }
        else{
            int delta;
            switch(key){
            case VK_UP:delta=-1;break;case VK_DOWN:delta=1;break;
            case VK_PRIOR:delta=-v.rollerSlots;break;case VK_NEXT:delta=v.rollerSlots;break;
            case VK_HOME:delta=-player.selected;break;case VK_END:delta=v.playlistCount-1-player.selected;break;
            default:return false;
            }
            music::ui::scroll(delta);
        }
        if(!downloadAction(v.playerFocus))v.playerFocus=PlayerRowFirst;
    }else if(focus!=actions.end() && (v.playerFocus==PlayerVolume || v.playerFocus==PlayerSeek)){
        if(key!=VK_LEFT && key!=VK_RIGHT)return false;
        const int direction=key==VK_RIGHT?1:-1;
        if(v.playerFocus==PlayerVolume)music::ui::setVolume(std::clamp(player.flags.volume+5*direction,0,100));
        else if(player.track.duration>0)music::ui::seek((player.track.position+direction*5)/player.track.duration);
    }else if(focus!=actions.end() && (key==VK_SPACE || key==VK_RETURN))cardAction(v.playerFocus);
    else return false;
    render(v);return true;
}

void playerContextMenu(View& v,POINT screenPoint){
    const auto p=music::ui::state();
    const auto playlists=v.drawnPlaylists;
    HMENU menu=CreatePopupMenu();
    if(!menu)return;
    const auto add=[&](int action,const std::wstring& label){
        AppendMenuW(menu,MF_STRING,UINT_PTR(action),label.c_str());
    };
    enum { VolumeDown=1,VolumeUp,SeekBack,SeekAhead };
    std::vector<int> added;
    for(const auto& h:v.hits){
        const int id=h.action;
        if((id<PlayerPrevious && id!=PlayerArchive) || id==PlayerScrollbar || std::find(added.begin(),added.end(),id)!=added.end())continue;
        added.push_back(id);
        if(id>=PlayerRowFirst){
            const int index=id-PlayerRowFirst;
            if(index>=int(p.library.lists().size()))continue;
            std::wstring title=p.library.lists()[index].title;
            for(size_t i=0;(i=title.find(L'&',i))!=title.npos;i+=2)title.insert(i,1,L'&');
            add(id,L"Play "+title);
        }else if(downloadAction(id)){
            const auto& row=playlists[id-PlayerDownloadFirst];
            if(!row.id.empty())add(id,playerControlLabel(id,p)+L" — "+row.title);
        }else if(id==PlayerVolume){
            add(VolumeDown,L"Volume down 5%");add(VolumeUp,L"Volume up 5%");
        }else if(id==PlayerSeek){
            add(SeekBack,L"Back 5 seconds");add(SeekAhead,L"Forward 5 seconds");
        }else add(id,playerControlLabel(id,p));
    }
    if(std::find(added.begin(),added.end(),DownloadLocation)==added.end())
        add(DownloadLocation,playerControlLabel(DownloadLocation,p));
    menuOpen=true;
    const int chosen=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,screenPoint.x,screenPoint.y,0,v.hwnd,nullptr);
    DestroyMenu(menu);menuOpen=false;
    if(!chosen)return;
    const auto now=music::ui::state();
    if(chosen==VolumeDown || chosen==VolumeUp)music::ui::setVolume(std::clamp(now.flags.volume+(chosen==VolumeUp?5:-5),0,100));
    else if(chosen==SeekBack || chosen==SeekAhead){
        if(now.track.duration>0)music::ui::seek((now.track.position+(chosen==SeekAhead?5:-5))/now.track.duration);
    }else if(downloadAction(chosen)){
        manageDownload(v,playlists[chosen-PlayerDownloadFirst]);
        render(v);
    }else if(chosen==DownloadLocation){
        downloadCommand(v,chosen);renderIslands();
    }else if(chosen>=PlayerRowFirst){
        const auto& wanted=p.library.lists()[chosen-PlayerRowFirst].id;
        const auto& rows=now.library.lists();
        const auto row=std::find_if(rows.begin(),rows.end(),[&](const auto& r){return r.id==wanted;});
        if(row!=rows.end() && v.playlistCount)music::ui::playIndex(int(row-rows.begin()));
    }else if(std::any_of(v.hits.begin(),v.hits.end(),[&](const Hit& h){return h.action==chosen;}))cardAction(chosen);
}

void armMinute(){
    SYSTEMTIME t;GetLocalTime(&t);
    SetTimer(dock.hwnd,Minute,60000-t.wSecond*1000-t.wMilliseconds+40,nullptr);
}
LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){
    auto* v=reinterpret_cast<View*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if(msg==WM_NCCREATE){
        v=static_cast<View*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(v)); v->hwnd=hwnd;
    }
    if(!v) return DefWindowProcW(hwnd,msg,wp,lp);
    if(auto result=popup::handle(msg,wp,lp,v->scale))return *result;
    if(shellMessage && msg==shellMessage){
        if(wp==HSHELL_WINDOWCREATED || wp==HSHELL_WINDOWDESTROYED || wp==HSHELL_WINDOWREPLACED)
            SetTimer(hwnd,AppsChanged,200,nullptr);
        return 0;
    }
    if(taskbarCreated && msg==taskbarCreated && v==&dock){
        refreshTaskbarGuard();
        Shell_NotifyIconW(NIM_ADD,&trayIcon);
        RegisterShellHookWindow(dock.hwnd);
        SetTimer(hwnd,AppsChanged,200,nullptr);
        return 0;
    }
    float x=GET_X_LPARAM(lp)/v->scale,y=GET_Y_LPARAM(lp)/v->scale;
    switch(msg){
    case StartKey:{
        if(replacement && guarding){
            const HMONITOR display=MonitorFromWindow(GetForegroundWindow(),MONITOR_DEFAULTTOPRIMARY);
            const auto source=std::find_if(extraDocks.begin(),extraDocks.end(),
                [display](const auto& d){return d->monitor==display;});
            openStartMenu(source==extraDocks.end()?dock:**source);
        }
        return 0;
    }
    case StartKeyFailed:content::notice(L"Start key not replaced",L"Windows blocked Edge Island's keyboard hook");return 0;
    case LauncherClosed:
        // Ignore a close posted by the previous Start session when a newer one is open.
        if(launcherOpen()) return 0;
        startMenuOpen=false;
        startDock=nullptr;
        if(fullscreen) hideDockNow(dock);
        refreshFront();
        return 0;
    case WM_WTSSESSION_CHANGE:
        if(v==&dock && (wp==WTS_SESSION_UNLOCK || wp==WTS_CONSOLE_CONNECT)){
            refreshTaskbarGuard();
            SetTimer(hwnd,LayoutChanged,30,nullptr);
        }
        if(v==&dock && startKeyThreadId && (wp==WTS_SESSION_LOCK || wp==WTS_SESSION_UNLOCK || wp==WTS_SESSION_LOGOFF || wp==WTS_CONSOLE_DISCONNECT || wp==WTS_CONSOLE_CONNECT))
            PostThreadMessageW(startKeyThreadId,StartKeyReset,0,0);
        return 0;
    // The Music page is keyboard-navigable after an explicit click. Every other
    // island surface keeps the old no-activate behaviour, so hovering the bar
    // never steals focus from the app behind it.
    case WM_MOUSEACTIVATE:{
        bool musicTab=false;
        if(v->kind==Surface::Island && v->goal==1){
            POINT pt{}; GetCursorPos(&pt); ScreenToClient(v->hwnd,&pt);
            const float tabX=(v->width-224.f)*.5f;
            musicTab=pt.y>=0 && pt.y<=20 &&
                     ((pt.x>=tabX && pt.x<tabX+22) || (pt.x>=tabX+22 && pt.x<tabX+44));
        }
        return (v->kind==Surface::Panel ||
                (v->kind==Surface::Island && v->goal==1 &&
                 (v->pageIndex==int(Page::Network) || (v==&island && page==Page::Network) || musicTab)))
               ? MA_ACTIVATE : MA_NOACTIVATE;
    }
        case WM_CHAR:if(v->kind==Surface::Island){focusIsland(*v);if(typingCity){cityKey(wchar_t(wp));return 0;}}break;
    case WM_MOUSEWHEEL:
        if(v->kind==Surface::Island){focusIsland(*v);}
        if(v->kind==Surface::Island && v->goal==1){
            if(page==Page::Music && musicDrag==MusicDrag::None && musicVolumeEnabled()){
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd,&pt);
                int action=v->at(pt.x/v->scale,pt.y/v->scale);
                if(action==MusicVolume || action==MusicMute){
                    v->wheelRemainder+=GET_WHEEL_DELTA_WPARAM(wp);
                    const int steps=v->wheelRemainder/WHEEL_DELTA;
                    v->wheelRemainder%=WHEEL_DELTA;
                    if(steps)changeMusicVolume(state.media.volume.level+2*steps);
                }
                return 0;
            }
            if(playlistHandle(v->pressed))return 0;
            int delta=GET_WHEEL_DELTA_WPARAM(wp)>0?-1:1;
            if(page==Page::Clips)clipOffset+=delta;else if(page==Page::Notices)noticeOffset+=delta;
            else if(page==Page::Shelf)shelfIndex+=delta;else if(page==Page::Network){
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};ScreenToClient(hwnd,&pt);
                if(!v->playlistCount || pt.y/v->scale<v->rollerTop || pt.y/v->scale>v->rollerTop+v->rollerHeight)return 0;
                v->wheelRemainder-=GET_WHEEL_DELTA_WPARAM(wp);
                const int steps=v->wheelRemainder/WHEEL_DELTA;
                v->wheelRemainder%=WHEEL_DELTA;
                if(steps && music::ui::scroll(steps)){v->hot=None;render(*v);}
                return 0;
            }
            renderIslands();}return 0;
    case music::PaneModeMessage:{
        auto& pane=music::runtime::pane();
        if(v->kind!=Surface::Island || !music::isPaneIsland(hwnd) || !pane.visible()){
            if(wp)music::ui::restoreVideo();
            return 0;
        }
        if(wp){
            if(!v->goal || !IsWindowVisible(hwnd)){music::ui::restoreVideo();return 0;}
            pane.floatVideo(int(wp)-1);
            if(!pane.floating()) music::ui::restoreVideo();
            if(pane.floating()){
                v->playerPanePinned=false;
                closeIslandView(*v);
                updateCardTimer();
            }
        }else if(pane.floating()){
            focusIsland(*v);
            v->playerPanePinned=true;
            v->openedFromEdge=true;
            v->hint=v->reveal=false;
            v->started=0;
            v->goal=v->progress=1;
            selectPage(Page::Network);
            pane.dockVideo();
            music::runtime::showPane();
        }else music::ui::requestVideo(hwnd);
        return 0;}
    case music::local::ReturnMessage:
        focusIsland(*v);
        v->openedFromEdge=true;
        v->hint=v->reveal=false;
        v->started=0;
        v->goal=v->progress=1;
        selectPage(Page::Network);
        render(*v);return 0;
    case music::downloads::ChangedMessage:
        music::ui::refreshDownloads();
        renderIslands();return 0;
    case music::ui::ChangedMessage:
        music::ui::tick(false);
        [[fallthrough]];
    case music::local::ChangedMessage:
        refreshPlayerArtwork();
        renderIslands();return 0;
    case content::Changed:
        for(auto& n:instruments::takeNotices())content::notice(std::move(n.title),std::move(n.body),std::move(n.logo),std::move(n.action));
        renderIslands();return 0;
    case content::NewNotice:{
        auto it=std::find_if(content::notices.begin(),content::notices.end(),[wp](const auto& n){return n.serial==wp;});
        View* target=activeIsland && activeIsland->kind==Surface::Island?activeIsland:&island;
        if(it!=content::notices.end() && !target->fullscreen){
            if(bannerQueue.size()>=8)bannerQueue.erase(bannerQueue.begin()+1);
            bannerQueue.push_back(*it);
            if(!bannerShowing){bannerShowing=true;bannerOwner=target;SetTimer(hwnd,BannerTimeout,4500,nullptr);}
            // A notice takes precedence over the unopened strip; keep the hold cancelled.
            if(island.hint)hideIslandHint(island);
            for(auto& i:extraIslands)if(i->hint)hideIslandHint(*i);
        }
        renderIslands();return 0;}
    case content::DragShelf:if(v->kind==Surface::Island)focusIsland(*v);selectPage(Page::Shelf);return 0;
    case WM_CLIPBOARDUPDATE:if(v==&island){clipRetries=0;SetTimer(hwnd,ClipCapture,ClipDelay,nullptr);}return 0;
    case WM_MOUSEMOVE:{
        if(v->kind==Surface::Island)focusIsland(*v);
        if(playlistHandle(v->pressed)){previewPlaylistMove(*v,y);return 0;}
        if(v->kind==Surface::Island && v->pressed==ShelfDrag && !startingDrag && !content::shelf.empty() &&
           (abs(GET_X_LPARAM(lp)-pressPoint.x)>6 || abs(GET_Y_LPARAM(lp)-pressPoint.y)>6)){
            auto path=content::shelf[shelfIndex];v->pressed=0;ReleaseCapture();startingDrag=true;content::dragFile(path);startingDrag=false;return 0;
        }
        if(v->pressed==PlayerScrollbar){movePlaylistThumb(*v,y);return 0;}
        if(v->kind==Surface::Island && musicDrag!=MusicDrag::None){updateMusicDrag(x);return 0;}
        if(v->kind==Surface::Island && playerSeekDrag){updatePlayerSeek(x);return 0;}
        if(v->kind==Surface::Island && page==Page::Network && playerVolumePreview>=0){
            float local=x-(v->width-music::ui::PageWidth)*.5f;
            int next=playerVolumeValueAt(local);
            if(next!=playerVolumePreview){playerVolumePreview=next;render(*v);}
            return 0;
        }
        if(!v->tracking){
            TRACKMOUSEEVENT tr{sizeof(tr),TME_LEAVE,hwnd,0}; TrackMouseEvent(&tr); v->tracking=true;
            KillTimer(hwnd,Collapse);
            if(v->kind==Surface::Dock && wave) animate(*v,1);
            if(v->kind==Surface::Island && hoverOpen && v->goal) SetTimer(hwnd,HoverOpen,130,nullptr);
        }
        int previousHot=v->hot;
        float last=v->pointer;v->pointer=x;v->hot=v->at(x,y);
        if(v->kind==Surface::Dock)trackDockPreview(*v);
        if(v->pressed==Volume || v->pressed==Brightness){
            int level=brightnessSliderValue(y,v->kind==Surface::Island);
            if(level!=v->sliderPreview){v->sliderPreview=level;render(*v);}
        }else if(v->pressed==BrightnessBar){
            int level=brightnessBarValue(x,v->width);
            if(level!=v->sliderPreview){v->sliderPreview=level;render(*v);}
        }
        if(v->kind==Surface::Dock && wave && std::abs(x-last)>.4f)v->pointerDirty=true;
        // The player's periodic refresh serves playback state. Hover feedback
        // only needs a new frame when the pointer changes hit targets.
        if(v->kind==Surface::Island && (page==Page::Network || page==Page::Music) && !controlsTab && v->hot!=previousHot)
            render(*v);
        SetCursor(LoadCursor(nullptr,playlistHandle(v->hot) && v->hot<PlayerMoreFirst?IDC_SIZENS:v->hot?IDC_HAND:IDC_ARROW)); return 0;
    }
    case WM_MOUSELEAVE:{
        if(v->kind==Surface::Dock)preview::left();
        const bool clearPlayerHover=v->kind==Surface::Island && (v->pageIndex==int(Page::Network) || v->pageIndex==int(Page::Music))
            && !v->controlsPage && v->hot!=None;
        v->tracking=false;v->hot=0;KillTimer(hwnd,HoverOpen);
        if(v->kind==Surface::Dock){
            // Let the wave settle at the last icon instead of jumping left.
            animate(*v,0);
            return 0;
        }
        v->pointer=-1000;
        if(clearPlayerHover)render(*v);
        if(v->kind==Surface::Island && (playlistHandle(v->pressed)||musicDrag!=MusicDrag::None||playerSeekDrag||playerVolumePreview>=0)) KillTimer(hwnd,Collapse);
        else if(v!=&panel) SetTimer(hwnd,Collapse,200,nullptr);
        return 0;}
    case WM_LBUTTONDOWN:
        if(v->kind==Surface::Island)focusIsland(*v);
        pressPoint={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        v->pressed=v->at(x,y);
        v->pressedPlaylistId.clear();
        if(v->kind==Surface::Island && page==Page::Network)
            if(const auto* row=drawnPlaylist(*v,v->pressed))v->pressedPlaylistId=row->id;
        pressedNoticeSerial=v->kind==Surface::Island?noticePressSerial(*v):0;
        v->playerFocus=0;
        if(v->pressed==PlayerScrollbar){
            v->thumbGrip=y>=v->thumbTop && y<=v->thumbTop+v->thumbHeight?y-v->thumbTop:v->thumbHeight*.5f;
            SetCapture(hwnd);movePlaylistThumb(*v,y);render(*v);return 0;
        }
        if(v->kind==Surface::Island && page==Page::Network && v->pressed==PlayerSeek){
            if(beginPlayerSeek(x)){SetCapture(hwnd);pressedNoticeSerial=0;return 0;}
            v->pressed=0;return 0;
        }
        if(v->kind==Surface::Island && page==Page::Network && v->pressed==PlayerVolume){
            float local=x-(v->width-music::ui::PageWidth)*.5f;
            playerVolumePreview=playerVolumeValueAt(local);
            SetCapture(hwnd);render(*v);return 0;
        }
        if(v->kind==Surface::Island && (v->pressed==Seek || v->pressed==MusicVolume || v->pressed==MusicMute)){
            if(beginMusicDrag(v->pressed,x)){SetCapture(hwnd);pressedNoticeSerial=0;return 0;}
            v->pressed=0;return 0;
        }
        if(v->pressed) SetCapture(hwnd);
        if(v->pressed==Volume || v->pressed==Brightness){
            v->sliderPreview=brightnessSliderValue(y,v->kind==Surface::Island);render(*v);
        }else if(v->pressed==BrightnessBar){
            v->sliderPreview=brightnessBarValue(x,v->width);render(*v);
        }
        return 0;
    case WM_LBUTTONUP:{
        if(playlistHandle(v->pressed)){
            const int pressed=v->pressed;
            const auto id=v->pressedPlaylistId,target=v->moveTarget;
            const bool moving=v->moveFrom>=0;
            const bool tap=!moving && pressed==v->at(x,y);
            cancelPlaylistMove(*v);
            if(moving && id!=target && !target.empty()){
                music::ui::editPlaylist(id,music::ui::PlaylistEdit::Move,target);
                renderIslands();
            }else if(tap){
                const auto* row=drawnPlaylist(*v,pressed);
                if(row && row->id==id)cardAction(pressed);
            }
            return 0;
        }
        if(v->pressed==PlayerScrollbar){
            movePlaylistThumb(*v,y);v->pressed=0;if(GetCapture()==hwnd)ReleaseCapture();render(*v);return 0;
        }
        if(playerSeekDrag){v->pressed=0;playerSeekPreview=playerSeekFractionAt(x,v->width);finishPlayerSeek(!playerSeekEnabled(music::ui::state()));pressedNoticeSerial=0;return 0;}
        if(musicDrag!=MusicDrag::None){
            if(musicDrag==MusicDrag::Volume)updateMusicDrag(x);
            finishMusicDrag(musicDrag==MusicDrag::Mute && v->at(x,y)!=MusicMute);
            return 0;
        }
        if(v->kind==Surface::Island && page==Page::Network && playerVolumePreview>=0){
            const float local=x-(v->width-music::ui::PageWidth)*.5f;
            music::ui::setVolume(playerVolumeValueAt(local));
            playerVolumePreview=-1;v->pressed=0;
            if(GetCapture()==hwnd)ReleaseCapture();
            settleMusicDragHover();renderIslands();pressedNoticeSerial=0;return 0;
        }
        int pressed=v->pressed; v->pressed=0; if(GetCapture()==hwnd) ReleaseCapture();
        if(!v->pressedPlaylistId.empty()){
            const auto* row=drawnPlaylist(*v,pressed);
            const bool matches=row && row->id==v->pressedPlaylistId;
            const auto snapshot=music::ui::state();
            const auto& rows=snapshot.library.lists();
            const int index=pressed>=PlayerRowFirst?pressed-PlayerRowFirst:
                snapshot.selected+pressed-PlayerDownloadFirst-2;
            if(!matches || index<0 || index>=int(rows.size()) || rows[index].id!=v->pressedPlaylistId)pressed=0;
            v->pressedPlaylistId.clear();
        }
        bool dragged=noticeDragged(pressed,GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
        if(pressed && !dragged && (pressed==v->at(x,y) || pressed==Volume || pressed==Brightness || pressed==BrightnessBar))
            invoke(*v,pressed,x,y);
        else if(!pressed && v->kind==Surface::Island && capturePick!=CapturePick::None){capturePick=CapturePick::None;render(*v);}
        pressedNoticeSerial=0;
        return 0;
    }
    case WM_CAPTURECHANGED:{
        if(playlistHandle(v->pressed)){cancelPlaylistMove(*v);return 0;}
        if(playerSeekDrag)cancelPlayerSeek();
        if(musicDrag!=MusicDrag::None)cancelMusicDrag();
        const bool cancelledVolume=v->kind==Surface::Island && v->pressed==PlayerVolume && playerVolumePreview>=0;
        playerVolumePreview=-1;
        v->pressed=0;v->sliderPreview=-1;pressedNoticeSerial=0;
        if(cancelledVolume)render(*v);
        return 0;}
    case WM_CONTEXTMENU:{
        if(v->kind==Surface::Dock)preview::dismiss();
        if(v->kind==Surface::Island)focusIsland(*v);
        if(v->kind==Surface::Island && page==Page::Network && !controlsTab && v->goal==1){
            POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(keyboardContext(lp)){pt={int(v->width*v->scale/2),int(music::ui::TransportY*v->scale)};ClientToScreen(hwnd,&pt);}
            POINT local=pt;ScreenToClient(hwnd,&local);
            const int action=keyboardContext(lp)?PlayerRowFirst+v->drawnSelection:v->at(local.x/v->scale,local.y/v->scale);
            if(const auto* row=drawnPlaylist(*v,action)){playlistMenu(*v,*row,pt);return 0;}
            playerContextMenu(*v,pt);return 0;
        }
        // The keyboard menu key sends (-1,-1); a mouse right-click sends screen
        // coordinates, so both must be normalised before v->at() is asked.
        int action=v->hot;
        if(!keyboardContext(lp)){
            POINT hit=contextClientPoint(hwnd,lp);
            action=v->at(float(hit.x)/v->scale,float(hit.y)/v->scale);
        }
        bool captureSlot=v->kind==Surface::Island && page==Page::Capture && action>=SlotFirst && action<SlotFirst+6;
        size_t appIndex=action>=AppFirst?size_t(action-AppFirst):size_t(-1);
        switch(contextTarget(v->kind,action,appIndex,apps.size(),captureSlot)){
        case ContextTarget::PowerUserMenu:
            dismiss();closeTrayOverflow();
            if(startMenuOpen)closeStartMenu();
            openPowerMenu(*v);
            break;
        case ContextTarget::AppMenu:{
            const POINT point=dockAppMenuAnchor(*v,appIndex);
            menuOpen=true;
            if(!appmenu::show(hwnd,point,apps[appIndex],changeDockPin))menuOpen=false;
            break;}
        case ContextTarget::NotificationMenu:showNotificationMenu(*v);break;
        case ContextTarget::ClearCaptureSlot:{auto i=action-SlotFirst;slots[i].clear();saveCardValue(L"Shortcuts",std::to_wstring(i),L"");render(*v);break;}
        case ContextTarget::None:break;
        }
        return 0;}
    case WM_ACTIVATE:if(v==&panel && LOWORD(wp)==WA_INACTIVE && !menuOpen && !modalCard) dismiss();return 0;
    case WM_KEYDOWN:
        if(v->kind==Surface::Island)focusIsland(*v);
        if(typingCity && v->kind==Surface::Island)return DefWindowProcW(hwnd,msg,wp,lp);
                if(wp==VK_ESCAPE){
            if(playlistHandle(v->pressed)){cancelPlaylistMove(*v);return 0;}
            if(v->kind==Surface::Island && page==Page::Network && v->downloadPlaylist.id.empty() && music::ui::state().showingArchive){
                cardAction(PlayerArchive);return 0;
            }
            if(playerSeekDrag){cancelPlayerSeek();return 0;}
            if(v->kind==Surface::Island && page==Page::Network && !v->downloadPlaylist.id.empty()){
                v->downloadPlaylist={};v->playerFocus=0;render(*v);return 0;
            }
            if(musicDrag!=MusicDrag::None){cancelMusicDrag();return 0;}
            if(capturePick!=CapturePick::None){capturePick=CapturePick::None;renderIslands();return 0;}
            if(v->pressed){v->pressed=0;v->sliderPreview=-1;if(GetCapture()==hwnd)ReleaseCapture();render(*v);}
            dismiss();
            if(v->kind==Surface::Island){
                v->waitForEdgeLeave=true;
                animate(*v,0);
            }
        }else if(v->kind==Surface::Island && page==Page::Network && !controlsTab && v->goal==1){
            if(wp==VK_F10 && (GetKeyState(VK_SHIFT)&0x8000))SendMessageW(hwnd,WM_CONTEXTMENU,WPARAM(hwnd),MAKELPARAM(-1,-1));
            else playerKey(*v,wp);
        }
        return 0;
    case WM_TIMER:
        switch(wp){

        case PlaylistScrollTimer:previewPlaylistMove(*v,v->moveY,true);break;
        case CardPulse:pulseCard();break;
        case FocusEnd:KillTimer(hwnd,FocusEnd);deadline=0;content::notice(breakTime?L"Break complete":L"Focus session complete",breakTime?L"Ready for another session":L"Time for a five-minute break");breakTime=!breakTime;timerSeconds=(breakTime?5:minutes)*60;MessageBeep(MB_OK);renderIslands();break;
        case MusicDragPoll:pollMusicDrag();break;
        case ClipCapture:{
            KillTimer(hwnd,ClipCapture);
            if(content::clipboardChanged())clipRetries=0;
            else if(++clipRetries<=8)SetTimer(hwnd,ClipCapture,ClipRetryDelay,nullptr);
            break;}
        case HoverOpen:KillTimer(hwnd,HoverOpen);if(v->kind==Surface::Island)focusIsland(*v);if(v->tracking && hoverOpen && v->goal){animate(*v,1);if(controlsTab){setBrightnessTarget(v->device);sendCommand(Command::Controls);}else if(page==Page::Music)sendCommand(Command::Refresh);updateCardTimer();}break;
        case Collapse:
            KillTimer(hwnd,Collapse);
            if(v->kind==Surface::Island){
                if(v->playerPanePinned && music::ui::paneKeepsIslandOpen())break;
                POINT pt{};if(GetCursorPos(&pt) && topCenter(*v,pt))break;
            }
            if(!v->tracking && musicDrag==MusicDrag::None && !playlistHandle(v->pressed) && v->pressed!=PlayerScrollbar && !playerSeekDrag && playerVolumePreview<0 && !menuOpen &&
               !modalCard && !startingDrag && !typingCity &&
               !(v->kind==Surface::Island && panel.visible && isSettings && panel.device==v->device)){
                if(v->kind==Surface::Island)capturePick=CapturePick::None;
                animate(*v,0);
            }
            break;
        case EdgeWatch:{
            POINT pt{};if(GetCursorPos(&pt))checkTopEdge(pt);
            break;}
        case TopHover:{
            KillTimer(hwnd,TopHover);
            if(!v->topHoverPending)break;
            v->topHoverPending=false;
            POINT pt{};if(GetCursorPos(&pt) && !v->fullscreen && hoverOpen && !modalCard && !menuOpen && !v->goal && topHoverTarget(*v,pt)){
                v->hint=false;
                v->reveal=true;
                focusIsland(*v);selectPage(Page(v->pageIndex));v->openedFromEdge=true;
            }else hideIslandHint(*v);
            break;}
        case DockAutoHide:autoHideDock(*v);break;
        case DockWatch:
            if(v==&dock){
                // The helper can be killed independently of the app. Put the stock bar
                // back when it disappears. Stop retrying after repeated deaths.
                if(guarding && !taskbarGuardRunning()){
                    guarding=false;restoreTaskbars();
                    bool retry=GetTickCount64()>=guardRetryAt;
                    guardRetryAt=GetTickCount64()+30000;
                    if(retry && replaceTaskbars(recoveryAttempt))guarding=true;
                    else{replacement=false;stopStartKeyHook();showExtraDocks(false);
                         content::notice(L"Windows taskbar kept visible",L"Edge Island could not restart its taskbar helper.");
                         renderDocks();renderIslands();render(panel);}
                }
                watchPrimaryCoverage();
            }else autoHideDock(*v);
            break;

        case BannerTimeout:
            KillTimer(hwnd,BannerTimeout);if(!bannerQueue.empty())bannerQueue.pop_front();
            bannerShowing=!bannerQueue.empty();if(!bannerShowing)bannerOwner=&island;
            if(bannerShowing)SetTimer(hwnd,BannerTimeout,4500,nullptr);renderIslands();break;
        case Minute:armMinute();renderDocks();renderIslands();
            if(panel.visible){setBrightnessTarget(panel.device);sendCommand(Command::Controls);}
            else if(View* controls=controlsIsland()){setBrightnessTarget(controls->device);sendCommand(Command::Controls);}
            break;
        case Elapsed:sendCommand(Command::Refresh);state.media=getSnapshot().media;renderIslands();break;

        case LayoutChanged:KillTimer(hwnd,LayoutChanged);preview::dismiss();geometry();syncDocks();syncIslands();renderDocks();renderIslands();render(panel);refreshLauncherLayout();break;
        case AppsChanged:KillTimer(hwnd,AppsChanged);apps=listApps(apps,dockPins);geometry();syncDocks();syncIslands();renderDocks();break;
        }
        return 0;
    case IndicatorsChanged:{
        auto& status=static_cast<Indicators&>(state.controls);
        const auto latest=getIndicators();
        if(status==latest)return 0;
        status=latest;
        renderDocks();
        if(panel.visible && !isSettings)render(panel);
        if(island.goal && island.controlsPage)render(island);
        for(auto& i:extraIslands)if(i->goal && i->controlsPage)render(*i);
        return 0;}
    case SystemChanged:{
        auto prev=state.controls.revision;state=getSnapshot();
        if(prev!=state.controls.revision)for(const auto& item:state.controls.brightnessInfo)
            if(!syncDisplayDimmer(item.second))cardFeedback(L"Windows could not dim this display.");
        if(prev!=state.controls.revision && !state.controls.message.empty())cardFeedback(state.controls.message);
        auto syncBrightness=[&](View& view){
            // Prefer the display's own published reading. Concurrent Controls
            // surfaces must not overwrite one another through one global target.
            auto found=state.controls.brightnessByDisplay.find(view.device);
            if(found!=state.controls.brightnessByDisplay.end())view.brightness=found->second;
            else if(view.device==state.controls.brightnessSource)view.brightness=state.controls.brightness;
        };
        syncBrightness(island);for(auto& i:extraIslands)syncBrightness(*i);syncBrightness(panel);
        }loadCover();refreshPlayerArtwork();syncElapsed();renderDocks();renderIslands();render(panel);return 0;
    case appmenu::Closed:menuOpen=false;renderDocks();renderIslands();return 0;
    case ForegroundChanged:refreshFront();music::ui::foregroundChanged(reinterpret_cast<HWND>(wp));return 0;
    case TrayMessage:if(lp==WM_RBUTTONUP || lp==WM_LBUTTONUP) showNotificationMenu(dock);return 0;
    case WM_DISPLAYCHANGE:
        if(v==&dock && island.hwnd){
            refreshTaskbarGuard();
            preview::dismiss();
            closeTrayOverflow();
            // A source name can be reused by a different panel after a topology
            // change; drop the cached WMI instance/backend before repainting.
            clearDisplayDimmers();resetBrightnessCache();
            geometry();syncDocks();syncIslands();renderDocks();renderIslands();render(panel);refreshLauncherLayout();
            if(panel.visible){setBrightnessTarget(panel.device);sendCommand(Command::Controls);}
            else if(View* controls=controlsIsland()){setBrightnessTarget(controls->device);sendCommand(Command::Controls);}
        }return 0;
    case WM_DPICHANGED:case WM_SETTINGCHANGE:
        // Moving a layered window can send WM_DPICHANGED synchronously.
        // Relayout once on the primary thread after the current render unwinds.
        if(dock.hwnd && island.hwnd)SetTimer(dock.hwnd,LayoutChanged,30,nullptr);
        return 0;
    case WM_TIMECHANGE:armMinute();renderDocks();renderIslands();return 0;
    case WM_POWERBROADCAST:
        if(v!=&dock)return TRUE;
        refreshPowerStatus(wp==PBT_APMRESUMEAUTOMATIC || wp==PBT_APMRESUMESUSPEND);
        if(v==&dock && guarding && (wp==PBT_APMRESUMEAUTOMATIC || wp==PBT_APMRESUMESUSPEND)){
            refreshTaskbarGuard();
            SetTimer(hwnd,LayoutChanged,30,nullptr);
            stopStartKeyHook();startStartKeyHook();
        }
        if(wp!=PBT_POWERSETTINGCHANGE && panel.visible)sendCommand(Command::Controls);
        return TRUE;
    case WM_CLOSE:
        if(v==&panel)dismiss();
        else if(v->kind==Surface::Dock || v->kind==Surface::Island)PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
}
// Explorer can also start the installed EXE by its filesystem path. Forward that
// launch to Windows so it carries the same notification identity as the Start tile.
static bool activateDesktopInstallation(PWSTR arguments){
    if(packagedApp())return false;
    wchar_t path[32768]{};
    if(!GetModuleFileNameW(nullptr,path,ARRAYSIZE(path)))return false;
    PWSTR local{};
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local)))return false;
    auto installed=std::filesystem::path(local)/L"Programs"/L"Edge Island"/L"EdgeIsland.exe";
    CoTaskMemFree(local);
    if(_wcsicmp(path,installed.c_str())!=0)return false;
    // Setup writes this AUMID only after Windows actually registered the
    // notification identity; a stale file simply falls back to a direct launch.
    std::wifstream identity(installed.parent_path()/L"package-aumid.txt");
    std::wstring aumid;std::getline(identity,aumid);
    while(!aumid.empty() && (aumid.back()==L'\r' || aumid.back()==L'\n' || aumid.back()==L' '))aumid.pop_back();
    if(aumid.empty())return false;
    HRESULT apartment=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(apartment))return false;
    Microsoft::WRL::ComPtr<IApplicationActivationManager> activation;
    HRESULT result=CoCreateInstance(CLSID_ApplicationActivationManager,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&activation));
    if(SUCCEEDED(result)){
        CoAllowSetForegroundWindow(activation.Get(),nullptr);
        DWORD pid{};
        result=activation->ActivateApplication(aumid.c_str(),arguments && *arguments?arguments:nullptr,AO_NONE,&pid);
    }
    activation.Reset();CoUninitialize();
    return SUCCEEDED(result);
}
LONG WINAPI reportCrash(EXCEPTION_POINTERS* info){
    if(crashSignal)SetEvent(crashSignal);
    // With the helper running, terminate now so WER cannot hold the process and delay
    // the relaunch. Without it, leave the decision to Windows Error Reporting.
    if(guarding){
        auto code=info && info->ExceptionRecord?info->ExceptionRecord->ExceptionCode:DWORD(0xC0000005);
        TerminateProcess(GetCurrentProcess(),code);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
void reportTerminate(){if(crashSignal)SetEvent(crashSignal);if(guarding)TerminateProcess(GetCurrentProcess(),DWORD(0xC0000409));std::abort();}
int WINAPI wWinMain(HINSTANCE h,HINSTANCE,PWSTR arguments,int){
    constexpr wchar_t guardPrefix[]=L"--taskbar-guard ";
    if(wcsncmp(arguments,guardPrefix,std::size(guardPrefix)-1)==0){
        auto rest=arguments+std::size(guardPrefix)-1;
        auto pid=wcstoul(rest,nullptr,10);int attempt=0;
        if(auto space=wcschr(rest,L' '))attempt=std::clamp(int(wcstol(space+1,nullptr,10)),0,3);
        return guardTaskbars(pid,attempt);
    }
    int recovered=0;
    const bool earlyStart=arguments && !wcscmp(arguments,L"--early-start");
    if(earlyStart && !earlyStartEnabled())return 0;
    if(arguments && swscanf_s(arguments,L"--recovered %d",&recovered)==1)recoveryAttempt=std::clamp(recovered,0,3);
    if(activateDesktopInstallation(arguments))return 0;
    HANDLE mutex=CreateMutexW(nullptr,FALSE,L"Local\\EdgeIsland.Desktop.v1");
    if(!mutex || GetLastError()==ERROR_ALREADY_EXISTS){if(mutex) CloseHandle(mutex);return 0;}
    // A crash filter marks a named event for the taskbar helper, which relaunches the
    // app after an unhandled exception. WER registration remains the fallback.
    std::wstring crashName=L"Local\\EdgeIsland.Crashed."+std::to_wstring(GetCurrentProcessId());
    crashSignal=CreateEventW(nullptr,TRUE,FALSE,crashName.c_str());
    RegisterApplicationRestart(nullptr,0);
    SetUnhandledExceptionFilter(reportCrash);
    std::set_terminate(reportTerminate);
    bool perMonitorDpi = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE;
    if(!perMonitorDpi) SetProcessDPIAware();
    OleInitialize(nullptr);
    GdiplusStartupInput startup; ULONG_PTR gdip{};
    if(GdiplusStartup(&gdip,&startup,nullptr)!=Ok) return 1;
    instance=h; readPrefs(); geometry();
    WNDCLASSW cls{};cls.lpfnWndProc=proc;cls.hInstance=h;cls.lpszClassName=L"EdgeIsland.Native";
    cls.hCursor=LoadCursor(nullptr,IDC_ARROW); RegisterClassW(&cls);
    for(View* v:{&dock,&island,&panel}){
        const wchar_t* name=v==&dock?L"Edge Island Taskbar":v==&island?L"Edge Island Music":L"Edge Island Controls";
        DWORD ex=WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_TOPMOST;
        // The island can take focus only for the Music page's explicit click
        // (WM_MOUSEACTIVATE); the dock never does.
        if(v==&dock) ex|=WS_EX_NOACTIVATE;
        if(!CreateWindowExW(ex,cls.lpszClassName,name,WS_POPUP,0,0,1,1,nullptr,nullptr,h,v)) return 2;
    }
    // Paint a usable dock on every monitor before starting the guard. Shell
    // icon discovery, tray automation and player setup can all block at logon.
    front=GetForegroundWindow();
    dock.visible=island.visible=true;
    render(dock);
    showEdgeOverlay(dock.hwnd);
    syncDocks();
    if(replacement){
        replacement=replaceTaskbars(recoveryAttempt);guarding=replacement;
        if(guarding)startStartKeyHook();
        else showExtraDocks(false);
    }
    const bool takeoverFailed=!replacement && GetPrivateProfileIntW(L"Appearance",L"ReplaceTaskbar",1,ini.c_str());
    reconcileStartup();
    readCardPreferences();
    music::ui::initialize(island.hwnd);
    shellMessage=RegisterWindowMessageW(L"SHELLHOOK"); taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
    RegisterShellHookWindow(dock.hwnd);
    WTSRegisterSessionNotification(dock.hwnd,NOTIFY_FOR_THIS_SESSION);
    foregroundHook=SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,nullptr,onForeground,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
    if(!ini.empty()){
        dockPinStorage=std::filesystem::path(ini).parent_path()/L"TaskbarPins.dat";
        dockPinsReady=initializeDockPins(dockPinStorage,windowsTaskbarShortcuts(),dockPins);
    }
    apps=listApps({},dockPins); geometry();
    renderDocks();
    trayIcon.hWnd=dock.hwnd;trayIcon.uID=1;trayIcon.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;
    trayIcon.uCallbackMessage=TrayMessage;trayIconHandle=loadTrayIcon();trayIcon.hIcon=trayIconHandle;
    wcscpy_s(trayIcon.szTip,L"Edge Island " EDGE_ISLAND_VERSION);Shell_NotifyIconW(NIM_ADD,&trayIcon);
    content::init(island.hwnd);
    if(!perMonitorDpi)
        content::notice(L"Display scaling is limited",L"Windows refused per-monitor DPI; restart Edge Island.");
    if(firstRun){
        content::notice(L"Welcome to Edge Island",L"Hover the top centre for controls.");
        // Creating settings.ini also marks the welcome as seen, so a person who
        // never changes a setting does not get this banner on every launch.
        savePref(L"WelcomeShown",true);
    }
    if(takeoverFailed)content::notice(L"Windows taskbar kept visible",L"Edge Island could not hide the stock taskbar.");
    syncIslands();renderDocks();renderIslands();startSystem(dock.hwnd); armMinute(); refreshFront();SetTimer(island.hwnd,EdgeWatch,50,nullptr);SetTimer(dock.hwnd,DockWatch,100,nullptr);instruments::connectNotices(island.hwnd,true);
    if(!earlyStart && earlyStartEnabled())configureEarlyStart(true);
    runMessageLoop();
    clearDisplayDimmers();
    // Stop the crash supervisor before any cleanup that can fail. Otherwise a crash
    // while exiting could look like an app crash and relaunch what the user closed.
    restoreTaskbars();guarding=false;
    stopStartKeyHook();
    preview::dismiss();
    // Playback can outlive the island. Release Explorer before waiting for the player.
    music::ui::shutdown();
    appmenu::close();
    WTSUnRegisterSessionNotification(dock.hwnd);
    closeTrayOverflow();editor::close();trim::shutdown();instruments::stop();content::shutdown();if(nightWindow)DestroyWindow(nightWindow);disposeLauncher();stopSystem(); Shell_NotifyIconW(NIM_DELETE,&trayIcon);
    if(trayIconOwned && trayIconHandle)DestroyIcon(trayIconHandle);
    trayIconHandle=nullptr;trayIconOwned=false;
    if(foregroundHook) UnhookWinEvent(foregroundHook); DeregisterShellHookWindow(dock.hwnd);
    for(auto& i:extraIslands){if(i->hwnd)DestroyWindow(i->hwnd);i->hwnd=nullptr;}
    extraIslands.clear();
    for(auto& d:extraDocks){if(d->hwnd)DestroyWindow(d->hwnd);d->hwnd=nullptr;}
    extraDocks.clear();
    for(View* v:{&panel,&island,&dock}){DestroyWindow(v->hwnd);v->hwnd=nullptr;}
    bannerQueue.clear();content::notices.clear();apps.clear();sourceIcon.reset();cover.reset();backdrop.reset();playerArtwork={};text::shutdown();GdiplusShutdown(gdip);OleUninitialize();if(crashSignal){CloseHandle(crashSignal);crashSignal=nullptr;}CloseHandle(mutex);return 0;
}
