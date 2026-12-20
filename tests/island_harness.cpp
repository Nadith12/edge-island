// Item 5 harness. It includes the real main.cpp so syncIslands, loadPreferences
// and the brightness hit mapping are the production functions, not copies.
#define EDGE_ISLAND_TEST_HOOKS
#include <winrt/base.h>
#include "../src/apps.h"
#include "private_desktop.h"
static int centreCalls{};
static WORD sentModifier{},sentKey{};
static void captureShellKeys(WORD modifier,WORD key){sentModifier=modifier;sentKey=key;}
#define shellKeys captureShellKeys
static NoticeRoute testCentre(){++centreCalls;return NoticeRoute::Shortcut;}
#define openNotificationCentre testCentre
#define wWinMain EdgeIslandProductionWinMain
#include "../src/main.cpp"
#undef wWinMain
#undef openNotificationCentre
#undef shellKeys
#include "../src/monitor.h"

#include <cstdio>
#include <shobjidl.h>
#include <wrl/client.h>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace music {
struct PaneFixture {
    static void setWindow(Pane& pane, HWND body) { pane.hwnd_ = body; }
};
}

namespace {
int passed{}, failed{};
void check(bool condition, const char* name) {
    if (condition) ++passed;
    else { ++failed; std::printf("FAIL: %s\n", name); }
}

void menuPreview(HWND w,const wchar_t* path){
    if(!GetEnvironmentVariableW(L"EDGEISLAND_MENU_PREVIEW",nullptr,0))return;
    RECT rect{};GetWindowRect(w,&rect);
    Bitmap shot(rect.right-rect.left,rect.bottom-rect.top,PixelFormat32bppRGB);
    {
        Graphics g(&shot);
        HDC dc=g.GetHDC();
        SendMessageW(w,WM_PRINT,WPARAM(dc),PRF_CLIENT|PRF_NONCLIENT|PRF_ERASEBKGND);
        g.ReleaseHDC(dc);
    }
    CLSID png{};
    CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
    shot.Save(path,&png);
}

template<class Open> bool probeMenu(const wchar_t* path,Open open){
    static const wchar_t* preview;
    static bool styled;
    preview=path;
    styled=false;
    UINT_PTR timer=SetTimer(nullptr,0,65,[](HWND,UINT,UINT_PTR id,DWORD){
        KillTimer(nullptr,id);
        for(HWND w=nullptr;(w=FindWindowExW(nullptr,w,L"#32768",nullptr));){
            if(!IsWindowVisible(w) || GetWindowThreadProcessId(w,nullptr)!=GetCurrentThreadId())continue;
            styled=!popup::active.empty();
            menuPreview(w,preview);
            break;
        }
        EndMenu();
    });
    if(!timer)return false;
    open();
    KillTimer(nullptr,timer);
    return styled && popup::active.empty();
}

std::wstring tempIni() {
    wchar_t tempPath[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempPath);
    return std::wstring(tempPath) + L"edge-island-item5-harness-" +
           std::to_wstring(GetCurrentProcessId()) + L".ini";
}

float textWidth(const wchar_t* text,float size,bool bold=true) {
    Bitmap surface(1,1,PixelFormat32bppPARGB);
    Graphics graphics(&surface);
    Font font(L"Segoe UI",size,bold?FontStyleBold:FontStyleRegular,UnitPixel);
    StringFormat format;
    RectF layout(0,0,1000,40),bounds;
    graphics.MeasureString(text,-1,&font,layout,&format,&bounds);
    return bounds.Width;
}

std::vector<std::wstring> monitorDevices() {
    std::vector<std::wstring> found;
    EnumDisplayMonitors(nullptr, nullptr, +[](HMONITOR handle, HDC, LPRECT, LPARAM data) -> BOOL {
        MONITORINFOEXW info{}; info.cbSize = sizeof(info);
        if (GetMonitorInfoW(handle, &info))
            reinterpret_cast<std::vector<std::wstring>*>(data)->push_back(info.szDevice);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}
}

// These replace the real system command/target methods in this harness. The
// production system.cpp is compiled with both names redirected so no worker or
// hardware write is reachable from these tests.
std::vector<Command> harnessCommands;
std::vector<double> harnessValues;
struct VolumeWrite { std::wstring source; SourceVolume volume; bool muteOnly; };
std::vector<VolumeWrite> harnessVolumeWrites;
void setSourceVolume(const std::wstring& source, const SourceVolume& volume, bool muteOnly) {
    harnessVolumeWrites.push_back({source,volume,muteOnly});
}
std::wstring harnessBrightnessTarget;
int noticeShellCalls{};
notices::Kind lastNoticeKind{notices::Kind::None};
std::wstring lastNoticeTarget;
bool noticeLaunchSpy(notices::Kind kind,const std::wstring& target,const std::wstring&,std::wstring*) {
    ++noticeShellCalls;
    lastNoticeKind=kind;
    lastNoticeTarget=target;
    return true;
}
void sendCommand(Command command, double value) {
    harnessCommands.push_back(command);
    harnessValues.push_back(value);
}
void setBrightnessTarget(const std::wstring& source) {
    harnessBrightnessTarget = source;
}

#include "music_bridge_fixture.h"
int runPlaylistBurstFixture();

void testSourceVolume(View& view) {
    using source_volume::match;
    using source_volume::Match;
    check(match(L"Brave.music.youtube.com_/.braveprofile.Default",L"",L"",L"C:\\Browser\\brave.exe")==Match::Name &&
          match(L"Chrome",L"",L"",L"C:\\Browser\\CHROME.EXE")==Match::Name &&
          match(L"MSEdge._crx_123",L"",L"",L"msedge.exe")==Match::Name &&
          match(L"308046B0AF4A39CB",L"",L"",L"firefox.exe")==Match::Name,
          "browser, profile and web app IDs resolve to the corresponding audio process");
    check(match(L"Chrome",L"",L"",L"brave.exe")==Match::None &&
          match(L"ChromeHelper",L"",L"",L"chrome.exe")==Match::None &&
          match(L"MSEdge",L"",L"",L"msedgewebview2.exe")==Match::None &&
          match(L"",L"",L"",L"player.exe")==Match::None,
          "unrelated browsers, helpers and unidentified sources cannot take a volume write");
    check(match(L"Package_123!App",L"",L"Package_123!App",L"worker.exe")==Match::Exact &&
          match(L"Package_123!App",L"player.exe",L"Other_123!App",L"player.exe")==Match::None &&
          match(L"Opaque",L"C:\\App\\Audio.exe",L"",L"c:\\app\\audio.exe")==Match::Exact &&
          match(L"Player.exe",L"",L"",L"C:\\Music\\player.exe")==Match::Name,
          "packaged identities, resolved shell links and desktop executable names are supported");

    const auto saved=state;
    view.pageIndex=int(Page::Music);
    focusIsland(view);
    state.controls.volume=89;
    state.controls.muted=true;
    auto& media=state.media;
    media={};
    media.active=media.canSeek=true;
    media.title=L"Midnight";
    media.artist=L"Fixture artist";
    media.duration=392;
    media.position=98;
    media.source=L"Chrome";
    media.volume={L"session-a",64,false};
    render(view);
    if(GetEnvironmentVariableW(L"EDGEISLAND_PLAYER_PREVIEW",nullptr,0)){
        CLSID png{};
        CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
        const SIZE size{LONG(view.width),LONG(view.height)};
        std::vector<BYTE> pixels(size.cx*size.cy*4);
        paintSurface(view,size,pixels.data());
        Bitmap snapshot(size.cx,size.cy,size.cx*4,PixelFormat32bppPARGB,pixels.data());
        check(snapshot.Save(L"source-volume-preview.png",&png)==Ok,"saved the Now Playing volume preview");
    }
    const int left=int(cardLeft());
    const int x=left+int(MusicVolumeX), y=int(MusicVolumeY);
    check(view.at(float(x),float(y))==MusicVolume && view.at(float(x+120),float(y))==MusicVolume &&
          view.at(float(x),MusicSeekTrackY)==Seek && view.at(float(x-19),float(y))==MusicMute,
          "source level, mute and seek have distinct targets even with master audio muted");
    auto pointer=[&](UINT message,int px){
        SendMessageW(view.hwnd,message,message==WM_LBUTTONUP?0:MK_LBUTTON,MAKELPARAM(px,y));
    };
    harnessCommands.clear();
    harnessVolumeWrites.clear();
    pointer(WM_LBUTTONDOWN,x+30);
    check(media.volume.level==25 && GetCapture()==view.hwnd,"clicking the line sets an absolute source level");
    pointer(WM_MOUSEMOVE,x-25);
    check(media.volume.level==0,"dragging past the start reaches zero");
    pointer(WM_LBUTTONUP,x+150);
    check(media.volume.level==100 && GetCapture()!=view.hwnd && !harnessVolumeWrites.empty() &&
          harnessVolumeWrites.back().source==L"Chrome" && harnessVolumeWrites.back().volume.instance==L"session-a",
          "the captured drag reaches full volume on release and targets only the selected audio session");
    pointer(WM_LBUTTONDOWN,x-19);
    pointer(WM_LBUTTONUP,x-19);
    check(media.volume.muted && !harnessVolumeWrites.empty() && harnessVolumeWrites.back().muteOnly,
          "speaker clicks only toggle source mute");
    pointer(WM_LBUTTONDOWN,x+60);
    check(media.volume.level==50 && !media.volume.muted,"dragging a muted source adjusts and unmutes it");
    SendMessageW(view.hwnd,WM_KEYDOWN,VK_ESCAPE,0);
    check(media.volume.muted && media.volume.level==100 && musicDrag==MusicDrag::None,
          "cancelling restores the source's previous scalar and mute");
    POINT point{x+60,y};
    ClientToScreen(view.hwnd,&point);
    auto wheel=[&](short amount){
        SendMessageW(view.hwnd,WM_MOUSEWHEEL,MAKEWPARAM(0,amount),MAKELPARAM(point.x,point.y));
    };
    wheel(-60);
    check(media.volume.level==100 && media.volume.muted,"a partial wheel detent waits for more input");
    wheel(-60);wheel(-240);
    check(media.volume.level==94 && !media.volume.muted,"precision scrolling applies each two-percent step once");
    pointer(WM_LBUTTONDOWN,x+60);
    const size_t beforeSwitch=harnessVolumeWrites.size();
    media.source=L"Spotify";
    media.volume={L"session-b",37,false};
    pointer(WM_MOUSEMOVE,x+80);
    pointer(WM_LBUTTONUP,x+90);
    check(media.volume.level==37 && harnessVolumeWrites.size()==beforeSwitch && musicDrag==MusicDrag::None,
          "a source change cancels a captured volume drag without writing to its replacement");
    pointer(WM_LBUTTONDOWN,x+80);
    media.volume={L"session-c",42,false};
    pointer(WM_LBUTTONUP,x+50);
    check(media.volume.level==42 && musicDrag==MusicDrag::None,
          "an output switch within the same app cannot inherit a pending gesture");
    media.volume={};
    render(view);
    check(view.at(float(x+60),float(y))==None && view.at(float(x-19),float(y))==None &&
          harnessCommands.empty() && state.controls.volume==89 && state.controls.muted,
          "unmatched sources disable the controls and all media gestures bypass master volume");
    state=saved;
    view.pageIndex=int(Page::Network);
    view.hot=None;
    focusIsland(view);
}

void testSystemIndicators(){
    using namespace statusIcons;
    check(speaker(0,false)==0xe992 && speaker(1,false)==0xe993 && speaker(33,false)==0xe993 &&
          speaker(34,false)==0xe994 && speaker(66,false)==0xe994 && speaker(67,false)==0xe995 &&
          speaker(100,false)==0xe995,"the dock speaker has zero, one, two or three waves at the Windows volume thresholds");
    check(speaker(90,true)==0xe74f && speaker(-1,false)==0xe74f,"mute and missing audio override the speaker waves");
    Indicators desktop{};
    desktop.battery={1,128,255,0,0,0};
    check(noBattery(desktop.battery) && statusIcons::percent(desktop.battery)==-1 &&
          !charging(desktop.battery),"a desktop without a battery reports AC power without a percentage");
    Indicators unknown;
    check(!noBattery(unknown.battery) && !charging(unknown.battery) && statusIcons::percent(unknown.battery)==-1,
          "unknown power flags cannot be misread as charging or a missing battery");
    Indicators laptop;
    laptop.battery={1,9,82,0,0,0};
    check(charging(laptop.battery) && statusIcons::percent(laptop.battery)==82,
          "battery percentage and charging status are independent");
    laptop.battery.BatteryFlag=1;
    check(!charging(laptop.battery) && !wcscmp(powerLabel(laptop.battery),L"Plugged in"),
          "plugged in at a charge limit is distinct from charging");
    auto previous=laptop;
    previous.battery.BatteryLifeTime=55;
    check(laptop==previous,"an unrelated battery runtime estimate does not redraw the dock");
    previous.battery.BatteryLifePercent--;
    check(laptop!=previous,"a one percent change invalidates the battery");
    auto paintIndicator=[](Indicators value){
        std::vector<Ink> frame(128*44);
        Bitmap bitmap(128,44,128*4,PixelFormat32bppPARGB,reinterpret_cast<BYTE*>(frame.data()));
        {
            Graphics graphics(&bitmap);graphics.ScaleTransform(2,2);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            Canvas c{graphics};
            network(c,value,10,11,white);
            c.glyph(speaker(value.volume,value.muted),22,0,20,22,14,white);
            battery(c,value.battery,54,11,white,shellBackground);
        }
        return frame;
    };
    laptop.battery={0,2,12,0,0,0};
    auto low=paintIndicator(laptop);
    laptop.battery.BatteryLifePercent=91;
    check(low!=paintIndicator(laptop) && paintIndicator(desktop)!=paintIndicator(unknown),
          "low, high, unknown and battery-free displays draw distinct indicators");
    laptop.connection=ConnectionKind::Wifi;
    laptop.signalBars=1;
    auto weak=paintIndicator(laptop);
    laptop.signalBars=5;
    auto strong=paintIndicator(laptop);
    laptop.connection=ConnectionKind::Ethernet;
    auto wired=paintIndicator(laptop);
    laptop.connection=ConnectionKind::Offline;
    check(weak!=strong && strong!=wired && wired!=paintIndicator(laptop),
          "Wi-Fi signal, Ethernet and offline graphics follow the connected network");
}

void testIslandMotion(View& v) {
    constexpr float cardBottom=music::ui::CardY+music::ui::CardH+1;
    for(int hz:{60,90,120,144,240}){
        islandMotion::Transition m;
        m.begin({}, {islandOpenWidth,music::ui::PageHeight,0},false,true,false,cardBottom,1000);
        bool contained=true,monotone=true,separate=false,gradual=false;
        for(int i=0;m.t<1 && i<hz;++i){
            const auto previous=m.pose;
            const float prior=m.incoming(80);
            m.advance(1000+i*1000./hz);
            const float card=m.incoming(80);
            if(card>0)contained &= m.pose.w>=396 && m.pose.h-m.pose.bow>=cardBottom+9;
            contained &= card==m.incoming(music::ui::CardY) && card==m.incoming(cardBottom-1);
            monotone &= m.pose.w+.001f>=previous.w && m.pose.h+.001f>=previous.h && card>=prior;
            separate |= m.tabs()>.95f && card==0;
            gradual |= card>.2f && card<.9f && m.incoming(310)<card;
        }
        check(contained && separate && gradual,"the player enters as one card after its shell, ahead of the playlist");
        check(monotone && m.t==1 && m.pose.w==islandOpenWidth && m.pose.h==music::ui::PageHeight &&
              m.pose.bow==0 && m.incoming(350)==1,"island opening settles exactly at every tested refresh rate");
    }
    closeIslandView(v);
    focusIsland(v);
    v.hint=true;
    render(v);
    auto moveTo=[&](Page destination){
        const bool changed=v.pageIndex!=int(destination);
        v.pageIndex=int(destination);
        v.controlsPage=destination==Page::Controls;
        focusIsland(v);
        animate(v,1,changed);
        render(v);
    };
    auto step=[&](double fraction){
        const auto& m=v.frames.motion;
        return tickIsland(v,m.began+fraction*m.duration+.01);
    };
    auto actionable=[&](int action){
        return std::any_of(v.hits.begin(),v.hits.end(),[&](const Hit& hit){return hit.action==action;});
    };
    moveTo(Page::Network);
    check(v.started && v.width==islandHintWidth && v.height==islandHintHeight && v.hits.empty(),
          "opening begins on the handle with no invisible controls");
    step(.32);
    check(v.frameReady && v.height<cardBottom && actionable(TabFirst) && !actionable(PlayerPlay),
          "tabs become usable before the player");
    step(.55);
    SIZE size{LONG(std::ceil(v.width*v.scale)),LONG(std::ceil(v.height*v.scale))};
    std::vector<Ink> pixels(size_t(size.cx)*size.cy);
    paintIslandFrame(v,size,reinterpret_cast<BYTE*>(pixels.data()));
    check((pixels[(size.cy-1)*size.cx]>>24)==0 && (pixels[40*size.cx+size.cx/2]>>24)==255 &&
          !actionable(PlayerPlay),"the mid-reveal outline clips the artwork and guards partially visible actions");
    const auto time=v.frames.motion.began;
    render(v);
    check(v.frames.dirty && v.frames.motion.began==time,"media refreshes coalesce without restarting the reveal");
    check(step(1)==0 && !v.started && !v.frames.dirty && actionable(PlayerPlay) &&
          v.at(islandOpenWidth/2,music::ui::TransportY)==PlayerPlay,"the resting player has live, aligned controls and no frame timer");
    moveTo(Page::Music);
    step(.43);
    const float halfway=v.height;
    const auto previous=v.frames.blend.pixels;
    moveTo(Page::Network);
    check(halfway>166 && halfway<music::ui::PageHeight && v.height==halfway && v.frames.blend.pixels==previous,
          "a quick tab reversal starts on the displayed frame");
    step(.59);
    animate(v,0);
    render(v);
    step(.36);
    const auto closing=v.frames.blend.pixels;
    const float width=v.width,height=v.height;
    moveTo(Page::Network);
    check(v.width==width && v.height==height && v.frames.blend.pixels==closing && !actionable(PlayerPlay),
          "reopening during a close preserves the current image and geometry");
    step(1);
    for(Page next:{Page::Notices,Page::Shelf,Page::Clips,Page::Widgets,Page::Controls,
                   Page::Capture,Page::Calls,Page::Settings,Page::Music,Page::Network}){
        const float from=v.height;
        moveTo(next);
        const float target=fullHeight();
        step(.5);
        check(v.frameReady && v.started && v.height>std::min(from,target) && v.height<std::max(from,target) &&
              actionable(TabFirst+int(next)),"each island tab animates through intermediate sizes with working tabs");
        check(step(1)==0 && v.frameReady && v.height==target && v.frames.motion.pose.tab==islandMotion::tabX(int(next)) &&
              v.hits.size()==v.frames.hits.size(),"all tabs settle on their measured content and restore hit testing");
    }
    SendMessageW(v.hwnd,WM_KEYDOWN,VK_ESCAPE,0);
    check(!v.goal && v.waitForEdgeLeave,"Escape closes the player without allowing the edge to reopen it immediately");
    render(v);
    check(step(1)==0 && !v.started && !IsWindowVisible(v.hwnd) && v.hits.empty() &&
          v.frames.page.pixels.empty() && v.frames.blend.pixels.empty(),"closing releases the cached pages and stops the animation");
    v.waitForEdgeLeave=false;
    v.progress=v.goal=1;
    focusIsland(v);
}

int main(int argc,char** argv) {
    if(argc==3 && std::string(argv[1])=="--video-surface"){
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        HWND source=reinterpret_cast<HWND>(_strtoui64(argv[2],nullptr,10));
        wchar_t title[256]{};
        GetWindowTextW(source,title,256);
        if(!wcsstr(title,L"EdgeIslandVideoFixture"))return 2;
        auto& pane=music::runtime::pane();
        music::PaneFixture::setWindow(pane,source);
        pane.prepareStrip();
        pane.maintain();
        int chrome=0;
        swscanf_s(title,L"EdgeIslandVideoFixture %d",&chrome);
        printf("measured chrome %d\n",chrome);
        pane.floatVideo(chrome);
        HWND strip=pane.stripWindow();
        auto pump=[&]{
            for(int i=0;i<25;++i){
                MSG m{};
                while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
                SendMessageW(strip,WM_TIMER,1,0);
                Sleep(40);
            }
        };
        bool ok=pane.floating();
        for(int size : {0,-2000,5000}){
            if(size){
                RECT r{};GetClientRect(strip,&r);
                ShowWindow(strip,SW_SHOWNOACTIVATE);
                SendMessageW(strip,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(r.right-5,r.bottom-5));
                SendMessageW(strip,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(size,size));
                SendMessageW(strip,WM_LBUTTONUP,0,0);
            }
            pump();
            RECT r=pane.bodyRect(),s{};GetWindowRect(source,&s);
            ok &= s.right<=GetSystemMetrics(SM_XVIRTUALSCREEN);
            printf("surface %ld x %ld, browser right %ld size %ld x %ld\n",r.right-r.left,r.bottom-r.top,s.right,s.right-s.left,s.bottom-s.top);
            HDC dc=GetDC(nullptr);
            GetWindowTextW(source,title,256);
            wprintf(L"%s\n",title);
            for(int y : {int(r.top+1),int((r.top+r.bottom)/2),int(r.bottom-2)}){
                auto pixel=GetPixel(dc,(r.left+r.right)/2,y);
                printf("green sample %d blue %d\n",int(GetGValue(pixel)),int(GetBValue(pixel)));
                ok &= GetGValue(pixel)>180 && GetRValue(pixel)<60;
            }
            ReleaseDC(nullptr,dc);
        }
        pane.hide();
        music::PaneFixture::setWindow(pane,nullptr);
        return ok?0:1;
    }
    if(argc==2 && std::string(argv[1])=="--playlist-burst")return runPlaylistBurstFixture();
    if(argc==2 && std::string(argv[1])=="--native-toast-fixture"){
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        toasts::start(nullptr);
        bool invoked=false;
        for(int attempts=0;attempts<150 && !invoked;++attempts){
            for(const auto& event:toasts::take()){
                if(event.title!=L"Edge Island UI test title" || event.body!=L"Edge Island UI test body")continue;
                if(!notificationCentreVisible())openNotificationCentre();
                Sleep(350);
                invoked=toasts::invokeNativeCard({event.order,event.fileTime,event.title,event.body});
                std::printf("Fixture native Invoke: %s\n",invoked?"accepted":"unavailable");
                attempts=150;
                break;
            }
            if(attempts<150)Sleep(100);
        }
        toasts::stop();
        winrt::uninit_apartment();
        return invoked?0:1;
    }
    if(argc==4 && std::string(argv[1])=="--music-fixture")return runMusicBridgeFixture(atoi(argv[2]),argv[3]);
    if(argc==1)return onPrivateDesktop();
    if(!privateDesktop())return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("start\n");
    GdiplusStartupInput gdiInput;
    ULONG_PTR gdiToken{};
    if (GdiplusStartup(&gdiToken, &gdiInput, nullptr) != Ok) return 2;
    testSystemIndicators();
    instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = proc;
    cls.hInstance = instance;
    cls.lpszClassName = L"EdgeIsland.Native";
    check(RegisterClassW(&cls) != 0, "registered the real EdgeIsland window class");
    geometry();
    std::printf("geometry, primary refresh %.2f Hz\n",1000./dock.frameMs);
    {
        View hd(Surface::Island),uhd(Surface::Island);
        MONITORINFOEXW first{sizeof(first)},second{sizeof(second)};
        first.rcMonitor=first.rcWork={-1920,0,0,1080};
        second.rcMonitor=second.rcWork={0,0,3840,2160};
        assignDisplay(hd,nullptr,first,1.f,displayMetrics::interval({60000,1001},60));
        assignDisplay(uhd,nullptr,second,2.f,displayMetrics::interval({144,1},60));
        check(centerX(hd)==-960 && centerX(uhd)==1920 && hd.scale==1 && uhd.scale==2,
              "1080p and 4K views have independent size and origin");
        check(std::abs(hd.frameMs-1001./60)<.00001 && std::abs(uhd.frameMs-1000./144)<.00001,
              "59.94 and 144 Hz displays use their own animation clocks");
        check(displayMetrics::interval({},120)==1000./120 && displayMetrics::interval({},0)==1000./60,
              "an unavailable fractional refresh uses the current mode then a safe fallback");
    }

    {
        StartKeyState keys;
        using Action=StartKeyAction;
        check(routeStartKey(keys,VK_LWIN,true,false)==Action::Hold &&
              routeStartKey(keys,VK_LWIN,true,false)==Action::Hold &&
              routeStartKey(keys,VK_LWIN,false,false)==Action::Open &&
              routeStartKey(keys,VK_LWIN,false,false)==Action::Pass,
              "a repeated lone Win press opens Edge Island once");
        check(routeStartKey(keys,VK_RWIN,true,false)==Action::Hold &&
              routeStartKey(keys,'D',true,false)==Action::ReplayChord,
              "Win+D goes through the Windows shortcut replay path");
        check(routeStartKey(keys,VK_RWIN,false,false)==Action::Hold,
              "a failed shortcut replay never opens either Start menu on release");
        check(routeStartKey(keys,VK_RWIN,true,true)==Action::Pass &&
              routeStartKey(keys,VK_RWIN,false,true)==Action::Pass,
              "an existing modifier chord keeps its normal key transitions");
    }

    {
        HWND overlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"",
                                       WS_POPUP, 10, 10, 120, 40, nullptr, nullptr, instance, nullptr);
        HWND blocker = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"",
                                       WS_POPUP, 10, 10, 120, 40, nullptr, nullptr, instance, nullptr);
        check(overlay && blocker, "created windows for the overlay stacking regression");
        if (overlay && blocker) {
            ShowWindow(blocker, SW_SHOWNOACTIVATE);
            SetWindowPos(overlay, blocker, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            auto above = [](HWND aboveWindow, HWND belowWindow) {
                for (HWND cursor = GetWindow(aboveWindow, GW_HWNDNEXT); cursor;
                     cursor = GetWindow(cursor, GW_HWNDNEXT)) {
                    if (cursor == belowWindow) return true;
                }
                return false;
            };
            check(above(blocker, overlay), "the blocker starts above a hidden topmost overlay");
            HWND foreground = GetForegroundWindow();
            showEdgeOverlay(overlay);
            check(IsWindowVisible(overlay) && above(overlay, blocker),
                  "revealing an overlay brings it above the blocker");
            check(GetForegroundWindow() == foreground, "revealing an overlay preserves foreground focus");
        }
        if (blocker) DestroyWindow(blocker);
        if (overlay) DestroyWindow(overlay);
    }

    // Exercise both OS branches through the same gate the product uses. The
    // fake build only changes the build-number decisions; the rest of the test
    // still runs on this real Windows machine.
    {
        wchar_t oldFake[64]{};
        DWORD oldLength = GetEnvironmentVariableW(L"EDGEISLAND_FAKE_OS", oldFake, ARRAYSIZE(oldFake));
        const bool hadFake = oldLength > 0;
        auto setFake = [&](const wchar_t* value) {
            SetEnvironmentVariableW(L"EDGEISLAND_FAKE_OS", value);
            os::resetForTests();
        };
        setFake(L"not-a-version");
        check(!os::version().fake && os::version().build >= 10240,
              "an invalid fake-OS value falls back to the real kernel build");
        setFake(L"10.0.19045");
        check(os::version().build == 19045 && !os::isWindows11(),
              "the fake OS selects the Windows 10 build path");
        check(!os::supportsRoundedCorners(), "Windows 10 does not take the DWM rounded-corner path");
        check(!os::supportsPowerModes(), "Windows 10 does not offer Windows 11 power modes");
        check(!os::supportsNotifyIconSnapshots(), "Windows 10 skips the Windows 11 tray snapshots");
        check(os::notificationShortcut() == L'A', "Windows 10 uses Win+A for Action Center");
        check(std::wstring(os::trayOverflowClasses()[0]) == L"NotifyIconOverflowWindow",
              "Windows 10 looks for the classic tray overflow first");
        check(std::wstring(os::notificationCentreClasses()[0]) == L"Windows.UI.Core.CoreWindow",
              "Windows 10 looks for the classic Action Center window first");

        auto modesDrawn = [&] {
            Bitmap surface(383, 182, PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            View panelView(Surface::Panel);
            panelView.width = 383.f;
            panelView.height = 182.f;
            auto saved = state.controls;
            state.controls = {};
            drawControls(canvas, panelView, 0, 0);
            state.controls = saved;
            for (auto& hit : panelView.hits)
                if (hit.action >= Mode0 && hit.action <= Mode2) return true;
            return false;
        };
        check(!modesDrawn(), "Windows 10 paints no dead power-mode buttons");

        HWND shapeWindow = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 300, 200,
                                           nullptr, nullptr, instance, nullptr);
        check(shapeWindow != nullptr, "created a probe window for the corner fallback");
        auto tenShape = applyWindowShape(shapeWindow, 300, 200);
        check(tenShape == WindowShape::RoundedRegion,
              "Windows 10 uses the rounded-region fallback instead of DWM corners");
        HRGN shapeRegion = CreateRectRgn(0, 0, 1, 1);
        int shapeType = shapeRegion ? GetWindowRgn(shapeWindow, shapeRegion) : ERROR;
        if (shapeRegion) DeleteObject(shapeRegion);
        check(shapeType != ERROR, "the Windows 10 fallback installs a real window region");

        setFake(L"11.0.22621");
        check(applyWindowShape(shapeWindow, 300, 200) == WindowShape::DwmCorners,
              "Windows 11 takes the DWM rounded-corner path");
        RECT work{}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        SetWindowRgn(shapeWindow, nullptr, TRUE);
        SetWindowPos(shapeWindow, nullptr, work.right - 400, work.top + 80, 400, 500,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        check(notificationFlyoutWindow(shapeWindow),
              "a right-edge flyout shape is recognised as the notification centre");
        SetWindowPos(shapeWindow, nullptr, work.left + 100, work.top + 80, 400, 500,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        check(!notificationFlyoutWindow(shapeWindow),
              "a centred shell window is not mistaken for the notification centre");
        SetWindowPos(shapeWindow, nullptr, work.left, work.top,
                     work.right - work.left, work.bottom - work.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        HRGN visibleRegion = CreateRectRgn(work.right - work.left - 400, 0,
                                           work.right - work.left, work.bottom - work.top);
        bool regionSet = visibleRegion && SetWindowRgn(shapeWindow, visibleRegion, TRUE);
        if (!regionSet && visibleRegion) DeleteObject(visibleRegion);
        check(regionSet && notificationFlyoutWindow(shapeWindow),
              "a large transparent host with a right-edge visible region is accepted");
        HRGN fullRegion = CreateRectRgn(0, 0, work.right - work.left, work.bottom - work.top);
        regionSet = fullRegion && SetWindowRgn(shapeWindow, fullRegion, TRUE);
        if (!regionSet && fullRegion) DeleteObject(fullRegion);
        check(regionSet && !notificationFlyoutWindow(shapeWindow),
              "a full-width host region is rejected even when its right edge touches the work area");
        SetWindowRgn(shapeWindow, nullptr, TRUE);
        SetWindowPos(shapeWindow, nullptr, work.right - 1, work.top + 80, 1, 1,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        check(!notificationFlyoutWindow(shapeWindow),
              "a 1x1 right-edge placeholder is not a notification centre");
        if (shapeWindow) DestroyWindow(shapeWindow);
        check(os::isWindows11() && os::supportsRoundedCorners() && os::supportsPowerModes(),
              "Windows 11 enables the rounded-corner and power-mode paths");
        check(os::supportsNotifyIconSnapshots(), "Windows 11 uses tray-icon snapshots");
        check(os::notificationShortcut() == L'N', "Windows 11 uses Win+N for Notification Center");
        check(std::wstring(os::trayOverflowClasses()[0]) == L"TopLevelWindowForOverflowXamlIsland",
              "Windows 11 looks for the XAML tray overflow first");
        check(std::wstring(os::notificationCentreClasses()[0]) == L"XamlExplorerHostIslandWindow",
              "Windows 11 looks for the XAML notification centre first");
        check(modesDrawn(), "Windows 11 paints the three power-mode buttons");

        setFake(L"11.0.22631");
        check(os::version().build == 22631 && os::isWindows11() &&
                  os::notificationShortcut() == L'N' &&
                  std::wstring(os::notificationCentreClasses()[0]) == L"XamlExplorerHostIslandWindow",
              "the 23H2 build keeps the Windows 11 shortcut and XAML route");
        setFake(L"11.0.26100");
        check(os::version().build == 26100 && os::isWindows11() &&
                  std::wstring(os::trayOverflowClasses()[0]) == L"TopLevelWindowForOverflowXamlIsland",
              "a 24H2-style build remains on the Windows 11 tray path");

        if (hadFake) SetEnvironmentVariableW(L"EDGEISLAND_FAKE_OS", oldFake);
        else SetEnvironmentVariableW(L"EDGEISLAND_FAKE_OS", nullptr);
        os::resetForTests();
        check(os::version().build >= 10240, "the real kernel build is readable after the fake-OS test");

        std::ifstream launcherSource("src/launcher.cpp", std::ios::binary);
        std::ifstream appsSource("src/apps.cpp", std::ios::binary);
        std::ifstream taskbarSource("src/taskbar.cpp", std::ios::binary);
        std::ifstream mainSource("src/main.cpp", std::ios::binary);
        std::string launcherText((std::istreambuf_iterator<char>(launcherSource)), std::istreambuf_iterator<char>());
        std::string appsText((std::istreambuf_iterator<char>(appsSource)), std::istreambuf_iterator<char>());
        std::string taskbarText((std::istreambuf_iterator<char>(taskbarSource)), std::istreambuf_iterator<char>());
        std::string mainText((std::istreambuf_iterator<char>(mainSource)), std::istreambuf_iterator<char>());
        check(launcherText.find("os::supportsRoundedCorners") != std::string::npos &&
                  launcherText.find("CreateRoundRectRgn") != std::string::npos &&
                  launcherText.find("applyWindowShape(window") != std::string::npos,
              "the launcher gates DWM corners, keeps a Windows 10 region fallback and calls it on show");
        check(appsText.find("os::notificationShortcut") != std::string::npos,
              "the notification-centre route uses the OS-specific shortcut");
        check(taskbarText.find("os::trayOverflowClasses") != std::string::npos &&
                  taskbarText.find("if(!os::supportsNotifyIconSnapshots())return index") != std::string::npos,
              "the tray overflow gates both the class order and the Windows 11 registry store");
        check(taskbarText.find("Notification Chevron") != std::string::npos &&
                  taskbarText.find("L\"1502\"") != std::string::npos,
              "the tray chevron includes the Windows 10 UIA identity");
        check(mainText.find("Power mode needs Windows 11") != std::string::npos &&
                  mainText.find("Display scaling is limited") != std::string::npos &&
                  mainText.find("SetProcessDPIAware") != std::string::npos,
              "the Controls fallback and DPI fallback messages are wired in main.cpp");
    }

    const auto monitorList = monitorDevices();
    check(!monitorList.empty(), "enumerated at least one real display");
    check(island.device == monitor.szDevice, "primary island is tied to the real primary display");
    check(centerX(island) == (island.screen.rcWork.left + island.screen.rcWork.right) / 2,
          "island center comes from its display work area");

    const std::wstring iniPath = tempIni();
    DeleteFileW(iniPath.c_str());
    ini = iniPath;
    islandOnAllDisplays = true;
    loadPreferences();
    check(!islandOnAllDisplays, "all-displays setting defaults off");

    { std::ofstream old(std::filesystem::path(iniPath),std::ios::binary);
      old << "[Other]\r\nPreserved=1\r\n"; }
    check(savePref(L"IslandAllDisplays", true),"first save succeeds when migrating existing ANSI settings");
    islandOnAllDisplays = false;
    loadPreferences();
    check(islandOnAllDisplays, "settings.ini round-trips the all-displays setting on restart");
    check(GetPrivateProfileIntW(L"Other",L"Preserved",0,ini.c_str())==1,
          "legacy INI conversion preserves unrelated sections");
    saveCardValue(L"Widgets",L"City",L"東京 🏙");
    readCardPreferences();
    check(city==L"東京 🏙","city text survives a Unicode settings round trip");
    city.clear();
    check(std::abs(dock.scale-monitorScale(dock.monitor))<.001f,
          "primary geometry reads the destination monitor scale");
    check(!docksReady(1),"a window with no published frame cannot start taskbar replacement");
    dock.frameReady=true;
    check(docksReady(1) && !docksReady(2),"all attached monitors require a rendered dock");
    dock.frameReady=false;
    {
        View testDock(Surface::Dock);
        testDock.frame={-920,900,-120,980};testDock.scale=1.25f;
        testDock.hit(Tray,300,0,24,44);
        check(trayAnchorX(testDock,-920,301)==-530,
              "drawer follows the painted chevron on a scaled left-hand screen");
        testDock.hits.clear();
        check(trayAnchorX(testDock,-920,100)==-795,
              "a missing tray hit rectangle falls back to the source pointer");
    }

    // Real window creation/teardown. One extra island is expected for every
    // non-primary display; with a single-display machine the expected count is 0.
    islandOnAllDisplays = true;
    std::printf("sync on\n");
    syncIslands();
    std::printf("sync on done active=%p island=%p\n", (void*)activeIsland, (void*)&island);
    for (auto& extra : extraIslands) std::printf("extra=%p hwnd=%p\n", (void*)extra.get(), (void*)extra->hwnd);
    const size_t expectedExtras = monitorList.empty() ? 0 : monitorList.size() - 1;
    check(extraIslands.size() == expectedExtras, "syncIslands creates one island per non-primary display");
    std::vector<HWND> extraHandles;
    for (auto& extra : extraIslands) {
        extraHandles.push_back(extra->hwnd);
        check(IsWindow(extra->hwnd) != FALSE, "secondary island has a real window");
        check(std::abs(extra->scale-monitorScale(extra->monitor))<.001f,
              "secondary island scale belongs to its own display");
        check(!extra->device.empty(), "secondary island has a display device");
        check(!(extra->screen.dwFlags & MONITORINFOF_PRIMARY), "secondary island is not the primary display");
        check(extra->scale >= .75f, "secondary island has a usable DPI scale");
        check(islandForDevice(extra->device) == extra.get(), "display device resolves to its own island");
        POINT topHere{centerX(*extra), extra->screen.rcWork.top};
        check(islandAtPoint(topHere) == extra.get(), "a display's top center resolves to that display's island");
        check(topCenter(*extra, topHere), "secondary island's hover trigger is centered on its display");
        check(topCenter(*extra, POINT{centerX(*extra), extra->screen.rcWork.top + 3}),
              "the secondary hover trigger tolerates a small virtual-top offset");
        check(!topCenter(*extra, POINT{centerX(*extra), extra->screen.rcWork.top + 4}),
              "the secondary hover trigger stays at the display's top edge");
        check(!topCenter(island, topHere), "primary island does not claim a secondary display's top edge");
        auto extraBrightness = readBrightness(extra->device);
        std::printf("secondary device=%ls rect=%ld,%ld..%ld,%ld name=%ls backend=%d internal=%d dim=%d percent=%d\n",
                    extra->device.c_str(), extra->screen.rcMonitor.left, extra->screen.rcMonitor.top,
                    extra->screen.rcMonitor.right, extra->screen.rcMonitor.bottom,
                    extraBrightness.name.c_str(), int(extraBrightness.backend),
                    extraBrightness.internal, extraBrightness.dim, extraBrightness.percent);
        std::printf("secondary name=%ls backend=%d internal=%d dim=%d percent=%d\n",
                    extraBrightness.name.c_str(), int(extraBrightness.backend),
                    extraBrightness.internal, extraBrightness.dim, extraBrightness.percent);
        check(extraBrightness.source == extra->device, "secondary brightness is read from the secondary display");
        check(extraBrightness.percent >= -1 && extraBrightness.percent <= 100,
              "secondary brightness is a real percentage or honestly unsupported");
        check(!extraBrightness.name.empty(), "secondary brightness carries a display name");
        if (extraBrightness.internal) {
            check(extraBrightness.backend == BrightnessBackend::Wmi ||
                  extraBrightness.backend == BrightnessBackend::Gamma,
                  "an internal panel selects WMI (or gamma only after WMI fails)");
            check(extraBrightness.name == L"Laptop display", "an internal panel is named as the laptop display");
        } else {
            check(extraBrightness.backend == BrightnessBackend::Ddc ||
                  extraBrightness.backend == BrightnessBackend::Gamma,
                  "an external monitor selects DDC (or gamma only after DDC fails)");
        }
        auto cachedBrightness = readBrightness(extra->device);
        check(cachedBrightness.backend == extraBrightness.backend,
              "the selected backend is remembered for the same display");
        if (extraBrightness.internal && extraBrightness.backend == BrightnessBackend::Wmi &&
            extraBrightness.percent >= 0) {
            // Exercise the panel's own WMI instance without changing the level:
            // this is the path Windows' brightness slider uses for a laptop panel.
            check(setBrightness(extra->device, extraBrightness.percent),
                  "the internal panel accepts a WMI brightness write");
            auto afterWrite = readBrightness(extra->device);
            check(afterWrite.percent == extraBrightness.percent,
                  "the internal panel re-reads the same WMI brightness after a write");
            int probeValue = extraBrightness.percent > 0 ? extraBrightness.percent - 1 : extraBrightness.percent + 1;
            check(setBrightness(extra->device, probeValue),
                  "the internal panel accepts a changed WMI brightness write");
            auto changed = readBrightness(extra->device);
            check(changed.percent == probeValue,
                  "the internal panel reads back the changed WMI brightness");
            check(setBrightness(extra->device, extraBrightness.percent),
                  "the internal panel restores its original WMI brightness");
        }
    }
    if (!extraIslands.empty()) {
        check(extraIslands.front()->hwnd != island.hwnd, "secondary island is a distinct window");
        island.fullscreen = true;
        extraIslands.front()->goal = 1;
        extraIslands.front()->pageIndex = int(Page::Network);
        check(anyIslandOpen(), "a secondary island stays active while the primary is full-screen");
        check(anyIslandPage(Page::Network), "a secondary page remains eligible for its own card timers");
        island.fullscreen = false;
        extraIslands.front()->goal = 0;
        extraIslands.front()->pageIndex = int(Page::Music);
        check(extraIslands.front()->device != island.device, "secondary island has a distinct display");
    }

    if (!extraIslands.empty()) {
        auto& extra = *extraIslands.front();
        POINT secondaryTop{centerX(extra), extra.screen.rcWork.top};
        checkTopEdge(secondaryTop);
        check(extra.hint, "the real edge watcher raises the secondary island hint");
        check(IsWindowVisible(extra.hwnd) != FALSE, "the secondary hint window is visible at its top edge");
        RECT bounds{};
        GetWindowRect(extra.hwnd, &bounds);
        check(bounds.top == extra.screen.rcWork.top,
              "the secondary island is positioned at its own top edge");
        check(bounds.left >= extra.screen.rcWork.left && bounds.right <= extra.screen.rcWork.right,
              "the secondary island stays inside its own display");
        if (extra.topHoverPending) {
            extra.topHoverPending = false;
            KillTimer(extra.hwnd, TopHover);
        }
        hideIslandHint(extra);
        POINT notTop{centerX(extra), extra.screen.rcWork.top + 20};
        checkTopEdge(notTop);
        check(!extra.hint, "moving away from the secondary display's top edge hides its hint");

        // Moving from the thin top strip into the growing island must not cancel
        // the reveal during its first frames.
        extra.goal = 1;
        extra.progress = .2f;
        extra.openedFromEdge = true;
        extra.reveal = true;
        ShowWindow(extra.hwnd, SW_SHOWNOACTIVATE);
        checkTopEdge(notTop);
        check(extra.goal == 1, "an opening secondary island is not cancelled before it can grow");
        extra.goal = extra.progress = 0;
        extra.openedFromEdge = extra.reveal = false;
    }

    bool destroyed = true;
    islandOnAllDisplays = false;
    std::printf("sync off\n");
    syncIslands();
    std::printf("sync off done\n");
    for (HWND handle : extraHandles) if (IsWindow(handle)) destroyed = false;
    check(destroyed, "turning the setting off destroys every secondary island window");
    check(extraIslands.empty(), "turning the setting off leaves no tracked secondary islands");
    std::printf("active=%p island=%p extras=%zu\n", (void*)activeIsland, (void*)&island, extraIslands.size());
    check(activeIsland == &island, "active island falls back to the primary after teardown");

    // Exercise the actual settings action, not just a direct flag write.
    islandOnAllDisplays = false;
    applyPreference(IslandAllOption);
    check(islandOnAllDisplays, "the settings action turns all-display islands on immediately");
    check(extraIslands.size() == expectedExtras, "the settings action creates secondary windows immediately");
    applyPreference(IslandAllOption);
    check(!islandOnAllDisplays, "the settings action turns all-display islands off immediately");
    check(extraIslands.empty(), "the settings action tears down secondary windows immediately");
    check(activeIsland == &island, "the settings action leaves the primary active");

    // Target resolution is by real GDI source, and missing displays stay missing.
    check(backendFor(true, true) == BrightnessBackend::Wmi,
          "the internal-panel policy selects WMI");
    check(backendFor(false, true) == BrightnessBackend::Ddc,
          "the external-monitor policy selects DDC/CI");
    check(backendFor(true, false) == BrightnessBackend::Gamma &&
          backendFor(false, false) == BrightnessBackend::Gamma,
          "gamma is the last resort when the native backend is unavailable");

    auto primaryBrightness = readBrightness(island.device);
    std::printf("primary device=%ls rect=%ld,%ld..%ld,%ld name=%ls backend=%d internal=%d dim=%d percent=%d\n",
                island.device.c_str(), island.screen.rcMonitor.left, island.screen.rcMonitor.top,
                island.screen.rcMonitor.right, island.screen.rcMonitor.bottom,
                primaryBrightness.name.c_str(), int(primaryBrightness.backend),
                primaryBrightness.internal, primaryBrightness.dim, primaryBrightness.percent);
    std::printf("primary name=%ls backend=%d internal=%d dim=%d percent=%d\n",
                primaryBrightness.name.c_str(), int(primaryBrightness.backend),
                primaryBrightness.internal, primaryBrightness.dim, primaryBrightness.percent);
    check(primaryBrightness.source == island.device, "brightness read is addressed to the requested display");
    check(primaryBrightness.percent >= -1 && primaryBrightness.percent <= 100,
          "brightness read is a real percentage or an honest unsupported value");
    check(!primaryBrightness.name.empty(), "primary brightness carries a display name");
    if (primaryBrightness.internal)
        check(primaryBrightness.name == L"Laptop display", "the internal panel is named Laptop display");
    auto primaryAgain = readBrightness(island.device);
    check(primaryAgain.backend == primaryBrightness.backend,
          "the primary display keeps its selected brightness backend");
    if (!primaryBrightness.internal && primaryBrightness.backend == BrightnessBackend::Ddc &&
        primaryBrightness.percent >= 0) {
        check(setBrightness(island.device, primaryBrightness.percent),
              "the external monitor accepts a DDC/CI brightness write");
        auto externalAfter = readBrightness(island.device);
        check(externalAfter.percent == primaryBrightness.percent,
              "the external monitor re-reads the same DDC/CI brightness after a write");
    }
    resetBrightnessCache();
    auto afterTopologyReset = readBrightness(island.device);
    check(afterTopologyReset.backend == primaryBrightness.backend &&
          afterTopologyReset.name == primaryBrightness.name,
          "a display-topology reset re-probes the same display without cross-addressing");
    if (!primaryBrightness.source.empty()) {
        check(gammaTestApply(primaryBrightness.source, 98),
              "the gamma fallback saves the current ramp and applies Dim");
        check(gammaTestApply(primaryBrightness.source, 100),
              "the gamma fallback restores the saved ramp at 100%");
        gammaTestRestore();
    }
    auto missing = readBrightness(L"\\\\?\\DISPLAY#ITEM5-NOT-PRESENT");
    check(missing.percent == -1, "an unknown display reports unsupported brightness");
    check(!setBrightness(L"\\\\?\\DISPLAY#ITEM5-NOT-PRESENT", 50),
          "an unknown display never falls back to another monitor");

    // Each island owns its page/control state; selecting a page on one must not
    // rewrite the other island's page index.
    auto pageView = std::make_unique<View>(Surface::Island);
    pageView->device = L"\\\\?\\DISPLAY#ITEM5-PAGE";
    pageView->pageIndex = int(Page::Music);
    extraIslands.push_back(std::move(pageView));
    island.pageIndex = int(Page::Music);
    island.controlsPage = false;
    focusIsland(island);
    selectPage(Page::Network);
    check(island.pageIndex == int(Page::Network), "primary island owns its selected page");
    check(extraIslands.back()->pageIndex == int(Page::Music), "selecting a page on the primary leaves the secondary page alone");
    focusIsland(*extraIslands.back());
    selectPage(Page::Controls);
    check(extraIslands.back()->pageIndex == int(Page::Controls), "secondary island owns its selected page");
    check(extraIslands.back()->controlsPage, "secondary island owns its controls-tab state");
    check(island.pageIndex == int(Page::Network), "selecting controls on the secondary leaves the primary page alone");
    extraIslands.clear();
    island.pageIndex = int(Page::Music);
    island.controlsPage = false;
    page = Page::Music;
    controlsTab = false;
    activeIsland = &island;

    auto fake = std::make_unique<View>(Surface::Island);
    fake->device = L"\\\\?\\DISPLAY#ITEM5-FAKE";
    fake->screen = island.screen;
    fake->scale = 1.f;
    auto* fakeRaw = fake.get();
    extraIslands.push_back(std::move(fake));
    check(islandForDevice(L"\\\\?\\DISPLAY#ITEM5-FAKE") == fakeRaw,
          "a secondary display source resolves to its secondary island");
    extraIslands.clear();

    check(brightnessSliderValue(23.f, true) == 100, "island brightness slider top is 100");
    check(brightnessSliderValue(143.f, true) == 0, "island brightness slider bottom is 0");
    check(brightnessSliderValue(10.f, false) == 100, "panel brightness slider top is 100");
    check(brightnessSliderValue(130.f, false) == 0, "panel brightness slider bottom is 0");
    check(brightnessBarValue(21.f, 306.f) == 0, "settings brightness bar starts at 0");
    check(brightnessBarValue(153.f, 306.f) == 50, "settings brightness bar midpoint is 50");
    check(brightnessBarValue(285.f, 306.f) == 100, "settings brightness bar ends at 100");
    check(brightnessLabel(-1, false) == L"None", "an unsupported display has a full-word None label");
    check(brightnessLabel(42, false) == L"42%", "a normal display has a percentage label");
    check(brightnessLabel(42, true) == L"Dim 42%", "gamma-ramp dimming is labelled Dim, not brightness");
    check(textWidth(brightnessLabel(-1, false).c_str(), 9.8f) <= 52.f,
          "the None label fits the brightness chip");
    check(textWidth(brightnessLabel(100, false).c_str(), 9.8f) <= 52.f,
          "the widest percentage label fits the brightness chip");
    check(textWidth(brightnessLabel(100, true).c_str(), 9.8f) <= 52.f,
          "the widest gamma Dim label fits the brightness chip");
    check(textWidth(L"Laptop display", 8.5f, false) <= 367.f,
          "the laptop display name fits the Controls header");
            check(textWidth(L"A very long external monitor", 8.5f, false) <= 367.f,
              "a long monitor name is not clipped by the Controls header");
        check(textWidth(L"Use the window button at top right to start Brave, then pick a playlist below.", 8.5f, false) <= 340.f,
              "the first-run player hint names the window button and fits the page");
    check(settingsRows()[5].label == std::wstring(L"Top island on all displays"),
          "the all-displays toggle is reachable in the settings rows");
    check(settingsRows()[0].label == std::wstring(L"Top-center hover"),
          "the top-hover row is not labelled as primary-only");

    {
        Bitmap surface(400,220,PixelFormat32bppPARGB);
        Graphics graphics(&surface);
        Canvas canvas{graphics};
        auto savedControls = state.controls;
        state.controls = {};
        View dead(Surface::Panel);
        dead.device = L"\\\\?\\DISPLAY#ITEM5-DEAD-SLIDER";
        dead.width = 383.f;
        dead.height = 182.f;
        dead.brightness = -1;
        drawControls(canvas,dead,0,0);
        bool hasBrightnessHit = false;
        for (auto& hit : dead.hits) if (hit.action == Brightness) hasBrightnessHit = true;
        check(!hasBrightnessHit, "an unsupported display never paints a live brightness slider");
        View named(Surface::Island);
        named.device = L"\\\\?\\DISPLAY#ITEM5-NAMED";
        BrightnessInfo namedInfo;
        namedInfo.source = named.device;
        namedInfo.name = L"Laptop display";
        namedInfo.internal = true;
        namedInfo.dim = true;
        namedInfo.percent = 42;
        state.controls.brightnessInfo[named.device] = namedInfo;
        check(displayNameForView(named) == L"Laptop display",
              "the UI names a display from its brightness metadata");
        check(displayDimForView(named), "the UI knows when a display is using gamma Dim");

        state.controls.brightnessSource = dead.device;
        state.controls.brightness = 42;
        dead.brightness = 42;
        drawControls(canvas,dead,0,0);
        hasBrightnessHit = false;
        for (auto& hit : dead.hits) if (hit.action == Brightness) hasBrightnessHit = true;
        check(hasBrightnessHit, "a supported display paints a live brightness slider");
        state.controls = savedControls;
    }

    panel.visible = true;
    panel.pressed = Brightness;
    panel.sliderPreview = 42;
    panel.pointer = 12;
    panel.hot = Brightness;
    dismiss();
    check(panel.pressed == 0 && panel.sliderPreview == -1 && panel.pointer == -1000 && panel.hot == 0,
          "dismiss clears a pending brightness drag on the panel");

    page = Page::Network;
    island.pageIndex = int(Page::Network);
    harnessCommands.clear();
    View secondaryDock(Surface::Dock);
    secondaryDock.device = L"\\\\?\\DISPLAY#ITEM5-NO-ISLAND";
    secondaryDock.screen = island.screen;
    invoke(secondaryDock, Bell, 0.f, 0.f);
    check(centreCalls==1, "secondary bell requests the centre without sending live Windows keys");
    check(harnessCommands.empty(), "a secondary dock without an island does not leak a page action");
    check(page == Page::Network, "a secondary dock without an island leaves the current page alone");

    // A dock on a display with no island of its own still has to open the one
    // player page. The old close path only recognised the primary dock/island,
    // so an extra dock window ignored WM_CLOSE and left the process running.
    View extraDockView(Surface::Dock);
    HWND extraDockWindow = CreateWindowExW(WS_EX_LAYERED, L"EdgeIsland.Native", L"Edge Island Taskbar Test",
                                           WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, &extraDockView);
    check(extraDockWindow != nullptr, "a secondary dock window is created for the close check");
    if (extraDockWindow) {
        extraDockView.visible=true;
        extraDockView.screen=dock.screen;
        extraDockView.scale=1.25f;
        const bool previousFullscreen=fullscreen;
        fullscreen=true;
        render(extraDockView);
        fullscreen=previousFullscreen;
        RECT rendered{};GetWindowRect(extraDockWindow,&rendered);
        check(extraDockView.width>1 && rendered.bottom-rendered.top==LONG(std::ceil(DockHeight*extraDockView.scale)),
              "primary full screen does not block secondary dock rendering");
        const bool wasReplacing=replacement;
        replacement=true;
        auto& bar=extraDockView;
        ShowWindow(extraDockWindow,SW_SHOWNOACTIVATE);
        HMENU shortcuts=buildPowerMenu();
        check(shortcuts && GetMenuItemCount(shortcuts)==20 &&
              GetMenuItemCount(GetSubMenu(shortcuts,18))==4,
              "Start has all shortcut groups and the four power commands");
        popup::begin(shortcuts,1.f);
        HMENU shutdownMenu=GetSubMenu(shortcuts,18);
        popup::begin(shutdownMenu,1.f);
        auto keyChoice=popup::handle(WM_MENUCHAR,MAKEWPARAM('T',MF_POPUP),LPARAM(shortcuts),1.f);
        check(keyChoice && HIWORD(*keyChoice)==MNC_EXECUTE && LOWORD(*keyChoice)==12,
              "dark Start menu retains its Task Manager mnemonic with a submenu open");
        popup::end(shutdownMenu);
        popup::end(shortcuts);
        check(GetMenuItemID(shortcuts,12)==UINT(PowerItem::Tasks) && GetSubMenu(shortcuts,18)==shutdownMenu,
              "restoring menu presentation keeps command ids and submenu handles");
        DestroyMenu(shortcuts);
        // Exercise the actual WM_CONTEXTMENU path. Observe the OS-created
        // popup before cancelling it, without launching a single command.
        static RECT observed{},afterMove{};
        auto previousApps=apps;
        const int previousLimit=bar.limit;
        auto previousScreen=bar.screen;
        std::vector<MONITORINFOEXW> displays;
        EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR display,HDC,LPRECT,LPARAM data)->BOOL{
            MONITORINFOEXW info{sizeof(info)};
            if(GetMonitorInfoW(display,&info))reinterpret_cast<std::vector<MONITORINFOEXW>*>(data)->push_back(info);
            return TRUE;
        },LPARAM(&displays));
        for(auto& screen:displays)for(float scale:{1.f,1.25f,1.5f})for(int count:{1,9}){
            bar.screen=screen;bar.scale=scale;bar.limit=10;apps.resize(count);
            bar.progress=bar.goal=1;bar.started=0;bar.pointer=35;bar.tracking=true;
            render(bar);
            observed=afterMove={};
            POINT startPoint{LONG(std::lround(35*bar.scale)),LONG(32*bar.scale)};
            ClientToScreen(extraDockWindow,&startPoint);
            UINT_PTR probe=SetTimer(nullptr,0,65,[](HWND,UINT,UINT_PTR id,DWORD){
                for(HWND w=nullptr;(w=FindWindowExW(nullptr,w,L"#32768",nullptr));){
                    if(IsWindowVisible(w) && GetWindowThreadProcessId(w,nullptr)==GetCurrentThreadId()){
                        if(IsRectEmpty(&observed)){
                            GetWindowRect(w,&observed);
                            check(!popup::active.empty(),"the live Start popup uses the dark menu renderer");
                            menuPreview(w,L"work\\start-menu-dark.png");
                            SendMessageW(powerMenuOwner,WM_MOUSEMOVE,0,MAKELPARAM(66,26));
                            SendMessageW(powerMenuOwner,WM_MOUSELEAVE,0,0);
                            SendMessageW(powerMenuOwner,WM_TIMER,DockAutoHide,0);
                            return;
                        }
                        GetWindowRect(w,&afterMove);
                        break;
                    }
                }
                KillTimer(nullptr,id);
                EndMenu();
            });
            if(probe)SendMessageW(extraDockWindow,WM_CONTEXTMENU,WPARAM(extraDockWindow),MAKELPARAM(startPoint.x,startPoint.y));
            if(probe)KillTimer(nullptr,probe);
            LONG center=(observed.left+observed.right)/2;
            std::printf("Start popup: scale %.2f apps %d logo %ld menu %ld gap %ld\n",
                        scale,count,startPoint.x,center,bar.frame.top-observed.bottom);
            check(!IsRectEmpty(&observed) && std::abs(center-startPoint.x)<=2 &&
                  observed.bottom<=bar.frame.top && bar.frame.top-observed.bottom<=12,
                  "actual Start popup opens centered above the rendered icon");
            check(EqualRect(&observed,&afterMove) && bar.slideGoal && IsWindowVisible(extraDockWindow),
                  "moving off Start and polling auto-hide leave the menu and dock in place");
            check(!powerMenuOwner && !sentKey && !sentModifier,"dismissal releases the dock without sending any shell shortcut");
            check(popup::active.empty(),"closing Start releases all menu styling resources");
        }
        apps=previousApps;bar.screen=previousScreen;bar.scale=1.25f;bar.limit=previousLimit;
        View player(Surface::Island);
        player.hwnd=extraDockWindow;
        for(int action:{PlayerPrevious,PlayerPlay,PlayerNext,PlayerVolume,PlayerSeek})
            player.hit(action,0,0,10,10);
        check(probeMenu(L"work\\player-menu-dark.png",[&]{playerContextMenu(player,{200,200});}),
              "top island music commands open and release a styled menu");
        HMENU notices=buildNotificationMenu();
        EnableMenuItem(notices,Options,MF_BYCOMMAND|MF_GRAYED);
        CheckMenuItem(notices,Music,MF_BYCOMMAND|MF_CHECKED);
        check(probeMenu(L"work\\notice-menu-dark.png",[&]{
            TrackPopupMenu(notices,TPM_RETURNCMD,200,200,0,extraDockWindow,nullptr);
        }),"notification menu supports checked and disabled rows");
        check((GetMenuState(notices,Music,MF_BYCOMMAND)&MF_CHECKED) &&
              (GetMenuState(notices,Options,MF_BYCOMMAND)&MF_GRAYED),"menu styling preserves command state");
        DestroyMenu(notices);
        showLauncher(extraDockWindow,{400,100},true,{});
        HWND search=FindWindowExW(FindWindowW(L"EdgeIsland.Launcher",nullptr),nullptr,L"EDIT",nullptr);
        check(search && probeMenu(L"work\\search-menu-dark.png",[&]{
            SendMessageW(search,WM_CONTEXTMENU,WPARAM(search),MAKELPARAM(300,150));
        }),"Start search opens and releases a styled editing menu");
        if(search){
            SetWindowTextW(search,L"sample search");
            SendMessageW(search,EM_SETSEL,3,5);
            // Only this private test desktop's UI thread receives the chord.
            BYTE original[256]{},keys[256]{};
            const bool saved=GetKeyboardState(original)!=FALSE;
            keys[VK_CONTROL]=keys[VK_LCONTROL]=0x80;
            if(saved && SetKeyboardState(keys)){
                SendMessageW(search,WM_KEYDOWN,'A',1);
                SendMessageW(search,WM_CHAR,1,1);
                SetKeyboardState(original);
            }
            DWORD first{},last{};
            SendMessageW(search,EM_GETSEL,WPARAM(&first),LPARAM(&last));
            check(first==0 && last==13,"Ctrl+A highlights the entire Start search query");
            SendMessageW(search,WM_CHAR,'a',1);
            wchar_t queryText[32]{};
            GetWindowTextW(search,queryText,ARRAYSIZE(queryText));
            check(!wcscmp(queryText,L"a"),"the next character replaces the entire search selection");
        }
        closeLauncher();
        disposeLauncher();
        resetDockInteraction(bar);
        render(bar);
        showDock(bar,false);
        const double began=bar.phaseAt;
        advanceDock(bar,began+50);
        showDock(bar,false);
        check(bar.phaseAt==began && bar.phase==DockPhase::Collapse && bar.morph<1,
              "the 50 ms auto-hide poll cannot restart a collapse");
        float previous=bar.morph;
        bool monotone=true;
        for(int ms=51;ms<=DockCollapseMs;++ms){
            advanceDock(bar,began+ms);
            monotone&=bar.morph<=previous && bar.morph>=0;
            previous=bar.morph;
        }
        check(monotone && bar.morph==0 && bar.phase==DockPhase::Drop && bar.slide==1,
              "the outline contracts continuously before the drop");
        for(float scale:{1.f,1.25f,2.f}){
            bar.scale=scale;
            SIZE size{LONG(std::ceil(bar.width*scale)),LONG(std::ceil(bar.height*scale))};
            std::vector<BYTE> pixels(size.cx*size.cy*4);
            paintSurface(bar,size,pixels.data());
            int minX=size.cx,maxX=-1,minY=size.cy,maxY=-1,count=0;
            for(int y=0;y<size.cy;++y)for(int x=0;x<size.cx;++x){
                if(pixels[(y*size.cx+x)*4+3]<128)continue;
                minX=std::min(minX,x);maxX=std::max(maxX,x);
                minY=std::min(minY,y);maxY=std::max(maxY,y);++count;
            }
            float diameter=DockDropDiameter*scale;
            check(std::abs(maxX-minX+1-diameter)<2 && std::abs(maxY-minY+1-diameter)<2 &&
                  std::abs(count/(diameter*diameter)-.7854f)<.04f && bar.hits.empty(),
                  "the last frame is a round, non-interactive drop at each DPI");
        }
        const double falling=bar.phaseAt;
        advanceDock(bar,falling+DockDropMs/2);
        check(std::abs(bar.slide-.75f)<.001f && bar.morph==0,"a circular drop accelerates downward");
        showDock(bar,true);
        check(bar.phase==DockPhase::Rise && bar.phaseFrom==bar.slide,"a reversal starts at the current drop height");
        advanceDock(bar,bar.phaseAt+DockRiseMs);
        advanceDock(bar,bar.phaseAt+DockExpandMs);
        check(bar.phase==DockPhase::Idle && bar.slide==1 && bar.morph==1,"reversal restores the full dock");
        bar.scale=1.25f;
        for(double hz:{60.,120.,144.,240.}){
            bar.frameMs=1000./hz;
            bar.nextFrame=0;
            bar.pointerDirty=true;
            tickDock(bar,100.);
            bar.pointerDirty=true;
            double next=tickDock(bar,101.);
            check(std::abs(next-100.-bar.frameMs)<.0001 && bar.pointerDirty,
                  "pointer frames coalesce to the monitor interval");
            tickDock(bar,100.+3.5*bar.frameMs);
            check(!bar.pointerDirty && std::abs(bar.nextFrame-100.-4*bar.frameMs)<.0001,
                  "late frames keep the same cadence without a burst");
        }
        replacement=wasReplacing;
        MSG stale{};
        while (PeekMessageW(&stale, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE)) {}
        proc(extraDockWindow, WM_CLOSE, 0, 0);
        MSG quit{};
        bool quitPosted = false;
        while (PeekMessageW(&quit, nullptr, 0, 0, PM_REMOVE)) {
            if (quit.message == WM_QUIT) { quitPosted = true; break; }
        }
        check(quitPosted,
              "closing a secondary dock window exits Edge Island instead of ignoring the close");
        DestroyWindow(extraDockWindow);
    }

    page = Page::Music;
    island.pageIndex = int(Page::Music);

    auto savedControls = state.controls;
    state.controls.brightnessSource = L"DISPLAY-A";
    state.controls.brightness = 42;
    View viewA(Surface::Island), viewB(Surface::Island);
    viewA.device = L"DISPLAY-A";
    viewA.brightness = 42;
    viewB.device = L"DISPLAY-B";
    check(brightnessForView(viewA) == 42, "a view shows the brightness read for its own display");
    viewA.brightness = -1;
    check(brightnessForView(viewA) == -1, "opening Controls does not present a cached value as current");
    viewA.brightness = 42;
    check(brightnessForView(viewB) == -1, "a view never borrows another display's brightness");
    state.controls.brightnessByDisplay[L"DISPLAY-A"] = 42;
    state.controls.brightnessByDisplay[L"DISPLAY-B"] = 70;
    state.controls.brightnessSource = L"DISPLAY-B";
    state.controls.brightness = 70;
    viewB.brightness = 70;
    check(brightnessForView(viewA) == 42, "concurrent Controls surfaces keep display A's published reading");
    check(brightnessForView(viewB) == 70, "concurrent Controls surfaces keep display B's published reading");
    state.controls = savedControls;

    // Exercise the real invoke() path with a spy standing in for the system
    // worker. This checks target selection and that a commit is one command.
    harnessCommands.clear(); harnessValues.clear(); harnessBrightnessTarget.clear();
    View target(Surface::Island);
    target.device = L"\\\\?\\DISPLAY#ITEM5-FAKE";
    target.screen = island.screen;
    target.scale = 1.f;
    activeIsland = &target;
    std::printf("invoke\n");
    invoke(target, Brightness, 0.f, 73.f);
    std::printf("invoke done\n");
    check(harnessBrightnessTarget == target.device, "brightness commit targets the island's display");
    check(harnessCommands.size() == 1 && harnessCommands.front() == Command::Brightness,
          "releasing the slider sends exactly one brightness command");
    check(!harnessValues.empty() && harnessValues.front() >= 0 && harnessValues.front() <= 100,
          "brightness commit is a bounded percentage");

    harnessCommands.clear(); harnessValues.clear(); harnessBrightnessTarget.clear();
    View panelTarget(Surface::Panel);
    panelTarget.device = L"\\\\?\\DISPLAY#ITEM5-PANEL";
    panelTarget.width = 306.f;
    panelTarget.scale = 1.f;
    invoke(panelTarget, BrightnessBar, 153.f, 0.f);
    check(harnessBrightnessTarget == panelTarget.device, "Island settings brightness targets the panel's display");
    check(harnessCommands.size() == 1 && harnessCommands.front() == Command::Brightness,
          "Island settings brightness commits once on release");
    check(!harnessValues.empty() && harnessValues.front() == 50,
          "Island settings brightness maps the bar position to a percentage");
    activeIsland = &island;

    // Notification targets are validated before an executor can see them. The
    // hostile table includes the exact bare separator that reached Explorer.
    std::error_code tempError;
    auto tempFolder=std::filesystem::temp_directory_path(tempError)/
        (L"edge-island-notice-"+std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(tempFolder,tempError);
    auto existingFile=tempFolder/L"existing target.txt";
    { std::ofstream out(existingFile,std::ios::binary|std::ios::trunc); out << "target"; }
    auto unknownFile=tempFolder/L"unknown target.edgeislandtest";
    { std::ofstream out(unknownFile,std::ios::binary|std::ios::trunc); out << "target"; }
    const std::wstring existingPath=existingFile.wstring();
    const std::wstring unknownPath=unknownFile.wstring();
    const std::wstring notepad=L"C:/Windows/System32/notepad.exe";
    const std::wstring folderPath=tempFolder.wstring();
    const std::wstring trailingFolder=folderPath+L"\\";
    const std::wstring missingPath=(tempFolder/L"nope" / L"x.txt").wstring();
    const std::wstring quotedPath=L"\""+existingPath+L"\"";
    const std::wstring validAumid=L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App";
    auto rejectNotice=[&](const std::wstring& text,const char* name){
        auto info=notices::resolve(text,L"",L"",L"");
        int before=noticeShellCalls;
        bool launched=notices::execute(info,noticeLaunchSpy);
        check(!info.actionable(),name);
        check(!launched && noticeShellCalls==before,name);
    };
    rejectNotice(L"\\","bare backslash notification is not launchable");
    rejectNotice(L"\\\\","double backslash notification is not launchable");
    rejectNotice(L"\\\\?\\","device namespace notification is not launchable");
    rejectNotice(L"\\\\?\\UNC\\","UNC namespace notification is not launchable");
    rejectNotice(L"C:","drive-only notification is not launchable");
    rejectNotice(L"C:\\","drive-root notification is not launchable");
    rejectNotice(L"/","bare slash notification is not launchable");
    rejectNotice(L".","dot notification is not launchable");
    rejectNotice(L"..","dot-dot notification is not launchable");
    rejectNotice(L"","empty notification is not launchable");
    rejectNotice(L"   \t  ","whitespace notification is not launchable");
    rejectNotice(missingPath,"non-existent notification path is not launchable");
    std::filesystem::create_directory(tempFolder/L"Work",tempError);
    rejectNotice((tempFolder/L"Work files"/L"missing.txt").wstring(),
                 "missing path with spaces does not launch an existing sibling folder");
    rejectNotice(L"https://","truncated URL notification is not launchable");
    rejectNotice(L"https://www.","truncated www URL notification is not launchable");
    rejectNotice(L"https://example.com:80:90","multi-colon URL notification is not launchable");
    rejectNotice(notepad+L".","executable path with a trailing dot is not launchable");
    rejectNotice(notepad+L"?","executable path with a query delimiter is not launchable");
    rejectNotice(L"https://www","bare www URL notification is not launchable");
    rejectNotice(notepad+std::wstring(1,L'\\'),"executable path with a trailing separator is not launchable");
    rejectNotice(unknownPath,"existing file without an open handler is not launchable");
    rejectNotice(L"C:\\Windows\\System32\\notepad.exe \\","executable path with a space before a trailing separator is not launchable");
    rejectNotice(L"C:\\Windows\\System32\\notepad.exe. \\","executable path with a dot before a trailing separator is not launchable");
    rejectNotice(L"file:///","root file URL is not launchable");

    noticeShellCalls=0; lastNoticeKind=notices::Kind::None; lastNoticeTarget.clear();
    auto plainFileInfo=notices::resolve(existingPath,L"",L"",L"");
    check(plainFileInfo.kind==notices::Kind::File && plainFileInfo.target==existingPath,
          "an existing file with an open handler resolves to that file");
    check(notices::execute(plainFileInfo,noticeLaunchSpy) && noticeShellCalls==1,
          "an existing file reaches the executor once");
    auto punctuatedPath=notices::resolve(existingPath+L".",L"",L"",L"");
    check(punctuatedPath.kind==notices::Kind::File && punctuatedPath.target==existingPath,
          "a normal path followed by sentence punctuation still resolves");
    auto parenthesizedPath=notices::resolve(L"("+existingPath+L")",L"",L"",L"");
    check(parenthesizedPath.kind==notices::Kind::File && parenthesizedPath.target==existingPath,
          "a parenthesized normal path still resolves");
    noticeShellCalls=0;
    auto quotedInfo=notices::resolve(quotedPath,L"",L"",L"");
    check(quotedInfo.kind==notices::Kind::File && quotedInfo.target==existingPath,
          "a quoted existing path resolves to the file");
    check(notices::execute(quotedInfo,noticeLaunchSpy) && noticeShellCalls==1,
          "a quoted existing path reaches the executor once");
    auto trailingInfo=notices::resolve(trailingFolder,L"",L"",L"");
    check(trailingInfo.kind==notices::Kind::Folder && trailingInfo.target==folderPath,
          "a trailing backslash is normalized to the existing folder");
    auto linkInfo=notices::resolve(L"https://example.com/path",L"",L"",L"");
    check(linkInfo.kind==notices::Kind::Link && linkInfo.target==L"https://example.com/path",
          "an http(s) URL resolves to a validated link");
    auto localLink=notices::resolve(L"https://localhost",L"",L"",L"");
    check(localLink.kind==notices::Kind::Link && localLink.target==L"https://localhost",
          "a single-label http host remains a valid link");
    auto proseLink=notices::resolve(L"Visit https://example.com.",L"",L"",L"");
    check(proseLink.kind==notices::Kind::Link && proseLink.target==L"https://example.com",
          "a sentence-ending URL still resolves to the URL without its punctuation");
    auto appInfo=notices::resolve(L"",L"",L"",validAumid);
    check(appInfo.kind==notices::Kind::App && appInfo.target==validAumid,
          "a registered AUMID resolves to an app target");
    auto sourceInfo=notices::resolve(L"",L"",L"Calculator",L"");
    check(sourceInfo.kind==notices::Kind::Window && sourceInfo.target==L"Calculator",
          "a known source app falls back to its own window");
    int beforeSource=noticeShellCalls;
    check(notices::execute(sourceInfo,noticeLaunchSpy) && noticeShellCalls==beforeSource+1,
          "the source-window fallback reaches the executor once without a shell path");
    auto bogusAumid=notices::resolve(L"",L"",L"",L"Bogus.App_0000000000000!App");
    int before=noticeShellCalls;
    check(!bogusAumid.actionable() && !notices::execute(bogusAumid,noticeLaunchSpy) && noticeShellCalls==before,
          "a bogus AUMID never reaches the executor");
    notices::Info directFolder{notices::Kind::Folder,L"\\",L"",true};
    notices::Info directLink{notices::Kind::Link,L"https://",L"",true};
    notices::Info directApp{notices::Kind::App,L"Bogus.App_0000000000000!App",L"",true};
    before=noticeShellCalls;
    check(!notices::execute(directFolder,noticeLaunchSpy) && !notices::execute(directLink,noticeLaunchSpy) &&
          !notices::execute(directApp,noticeLaunchSpy) && noticeShellCalls==before,
          "defensively constructed invalid targets never reach the executor");
    int beforeOpen=noticeShellCalls;
    check(!notices::open(directFolder) && !notices::open(directLink) && !notices::open(directApp) &&
          noticeShellCalls==beforeOpen,
          "the public open() path rejects invalid targets without reaching the system shell");
    notices::Info notepadApp{notices::Kind::App,L"C:\\Windows\\System32\\notepad.exe",L"",true};
    check(notices::execute(notepadApp,noticeLaunchSpy) && noticeShellCalls==before+1,
          "an existing executable app target is validated and accepted");
    std::filesystem::remove_all(tempFolder,tempError);

    // Item 6: hostile UTF-16 strings, fallback-aware layout, grapheme-safe
    // truncation and the lookup-URL gate use the production text module.
    auto hasLoneSurrogate=[](const std::wstring& value){
        for(size_t i=0;i<value.size();++i){
            wchar_t c=value[i];
            if(c>=0xD800 && c<=0xDBFF){
                if(i+1>=value.size() || value[i+1]<0xDC00 || value[i+1]>0xDFFF)return true;
                ++i;
            }else if(c>=0xDC00 && c<=0xDFFF)return true;
        }
        return false;
    };
    auto contains=[](const std::wstring& value,const wchar_t* needle){
        return value.find(needle)!=std::wstring::npos;
    };
    auto containsLookup=[](const std::wstring& value){
        std::wstring lower=value;
        for(auto& c:lower)c=wchar_t(std::towlower(c));
        return lower.find(L"unicodecharacter.com")!=std::wstring::npos;
    };
    auto hasBidiControl=[](const std::wstring& value){
        for(wchar_t c:value)
            if(c==0x061C || c==0x200E || c==0x200F || (c>=0x202A && c<=0x202E) || (c>=0x2066 && c<=0x2069))return true;
        return false;
    };
    auto visiblePixels=[](Bitmap& bitmap){
        int count=0;
        for(UINT y=0;y<bitmap.GetHeight();++y)for(UINT x=0;x<bitmap.GetWidth();++x){
            Color color;bitmap.GetPixel(x,y,&color);if(color.GetA()>20)++count;
        }
        return count;
    };

    float warmMeasure=text::measure(L"x",11,false);
    check(warmMeasure>0,"text engine resolves a measurable glyph on first use");
    std::printf("text: engine warm in the harness (first-use cost measured by text_probe); scratch %.1f MB\n",1400.0*320.0*4.0/1024.0/1024.0);

    const std::wstring family=L"👨‍👩‍👧‍👦";
    const std::wstring hostile=L"𝐒𝐚𝐦 𝓢𝓪𝓶 Ｓａｍ A\u0301\u0307\u0323 "+family+L" 🇦🇺 👍🏽 مرحبا שלום A\u2068B\u2069 \u202Eevil\u202C";
    auto clean=text::sanitize(hostile);
    check(contains(clean,L"𝐒𝐚𝐦"),"mathematical alphanumeric text survives sanitizing");
    check(contains(clean,L"Ｓａｍ"),"fullwidth forms survive sanitizing");
    check(contains(clean,L"A\u0301\u0307\u0323"),"stacked combining marks survive sanitizing");
    check(contains(clean,family.c_str()),"ZWJ family emoji survives sanitizing");
    check(contains(clean,L"🇦🇺"),"regional-indicator flag survives sanitizing");
    check(contains(clean,L"👍🏽"),"skin-tone modifier survives sanitizing");
    check(contains(clean,L"مرحبا") && contains(clean,L"שלום"),"RTL letters survive sanitizing");
    check(!hasBidiControl(clean),"bidi isolates and overrides are removed from display text");
    check(!hasLoneSurrogate(clean),"sanitized text never contains a lone surrogate");
    check(contains(clean,L"AB") && contains(clean,L"evil"),"isolate/override characters do not leak into words");

    const std::wstring lookup=L"https://unicodecharacter.com/characters/u-2068?utm_source=chatgpt.com";
    auto lookupMixed=text::sanitize(L"𝐒𝐚𝐦 "+lookup);
    check(contains(lookupMixed,L"𝐒𝐚𝐦"),"a fancy name remains beside a lookup URL");
    check(!containsLookup(lookupMixed),"the codepoint lookup URL is stripped before any surface sees it");
    auto bareLookup=text::sanitize(L"𝐒𝐚𝐦 unicodecharacter.com/characters/u-2068");
    check(!containsLookup(bareLookup),"a scheme-less codepoint lookup URL is stripped too");
    auto nestedLookup=text::sanitize(L"https://example.com/?u="+lookup);
    check(!containsLookup(nestedLookup),"a lookup URL nested in a genuine URL is stripped");
    auto nestedLink=notices::resolve(nestedLookup,L"",L"",L"");
    check(nestedLink.kind==notices::Kind::Link && !containsLookup(nestedLink.target),
          "the genuine outer URL remains clickable after nested lookup removal");
    auto separatorLookup=text::sanitize(L"q=unicodecharacter.com/characters/u-2068");
    check(!containsLookup(separatorLookup),"a lookup URL immediately after '=' is stripped");
    check(text::sanitize(L"unicodecharacter.com/characters/u-2068").empty(),
          "a bare lookup URL alone cannot become a notification");
    check(text::sanitize(L"https://unicodecharacter.com/characters").empty(),
          "the lookup-service root path is stripped");
    check(text::sanitize(L"https://unicodecharacter.com./characters/u-2068").empty(),
          "a trailing-dot lookup host is stripped");
    check(!notices::resolve(L"https://unicodecharacter.com/characters",L"",L"",L"").actionable(),
          "the lookup-service root is never a clickable target");
    check(text::sanitize(lookup).empty(),"a lookup-only toast cannot become a displayed URL");
    check(text::sanitize(L"\u200D\uFE0F").empty(),"a ZWJ/variation-selector-only title is dropped as invisible");
    check(text::sanitize(L"\u2003\u3000").empty(),"a Unicode-whitespace-only title is dropped as invisible");
    check(!notices::resolve(lookup,L"",L"",L"").actionable(),"a lookup URL is never a clickable target");
    auto realLinkText=text::sanitize(L"𝐒𝐚𝐦 https://example.com/path?q=1");
    check(contains(realLinkText,L"https://example.com/path?q=1"),"a sender's genuine URL remains in display text");
    auto realLink=notices::resolve(realLinkText,L"",L"",L"");
    check(realLink.kind==notices::Kind::Link && realLink.target==L"https://example.com/path?q=1",
          "a genuine URL mixed into a fancy name remains clickable");

    std::wstring controls=L"A\u0001B\u0085C\u200BD";
    auto controlClean=text::sanitize(controls);
    check(!contains(controlClean,L"\u200B") && contains(controlClean,L"A B C D"),
          "C0/C1 controls and zero-width spaces become harmless separators");
    std::wstring lone;lone+=wchar_t(0xD800);lone+=L"x";lone+=wchar_t(0xDC00);
    auto loneClean=text::sanitize(lone);
    check(contains(loneClean,L"\uFFFD") && !hasLoneSurrogate(loneClean),
          "lone surrogates become the visible replacement character");

    struct FontCase {const char* name;std::wstring sample;};
    const FontCase fontCases[]={
        {"mathematical bold",L"𝐒𝐚𝐦"},{"mathematical script",L"𝓢𝓪𝓶"},{"mathematical italic",L"𝑺𝒂𝒎"},
        {"fullwidth",L"Ｓａｍ"},{"combining",L"A\u0301\u0307\u0323"},{"ZWJ family",family},
        {"flag",L"🇦🇺"},{"skin tone",L"👍🏽"},{"Arabic",L"مرحبا"},{"Hebrew",L"שלום"},{"enclosed",L"①ⓐ"},
        {"small caps",L"ꜱᴍᴀʟʟ"}
    };
    for(const auto& item:fontCases){
        auto report=text::fontReport(item.sample,15,true);
        check(report.glyphRuns>0 && report.missingGlyphs==0 && !report.firstFamily.empty(),item.name);
    }
    auto mathReport=text::fontReport(L"𝐒𝐚𝐦",15,true);
    check(mathReport.firstFamily!=L"Segoe UI","mathematical letters resolve through a fallback face");
    check(text::measure(L"𝐒𝐚𝐦",15,true)>0,"fallback text has a real measured width");

    const float one= text::measure(family,15,true);
    const float dots=text::measure(L"…",15,true);
    const std::wstring tail=L"tailtailtailtailtail";
    auto cut=text::truncate(family+tail,one+dots+1,15,true);
    check(cut.compare(0,family.size(),family)==0,"truncation keeps the complete family emoji");
    check(!cut.empty() && cut.back()==0x2026,"truncation ends with a real ellipsis");
    check(!contains(cut,L"tail"),"a long emoji word is actually shortened");
    check(!hasLoneSurrogate(cut),"truncation never leaves a half surrogate");
    auto exact=text::truncate(family+family+family,one*2+dots+1,15,true);
    check(exact==family+family+L"…","an emoji at the exact boundary stays intact and is ellipsized");
    check(!hasLoneSurrogate(exact),"an exact-boundary emoji truncation remains valid UTF-16");
    std::wstring rtlCutText=L"مرحبا بالعالم";
    auto rtlCut=text::truncate(rtlCutText,text::measure(rtlCutText,15,true)*0.72f,15,true);
    check(!rtlCut.empty() && rtlCut.back()==0x2026,"RTL text truncates with a clean ellipsis");
    check(rtlCut.find(L"مرحبا")==0,"RTL truncation keeps a complete leading word");
    check(!hasBidiControl(rtlCut) && !hasLoneSurrogate(rtlCut),"RTL truncation keeps bidi and UTF-16 integrity");

    {
        Bitmap textBitmap(400,80,PixelFormat32bppPARGB);
        Graphics graphics(&textBitmap);graphics.Clear(Color(0));
        text::draw(graphics,L"𝐒𝐚𝐦 "+family,8,8,360,50,22,0xffffffff,true,false);
        check(visiblePixels(textBitmap)>50,"the text layer renders visible pixels");
    }

    // Item 8: Windows-toast suppression decisions, persistence, per-app allow
    // list, payload retention, and honest OS-refusal behavior.
    DeleteFileW(iniPath.c_str());
    silenceWindowsToasts=false;allowedToastApps.clear();
    loadPreferences();
    check(!silenceWindowsToasts,"the Windows-toast toggle is off by default");
    applyPreference(SilenceOption);
    check(silenceWindowsToasts,"the settings action enables Windows-toast suppression");
    loadPreferences();
    check(silenceWindowsToasts,"the suppression toggle survives a restart");
    applyPreference(SilenceOption);
    check(!silenceWindowsToasts,"the settings action disables Windows-toast suppression");
    loadPreferences();
    check(!silenceWindowsToasts,"the disabled suppression toggle survives a restart");

    allowedToastApps={L"com.example.one"};
    saveToastPreferences();
    allowedToastApps.clear();
    loadPreferences();
    check(allowedToastApps.size()==1 && allowedToastApps.count(L"com.example.one"),
          "a per-app allow entry survives a restart");
    allowedToastApps={L"com.example.one",L"com.example.two"};
    saveToastPreferences();
    allowedToastApps.clear();
    loadPreferences();
    check(allowedToastApps.size()==2 && allowedToastApps.count(L"com.example.two"),
          "the per-app allow list round-trips more than one app");
    allowedToastApps.clear();
    saveToastPreferences();
    loadPreferences();
    check(allowedToastApps.empty(),"an empty per-app allow list round-trips as empty");
    check(!toasts::shouldSuppress(true,true,true),"an allowed app keeps its own toast");
    check(toasts::shouldSuppress(true,false,true),"a non-allowed app is suppressed while the master is on");
    check(!toasts::shouldSuppress(false,false,true),"suppression is off while the master toggle is off");
    check(!toasts::shouldSuppress(true,false,false),"the app never claims suppression when Windows is hiding banners");
    check(!toasts::shouldSuppress(true,true,false),"an allowed app is untouched when Windows is hiding banners");
    check(settingsRows()[6].label==std::wstring(L"Don't show Windows toasts"),
          "the Windows-toast master toggle is present in the settings rows");
    check(textWidth(L"Don't show Windows toasts",13,false)<=220.f,
          "the Windows-toast toggle label fits the floating settings panel");
    check(textWidth(L"Don't show Windows toasts",13,false)<=303.f,
          "the Windows-toast toggle label fits the Island settings card");
    check(!instruments::noticeStatus().empty(),"the notification status is never blank");
    check(!instruments::suppressionStatus().empty(),"the suppression status is never blank");

    {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        const auto parse=[](const char* xml){return toasts::bodyProtocol(xml);};
        const std::wstring declared=L"https://example.com/message?id=123&view=thread#reply";
        const auto toastTarget=parse(R"(<toast launch='https://example.com/message?id=123&amp;view=thread#reply' activationType='protocol'><visual><binding><text>https://example.com/different</text></binding></visual><actions><action activationType='protocol' arguments='https://example.com/button'/></actions></toast>)");
        check(toastTarget==declared,"toast body protocol preserves the exact decoded destination");
        check(parse(R"(<toast launch='https://example.com/app' activationType='foreground'/>)").empty(),
              "a foreground app argument is never treated as a URL");
        check(parse(R"(<toast><actions><action activationType='protocol' arguments='https://example.com/button'/></actions></toast>)").empty(),
              "a button destination is not used for a notification body click");
        check(parse(R"(<toast activationType='protocol' launch='https://example.com/app' protocolActivationTargetApplicationPfn='Example_App'/>)").empty(),
              "Windows handles a protocol bound to a specific app");
        check(parse(R"(<!DOCTYPE toast [<!ENTITY x SYSTEM 'file:///unreadable'>]><toast activationType='protocol' launch='&x;'/>)").empty(),
              "a DTD cannot supply notification launch data");
        check(parse("<toast activationType='protocol' launch='https://example.com/app'").empty(),
              "a malformed toast cannot declare a destination");
        winrt::uninit_apartment();

        auto browser=[](const notices::Info& info,std::wstring*){
            return info.target==L"https://example.com/message?id=123&view=thread#reply";
        };
        auto failOpen=[](const notices::Info&,std::wstring*){return false;};
        auto center=[](){return true;};
        auto failCenter=[](){return false;};
        const notices::Info::NativeCard card{42,100,L"Fixture title",L"Fixture body"};
        check(toasts::nativeCardLabelMatches(card,L"Fixture title. Fixture body. . Received at 8:44 PM",L"8:44 PM"),
              "matches the full native row label observed on Windows");
        check(!toasts::nativeCardLabelMatches(card,L"Fixture title. Wrong body. . Received at 8:44 PM",L"8:44 PM") &&
              !toasts::nativeCardLabelMatches(card,L"Fixture title. Fixture body. . Received at 8:45 PM",L"8:44 PM"),
              "rejects the wrong message or time");
        auto native=[](const notices::Info::NativeCard& value){return value.order==42;};
        const auto web=notices::windowsToast(toastTarget,L"Source");
        check(activateNotice(web,browser,failCenter)==NoticeClick::Opened,
              "a toast click opens the declared URL including query and fragment");
        check(activateNotice(web,failOpen,center)==NoticeClick::WindowsCenter,
              "a browser failure defers to the original toast");
        auto opaque=notices::windowsToast(L"example-app:private-argument",L"Source");
        check(opaque.actionable() && opaque.kind==notices::Kind::None &&
              activateNotice(opaque,browser,center)==NoticeClick::WindowsCenter,
              "app-specific activation is handed to Windows without trying an inferred app or URL");
        check(activateNotice(opaque,browser,failCenter)==NoticeClick::Failed,
              "a failed Windows handoff cannot be reported as a successful launch");
        content::notices.clear();
        opaque.card=card;
        check(activateNotice(opaque,failOpen,center,native)==NoticeClick::Opened,
              "a confirmed native card invocation completes the Edge Island click");
        content::notice(L"Fixture toast",L"",{},opaque);
        const auto serial=content::notices.front().serial;
        bannerQueue.push_back(content::notices.front());
        bannerShowing=true;bannerOwner=&island;
        finishNoticeClick(serial,NoticeClick::WindowsCenter);
        finishBannerClick(serial,NoticeClick::WindowsCenter);
        check(content::notices.size()==1 && bannerQueue.empty(),
              "both handoff paths keep the notice available for a retry");
        content::notices.clear();feedback.clear();messageUntil=0;
    }

    std::wstring parsedTitle,parsedBody;
    check(toasts::parsePayload("<toast><visual><binding template=\"ToastGeneric\"><text>Hello</text></binding></visual></toast>",
                               parsedTitle,parsedBody) && parsedTitle==L"Hello",
          "the database payload parser retains a toast title");
    parsedBody.clear();
    check(toasts::parsePayload("<toast><visual><binding><text>Hello</text><text>Body</text></binding></visual></toast>",
                               parsedTitle,parsedBody) && parsedTitle==L"Hello" && parsedBody==L"Body",
          "the database payload parser retains the body while suppression is active");
    check(toasts::parsePayload("<toast><visual><binding><text>Tom &amp; Jerry</text></binding></visual></toast>",
                               parsedTitle,parsedBody) && parsedTitle==L"Tom & Jerry",
          "the database payload parser decodes XML entities");
    check(toasts::parsePayload("<toast><visual><binding><text><b>Bold</b> title</text></binding></visual></toast>",
                               parsedTitle,parsedBody) && parsedTitle==L"Bold title",
          "the database payload parser strips nested formatting tags");
    check(!toasts::parsePayload("<toast><visual><binding></binding></visual></toast>",parsedTitle,parsedBody),
          "the database payload parser rejects a toast with no text");
    check(!toasts::parsePayload("",parsedTitle,parsedBody),
          "the database payload parser rejects an empty payload");
    check(toasts::appLabel(L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App")==
          L"Microsoft.WindowsCalculator_8wekyb3d8bbwe",
          "an AUMID label drops its package activation suffix");
    check(toasts::appLabel(L"")==L"Unknown app","an empty AUMID has an honest fallback label");
    check(toasts::appLabel(L"AVeryLongApplicationUserModelIdThatCannotFitInTheMenu_123456789!App").size()<=42,
          "a long AUMID label is bounded for the allow-list menu");
    check(toasts::parsePayload("<toast><visual><binding><text>Still delivered</text><text>While silenced</text></binding></visual></toast>",
                               parsedTitle,parsedBody) && toasts::shouldSuppress(true,false,true),
          "the listener content is parsed even when its popup is suppressed");
    check(toasts::parsePayload("<toast><visual><binding><text>Allowed app</text></binding></visual></toast>",
                               parsedTitle,parsedBody) && !toasts::shouldSuppress(true,true,true),
          "an allowed app's parsed notification is left for Windows to show");
    allowedToastApps={L"com.example.one"};
    check(toasts::shouldSuppress(true,allowedToastApps.count(L"com.example.one2")!=0,true),
          "an allow entry does not prefix-match a different app");
    silenceWindowsToasts=false;allowedToastApps.clear();instruments::setToastFilter(false,{});
    check(instruments::suppressionStatus().rfind(L"Off",0)==0,
          "the settings status says Off when the master toggle is off");
    silenceWindowsToasts=true;instruments::setToastFilter(true,{});
    check(instruments::suppressionStatus().rfind(L"On",0)==0,
          "the settings status says On when the master toggle is on");
    silenceWindowsToasts=false;instruments::setToastFilter(false,{});

    content::notices.clear();
    content::notice(L"𝐒𝐚𝐦 "+lookup);
    check(content::notices.size()==1 && !containsLookup(content::notices.front().title) && contains(content::notices.front().title,L"𝐒𝐚𝐦"),
          "the content ingestion path strips a lookup URL from a visible title");
    content::notice(lookup);
    check(content::notices.size()==1,"a lookup-only notification is dropped instead of shown blank");
    content::notice(L"\u200D\uFE0F");
    check(content::notices.size()==1,"an invisible-only notification is dropped instead of shown blank");
    content::notices.clear();

    {
        View source(Surface::Island);
        source.screen=island.screen;source.device=island.device;
        source.pageIndex=int(Page::Notices);
        focusIsland(source);
        filterIndex=3;clipOffset=7;
        content::clipboardNotice(L"Image copied to clipboard");
        const auto copied=content::notices.front();
        check(copied.action.actionable() && copied.action.kind==notices::Kind::Clipboard,
              "a copied-image notification carries an explicit Clipboard action");
        clickNotice(copied.serial);
        check(page==Page::Clips && source.goal==1 && filterIndex==0 && clipOffset==0 && !findNotice(copied.serial),
              "the copied-image notice opens Clipboard history at the newest items");

        content::clipboardNotice(L"Screenshot copied to clipboard");
        const auto screenshot=content::notices.front();
        bannerQueue.push_back(screenshot);
        bannerShowing=true;bannerOwner=&source;
        focusIsland(island);
        clickBanner(screenshot.serial);
        check(activeIsland==&source && page==Page::Clips && bannerQueue.empty() && !findNotice(screenshot.serial),
              "the screenshot banner opens Clipboard history on the island that showed it");
        focusIsland(island);
        content::notices.clear();
    }

    // A notice with no target used to vanish as if it had opened something.
    content::notice(L"Notice with no link");
    const unsigned noLinkSerial=content::notices.front().serial;
    clickNotice(noLinkSerial);
    check(content::notices.size()==1,
          "a notice with no target stays in the list instead of pretending to open");
    check(feedback==L"This notice has nothing to open",
          "a notice with no target says so instead of silently doing nothing");
    // The banner is a separate click path: it must not close silently either.
    bannerQueue.push_back(content::notices.front());
    bannerShowing=true;bannerOwner=&island;
    clickBanner(noLinkSerial);
    check(content::notices.size()==1,
          "a banner with no target keeps the notice instead of deleting it");
    check(bannerQueue.empty() && feedback==L"This notice has nothing to open",
          "a banner with no target closes and explains itself");
    feedback.clear();messageUntil=0;bannerFeedback=false;content::notices.clear();bannerQueue.clear();bannerShowing=false;

    {
        const auto root=std::filesystem::path(tempIni()+L".taskbar-pins");
        const auto source=root/L"Explorer", storage=root/L"EdgeIsland"/L"TaskbarPins.dat";
        std::filesystem::create_directories(source);
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        Microsoft::WRL::ComPtr<IPersistFile> file;
        wchar_t executable[MAX_PATH]{};
        GetModuleFileNameW(nullptr,executable,ARRAYSIZE(executable));
        const auto shortcut=source/L"Test pin.lnk";
        const bool created=SUCCEEDED(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&link))) &&
            SUCCEEDED(link->SetPath(executable)) && SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Save(shortcut.c_str(),TRUE));
        check(created,"created a real Explorer-format pin fixture");
        std::vector<DockApp> pins;
        check(initializeDockPins(storage,source,pins) && pins.size()==1 && pins[0].pinned &&
              pins[0].shortcut!=shortcut.wstring() && std::filesystem::exists(pins[0].shortcut),
              "first run imports the shortcut into independent storage");
        if(!pins.empty()){
            const DockApp imported=pins.front();
            check(toggleDockPin(storage,pins,imported) && pins.empty(),"unpin commits an empty taskbar list");
            check(initializeDockPins(storage,source,pins) && pins.empty(),"restart does not reimport an unpinned Explorer shortcut");
            DockApp running{L"fixture-running",L"Fixture window",L"",executable};
            check(toggleDockPin(storage,pins,running) && pins.size()==1 && pins[0].pinned,
                  "a running app without an Explorer shortcut can be pinned");
            std::vector<DockApp> reopened;
            check(initializeDockPins(storage,source,reopened) && reopened.size()==1 &&
                  reopened[0].exe==executable && reopened[0].shortcut.empty(),
                  "local pins retain a launch target after restart");
            check(!toggleDockPin(storage/L"blocked",pins,running) && pins.size()==1,
                  "write failure preserves the current pins");
        }
        file.Reset();link.Reset();CoUninitialize();
        std::error_code ignored;std::filesystem::remove_all(root,ignored);
    }

    // Item 10: the menu's screen placement and keyboard mapping are pure functions
    // of the work area, so they are checked without a real right-click.
    {
        RECT work{100, 50, 1380, 900};
        POINT right = appmenu::placedAt(POINT{1380, 900}, SIZE{300, 400}, work);
        check(right.x + 300 <= work.right - 8, "the app menu never runs off the right edge");
        POINT left = appmenu::placedAt(POINT{100, 900}, SIZE{300, 400}, work);
        check(left.x >= work.left + 8, "the app menu never runs off the left edge");
        POINT bottom = appmenu::placedAt(POINT{600, 900}, SIZE{300, 400}, work);
        check(bottom.y + 400 <= work.bottom - 8, "the app menu never runs off the bottom edge");
        POINT top = appmenu::placedAt(POINT{600, 60}, SIZE{300, 400}, work);
        check(top.y == work.top + 8, "placement clamps at the top instead of flipping below the anchor");
        int budget = appmenu::heightBudget(work, 1.f);
        POINT full = appmenu::placedAt(POINT{600, 900}, SIZE{300, budget}, work);
        check(budget > 0 && full.y >= work.top + 8 && full.y + budget <= work.bottom - 8,
              "a menu sized from the work-area budget stays inside every edge");
        View local(Surface::Dock);
        local.scale=1.5f;local.frame={-1100,824,-300,914};
        local.pointer=23;
        const POINT fixed=dockAppMenuAnchor(local,2);
        local.pointer=180;
        const POINT moved=dockAppMenuAnchor(local,2);
        check(fixed.x==moved.x && fixed.y==moved.y && fixed.x<0,
              "the app menu anchor stays fixed across pointer positions on a scaled secondary dock");
        const RECT aboveDock{-1280,0,0,fixed.y};
        const auto popup=appmenu::placedAt(fixed,{360,420},aboveDock,12);
        check(popup.y+420==local.frame.top-12,"the menu bottom sits above the dock with the DPI-scaled gap");
        check(appmenu::keyCommand(VK_ESCAPE) == appmenu::Key::Close, "Escape closes the app menu");
        check(appmenu::keyCommand(VK_DOWN) == appmenu::Key::Next, "Down moves the app menu selection");
        check(appmenu::keyCommand(VK_UP) == appmenu::Key::Previous, "Up moves the app menu selection");
        check(appmenu::keyCommand(VK_RETURN) == appmenu::Key::Invoke, "Enter invokes the selected app menu entry");
        check(appmenu::keyCommand(VK_DELETE) == appmenu::Key::Remove, "Delete closes the selected window row");
        check(appmenu::keyCommand(VK_F5) == appmenu::Key::None, "unrelated keys pass through the app menu");
        check(appmenu::hookHandles(VK_TAB, false, false, false), "the menu hook takes Tab");
        check(appmenu::hookHandles(VK_DELETE, false, false, false), "the menu hook takes Delete");
        check(!appmenu::hookHandles(VK_TAB, false, true, false), "Alt+Tab is left to Windows");
        check(!appmenu::hookHandles(VK_TAB, false, false, true), "Win+Tab is left to Windows");
        check(!appmenu::hookHandles(VK_ESCAPE, true, false, false), "Ctrl+Escape is left to Windows");
    }

    // Item 12: the island context menu is gone. Every right-click resolves to
    // Start, an app menu, the bell/clock menu, a capture-slot clear, or nothing.
    {
        using K = Surface;
        constexpr size_t None = size_t(-1);
        constexpr int NoAction = -1;
        check(contextTarget(K::Dock, Start, None, 4, false)==ContextTarget::PowerUserMenu &&
              contextTarget(K::Island, Start, None, 4, false)==ContextTarget::None,"only dock Start opens the Windows power-user menu");
        check(contextTarget(K::Dock, AppFirst, 0, 4, false) == ContextTarget::AppMenu, "an app icon right-click opens the app menu");
        check(contextTarget(K::Dock, AppFirst + 3, 3, 4, false) == ContextTarget::AppMenu, "the last app icon opens the app menu");
        check(contextTarget(K::Dock, AppFirst + 4, 4, 4, false) == ContextTarget::None, "an empty app slot raises nothing");
        check(contextTarget(K::Dock, Bell, None, 4, false) == ContextTarget::NotificationMenu, "the bell right-click opens the notification menu");
        check(contextTarget(K::Dock, Clock, None, 4, false) == ContextTarget::NotificationMenu, "the clock right-click opens the notification menu");
        check(contextTarget(K::Dock, NoAction, None, 4, false) == ContextTarget::None, "the dock surface raises no island menu");
        check(contextTarget(K::Island, TabFirst, None, 4, false) == ContextTarget::None, "an island tab raises no island menu");
        check(contextTarget(K::Island, NoAction, None, 4, false) == ContextTarget::None, "the island surface raises no island menu");
        check(contextTarget(K::Island, SlotFirst, None, 4, true) == ContextTarget::ClearCaptureSlot, "an island capture slot still clears on right-click");
        check(contextTarget(K::Island, Bell, None, 4, false) == ContextTarget::None, "no island hit area reaches the notification menu");
        {
            WNDCLASSW probeClass{};
            probeClass.lpfnWndProc = DefWindowProcW;
            probeClass.hInstance = instance;
            probeClass.lpszClassName = L"EdgeIsland.ContextProbe";
            RegisterClassW(&probeClass);
            HWND probeWindow = CreateWindowExW(0, L"EdgeIsland.ContextProbe", L"", WS_POPUP, 300, 200, 400, 100, nullptr, nullptr, instance, nullptr);
            check(probeWindow != nullptr, "created a window for the context-menu point test");
            View probeView(Surface::Dock);
            probeView.hit(Bell, 500, 0, 60, 40);
            POINT mapped = contextClientPoint(probeWindow, MAKELPARAM(820, 220));
            check(mapped.x == 520 && mapped.y == 20, "WM_CONTEXTMENU screen point is converted to client space");
            check(probeView.at(float(mapped.x), float(mapped.y)) == Bell, "the converted context point finds the bell");
            check(probeView.at(820, 220) == Action::None, "the raw screen point would have missed the bell");
            POINT keyboard = contextClientPoint(probeWindow, MAKELPARAM(-1, -1));
            check(keyboard.x == -1 && keyboard.y == -1, "the keyboard menu sentinel is not converted");
            POINT leftEdge = contextClientPoint(probeWindow, MAKELPARAM(-1, 500));
            check(leftEdge.x == -301 && leftEdge.y == 300, "a real screen x=-1 is converted, not treated as a keyboard menu");
            check(!keyboardContext(MAKELPARAM(-1, 500)), "a lone x=-1 is a mouse click, not the keyboard sentinel");
            check(keyboardContext(MAKELPARAM(-1, -1)), "the keyboard sentinel needs both coordinates at -1");
            if (probeWindow) DestroyWindow(probeWindow);
        }

        HMENU m = buildNotificationMenu();
        wchar_t text[80]{};
        auto item = [&](int i, int id, const wchar_t* label) {
            return GetMenuItemID(m, i) == UINT(id) && GetMenuStringW(m, i, text, 80, MF_BYPOSITION) > 0 && !wcscmp(text, label);
        };
        check(GetMenuItemCount(m) == 8, "the bell menu holds the four island commands plus separators");
        check(item(0, Options, L"Island settings"), "the bell menu still opens Island settings");
        check(item(1, Quick, L"Quick controls"), "the bell menu still opens Quick controls");
        check(item(2, Music, L"Music"), "the bell menu still opens Music");
        check(item(4, NotificationsPage, L"Edge Island notifications"), "the bell menu still opens Island notifications");
        check(item(5, WindowsNotificationSettings, L"Windows notification settings"), "the bell menu still opens Windows notification settings");
        check(item(7, Quit, L"Exit Edge Island"), "the bell menu still exits Edge Island");
        DestroyMenu(m);
        check(notificationCommand(Options) == NotificationCommand::IslandSettings, "the settings row dispatches Island settings");
        check(notificationCommand(Quick) == NotificationCommand::QuickControls, "the quick row dispatches Quick controls");
        check(notificationCommand(Music) == NotificationCommand::Music, "the music row dispatches Music");
        check(notificationCommand(NotificationsPage) == NotificationCommand::Notices, "the notices row dispatches the Notices page");
        check(notificationCommand(WindowsNotificationSettings) == NotificationCommand::WindowsSettings, "the settings row dispatches Windows settings");
        check(notificationCommand(Quit) == NotificationCommand::Exit, "the last row dispatches Exit");
        check(notificationCommand(0) == NotificationCommand::None, "an unknown menu id dispatches nothing");
    }

    // ---- the Network page is the player, not a renamed network card ----
    {
        check(int(Page::Network) == 1 && int(Page::Count) == 10, "the Network page still occupies its second tab slot");
        check(islandTabs[0].action == Music && islandTabs[1].action == Network && islandTabs[2].action == Bell,
              "the island's tab order is unchanged around Network");
        check(islandTabs[1].icon == 0xe774, "the Network tab still uses the globe icon");
        page = Page::Music;
        island.pageIndex = int(Page::Music);
        island.width = 416.f;
        island.height = fullHeight();
        island.hits.clear();
        {
            Bitmap surface(416, int(fullHeight()), PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            drawCard(canvas);
        }
        bool coverHit = false, musicPrevious = false, musicToggle = false, musicNext = false;
        for (auto& hit : island.hits) {
            if (hit.action == Music) coverHit = true;
            if (hit.action == Previous) musicPrevious = true;
            if (hit.action == Toggle) musicToggle = true;
            if (hit.action == Next) musicNext = true;
        }
        check(coverHit, "the island's Music-page cover is a hit-testable Music entry point");
        check(musicPrevious && musicToggle && musicNext,
              "the Music tab's bar-and-triangle transport is hit-testable");
        page = Page::Network;
        check(fullHeight() == music::ui::PageHeight, "the Music page grows to the player's measured height");
        check(music::ui::PageHeight == 376.f, "the player page is the measured 376 px, down from 430");

        {
            const auto savedMedia=state.media;
            const auto savedCover=cover, savedBackdrop=backdrop;
            music::Track playing;
            playing.has=playing.playing=true;
            playing.title=L"Fixture track";playing.artist=L"Fixture artist";playing.videoId=L"first";
            state.media.active=true;
            state.media.title=playing.title;state.media.artist=playing.artist;
            cover=std::make_shared<Bitmap>(8,8);backdrop=std::make_shared<Bitmap>(8,4);
            updatePlayerArtwork(playing);
            const auto expectedCover=cover, expectedBackdrop=backdrop;
            playing.playing=false;
            state.media={};cover.reset();backdrop.reset();
            updatePlayerArtwork({});
            updatePlayerArtwork(playing);
            check(playerArtwork.matches(playing) && playerArtwork.cover==expectedCover &&
                  playerArtwork.backdrop==expectedBackdrop,
                  "the returning paused player keeps its cover and background without a Windows media session");

            state.media.active=true;
            state.media.title=playing.title;state.media.artist=playing.artist;
            cover=expectedCover;backdrop=expectedBackdrop;
            playing.videoId=L"second";
            updatePlayerArtwork(playing);
            updatePlayerArtwork(playing);
            check(!playerArtwork.cover && !playerArtwork.backdrop,
                  "another video with the same title cannot inherit the old cover and background");
            cover=std::make_shared<Bitmap>(8,8);backdrop=std::make_shared<Bitmap>(8,4);
            updatePlayerArtwork(playing);
            check(playerArtwork.cover==cover && playerArtwork.backdrop==backdrop,
                  "the replacement track accepts its new artwork");
            state.media=savedMedia;cover=savedCover;backdrop=savedBackdrop;playerArtwork={};
        }

        music::ui::testReset();
        page = Page::Music;
        island.pageIndex = int(Page::Music);
        focusIsland(island);
        lastStats = 12345;
        selectPage(Page::Network);
        check(page == Page::Network && island.pageIndex == int(Page::Network),
              "selecting Network still selects the same page slot");
        check(lastStats == 12345, "selecting Network no longer samples the old network stats");
        check(music::ui::testOpenCount() == 1, "selecting Network opens the player's one surface");

        page = Page::Music;
        island.pageIndex = int(Page::Music);
        openPlayerPage(island);
        check(page == Page::Network, "the cover Music tile opens the Network player page");
        page = Page::Music;
        island.pageIndex = int(Page::Music);
        invoke(island, Music, 0.f, 0.f);
        check(page == Page::Network, "the island cover Music action opens the Network player page");
        page = Page::Music;
        island.pageIndex = int(Page::Music);
        invoke(island, int(TabFirst) + int(Page::Network), 0.f, 0.f);
        check(page == Page::Network, "the bell menu's Music target is the Network page");
        page = Page::Music;
        island.pageIndex = int(Page::Music);
        View dockOnly(Surface::Dock);
        dockOnly.device = L"\\\\?\\DISPLAY#ITEM6-NO-ISLAND";
        dockOnly.screen = island.screen;
        invoke(dockOnly, Music, 0.f, 0.f);
        check(page == Page::Network,
              "the cover Music tile on a dock without an island still opens the one player page");

        music::ui::State player;
        player.track.has = true;
        player.track.playing = true;
        player.track.title = L"Test track";
        player.track.artist = L"Test artist";
        player.track.position = 30;
        player.track.duration = 120;
        player.flags.valid = true;
        player.flags.shuffleKnown = true;
        player.flags.volume = 70;
        player.flags.shuffle = true;
        player.flags.loop = 2;
        player.paneAlive = true;
        player.paneVisible = false;
        player.selected = 2;
        player.library.auth = music::library::AuthState::SignedIn;
        player.library.everSynced = true;
        player.library.setLists({{L"One", L"1", L"music", false}, {L"Two", L"2", L"video", false},
                                {L"Both", L"3", L"music", true}, {L"Four", L"4", L"video", false},
                                {L"Five", L"5", L"music", false}});
        player.library.reads = {{L"music", L"music.youtube.com", L"", L"", L"out", L"", 0, 0, false},
                                {L"video", L"www.youtube.com", L"", L"", L"out", L"", 0, 0, false}};
        player.library.status = L"Test status";
        music::ui::testSetState(player);

        {
            auto view = std::make_unique<View>(Surface::Island);
            auto& playerView = *view;
            playerView.screen = island.screen;
            playerView.pageIndex = int(Page::Network);
            playerView.visible = true;
            playerView.progress = playerView.goal = 1.f;
            HWND playerWindow = CreateWindowExW(WS_EX_LAYERED, L"EdgeIsland.Native", L"Player hover test",
                WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, &playerView);
            check(playerWindow != nullptr, "created a layered player for the hover check");
            if (playerWindow) {
                testSourceVolume(playerView);
                testIslandMotion(playerView);
                render(playerView);
                const int playerLeft = int((playerView.width - music::ui::PageWidth) / 2.f);
                const int transportY = int(music::ui::TransportY);
                auto movePointer = [&](int x) {
                    playerView.frameReady = false;
                    SendMessageW(playerWindow, WM_MOUSEMOVE, 0, MAKELPARAM(playerLeft + x, transportY));
                    return playerView.frameReady;
                };
                check(movePointer(112) && playerView.hot == PlayerShuffle,
                      "moving onto Shuffle paints a frame without waiting for the player timer");
                check(!movePointer(113) && playerView.hot == PlayerShuffle,
                      "moving within the same player control does not paint another frame");
                check(movePointer(288) && playerView.hot == PlayerLoop,
                      "moving to Repeat immediately paints the new highlight");
                check(movePointer(340) && playerView.hot == None,
                      "moving into empty space immediately clears the highlight");
                movePointer(112);
                playerView.frameReady = false;
                SendMessageW(playerWindow, WM_MOUSELEAVE, 0, 0);
                check(playerView.frameReady && playerView.hot == None,
                      "leaving the island clears the highlight before collapse");

                auto longList=player;
                longList.library.reads.clear();
                std::vector<music::Playlist> fixtures(620);
                for(int i=0;i<620;++i)fixtures[i]={L"Fixture",std::to_wstring(i),L"music"};
                longList.library.setLists(std::move(fixtures));
                auto preview=longList;
                auto previewRows=preview.library.lists();
                previewRows[18].title=L"Night Drive";
                previewRows[19].title=L"Piano Sessions";
                previewRows[20].title=L"Evening Mix";
                previewRows[21].title=L"A long playlist name that should stay inside its row without covering the origin";
                previewRows[22].title=L"Sunday Morning";
                preview.library.setLists(std::move(previewRows));
                preview.selected=20;preview.track.title=L"Midnight";preview.track.artist=L"Fixture artist";
                music::ui::testSetState(preview);focusIsland(playerView);
                playerView.playerFocus=PlayerRowFirst;
                for(float scale:{1.f,1.25f,1.5f,2.f}){
                    Bitmap bitmap(int(416*scale),int(music::ui::PageHeight*scale),PixelFormat32bppPARGB);
                    {
                        Graphics graphics(&bitmap);graphics.Clear(Color(shellBackground));
                        graphics.SetSmoothingMode(SmoothingModeAntiAlias);graphics.ScaleTransform(scale,scale);
                        Canvas canvas{graphics};playerView.hits.clear();drawCard(canvas);
                    }
                    check(playerView.thumbTop>=playerView.rollerTop &&
                          playerView.thumbTop+playerView.thumbHeight<=playerView.rollerTop+playerView.rollerHeight &&
                          playerView.rollerTop+playerView.rollerHeight<=music::ui::PageHeight,
                          "scaled long-list frame keeps the selected thumb and rows in the roller");
                    if(scale==1.5f && GetEnvironmentVariableW(L"EDGEISLAND_PLAYER_PREVIEW",nullptr,0)){
                        CLSID png{};CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
                        check(bitmap.Save(L"player-preview.png",&png)==Ok,"saved the fixture player preview");
                    }
                }
                playerView.playerFocus=0;
                longList.selected=0;
                music::ui::testSetState(longList);render(playerView);
                const auto pointerAt=[&](float x,float y){
                    return MAKELPARAM(int(std::lround(x*playerView.scale)),int(std::lround(y*playerView.scale)));
                };
                const float railX=(playerView.width-music::ui::PageWidth)*.5f+381;
                const float top=playerView.rollerTop;
                {
                    auto spot=[&](int action){
                        for(const auto& h:playerView.hits)if(h.action==action)
                            return pointerAt(h.rect.X+h.rect.Width/2,h.rect.Y+h.rect.Height/2);
                        return LPARAM(0);
                    };
                    const auto priorPlay=music::ui::testPlayIndex();
                    auto startMove=[&](int action,LPARAM dest){
                        SendMessageW(playerWindow,WM_LBUTTONDOWN,MK_LBUTTON,spot(action));
                        SendMessageW(playerWindow,WM_MOUSEMOVE,MK_LBUTTON,dest);
                    };
                    // This standalone fixture is outside the application's renderIslands list.
                    auto drop=[&](LPARAM pos){SendMessageW(playerWindow,WM_LBUTTONUP,0,pos);render(playerView);};
                    const auto down=spot(PlayerRowFirst+1);
                    startMove(PlayerGripFirst+2,down);
                    check(playerView.moveTo==1 && playerView.drawnPlaylists[3].id==L"0" &&
                          music::ui::state().library.lists()[0].id==L"0","grip previews movement before drop");
                    drop(down);
                    check(music::ui::state().library.lists()[1].id==L"0" && GetCapture()!=playerWindow,
                          "dragging the dotted grip commits the row by ID");
                    const auto up=spot(PlayerRowFirst);
                    startMove(PlayerMoreFirst+2,up);drop(up);
                    check(music::ui::state().library.lists()[0].id==L"0" && music::ui::testPlayIndex()==priorPlay,
                          "the right handle reorders upward without starting playback");
                    const auto edge=pointerAt(railX-50,top+144);
                    startMove(PlayerGripFirst+2,edge);
                    SendMessageW(playerWindow,WM_TIMER,PlaylistScrollTimer,0);
                    SendMessageW(playerWindow,WM_TIMER,PlaylistScrollTimer,0);
                    check(playerView.moveTo>=4,"holding the grip at the edge scrolls past the original rows");
                    SendMessageW(playerWindow,WM_KEYDOWN,VK_ESCAPE,0);
                    check(music::ui::state().library.lists()[0].id==L"0" && playerView.moveFrom==-1 &&
                          GetCapture()!=playerWindow,"Escape cancels a drag without saving a move");
                    using music::ui::PlaylistEdit;
                    music::ui::testSetState(preview);
                    music::ui::editPlaylist(L"20",PlaylistEdit::Pin);
                    music::ui::editPlaylist(L"18",PlaylistEdit::Pin);
                    music::ui::editPlaylist(L"19",PlaylistEdit::Archive);
                    check(music::ui::editPlaylist(L"20",PlaylistEdit::Move,L"18") &&
                          !music::ui::editPlaylist(L"20",PlaylistEdit::Move,L"21"),
                          "pinned rows reorder together and stay above ordinary rows");
                    music::ui::scroll(1);
                    render(playerView);
                    check(spot(PlayerArchive) && music::ui::state().archivedCount==1,"archive is accessible after hiding a playlist");
                    auto saveOrderFrame=[&](const wchar_t* path){
                        if(!GetEnvironmentVariableW(L"EDGEISLAND_PLAYER_PREVIEW",nullptr,0))return;
                        Bitmap image(624,564,PixelFormat32bppPARGB);
                        {Graphics g(&image);g.Clear(Color(shellBackground));g.SetSmoothingMode(SmoothingModeAntiAlias);
                         g.ScaleTransform(1.5f,1.5f);Canvas canvas{g};playerView.hits.clear();drawCard(canvas);}
                        CLSID png{};CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
                        check(image.Save(path,&png)==Ok,"saved playlist organization preview");
                    };
                    saveOrderFrame(L"work/playlist-order.png");
                    cardAction(PlayerArchive);render(playerView);
                    check(music::ui::state().showingArchive && playerView.drawnPlaylists[2].id==L"19" &&
                          !spot(PlayerGripFirst+2),"archive displays only archived rows");
                    saveOrderFrame(L"work/playlist-archive.png");
                    auto restoreAt=spot(PlayerMoreFirst+2);
                    SendMessageW(playerWindow,WM_LBUTTONDOWN,MK_LBUTTON,restoreAt);drop(restoreAt);
                    check(!music::ui::state().showingArchive && !music::ui::state().archivedCount &&
                          music::ui::state().selectedId==L"19","restoring the last archived row returns to its original location");
                    music::ui::testSetState(longList);render(playerView);
                }
                check(playerView.at(railX,top+4)==PlayerScrollbar && playerView.thumbHeight>=18,
                      "long lists reserve a hit-testable scrollbar outside the rows");
                POINT wheelPoint{int(railX*playerView.scale),int((top+5)*playerView.scale)};
                ClientToScreen(playerWindow,&wheelPoint);
                auto wheel=[&](short delta){SendMessageW(playerWindow,WM_MOUSEWHEEL,MAKEWPARAM(0,delta),MAKELPARAM(wheelPoint.x,wheelPoint.y));};
                wheel(-30);wheel(-30);wheel(-30);
                check(music::ui::state().selected==0,"precision-wheel fragments do not over-scroll");
                wheel(-30);wheel(-240);
                check(music::ui::state().selected==3,"wheel accumulates partial detents and honors multi-detent input");
                SendMessageW(playerWindow,WM_LBUTTONDOWN,MK_LBUTTON,pointerAt(railX,playerView.thumbTop+5));
                SendMessageW(playerWindow,WM_MOUSEMOVE,MK_LBUTTON,pointerAt(railX,top+500));
                SendMessageW(playerWindow,WM_LBUTTONUP,0,pointerAt(railX,top+500));
                check(music::ui::state().selected==619 && GetCapture()!=playerWindow,"dragging outside reaches the last playlist and releases capture");
                cardAction(PlayerRowFirst+619);
                check(music::ui::testPlayIndex()==619,"playlist actions work past row 500");
                SendMessageW(playerWindow,WM_KEYDOWN,VK_HOME,0);SendMessageW(playerWindow,WM_KEYDOWN,VK_NEXT,0);
                check(music::ui::state().selected==5,"Home and Page Down navigate one visible page");
                auto locked=longList;locked.library.auth=music::library::AuthState::SignedOut;
                locked.flags.shuffleKnown=false;locked.flags.loop=-1;
                music::ui::testSetState(locked);render(playerView);
                SendMessageW(playerWindow,WM_KEYDOWN,VK_RETURN,0);
                check(music::ui::testPlayIndex()==619 && playerView.at(railX,top+4)!=PlayerScrollbar,
                      "Enter on the sign-in card cannot play a hidden cached row");
                check(playerView.at(float(playerLeft)+112,music::ui::TransportY)!=PlayerShuffle &&
                      playerView.at(float(playerLeft)+288,music::ui::TransportY)!=PlayerLoop,
                      "unknown modes have no hit targets");
                SendMessageW(playerWindow,WM_KEYDOWN,VK_TAB,0);
                check(playerView.playerFocus!=0,"Tab selects a visible player action");
                auto pending=player;pending.shufflePending=pending.repeatPending=true;
                music::ui::testSetState(pending);render(playerView);
                check(playerView.at(float(playerLeft)+112,music::ui::TransportY)!=PlayerShuffle &&
                      playerView.at(float(playerLeft)+288,music::ui::TransportY)!=PlayerLoop,
                      "pending controls cannot enqueue a second click");
                playerView.playerFocus=0;
                music::ui::testSetState(player);render(playerView);

                // Give the fixture its own display rectangle so the edge
                // watcher selects it instead of the primary island.
                const LONG offset = island.screen.rcMonitor.right - playerView.screen.rcMonitor.left + 1;
                OffsetRect(&playerView.screen.rcMonitor,offset,0);
                OffsetRect(&playerView.screen.rcWork,offset,0);
                extraIslands.push_back(std::move(view));
                focusIsland(playerView);
                cardAction(PlayerPane);
                check(playerView.playerPanePinned && !island.playerPanePinned,
                      "opening the pane pins only the island that requested it");
                auto paneState = player;
                paneState.starting = true;
                music::ui::testSetState(paneState);
                SendMessageW(playerWindow, WM_TIMER, Collapse, 0);
                check(playerView.goal == 1, "leaving the island keeps it open while Brave launches");
                paneState.starting = false;
                paneState.paneVisible = true;
                music::ui::testSetState(paneState);
                const POINT outside{centerX(playerView), playerView.screen.rcWork.bottom - 1};
                playerView.openedFromEdge = true;
                checkTopEdge(outside);
                SendMessageW(playerWindow, WM_TIMER, Collapse, 0);
                check(playerView.goal == 1, "both auto-collapse paths keep the island open while Brave is visible");
                {
                    auto& pane=music::runtime::pane();
                    HWND body=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"",WS_POPUP|WS_VISIBLE,
                                              100,100,720,480,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
                    music::PaneFixture::setWindow(pane,body);
                    pane.prepareStrip();
                    check(pane.show(false),"fixture pane docks to its requesting island");
                    HWND strip=pane.stripWindow();
                    auto videoButton=[&]{
                        RECT bar{};GetClientRect(strip,&bar);
                        if (pane.floating()) bar.bottom=MulDiv(26,GetDpiForWindow(strip),96);
                        LPARAM at=MAKELPARAM(bar.right-MulDiv(66,bar.bottom,36),bar.bottom/2);
                        SendMessageW(strip,WM_LBUTTONDOWN,MK_LBUTTON,at);
                        SendMessageW(strip,WM_LBUTTONUP,0,at);
                        MSG request{};
                        return PeekMessageW(&request,playerWindow,music::PaneModeMessage,music::PaneModeMessage,PM_REMOVE)!=0;
                    };
                    check(videoButton(),"video-only icon is distinct from minimize");
                    SendMessageW(playerWindow,music::PaneModeMessage,31,0);
                    SendMessageW(strip,WM_TIMER,1,0);
                    check(pane.floating() && !playerView.goal && !IsWindowVisible(playerWindow) &&
                          IsWindowVisible(body) && (GetWindowLongPtrW(strip,GWL_EXSTYLE)&WS_EX_TOPMOST) &&
                          !GetWindow(strip,GW_OWNER),"video floats above windows after its island closes");
                    const auto beforeDrag=pane.bodyRect();
                    const auto header=pane.stripRect();
                    const int dpi=GetDpiForWindow(strip), barHeight=MulDiv(26,dpi,96);
                    check(header.bottom==beforeDrag.bottom &&
                          header.top+barHeight==beforeDrag.top,"compact header sits above the video");
                    RECT parked{};
                    GetWindowRect(body,&parked);
                    check(parked.right<=GetSystemMetrics(SM_XVIRTUALSCREEN),
                          "Brave caption and frame are outside the desktop");
                    ShowWindow(strip,SW_SHOWNOACTIVATE);
                    SendMessageW(strip,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(12,10));
                    SendMessageW(strip,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(12,85));
                    SendMessageW(strip,WM_LBUTTONUP,0,MAKELPARAM(12,10));
                    check(pane.bodyRect().top==beforeDrag.top+75 && pane.floating(),
                          "dragging the floating strip moves the body without docking");
                    check(pane.stripRect().top+barHeight==pane.bodyRect().top,
                          "strip and clipped video stay aligned after dragging");
                    auto resizeVideo=[&](int delta,int expected){
                        RECT r{};GetClientRect(strip,&r);
                        const auto corner=MAKELPARAM(r.right-5,r.bottom-5);
                        SendMessageW(strip,WM_LBUTTONDOWN,MK_LBUTTON,corner);
                        SendMessageW(strip,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(delta,delta));
                        SendMessageW(strip,WM_LBUTTONUP,0,corner);
                        GetClientRect(strip,&r);
                        return r.right==expected && r.bottom==barHeight+MulDiv(expected,9,16) &&
                            pane.bodyRect().bottom==pane.stripRect().bottom;
                    };
                    MONITORINFO screen{sizeof(screen)};
                    GetMonitorInfoW(MonitorFromWindow(strip,MONITOR_DEFAULTTONEAREST),&screen);
                    const RECT work=screen.rcWork;
                    check(resizeVideo(-2000,MulDiv(128,dpi,96)),"floating video stops at minimum size");
                    check(resizeVideo(5000,std::min({MulDiv(960,dpi,96),int(work.right-work.left),
                          int(work.bottom-work.top-barHeight)*16/9})),"floating video stops at monitor-safe maximum");
                    SetWindowPos(body,nullptr,100,100,300,200,SWP_NOACTIVATE|SWP_NOZORDER);
                    SendMessageW(strip,WM_TIMER,1,0);
                    RECT restored{};
                    GetWindowRect(body,&restored);
                    check(restored.right<=GetSystemMetrics(SM_XVIRTUALSCREEN) &&
                          restored.right-restored.left==parked.right-parked.left,
                          "a browser frame reset restores the offscreen source");
                    check(videoButton(),"floating strip still exposes the return control");
                    SendMessageW(playerWindow,music::PaneModeMessage,0,0);
                    SendMessageW(strip,WM_TIMER,1,0);
                    check(!pane.floating() && playerView.goal && playerView.playerPanePinned &&
                          IsWindowVisible(playerWindow) && GetWindow(strip,GW_OWNER)==playerWindow,
                          "return reopens the original island and restores pane ownership");
                    pane.hide();
                    music::PaneFixture::setWindow(pane,nullptr);
                    DestroyWindow(body);
                }
                paneState.paneVisible = false;
                music::ui::testSetState(paneState);
                checkTopEdge(outside);
                check(!playerView.playerPanePinned && playerView.goal == 0,
                      "hiding Brave releases the pin and restores edge collapse even if playback remains alive");
                DestroyWindow(playerWindow);
                extraIslands.pop_back();
                focusIsland(island);
                music::ui::testSetState(player);
            }
        }

        page = Page::Network;
        island.pageIndex = int(Page::Network);
        island.width = 416.f;
        island.height = music::ui::PageHeight;
        island.hot = 0;
        island.hits.clear();
        int onLit = 0;
        {
            Bitmap surface(416, int(music::ui::PageHeight), PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            drawCard(canvas);
            for (int y = 114; y < 138; ++y)
                for (int x = 105; x < 136; ++x) {
                    Color px;
                    surface.GetPixel(x, y, &px);
                    if (px.GetRed() >= 200) ++onLit;
                }
        }
        int offLit = 0, offMid = 0;
        {
            auto offPlayer = player;
            offPlayer.flags.shuffle = false;
            music::ui::testSetState(offPlayer);
            Bitmap surface(416, int(music::ui::PageHeight), PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            drawCard(canvas);
            for (int y = 114; y < 138; ++y)
                for (int x = 105; x < 136; ++x) {
                    Color px;
                    surface.GetPixel(x, y, &px);
                    if (px.GetRed() >= 200) ++offLit;
                    if (px.GetRed() >= 90) ++offMid;
                }
            music::ui::testSetState(player);
        }
        check(onLit > 30 && offLit < 5 && offMid > 30,
              "the shuffle icon keeps its shape in both states and is brighter when on");
        auto playerHit = [&](int action) {
            for (auto& hit : island.hits) if (hit.action == action) return true;
            return false;
        };
        // The header's Sync icon is always present; a card action must be below
        // the header so the test cannot mistake the icon for the auth card's button.
        auto playerCardHit = [&](int action) {
            for (auto& hit : island.hits) if (hit.action == action && hit.rect.Y > 180) return true;
            return false;
        };
        check(playerHit(PlayerPrevious) && playerHit(PlayerPlay) && playerHit(PlayerNext),
              "previous, play and next are hit-testable on the Network page");
        check(playerHit(PlayerShuffle) && playerHit(PlayerLoop),
              "shuffle and repeat are hit-testable on the Network page");
        check(playerHit(PlayerSync) && playerHit(PlayerPane),
              "Sync and the pane button are hit-testable on the Music page");
        check(playerHit(PlayerVolume), "the YouTube volume control is hit-testable on the Music page");
        check(playerHit(PlayerSeek), "the player's progress bar is a hit-testable time line");
        check(playerHit(PlayerSignInMusic) && playerHit(PlayerSignInVideo),
              "each origin's sign-in row is hit-testable on the Music page");
        bool powerInHeader = false;
        for (auto& hit : island.hits)
            if (hit.action == PlayerQuitBrowser && hit.rect.Y > 20 && hit.rect.Y < 60) powerInHeader = true;
        check(playerHit(PlayerQuitBrowser) && powerInHeader,
              "the power control sits in the header while a pane exists");
        check(playerHit(PlayerRowFirst + 1) && playerHit(PlayerRowFirst + 3),
              "a signed-out page keeps three roller rows around its sign-in rows");
        check(!playerHit(PlayerRowFirst + 4), "the roller does not paint through the sign-in rows");
        check(playerHit(PlayerDownloadFirst+1) && playerHit(PlayerDownloadFirst+2) &&
              playerHit(PlayerDownloadFirst+3) && !playerHit(PlayerDownloadFirst),
              "the three-row roller gives each visible playlist a distinct save button");
        check(PlayerPrevious > NoticeBannerOpen && int(PlayerGetBrave) < int(ToastAllowFirst),
              "the player's fixed controls keep clear of the notice and toast menu ids");
        {
            View hint(Surface::Island);
            hint.visible=true;hint.hint=true;hint.width=120;hint.height=6;
            hint.device=island.device;hint.screen=island.screen;
            const bool savedHover=hoverOpen;hoverOpen=false;
            View* savedActive=activeIsland;activeIsland=&hint;
            Bitmap surface(120,6,PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            drawIsland(canvas);
            activeIsland=savedActive;hoverOpen=savedHover;
            check(hint.at(60,3)==OpenIsland,
                  "the quiet top strip is a click target when hover-to-open is off");
        }
        check(int(PlayerRowFirst) > int(ToastAllowFirst),
              "the playlist row ids do not collide with the toast app menu ids");
        const float cardLeft = (island.width - music::ui::PageWidth) / 2.f;
        const float cardRight = cardLeft + music::ui::PageWidth;
        bool inside = true, belowTabs = true;
        for (auto& hit : island.hits) {
            if (hit.rect.X < cardLeft || hit.rect.Y < 0 || hit.rect.X + hit.rect.Width > cardRight ||
                hit.rect.Y + hit.rect.Height > music::ui::PageHeight) inside = false;
            if (hit.rect.Y < 20) belowTabs = false;
        }
        check(inside, "every player control fits the island's 400 px card");
        check(belowTabs, "no player control starts in the island's tab strip");

        // With no sign-in prompts the roller has its full five slots. Repaint
        // without attention rows and prove the outer rows still fit.
        {
            auto five = player;
            five.library.reads.clear();
            music::ui::testSetState(five);
            island.hits.clear();
            Bitmap surface(416, int(music::ui::PageHeight), PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            drawCard(canvas);
            bool outer = false, overflow = false, below = true;
            for (auto& hit : island.hits) {
                if (hit.action == PlayerRowFirst + 4) outer = true;
                if (hit.rect.X < cardLeft || hit.rect.X + hit.rect.Width > cardRight ||
                    hit.rect.Y + hit.rect.Height > music::ui::PageHeight) overflow = true;
                if (hit.rect.Y < 20) below = false;
            }
            check(outer && !playerHit(PlayerRowFirst + 5), "the full roller exposes exactly five playlist rows");
            check(!overflow, "the five rows and every control stay inside the 376 px page");
            check(below, "the five-row page also stays below the tab strip");

            for(int i=0;i<5;++i){
                const auto arrow=std::find_if(island.hits.begin(),island.hits.end(),
                    [i](const Hit& h){return h.action==PlayerDownloadFirst+i;});
                const auto* row=drawnPlaylist(island,PlayerDownloadFirst+i);
                check(arrow!=island.hits.end() && arrow->rect.Width>=32 && row &&
                      row->id==five.library.lists()[i].id &&
                      island.at(arrow->rect.X-1,arrow->rect.Y+10)==PlayerRowFirst+i &&
                      island.at(arrow->rect.X+2,arrow->rect.Y+10)==PlayerDownloadFirst+i,
                      "adjacent play and download hit targets resolve to the same playlist");
            }
            auto drawDownload=[&](const wchar_t* preview){
                music::ui::testSetState(five);
                island.hits.clear();
                Bitmap frame(624,564,PixelFormat32bppPARGB);
                {
                    Graphics g(&frame);g.Clear(Color(shellBackground));g.SetSmoothingMode(SmoothingModeAntiAlias);
                    g.ScaleTransform(1.5f,1.5f);Canvas pageCanvas{g};drawCard(pageCanvas);
                }
                if(preview && GetEnvironmentVariableW(L"EDGEISLAND_PLAYER_PREVIEW",nullptr,0)){
                    CLSID png{};CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
                    check(frame.Save(preview,&png)==Ok,"saved a download sheet preview");
                }
            };
            island.downloadPlaylist={L"Evening Mix",L"3",L"music",true};
            drawDownload(L"work/playlist-format.png");
            check(playerHit(DownloadVideo) && playerHit(DownloadAudio) && playerHit(DownloadLocation) &&
                  playerHit(DownloadBack) && !playerHit(PlayerRowFirst+2) && !island.playlistCount,
                  "the format picker replaces the wheel while leaving playback available");
            music::downloads::Status copy;
            copy.playlist=island.downloadPlaylist;copy.folder=L"C:\\playlist";copy.video=true;
            copy.busy=true;copy.progress=57;copy.saved=11;copy.total=20;copy.detail=L"Saving track 12 of 20";
            auto showCopy=[&](const wchar_t* preview=nullptr){
                five.copies=std::make_shared<const std::vector<music::downloads::Status>>(
                    std::vector<music::downloads::Status>{copy});
                drawDownload(preview);
            };
            showCopy(L"work/playlist-progress.png");
            check(playerHit(DownloadPause) && playerHit(DownloadCancel) && !playerHit(DownloadVideo),
                  "an active download can be paused or cancelled without restarting it");
            copy.paused=true;copy.busy=false;showCopy();
            check(playerHit(DownloadResume) && !playerHit(DownloadPause),"paused downloads offer Resume");
            copy.paused=false;copy.failed=true;
            copy.issues={{L"Track one",L"Private or sign-in required."},{L"Track two",L"Video with sound unavailable."}};
            showCopy();
            check(playerHit(DownloadRetry) && playerHit(DownloadOpen) && playerHit(DownloadChangeFormat),
                  "partial playlists offer repair, folder and format actions");
            check(playerHit(DownloadDetails),"an incomplete copy offers per-track reasons");
            downloadCommand(island,DownloadDetails);showCopy();
            check(playerHit(DownloadNextIssue) && !playerHit(DownloadPriorIssue),"details start on the first skipped entry");
            downloadCommand(island,DownloadNextIssue);showCopy();
            check(playerHit(DownloadPriorIssue) && !playerHit(DownloadNextIssue),"details show the last skipped entry");
            downloadCommand(island,DownloadBack);

            copy.failed=false;copy.complete=true;copy.saved=96;copy.total=100;copy.unavailable=4;
            copy.detail=L"Saved for offline playback";
            copy.issues.assign(4,{L"Unavailable song",L"Unavailable on YouTube.",true});
            showCopy(L"work/playlist-unavailable.png");
            check(downloadCounts(copy)==L"96 downloaded · 4 unavailable" &&
                  playerControlLabel(PlayerDownloadFirst+2,five)==downloadCounts(copy) &&
                  text::measure(L"Video  ·  "+downloadCounts(copy),10.5f,true)<=320.f,
                  "the playlist and download sheet report the full saved subset and unavailable count");
            check(playerHit(DownloadRecheck) && playerHit(DownloadOpen) && playerHit(DownloadDetails) &&
                  !playerHit(DownloadRetry) && !playerHit(DownloadUpdate) && playerHit(PlayerPlay),
                  "unavailable tracks keep the saved collection playable and offer a check instead of repair");
            downloadCommand(island,DownloadDetails);showCopy();
            check(playerHit(DownloadNextIssue) && !playerHit(DownloadRetry),
                  "unavailable tracks retain their individual explanations");
            downloadCommand(island,DownloadBack);

            copy.saved=95;copy.failed=true;copy.complete=false;copy.detail=L"File missing or unfinished.";
            copy.issues.push_back({L"Missing song",copy.detail,false});
            showCopy();
            check(downloadCounts(copy)==L"95 downloaded · 4 unavailable · 1 missing" &&
                  text::measure(L"Video  ·  "+downloadCounts(copy),10.5f,true)<=320.f &&
                  playerHit(DownloadRetry) && playerHit(DownloadDetails) && !playerHit(DownloadRecheck),
                  "a genuinely missing eligible track stays visible and retryable alongside unavailable tracks");
            copy.saved=0;copy.total=4;copy.failed=false;copy.detail=L"No tracks available on YouTube.";
            copy.issues.pop_back();showCopy();
            check(downloadCounts(copy)==L"0 downloaded · 4 unavailable" &&
                  playerHit(DownloadRecheck) && !playerHit(DownloadRetry) && playerHit(DownloadDetails) &&
                  playerControlLabel(DownloadRecheck,five)==L"Check availability",
                  "a fully unavailable playlist offers a recheck without claiming there are missing files");
            copy.unavailable=0;copy.total=20;
            copy.issues.clear();
            copy.failed=false;copy.complete=true;copy.saved=20;copy.update=true;copy.detail=L"2 new tracks, 1 removed";
            showCopy(L"work/playlist-update.png");
            check(playerHit(DownloadUpdate) && !playerHit(DownloadRetry) && playerHit(DownloadOnline),
                  "changed snapshots wait for manual Update and can play online once");
            downloadCommand(island,DownloadBack);
            five.localPlayback=true;five.paneAlive=false;five.folderChosen=true;
            five.library.auth=music::library::AuthState::Unknown;
            five.library.everSynced=false;
            showCopy();
            check(playerHit(PlayerPlay) && playerHit(PlayerVolume) && playerHit(PlayerSeek) &&
                  playerHit(PlayerQuitBrowser) && playerHit(PlayerRowFirst+2) && !playerHit(PlayerPane),
                  "offline audio works without a browser or sign-in and leaves the video button disabled");
            five.localVideo=true;showCopy(L"work/playlist-offline.png");
            check(playerHit(PlayerPane),"a local video has its own pane control");
            five.selectedId=L"3";
            five.refreshLibrary({});
            check(five.library.lists().size()==1 && five.library.lists().front().id==L"3",
                  "a saved playlist is discoverable even without a browser cache");
            five.refreshLibrary(player.library);
            check(five.library.lists().size()==5 && five.selected==2,"merging by ID keeps the playlist centred and unique");

            music::ui::testSetState(player);
        }

        player.selected = 0;
        music::ui::testReset();
        music::ui::testSetState(player);
        music::ui::seek(0.42);
        check(music::ui::testSeekCount() == 1 &&
                  std::abs(music::ui::testSeekFraction() - 0.42) < 1e-9 &&
                  std::abs(music::ui::state().track.position - 0.42 * 120) < 1e-6,
              "the time line claims the target at once and seeks the pane player");
        {
            const float barX = (island.width - music::ui::PageWidth) * .5f + music::ui::ProgressX;
            const float half = barX + music::ui::ProgressW * .5f;
            check(std::abs(playerSeekFractionAt(barX, island.width)) < 1e-6f &&
                      std::abs(playerSeekFractionAt(half, island.width) - .5f) < 1e-4f &&
                      playerSeekFractionAt(barX - 40.f, island.width) == 0.f &&
                      playerSeekFractionAt(barX + music::ui::ProgressW + 40.f, island.width) == 1.f,
                  "the time line maps the bar to a clamped fraction");
            music::ui::testReset();
            music::ui::testSetState(player);
            check(beginPlayerSeek(barX + music::ui::ProgressW * .25f),
                  "a press on the time line starts a seek drag");
            updatePlayerSeek(barX + music::ui::ProgressW * .7f);
            finishPlayerSeek(false);
            check(music::ui::testSeekCount() == 1 &&
                      std::abs(music::ui::testSeekFraction() - .7) < 1e-4,
                  "one seek is sent on release at the dragged fraction");
            beginPlayerSeek(half);
            cancelPlayerSeek();
            check(music::ui::testSeekCount() == 1, "cancelling a seek drag sends no seek");
            music::ui::State closedPane = player;
            closedPane.paneAlive = false;
            music::ui::testSetState(closedPane);
            check(!beginPlayerSeek(barX), "a closed pane cannot start a seek drag");
            music::ui::testSetState(player);
        }
        cardAction(PlayerPrevious);
        check(music::ui::testTransportAction() == int(music::Transport::Previous), "the page's previous control drives the previous transport command");
        cardAction(PlayerPlay);
        check(music::ui::testTransportAction() == int(music::Transport::Toggle), "the page's play control drives the toggle transport command");
        cardAction(PlayerNext);
        check(music::ui::testTransportAction() == int(music::Transport::Next), "the page's next control drives the next transport command");
        const auto preClick=music::ui::testModeRevision();
        cardAction(PlayerShuffle);cardAction(PlayerShuffle);
        cardAction(PlayerLoop);cardAction(PlayerLoop);
        check(music::ui::testShuffleCount() == 1 && music::ui::testLoopCount() == 1,
              "the page's shuffle and repeat controls drive the page's own state");
        music::ui::testFinishMode(true,1);music::ui::testFinishMode(false,2);
        music::ui::testPublishModes(preClick);
        check(music::ui::state().flags.shuffle && music::ui::state().flags.loop==2,
              "a read started before rapid clicks cannot roll back either confirmed mode");
        music::ui::testPublishModes(music::ui::testModeRevision());
        check(!music::ui::state().flags.shuffle && music::ui::state().flags.loop==0,
              "a later external mode change appears on the island");
        cardAction(PlayerSync);
        cardAction(PlayerPane);
        cardAction(PlayerOpenBrowser);
        check(music::ui::testSyncCount() == 1 && music::ui::testPaneCount() == 2,
              "the page's Sync, pane toggle and Open browser controls are wired");
        cardAction(PlayerShowCached);
        check(music::ui::state().showCached,
              "the cached-playlists action opens the saved rows instead of starting a check");
        cardAction(PlayerSignInMusic);
        cardAction(PlayerSignInVideo);
        cardAction(PlayerCancelSignIn);
        check(music::ui::testSignInCount() == 2 && music::ui::testCancelSignInCount() == 1,
              "the page's per-origin sign-in rows open their own origin and can be cancelled");
        cardAction(PlayerRowFirst + 2);
        check(music::ui::testSelectedIndex() == 2 && music::ui::testPlayIndex() == 2,
              "one click on a playlist row centres it and starts it");
        check(music::ui::testColdPlayCount() == 1,
              "the cold-play path issues one playlist start, not a second click");
        const auto staleVolumeRead = music::ui::testVolumeRevision();
        music::ui::setVolume(37);
        check(music::ui::testVolumeCount() == 1 && music::ui::testVolumeValue() == 37,
              "the volume control sets YouTube's volume, not the Windows endpoint");
        const auto firstVolumeRequest = music::ui::testVolumeRevision();
        check(music::ui::state().flags.volume == 37,
              "the released volume is visible before the browser confirms it");
        music::ui::testPublishVolume(staleVolumeRead, 70);
        check(music::ui::state().flags.volume == 37,
              "a player read in flight does not snap the slider back after release");
        music::ui::setVolume(62);
        const auto secondVolumeRequest = music::ui::testVolumeRevision();
        music::ui::testFinishVolume(firstVolumeRequest, 37);
        check(music::ui::state().flags.volume == 62,
              "the first command's confirmation cannot replace a newer slider position");
        music::ui::testFinishVolume(secondVolumeRequest, 62);
        music::ui::testPublishVolume(secondVolumeRequest, 37);
        check(music::ui::state().flags.volume == 62,
              "a stale browser read cannot undo the newly confirmed volume");
        music::ui::testPublishVolume(music::ui::testVolumeRevision(), -1);
        check(music::ui::state().flags.volume == 62,
              "a busy browser still displays the last confirmed volume");
        music::ui::setVolume(18);
        music::ui::testFinishVolume(music::ui::testVolumeRevision(), -1);
        check(music::ui::state().flags.volume == 62,
              "a failed volume command returns to the last confirmed setting");
        music::ui::testPublishVolume(music::ui::testVolumeRevision(), 52);
        check(music::ui::state().flags.volume == 52,
              "fresh browser volume changes still update the slider");
        cardAction(PlayerQuitBrowser);
        check(music::ui::testQuitBrowserCount() == 1 && !music::ui::state().paneAlive,
              "the power control ends the pane and then disappears");
        music::ui::testSetState(player);

        // The first-run state is a sign-in card, never a fake empty roller.
        auto drawPlayer = [&](const music::ui::State& value) {
            music::ui::testSetState(value);
            island.hits.clear();
            Bitmap surface(416, int(music::ui::PageHeight), PixelFormat32bppPARGB);
            Graphics graphics(&surface);
            Canvas canvas{graphics};
            drawCard(canvas);
        };
        auto noPane = player;
        noPane.paneAlive = false;
        noPane.paneVisible = false;
        {
            auto idle = noPane;
            idle.track = {};
            music::ui::testSetState(idle);
            Bitmap frame(416, int(music::ui::PageHeight), PixelFormat32bppPARGB);
            Graphics graphics(&frame);
            Canvas canvas{graphics};
            drawCard(canvas);
            Color upper{}, lower{};
            frame.GetPixel(38, 31, &upper);
            frame.GetPixel(38, 150, &lower);
            const auto darkGray = [](Color pixel) {
                return pixel.GetA() == 255 && pixel.GetR() == pixel.GetG() &&
                       pixel.GetG() == pixel.GetB() && pixel.GetR() <= 0x24;
            };
            check(darkGray(upper) && darkGray(lower) && upper.GetR() > lower.GetR(),
                  "the idle player fills the now-playing card with a dark, neutral gray gradient");
        }
        drawPlayer(noPane);
        check(!playerHit(PlayerQuitBrowser),
              "the power control disappears when no pane exists");
        check(!playerHit(PlayerSeek),
              "a closed pane leaves the time line as a picture, not a control");
        drawPlayer(player);

        // Anchor math: right first, then left, then below, all inside the work
        // area. These are the same numbers the window layout uses.
        {
            RECT work{0, 0, 1920, 1040};
            RECT islandRect{752, 0, 1168, 400};
            const auto right = music::placePane(islandRect, work, 610, 8, 36, 360);
            check(right.side == music::PaneSide::Right && right.body.left == 1176 &&
                      right.body.top == 0 && right.body.right == 1912 && right.body.bottom == 610,
                  "the pane fills the right-side slot with a gap at each edge and a fixed height");
            check(right.strip.left == right.body.left && right.strip.right == right.body.right &&
                      right.strip.top == right.body.top && right.strip.bottom == 36,
                  "the header matches the browser's width and top edge");
            RECT rightIsland{1500, 0, 1916, 400};
            const auto below = music::placePane(rightIsland, work, 760, 8, 36, 360);
            check(below.side == music::PaneSide::Below && below.body.top == 408 &&
                      below.body.right == 1912 && below.body.bottom == 1032,
                  "a narrow right-side slot falls back below without covering the island");
            RECT narrowWork{1920, 3, 3456, 963};
            RECT narrowIsland{2480, 3, 2896, 483};
            const auto narrow = music::placePane(narrowIsland, narrowWork, 610, 8, 36, 360);
            check(narrow.side == music::PaneSide::Right && narrow.body.left == 2904 &&
                      narrow.body.right == 3448 && narrow.body.top == 3 && narrow.body.bottom == 613,
                  "the narrower secondary display still fills the room beside its island");
            RECT scaledWork{0, 0, 2560, 1440};
            RECT scaledIsland{700, 0, 1400, 600};
            const auto scaled = music::placePane(scaledIsland, scaledWork, 1140, 12, 54, 540);
            check(scaled.side == music::PaneSide::Right && scaled.body.left == 1412 &&
                      scaled.body.right == 2548 && scaled.body.top == 0 && scaled.body.bottom == 1140 &&
                      scaled.strip.bottom - scaled.strip.top == 54,
                  "the side gaps and header height scale at 150% DPI");
        }


        auto out = player;
        out.library.auth = music::library::AuthState::SignedOut;
        out.library.everSynced = false;
        out.library.setLists({});
        out.library.reads.clear();
        out.signingIn = false;
        drawPlayer(out);
        check(playerHit(PlayerSignInMusic), "a signed-out player shows the YouTube Music sign-in button");
        check(!playerHit(PlayerRowFirst), "a signed-out player paints no fake playlist rows");
        check(!playerHit(PlayerSignInVideo), "the first-run card is one sign-in action, not a list of origin rows");

        auto signedOutCached = player;
        signedOutCached.library.auth = music::library::AuthState::SignedOut;
        signedOutCached.library.everSynced = true;
        drawPlayer(signedOutCached);
        check(playerCardHit(PlayerSignInMusic) && playerCardHit(PlayerShowCached),
              "a signed-out session with saved rows offers both sign-in and cached playlists");
        signedOutCached.showCached = true;
        drawPlayer(signedOutCached);
        check(playerCardHit(PlayerRowFirst + 2),
              "saved playlists stay reachable after the session is proven signed out");

        auto signingIn = out;
        signingIn.signingIn = true;
        drawPlayer(signingIn);
        check(!playerHit(PlayerSignInMusic) && !playerHit(PlayerRowFirst),
              "sign-in in progress replaces the button and the empty list");
        check(playerCardHit(PlayerCancelSignIn),
              "sign-in in progress always keeps a visible Cancel way back");

        auto signedNotRead = player;
        signedNotRead.library.auth = music::library::AuthState::SignedIn;
        signedNotRead.library.everSynced = false;
        signedNotRead.library.setLists({});
        signedNotRead.library.reads.clear();
        drawPlayer(signedNotRead);
        check(playerHit(PlayerSync) && !playerHit(PlayerSignInMusic),
              "signed in but not read yet offers a sync, not sign-in");

        auto unknown = out;
        unknown.library.auth = music::library::AuthState::Unknown;
        unknown.library.busy = false;
        unknown.syncing = false;
        auto savedBrave = music::runtime::install();
        music::runtime::install().exe = LR"(C:\test\brave.exe)";
        drawPlayer(unknown);
        check(playerCardHit(PlayerSync) && playerCardHit(PlayerSignInMusic),
              "an unproven session offers a check and a sign-in instead of claiming signed out");

        auto checking = unknown;
        checking.syncing = true;
        drawPlayer(checking);
        check(!playerCardHit(PlayerSync) && !playerCardHit(PlayerSignInMusic),
              "an in-flight check shows progress instead of a card control it cannot honor");

        auto timedOut = unknown;
        timedOut.syncTimedOut = true;
        drawPlayer(timedOut);
        check(playerCardHit(PlayerSync) && playerCardHit(PlayerSignInMusic) && playerCardHit(PlayerOpenBrowser),
              "a timed-out check ends in Check again, Sign in and Open browser controls");
        check(!playerCardHit(PlayerShowCached),
              "a timed-out check with no cached rows does not offer an empty cached list");
        {
            bool failureInside = true, sized = true;
            for (auto& hit : island.hits) {
                if (hit.action != PlayerSync && hit.action != PlayerSignInMusic &&
                    hit.action != PlayerOpenBrowser) continue;
                if (hit.rect.Width <= 0 || hit.rect.Height <= 0) sized = false;
                if (hit.rect.X < 0 || hit.rect.Y < 0 ||
                    hit.rect.X + hit.rect.Width > 416.f ||
                    hit.rect.Y + hit.rect.Height > music::ui::PageHeight) failureInside = false;
            }
            check(failureInside && sized,
                  "the timeout card's Check again, Sign in and Open browser fit the 376 px page");
        }

        auto signedTimeout = signedNotRead;
        signedTimeout.syncTimedOut = true;
        drawPlayer(signedTimeout);
        check(playerCardHit(PlayerSync) && playerCardHit(PlayerOpenBrowser),
              "a stuck library read ends in Check again and Open browser controls");

        auto cached = timedOut;
        cached.library.everSynced = true;
        cached.library.playlists = player.library.playlists;
        drawPlayer(cached);
        check(playerCardHit(PlayerShowCached), "a timed-out check offers its cached playlists");
        {
            bool actionInside = true, sized = true;
            for (auto& hit : island.hits) {
                if (hit.action != PlayerShowCached) continue;
                if (hit.rect.Width <= 0 || hit.rect.Height <= 0) sized = false;
                if (hit.rect.X < 0 || hit.rect.Y < 0 ||
                    hit.rect.X + hit.rect.Width > 416.f ||
                    hit.rect.Y + hit.rect.Height > music::ui::PageHeight) actionInside = false;
            }
            check(actionInside && sized, "the cached-playlist action fits the 376 px page");
        }
        cached.showCached = true;
        drawPlayer(cached);
        check(playerCardHit(PlayerRowFirst + 2), "cached rows are visible on the page");
        check(playerHit(PlayerSync), "cached rows keep the header retry path instead of dead-ending the list");
        check(music::ui::state().syncTimedOut && music::ui::state().showCached,
              "the settled timeout and cached state survive the page snapshot");
        music::runtime::install() = savedBrave;

        // The card survives a cancelled sign-in: this is the state left after
        // the pane closes without proving LOGGED_IN.
        drawPlayer(out);
        check(playerHit(PlayerSignInMusic), "the sign-in row persists after a cancelled sign-in");
        check(music::ui::signInSignal(true, false, false, L"") == music::ui::SignInSignal::None,
              "the browser's startup gap is not treated as a cancelled sign-in");
        check(music::ui::signInSignal(true, true, false, L"") == music::ui::SignInSignal::Cancelled,
              "a closed sign-in pane cancels the attempt");
        check(music::ui::signInSignal(true, true, true, L"in") == music::ui::SignInSignal::Complete,
              "only the page's own in marker completes sign-in");
        check(music::ui::signInSignal(true, true, true, L"out") == music::ui::SignInSignal::None,
              "a signed-out page does not complete sign-in");
        check(music::ui::signInSignal(false, true, true, L"in") == music::ui::SignInSignal::None,
              "a marker read with no active attempt cannot claim a sign-in");

        std::ifstream cardsSource("src/cards.inl", std::ios::binary);
        std::string cardsText;
        if (cardsSource) cardsText.assign(std::istreambuf_iterator<char>(cardsSource), std::istreambuf_iterator<char>());
        check(!cardsText.empty(), "the replacement source is readable for the regression check");
        // The braced case is the drawCard body; the earlier fullHeight case
        // is a one-line return and must not be mistaken for it.
        size_t netStart = cardsText.find("case Page::Network:{");
        size_t netEnd = cardsText.find("case Page::Settings:", netStart);
        check(netStart != std::string::npos && netEnd != std::string::npos, "the Network page body is present");
        if (netStart != std::string::npos && netEnd != std::string::npos) {
            std::string body = cardsText.substr(netStart, netEnd - netStart);
            check(body.find("stats.network") == std::string::npos, "the Network page no longer paints a network name");
            check(body.find("No active connection") == std::string::npos, "the old no-connection text is gone");
            check(body.find("speed(stats.") == std::string::npos, "the Network page no longer paints network speeds");
            check(body.find("music::ui::state()") != std::string::npos, "the Network page paints the player state");
            check(body.find("PlayerPlay") != std::string::npos, "the player transport is in the Network page body");
            check(body.find("PlayerDownloadFirst") != std::string::npos, "the roller draws download actions");
            check(body.find("playlist.both?") == std::string::npos, "playlist rows no longer render origin tags");
            check(body.find("L\"Quit browser\"") == std::string::npos,
                  "the pane closes with an icon, not a Quit browser text button");
            check(body.find("0xe7e8") != std::string::npos,
                  "the close control uses the Windows power glyph");
            check(body.find("YouTube is not signed in here") != std::string::npos, "the YouTube sign-in row is in the page body");
            check(body.find("L\"Sign in to YouTube Music\"") != std::string::npos,
                  "the first-run card asks for YouTube Music sign-in");
            check(body.find("Create, edit or add to playlists in the pane") != std::string::npos,
                  "the page says playlist editing and adding are the browser-only steps");
            check(body.find("everything else plays here") == std::string::npos,
                  "the signed-in playlist list has no footer hint");
            check(body.find("player itself needs no browser") != std::string::npos,
                  "the page says ordinary playback needs no browser");
            check(body.find("L\"Network\"") == std::string::npos, "the page heading no longer says Network");
            check(body.find("L\"Playlists\"") == std::string::npos, "the Playlists heading is gone");
            check(body.find("L\"Filters ") == std::string::npos, "the filter micro-text is gone");
            check(body.find("syncedAt") == std::string::npos && body.find("filters.version") == std::string::npos,
                  "the playlist-count and filter footer are gone");
            check(body.find("PlayerVolume") != std::string::npos, "the page body has the YouTube volume action");
            check(body.find("sendMusic") == std::string::npos && body.find("Command::Volume") == std::string::npos,
                  "the page volume never routes through the Windows volume command");
        }
        std::ifstream pageSource("src/music/page.cpp", std::ios::binary);
        std::string pageText((std::istreambuf_iterator<char>(pageSource)), std::istreambuf_iterator<char>());
        std::ifstream runtimeSource("src/music/runtime.cpp", std::ios::binary);
        std::string runtimeText((std::istreambuf_iterator<char>(runtimeSource)), std::istreambuf_iterator<char>());
        check(pageText.find("Starting player…") != std::string::npos,
              "a cold playlist start says Starting player... on the page");
        check(music::ui::checkTimedOut(true, 1000, 9000) &&
                  !music::ui::checkTimedOut(true, 1000, 8999) &&
                  !music::ui::checkTimedOut(false, 0, 9000),
              "the page deadline expires once, at eight seconds, and not while idle");
        {
            music::ui::State busy;
            busy.library.busy = true;
            check(music::ui::checking(busy), "a busy library is an active check");
            busy.syncTimedOut = true;
            check(!music::ui::checking(busy), "a timed-out check is no longer in flight");
        }
        check(runtimeText.find("std::try_to_lock") != std::string::npos &&
                  runtimeText.find("publishedPaneAlive") != std::string::npos &&
                  runtimeText.find("publishedPaneVisible") != std::string::npos,
              "pane status reads publish a cache instead of blocking the UI on a cold launch");
        check(runtimeText.find("bool paneAlivePublished()") != std::string::npos &&
                  pageText.find("runtime::paneAlivePublished()") != std::string::npos &&
                  pageText.find("runtime::paneVisiblePublished()") != std::string::npos,
              "the page timer paints published pane state and never queries the pane itself");
        check(pageText.find("runtime::servicePaneVisibility()") != std::string::npos &&
                  pageText.find("runtime::visibilityPending()") != std::string::npos &&
                  runtimeText.find("void servicePaneVisibility()") != std::string::npos,
              "show/hide requests are applied by the page poller, not the UI thread");
        check(runtimeText.find("if (!publishedPaneAlive) publishedPaneVisible = false;") !=
                  std::string::npos,
              "an ensurePane exit cannot overwrite a new show or hide with a stale window read");
        check(runtimeText.find("void publishPaneTransition(bool show)") != std::string::npos &&
                  runtimeText.find("publishedPaneVisible = currentPane.show(true);") !=
                      std::string::npos &&
                  runtimeText.find("publishedPaneVisible = show;") == std::string::npos,
              "every pane path publishes the actual show result, never the requested state");
        check(runtimeText.find("for (int i = 0; i < 20 && !currentPane.responding(); ++i) Sleep(100);") !=
                      std::string::npos &&
                  runtimeText.find("currentSession.isOpen() && !currentPane.responding()") !=
                      std::string::npos,
              "a briefly stalled pane gets a grace period before it is replaced");
        check(pageText.find("COINIT_APARTMENTTHREADED") != std::string::npos,
              "the Brave download page opens without blocking the UI thread");
        check(pageText.find("takePlaybackError") != std::string::npos,
              "a failed playlist start is reported on the page");
        check(runtimeText.find("window.__eimVolume=%d") != std::string::npos &&
                  runtimeText.find("p.setVolume(vol)") != std::string::npos,
              "cold and warm starts restore the saved page volume");
        check(runtimeText.find("bool settlePlayerVolume()") != std::string::npos &&
                  runtimeText.find("SilentVolume") != std::string::npos &&
                  pageText.find("settlePlayerVolume()") != std::string::npos,
              "a silent remembered page volume settles to an audible one");
        {
            const size_t unmuteAt = runtimeText.find("if(want>0&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();");
            const size_t setAt = runtimeText.find("p.setVolume(want);");
            const size_t restoreAt = runtimeText.find("if(!window.__eimReleaseAudio&&vol>0&&p.isMuted&&p.isMuted()&&p.unMute)p.unMute();");
            const size_t applyAt = runtimeText.find("p.setVolume(vol);");
            check(unmuteAt != std::string::npos && setAt != std::string::npos && unmuteAt < setAt &&
                      restoreAt != std::string::npos && applyAt != std::string::npos && restoreAt < applyAt,
                  "unmute precedes a low volume change and is deferred during local playback");
        }
        check(runtimeText.find("ensurePane(request.mute, error, false)") != std::string::npos,
              "the playlist switch starts the one hidden pane when it is missing");
        check(runtimeText.find("beginMediaWarmUp") != std::string::npos &&
                  runtimeText.find("endMediaWarmUp") != std::string::npos,
              "the cold switch primes the hidden pane's media pipeline");
        check(runtimeText.find("showForSignIn") != std::string::npos,
              "the sign-in path shows the one pane at a readable size");
        check(runtimeText.find("playbackDetail") != std::string::npos,
              "the cold switch carries a concrete playback failure to the page");
        std::ifstream braveSource("src/music/brave.cpp", std::ios::binary);
        std::string braveText((std::istreambuf_iterator<char>(braveSource)), std::istreambuf_iterator<char>());
        check(braveText.find("SWP_ASYNCWINDOWPOS") != std::string::npos &&
                  braveText.find("ShowWindowAsync") != std::string::npos,
              "pane positioning and show/hide cannot wait on a browser that stopped responding");
        check(braveText.find("IsHungAppWindow") != std::string::npos,
              "pane style changes are skipped while the browser window is hung");
        check(braveText.find("if (responding()) SetForegroundWindow(window);") != std::string::npos,
              "foreground activation is skipped while the browser window is hung");
        check(braveText.find("options.startHidden") != std::string::npos &&
                  braveText.find("ShowWindowAsync(hwnd_, SW_HIDE)") != std::string::npos &&
                  braveText.find("!hiddenStart_") != std::string::npos,
              "a background check hides Chromium's window and never re-shows it before reading the page");
        check(braveText.find("CoInitializeEx(nullptr, COINIT_MULTITHREADED)") != std::string::npos,
              "audio-session changes initialize COM on their worker thread");
        check(braveText.find("PaneStripClass") != std::string::npos &&
                  braveText.find("WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE") != std::string::npos,
              "the pane's one-control strip is a separate tool window");
        check(pageText.find("pane().prepareStrip(island)") != std::string::npos,
              "the strip is created on the island UI thread before any pane worker");
        check(braveText.find("IsWindowVisible(window) || mediaPrimed_") != std::string::npos,
              "media warm-up does not hide the strip of an already visible pane");
        check(braveText.find("if (!EqualRect(&placement.body, &actual))") != std::string::npos &&
                  braveText.find("lockPaneFrame(window)") != std::string::npos,
              "a restarted pane reapplies the anchor instead of accepting Chromium's old bounds");
        check(braveText.find("if (!layoutPanel())") != std::string::npos &&
                  braveText.find("// Fail closed: no island anchor") != std::string::npos,
              "showing the pane fails closed when there is no island anchor");
        check(braveText.find("raiseStrip") != std::string::npos &&
                  pageText.find("foregroundChanged") != std::string::npos,
              "the island foreground hook raises the strip when the pane is activated");
        check(braveText.find("WM_LBUTTONDOWN") != std::string::npos &&
                  braveText.find("overPaneCollapse(window, point)") != std::string::npos &&
                  braveText.find("pane->hide()") != std::string::npos,
              "the strip handles the dash-collapse gesture");
    }

    // The product's own Volume key round-trips through a temporary app-data
    // directory, so this exercises loadSettings/saveSettings, not a test guess.
    {
        wchar_t temp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temp);
        const std::wstring dir = std::wstring(temp) + L"edge-island-music-state-" +
                                 std::to_wstring(GetCurrentProcessId());
        SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_APPDATA", dir.c_str());
        music::Settings saved;
        saved.volume = 37;
        saved.profileDir=dir+L"\\音楽";
        saved.hasPaneRect=true;
        saved.paneRect={28000,28000,29000,28700};
        music::saveSettings(saved);
        check(music::loadSettings().volume == 37, "the YouTube volume round-trips through music.ini");
        check(music::loadSettings().profileDir==saved.profileDir,"Unicode player profile survives restart");
        check(!music::loadSettings().hasPaneRect,"pane cannot restore onto an absent display");
        saved.paneRect={0,0,800,600};
        saved.volume = -1;
        saved.paneLayout = 2;
        saved.paneOffsetX = 17;
        saved.paneOffsetY = -9;
        music::saveSettings(saved);
        check(music::loadSettings().hasPaneRect,"visible player bounds survive restart");
        check(music::loadSettings().volume == -1, "an unset YouTube volume stays unset on disk");
        check(music::loadSettings().paneLayout == 2 && music::loadSettings().paneOffsetX == 17 &&
                  music::loadSettings().paneOffsetY == -9,
              "the piece-3 pane layout version and manual offset round-trip through music.ini");
        check(music::saveLastPlaylist(L"fixture-b") && music::loadSettings().lastPlaylist==L"fixture-b",
              "the last started playlist ID survives restart");
        music::ui::State centered;
        centered.selectedId=music::loadSettings().lastPlaylist;
        music::library::Store fresh;
        fresh.setLists({{L"A",L"a",L"music"},{L"B",L"fixture-b",L"music",true}});
        centered.refreshLibrary(fresh);
        check(centered.selected==1,"restart centers the cached playlist by id");
        fresh.setLists({{L"B",L"fixture-b",L"music",true},{L"A",L"a",L"music"}});
        centered.refreshLibrary(fresh);
        check(centered.selected==0,"changed library order preserves the centered identity");
        music::library::store()=fresh;
        music::library::save();
        music::library::load();
        auto cachedRows=music::library::snapshot();
        check(cachedRows.lists().size()==2 && cachedRows.lists()[0].both &&
              cachedRows.lists()[1].origin==L"music" && cachedRows.auth==music::library::AuthState::Unknown,
              "both-origin and legacy rows survive a cache round-trip without proving sign-in");
        SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_APPDATA", nullptr);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // Live taskbar previews: one card per window, a bounded strip, a separate
    // close target, and placement that follows the button and the work area.
    {
        RECT work{0,0,1920,1040};
        RECT anchor{500,1000,560,1056};
        auto layout=preview::layoutFor(anchor,work,3,1.f);
        check(layout.shown==3 && layout.hidden==0 && layout.cards.size()==3,
              "one preview card per window of the hovered app");
        check(layout.window.top+layout.height<=anchor.top,
              "the preview sits above the taskbar button");
        check(std::abs((layout.window.left+layout.window.right)/2-(anchor.left+anchor.right)/2)<=1,
              "the preview is centred on its button");
        check(layout.cards.front().left>=0 && layout.cards.back().right<=layout.width &&
                  layout.cards.front().top>=0 && layout.cards.back().bottom<=layout.height,
              "every preview card is inside its popup");
        POINT close{(layout.closes[1].left+layout.closes[1].right)/2,(layout.closes[1].top+layout.closes[1].bottom)/2};
        check(preview::closeAt(layout,close)==1,"a preview x belongs to its own card");
        check(preview::cardAt(layout,close)==-1,"the preview x never activates the window");
        check(layout.closes[1].right-layout.closes[1].left>=28 &&
                  layout.closes[1].bottom-layout.closes[1].top>=24,
              "the preview x hit area is comfortably larger than its glyph");
        POINT body{layout.cards[1].left+24,layout.cards[1].top+12};
        check(preview::cardAt(layout,body)==1,"the card body activates its own window");
        auto many=preview::layoutFor(anchor,work,8,1.f);
        check(many.shown==5 && many.hidden==3 && many.cards.size()==5 && many.height>layout.height,
              "a grouped button shows five cards and summarises the rest as +N more");
        auto narrow=preview::layoutFor({-480,1350,-408,1400},{-900,0,0,1400},8,1.5f);
        check(narrow.shown==4 && narrow.hidden==4 && narrow.window.left>=-900 && narrow.window.right<=0,
              "high-DPI portrait display keeps the preview inside its negative-coordinate work area");
        HWND fixture=CreateWindowExW(0,L"STATIC",L"Preview fixture",WS_POPUP,
                                      0,0,300,200,nullptr,nullptr,instance,nullptr);
        if(!fixture)return 2;
        preview::hover(fixture,L"first",L"First",nullptr,{fixture},anchor,1.f);
        check(preview::testOpenAt({530,1020})==L"first","first hover opens the preview");
        HWND sibling=CreateWindowExW(0,L"STATIC",L"Unrelated card",WS_POPUP,
                                      0,0,300,200,nullptr,nullptr,instance,nullptr);
        if(!sibling)return 2;
        preview::hover(fixture,L"second",L"Second",nullptr,{fixture,sibling},{560,1000,620,1056},1.f);
        check(preview::testOpenAt({590,1020})==L"second","one pointer move between app buttons arms the second preview");
        HWND strip=FindWindowW(L"EdgeIsland.Preview",nullptr);
        HWND firstClose=strip?FindWindowExW(strip,nullptr,L"Button",L"Close Preview fixture"):nullptr;
        check(firstClose!=nullptr,"the private preview exposes the first window's close control");
        if(firstClose){
            for(int click=0;click<2;++click)SendMessageW(firstClose,BM_CLICK,0,0);
            MSG pending{};
            while(PeekMessageW(&pending,strip,WM_APP,0xbfff,PM_REMOVE))DispatchMessageW(&pending);
            check(PeekMessageW(&pending,fixture,WM_CLOSE,WM_CLOSE,PM_REMOVE)!=FALSE,
                  "a queued preview close reaches the original window");
            check(!PeekMessageW(&pending,sibling,WM_CLOSE,WM_CLOSE,PM_REMOVE),
                  "a duplicate queued close cannot hit the newly shifted card");
        }
        preview::dismiss();
        DestroyWindow(sibling);
        DestroyWindow(fixture);
        auto top=preview::layoutFor({500,0,560,56},work,2,1.f);
        check(top.below && top.window.top>=56,
              "a button at the top edge puts the preview below it");
        auto edge=preview::layoutFor({1890,1000,1920,1056},work,3,1.f);
        check(edge.window.right<=work.right && edge.window.left>=work.left,
              "the preview is clamped inside the work area at the screen edge");
        auto scaled=preview::layoutFor(anchor,{0,0,2560,1400},3,1.5f);
        check(scaled.height>=int(layout.height*1.45f) && scaled.height<=int(layout.height*1.55f) &&
                  scaled.window.bottom<=anchor.top,
              "the preview follows the display dpi and still clears the button");
        auto empty=preview::layoutFor(anchor,work,0,1.f);
        check(empty.shown==0 && empty.cards.empty() && empty.width>0 && empty.height>0,
              "a hover with no windows can never produce an empty or stuck popup");
        std::ifstream previewSource("src/preview.cpp",std::ios::binary);
        std::string previewText((std::istreambuf_iterator<char>(previewSource)),std::istreambuf_iterator<char>());
        check(previewText.find("DwmRegisterThumbnail")!=std::string::npos &&
                  previewText.find("DWM_TNP_SOURCECLIENTAREAONLY")!=std::string::npos,
              "live previews are DWM thumbnails, not screenshots");
        check(previewText.find("PostMessageW(window,WM_CLOSE,0,0)")!=std::string::npos &&
                  previewText.find("TerminateProcess")==std::string::npos,
              "the preview x posts a normal WM_CLOSE and never kills the app");
        check(previewText.find("HoverDelay=350")!=std::string::npos &&
                  previewText.find("LeaveGrace=240")!=std::string::npos,
              "the preview waits for a deliberate hover and forgives the travel to it");
        check(previewText.find("BS_OWNERDRAW")!=std::string::npos &&
                  previewText.find("BS_PUSHBUTTON")==std::string::npos,
              "the preview x is owner-drawn so no button frame or focus edge can reach the card");
        check(previewText.find("DWMWA_CLOAKED")!=std::string::npos &&
                  previewText.find("PrintWindow")==std::string::npos,
              "a cloaked window never gets a thumbnail and no still is faked from PrintWindow");
    }

    ini.clear();
    DeleteFileW(iniPath.c_str());
    extraDocks.clear();
    extraIslands.clear();
    text::shutdown();
    GdiplusShutdown(gdiToken);
    if (expectedExtras == 0)
        std::printf("note: 31 secondary-display checks skipped (no second display)\n");
    std::printf("item6 harness: %d checks passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
