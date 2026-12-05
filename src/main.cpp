#include "apps.h"
#include "system.h"
#include "paint.h"
#include "launcher.h"
#include "content.h"
#include "instruments.h"
#include <dwmapi.h>
#include <appmodel.h>
#include <ctime>
#include "taskbar.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <filesystem>
#include <array>
#include <cwchar>

using namespace paint;
namespace {
enum Action { None, Start, Music, Toggle, Previous, Next, Seek, Tray, Quick, Clock, Bell, Desktop,
              Volume, Brightness, Wifi, Bluetooth, Night, Focus, Mute, Battery, Mode0, Mode1, Mode2,
              Options, HoverOption, WaveOption, TimeOption, ReplaceOption, TaskbarOption, ClosePanel, Quit, More,
              ControlsTab, Network, Files, Clipboard, Phone, Audio, AppFirst=100 };
enum class Surface { Dock, Island, Panel };
struct Hit { RectF rect; int action; };
struct View {
    Surface kind;
    HWND hwnd{};
    float width{}, height{}, scale{1}, progress{}, from{}, goal{}, pointer{-1000};
    ULONGLONG started{};
    bool tracking{}, visible{};
    int pressed{}, hot{};
    int sliderPreview{-1};
    std::vector<Hit> hits;
    explicit View(Surface k):kind(k){}
    void hit(int action,float x,float y,float w,float h){ hits.push_back({RectF(x,y,w,h),action}); }
    int at(float x,float y) const {
        for(auto i=hits.rbegin();i!=hits.rend();++i) if(i->rect.Contains(x,y)) return i->action;
        return None;
    }
} dock(Surface::Dock),island(Surface::Island),panel(Surface::Panel);
constexpr UINT_PTR Animation=1, Collapse=2, Minute=3, AppsChanged=4, Elapsed=5, HoverOpen=6, PointerFrame=7, LayoutChanged=8;
bool pointerFramePending{};
constexpr UINT ForegroundChanged=WM_APP+3, TrayMessage=WM_APP+4;
UINT shellMessage{}, taskbarCreated{};
HINSTANCE instance{};
HWINEVENTHOOK foregroundHook{};
HWND front{};
constexpr UINT_PTR EdgeWatch=31, BannerTimeout=32, DockAutoHide=33, DockSlide=34;
std::deque<content::Notice> bannerQueue;
bool bannerShowing{},openedFromEdge{};
std::unique_ptr<Bitmap> backdrop;
bool isSettings{},menuOpen{},fullscreen{};
bool dockAutoHidden{};
ULONGLONG dockFreeSince{};
enum class DockPhase { Idle, Collapse, Drop, Rise, Expand };
constexpr int DockCollapseMs=180, DockDropMs=120, DockRiseMs=120, DockExpandMs=180;
constexpr float DockPillWidth=48.f, DockPillTop=12.f;
float dockSlide=1.f, dockMorph=1.f, dockPhaseFrom=1.f;
bool dockSlideGoal=true;
DockPhase dockPhase=DockPhase::Idle;
ULONGLONG dockPhaseAt{};
bool controlsTab{},replacement=true;
constexpr float islandControlsY=13.f;
// Collapsed and fully open island widths; the open span is also the only part of the top edge that opens it.
constexpr float islandClosedWidth=330.f, islandOpenWidth=416.f;
float islandWidthAt(float progress){return islandClosedWidth+(islandOpenWidth-islandClosedWidth)*progress;}
bool hoverOpen=true, wave=true, clock24=false;
std::wstring ini;
std::vector<DockApp> apps;
Snapshot state;
std::shared_ptr<std::vector<unsigned char>> lastArt;
std::unique_ptr<Bitmap> cover; std::shared_ptr<Bitmap> sourceIcon; std::wstring sourceId;
MONITORINFO monitor{sizeof(MONITORINFO)};
int primaryCenterX(){return (monitor.rcWork.left+monitor.rcWork.right)/2;}
int appLimit=9;
NOTIFYICONDATAW trayIcon{sizeof(NOTIFYICONDATAW)};

void render(View& v);
void animate(View& v,float goal);
void showPanel(bool settings);
void dismiss();
void menu(HWND owner);
void openUri(const wchar_t* path){ ShellExecuteW(nullptr,L"open",path,nullptr,nullptr,SW_SHOWNORMAL); }
std::wstring percent(int v){ return v<0 ? L"—" : std::to_wstring(v)+L"%"; }
std::wstring timeText(bool date=false){
    SYSTEMTIME now{}; GetLocalTime(&now); wchar_t buffer[80]{};
    if(date) GetDateFormatEx(LOCALE_NAME_USER_DEFAULT,DATE_SHORTDATE,&now,nullptr,buffer,80,nullptr);
    else GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,0,&now,clock24 ? L"HH:mm" : L"h:mm tt",buffer,80);
    return buffer;
}
void readPrefs(){
    PWSTR base{}; if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&base))) return;
    ini=(std::filesystem::path(base)/L"EdgeIsland"/L"settings.ini").wstring(); CoTaskMemFree(base);
    hoverOpen=GetPrivateProfileIntW(L"Appearance",L"TopEdgeHover",1,ini.c_str())!=0;
    wave=GetPrivateProfileIntW(L"Appearance",L"Magnify",1,ini.c_str())!=0;
    clock24=GetPrivateProfileIntW(L"Appearance",L"Clock24",0,ini.c_str())!=0;
    replacement=GetPrivateProfileIntW(L"Appearance",L"ReplaceTaskbar",1,ini.c_str())!=0;
}
void savePref(const wchar_t* key,bool value){
    if(ini.empty()) return;
    std::error_code ec; std::filesystem::create_directories(std::filesystem::path(ini).parent_path(),ec);
    WritePrivateProfileStringW(L"Appearance",key,value ? L"1" : L"0",ini.c_str());
}
void geometry(){
    GetMonitorInfoW(MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY),&monitor);
    float s=float(GetDpiForSystem())/96;
    if(dock.hwnd) s=float(GetDpiForWindow(dock.hwnd))/96;
    dock.scale=island.scale=panel.scale=std::max(0.75f,s);
    // 62 px lead + 284 px right cluster + 18 px magnify + 8 px margin, matching dockWidth()'s fixed chrome.
    appLimit=std::clamp(int(((monitor.rcWork.right-monitor.rcWork.left)/s-372)/47),1,10);
}
void drawCover(Canvas& c,float x,float y,float size,float alpha=1.f){
    if(alpha<=.004f) return;
    auto tone=[&](Ink color){unsigned a=unsigned(std::clamp(alpha,0.f,1.f)*255.f+.5f);return (color&0x00ffffffu)|(a<<24);};
    c.box(x,y,size,size,std::min(12.f,size*.25f),tone(0xff29292c));
    if(cover){
        auto saved=c.g.Save(); GraphicsPath p; roundPath(p,x,y,size,size,std::min(12.f,size*.25f));
        c.g.SetClip(&p);
        if(alpha>=.996f)c.g.DrawImage(cover.get(),x,y,size,size);
        else{
            ColorMatrix matrix{}; matrix.m[0][0]=matrix.m[1][1]=matrix.m[2][2]=matrix.m[3][3]=alpha; matrix.m[4][4]=1;
            ImageAttributes attributes; attributes.SetColorMatrix(&matrix);
            c.g.DrawImage(cover.get(),RectF(x,y,size,size),0,0,float(cover->GetWidth()),float(cover->GetHeight()),UnitPixel,&attributes);
        }
        c.g.Restore(saved);
    }else c.glyph(0xe8d6,x,y,size,size,size*.47f,tone(white));
}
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
    if(original.GetLastStatus()!=Ok || !original.GetWidth() || !original.GetHeight()) return;
    int side=int(std::min(original.GetWidth(),original.GetHeight()));
    int sx=(int(original.GetWidth())-side)/2, sy=(int(original.GetHeight())-side)/2;
    int res=std::min(side,384);
    cover=std::make_unique<Bitmap>(res,res,PixelFormat32bppPARGB);
    {
        Graphics art(cover.get());art.SetInterpolationMode(InterpolationModeHighQualityBicubic);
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
    backdrop=std::make_unique<Bitmap>(bw,bh,PixelFormat32bppPARGB);
    for(int y=0;y<bh;++y)for(int x=0;x<bw;++x){auto v=a[y*bw+x];float gain=.70f-.39f*y/(bh-1);
        backdrop->SetPixel(x,y,Color(255,BYTE(v.r*gain),BYTE(v.g*gain),BYTE(v.b*gain)));}

}
int visibleApps(){return std::min(int(apps.size()),appLimit);}
// The right cluster spans 284 px, leaving the bell clear of the rounded shell edge.
constexpr float DockSystemSpan=284.f;
float dockWidth(){return 62.f+DockSystemSpan+44.f*(visibleApps()+(int(apps.size())>appLimit))+dock.progress*(wave ? 18.f : 0.f);}
void drawDock(Canvas& c){
    float w=dock.width,h=dock.height,morph=std::clamp(dockMorph,0.f,1.f);
    float p=dock.progress*morph;
    float x=10, base=h-44, middle=std::clamp(dock.pointer,44.f,w-44), center=w*.5f;
    auto inward=[&](float at){return center+(at-center)*morph;};
    // Center items fade first; the outer ones keep moving in until the shell clips them.
    auto alphaAt=[&](float at){
        float d=std::min(1.f,std::abs(at-center)/(w*.5f));
        float start=.95f-.20f*d, end=.45f-.30f*d;
        return std::clamp((morph-end)/(start-end),0.f,1.f);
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
    GraphicsPath shape;
    // The raised edge follows the cursor. Both tails meet the desktop edge tangentially.
    auto edge=[&](float xx){float d=(xx-middle)/85.f; return base+1-8*p*std::exp(-d*d);};
    shape.StartFigure(); shape.AddBezier(0.f,h,7.f,h,10.f,h-3,x,h-10);
    shape.AddLine(x,h-10,x,edge(x)+13); shape.AddBezier(x,edge(x)+13,x,edge(x)+4,x+5,edge(x),x+14,edge(x+14));
    for(float xx=x+14;xx<w-24;xx+=3) shape.AddLine(xx,edge(xx),std::min(w-24,xx+3),edge(std::min(w-24,xx+3)));
    shape.AddBezier(w-24,edge(w-24),w-15,edge(w-16),w-10,edge(w-10)+4,w-10,edge(w-10)+13);
    shape.AddLine(w-10,edge(w-10)+13,w-10,h-9); shape.AddBezier(w-10,h-9,w-10,h-2,w-7,h,w,h);
    shape.CloseFigure();
    bool clipped=morph<.999f, capClip=false;
    GraphicsPath shell;
    if(clipped){
        float shellW=DockPillWidth+(w+h-DockPillWidth)*morph;
        capClip=shellW<=w-20.f;
        if(capClip){
            float capH=h-DockPillTop, radius=std::min(22.f,shellW*.5f);
            roundPath(shell,center-shellW*.5f,DockPillTop,shellW,capH,radius);
        }else roundPath(shell,center-shellW*.5f,0,shellW,h,h*.5f);
        c.g.SetClip(&shell);
    }
    SolidBrush bg{Color(black)}; Pen border(Color(line),1); c.g.FillPath(&bg,&shape); c.g.DrawPath(&border,&shape);
    // The last, narrow part of the collapse becomes a real pill with a rounded top; without this it would be a flat slice of the bar.
    if(capClip) c.g.FillPath(&bg,&shell);
    float cy=h-23;
    float startX=35,startDist=(dock.pointer-startX)/53;
    float startZoom=wave?std::exp(-startDist*startDist)*p:0;
    float factor=1+startZoom*(10.f/24),logo=7.5f*factor;
    float startAlpha=alphaAt(startX),startCenter=inward(startX);
    for(int row=0;row<2;++row) for(int col=0;col<2;++col)
        c.box(startCenter+(-8.5f+col*9.5f)*factor,cy+(-8.5f+row*9.5f)*factor-3*startZoom,logo,logo,1.1f*factor,tone(white,startAlpha));
    dock.hit(Start,10,0,43+6*startZoom,h); x=56+6*startZoom;
    for(int i=0;i<visibleApps();++i){
        float layout=x+21;
        float dist=(dock.pointer-layout)/53; float zoom=wave ? std::exp(-dist*dist)*p : 0;
        float size=24+10*zoom; layout+=3*zoom;
        float iconCenter=inward(layout),a=alphaAt(layout);
        if(apps[i].icon) image(apps[i].icon.get(),iconCenter-size*.5f,cy-size*.5f-3*zoom,size,a);
        else c.glyph(0xe737,iconCenter-14,cy-14,28,28,21,tone(white,a));
        bool active=std::find(apps[i].windows.begin(),apps[i].windows.end(),front)!=apps[i].windows.end();
        if(!apps[i].windows.empty()) c.box(iconCenter-(active?8:3),h-4,active?16.f:6.f,3,1.5f,tone(active?white:0xff9d9d9d,a));
        dock.hit(AppFirst+i,x,0,44+6*zoom,h); x+=44+6*zoom;
    }
    if(int(apps.size())>appLimit){
        float a=alphaAt(x+21);
        c.glyph(0xe712,place(x+21,42),cy-13,42,26,17,tone(white,a));
        dock.hit(More,x,0,42,h); x+=44;
    }
    // Anchor the system controls to the right so they never drift during magnification.
    x=w-DockSystemSpan;
    c.stroke(inward(x),cy-10,inward(x),cy+11,tone(line,alphaAt(x)));
    float musicCenter=x+26;
    drawCover(c,inward(musicCenter)-14,cy-14,28,alphaAt(musicCenter)); dock.hit(Music,x+5,base,37,44);
    if(state.media.playing){
        c.box(place(x+45,3.1f),cy-5,3.1f,10,.6f,tone(white,alphaAt(x+46.5f)));
        c.box(place(x+51,3.1f),cy-5,3.1f,10,.6f,tone(white,alphaAt(x+52.5f)));
    }else{
        float pc=inward(x+49.5f),a=alphaAt(x+49.5f);
        PointF points[]={{pc-4.5f,cy-6},{pc+4.5f,cy},{pc-4.5f,cy+6}};SolidBrush ink{Color(tone(white,a))};c.g.FillPolygon(&ink,points,3);
    }
    dock.hit(Toggle,x+41,base,21,44);
    c.glyph(0xe70e,place(x+76,22),cy-12,22,24,10,tone(white,alphaAt(x+76))); dock.hit(Tray,x+62,base,28,44);
    c.glyph(0xe839,place(x+109,20),cy-11,20,22,15,tone(white,alphaAt(x+109)));
    c.glyph(state.controls.muted?0xe74f:0xe767,place(x+131,20),cy-11,20,22,14,tone(white,alphaAt(x+131)));
    c.glyph(0xe83e,place(x+153,20),cy-11,20,22,15,tone(white,alphaAt(x+153))); dock.hit(Quick,x+92,base,73,44);
    {
        float clockCenter=x+198.5f,a=alphaAt(clockCenter);
        c.text(timeText(),inward(clockCenter)-32.5f,cy-16,65,19,13,tone(white,a),true,true);
        c.text(timeText(true),inward(clockCenter)-33.5f,cy+1,67,16,11,tone(white,a),false,true);
    }
    dock.hit(Clock,x+165,base,66,44);
    constexpr float bellBox=24; float bellX=x+236;
    c.glyph(0xea8f,place(bellX,bellBox),cy-12,bellBox,bellBox,15,tone(white,alphaAt(bellX))); dock.hit(Bell,bellX,base,bellBox,44);
    c.stroke(inward(w-16),cy-10,inward(w-16),cy+11,tone(line,alphaAt(w-16))); dock.hit(Desktop,w-18,base,8,44);
    if(clipped){
        auto saved=c.g.Save();
        if(capClip) c.g.ResetClip(); else c.g.SetClip(&shape);
        Pen outline(Color(line),1); c.g.DrawPath(&outline,&shell);
        c.g.Restore(saved);
    }
    if(clipped || dockSlide<.999f) dock.hits.clear();
}
std::wstring elapsed(double sec){
    int n=int(std::clamp(sec,0.,359999.)); wchar_t s[20]; swprintf_s(s,L"%d:%02d",n/60,n%60);return s;
}
bool warmActive();bool focusActive();
void drawControls(Canvas& c,View& v,float dx,float dy){
    auto transform=c.g.Save();c.g.TranslateTransform(dx,dy);
    auto& s=state.controls;
    auto slider=[&](float x,int value,wchar_t symbol,int action){
        float y=10,barH=120; GraphicsPath shape; roundPath(shape,x,y,56,barH,17);
        c.box(x,y,56,barH,17,tile);
        float filled=barH*std::max(0,value)/100;
        auto saved=c.g.Save(); c.g.SetClip(&shape);
        c.box(x,y+barH-filled,56,filled,0,white); c.g.Restore(saved);
        c.text(value<0 && action==Brightness ? L"DDC/CI" : percent(value),x+2,y+5,52,19,11,filled>107?black:white,true,true);
        c.glyph(symbol,x,y+88,56,29,18,filled>20?black:white); if(value>=0) v.hit(action,x+dx,y+dy,56,barH);
    };
    slider(12,v.pressed==Brightness && v.sliderPreview>=0 && s.brightness>=0?v.sliderPreview:s.brightness,0xe706,Brightness);
    slider(76,v.pressed==Volume && v.sliderPreview>=0 && s.volume>=0?v.sliderPreview:s.volume,s.muted?0xe74f:0xe767,Volume);
    auto control=[&](int i,const wchar_t* title,std::wstring sub,wchar_t symbol,bool on,int action,Ink iconBg=0xff373737){
        float x=140.f+(i%3)*82,y=10.f+(i/3)*64;
        c.box(x,y,75,56,16,on?(action==Night?0xff50381e:blue):tile);
        c.box(x+7,y+6,23,23,12,on?(action==Night?0xffff9b16:accent):iconBg); c.glyph(symbol,x+7,y+6,23,23,13);
        c.text(title,x+9,y+27,65,15,11.5f,white,true);
        c.text(sub,x+9,y+39,65,15,11.1f,on?0xff97b9da:muted);
        v.hit(action,x+dx,y+dy,75,56);
    };
    auto status=[](int value){return value<0?L"Settings":value?L"On":L"Off";};
    control(0,L"Wi-Fi",status(s.wifi),0xe701,s.wifi==1,Wifi);
    control(1,L"Bluetooth",status(s.bluetooth),0xe702,s.bluetooth==1,Bluetooth);
    control(2,L"Night light",warmActive()?L"On":L"Off",0xe708,warmActive(),Night);
    control(3,L"Focus",focusActive()?L"On":L"Off",0xee79,focusActive(),Focus);
    control(4,L"Mute",s.volume<0?L"Settings":s.muted?L"Muted":L"Sound on",s.muted?0xe74f:0xe767,false,Mute);
    auto battery=s.battery.BatteryLifePercent;
    auto label=battery<=100 ? percent(battery) : L"Power";
    control(5,label.c_str(),s.battery.ACLineStatus==1?L"Plugged in":s.battery.ACLineStatus==0?L"On battery":L"Settings",0xe83e,false,Battery,0xff104321);
    c.box(12,138,367,33,12,tile);
    const wchar_t* modes[]={L"Battery",L"Balanced",L"Performance"};
    for(int i=0;i<3;++i){
        float x=15.f+i*121;
        if(s.power==i) c.box(x,141,116,26,10,white);
        c.text(modes[i],x,140,116,28,11.3f,s.power==i?black:muted,true,true);
        v.hit(Mode0+i,x+dx,138+dy,120,33);
    }
    c.g.Restore(transform);
}
#include "cards.inl"
#include "card-actions.inl"
bool warmActive(){return nightWindow!=nullptr;}bool focusActive(){return deadline!=0;}
void drawBanner(Canvas& c,const content::Notice& n,float y){
    auto &v=island;float x=(v.width-400)/2;
    if(y>0)c.box(x+12,y,376,54,17,0xff1c1c1e);
    if(n.logo)c.g.DrawImage(n.logo.get(),x+25,y+13,35.f,35.f);
    else {c.box(x+25,y+13,35,35,18,0xff353539);c.glyph(0xea8f,x+25,y+13,35,35,17);}
    c.text(n.title,x+74,y+8,288,25,16,white,true);
    c.text(n.detail,x+74,y+32,292,21,13,muted);
    for(int i=0;i<3;++i)c.box(x+373,y+18+i*7,3,3,1.5f,muted);
    v.hit(Bell,x+8,y,384,58);
}
void drawIsland(Canvas& c){
    auto& v=island; float p=v.progress,w=v.width,h=v.height;
    GraphicsPath path;
    float radius=std::min(34.f,h*.44f);
    path.StartFigure(); path.AddBezier(0.f,0.f,5.f,0.f,8.f,2.f,8.f,8.f);
    path.AddLine(8.f,8.f,8.f,h-radius); path.AddBezier(8.f,h-radius,8.f,h-radius*.43f,8+radius*.43f,h-1,8+radius,h-1);
    path.AddLine(8+radius,h-1,w-8-radius,h-1); path.AddBezier(w-8-radius,h-1,w-8-radius*.43f,h-1,w-8,h-radius*.43f,w-8,h-radius);
    path.AddLine(w-8,h-radius,w-8,8.f); path.AddBezier(w-8,8.f,w-8,2.f,w-5,0.f,w,0.f); path.CloseFigure();
    SolidBrush b{Color(black)}; Pen pen(Color(line),1); c.g.FillPath(&b,&path);
    auto frame=c.g.Save();c.g.SetClip(&path);
    if(page==Page::Music && backdrop && p>0.01f){
        ImageAttributes reflected;reflected.SetWrapMode(WrapModeTileFlipXY);
        c.g.DrawImage(backdrop.get(),RectF(0,0,w,166),0.f,0.f,float(backdrop->GetWidth()),float(backdrop->GetHeight()),UnitPixel,&reflected);
    }
    c.g.Restore(frame);c.g.DrawPath(&pen,&path);
    if(bannerShowing && p==0 && !bannerQueue.empty()){
        drawBanner(c,bannerQueue.front(),0);return;
    }
    struct Tab {wchar_t icon;int action;};
    constexpr Tab tabs[]={{0xe8d6,Music},{0xe774,Network},{0xea8f,Bell},{0xe8b7,Files},{0xe77f,Clipboard},
                          {0xf0e2,Start},{0xe9e9,ControlsTab},{0xe712,Tray},{0xe7f6,Audio},{0xe713,Options}};
    for(int i=0;i<int(std::size(tabs));++i){
        float x=(w-224)/2+i*22.f+(i==9?4.f:0.f);
        bool active=i==int(page);
        if(i==9)c.stroke(x-3,3,x-3,14,line);
        c.glyph(tabs[i].icon,x,0,22,17,13,active?white:0xff8e8e93);
        if(active)c.box(x+9,16,4,2,1,white);if(i==7 && content::recording())c.box(x+15,1,6,6,3,0xfff34a56);
        v.hit(TabFirst+i,x,0,22,20);
    }
    if(p<.6f)return;
    if(controlsTab){
        auto clip=c.g.Save();c.g.SetClip(&path);
        drawControls(c,v,(w-383)/2,islandControlsY);c.g.Restore(clip);
    }
    else {auto clip=c.g.Save();c.g.SetClip(&path);drawCard(c);c.g.Restore(clip);}
    if(bannerShowing && !bannerQueue.empty())drawBanner(c,bannerQueue.front(),fullHeight()-3);
}
void drawPanel(Canvas& c){
    auto& v=panel; float w=v.width,h=v.height;
    c.box(0,0,w,h,18,line); c.box(1,1,w-2,h-2,17,black);
    if(isSettings){
        c.text(L"Island settings",20,11,235,30,18,white,true);
        c.glyph(0xe711,w-44,10,31,30,14,muted); v.hit(ClosePanel,w-48,6,40,38);
        const wchar_t* names[]={L"Open at the top center",L"Magnify taskbar icons",L"24-hour clock",L"Replace Windows taskbar"};
        bool values[]={hoverOpen,wave,clock24,replacement};
        for(int i=0;i<4;++i){
            float y=49.f+i*36;
            c.text(names[i],21,y,220,29,13); c.box(w-61,y+6,38,19,10,values[i]?white:line);
            c.box(w-58+(values[i]?18:0),y+9,13,13,7,values[i]?black:muted);
            v.hit(HoverOption+i,12,y,w-24,31);
        }
        c.stroke(18,199,w-18,199,line);
        c.glyph(0xe790,17,210,25,25,15); c.text(L"Windows taskbar settings",51,208,224,28,13);
        c.glyph(0xe8a7,w-43,210,24,22,12,muted); v.hit(TaskbarOption,12,204,w-24,39);
        return;
    }
    drawControls(c,v,0,0);
}
void paintSurface(View& v,SIZE size,BYTE* pixels){
    float s=v.scale;

        Bitmap image(size.cx,size.cy,size.cx*4,PixelFormat32bppPARGB,static_cast<BYTE*>(pixels));
        // Keep text and fine vector strokes smooth on 1x displays; high-DPI output is already dense.
        int samples=s<1.75f?2:1;
        std::unique_ptr<Bitmap> hi;
        if(samples>1)hi=std::make_unique<Bitmap>(size.cx*samples,size.cy*samples,PixelFormat32bppPARGB);
        if(hi && hi->GetLastStatus()!=Ok){hi.reset();samples=1;}
        {
        Graphics g(hi?hi.get():&image);g.Clear(Color(0));g.SetPageUnit(UnitPixel);g.ScaleTransform(s*samples,s*samples);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetCompositingQuality(CompositingQualityHighQuality);
        g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        Canvas c{g}; v.hits.clear();
        if(v.kind==Surface::Dock) drawDock(c);
        else if(v.kind==Surface::Island) drawIsland(c); else drawPanel(c);
        }
        if(hi){Graphics output(&image);output.SetCompositingMode(CompositingModeSourceCopy);output.SetPixelOffsetMode(PixelOffsetModeHalf);
            output.SetInterpolationMode(InterpolationModeHighQualityBicubic);output.DrawImage(hi.get(),Rect(0,0,size.cx,size.cy),0,0,size.cx*samples,size.cy*samples,UnitPixel);}
    }
void render(View& v){
    if(!v.hwnd || !v.visible || (fullscreen && v.kind!=Surface::Panel)) return;
    if(v.kind==Surface::Dock){ v.width=dockWidth(); v.height=56; }
    if(v.kind==Surface::Island){
        if(v.progress==0 && !bannerShowing){
            if(IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_HIDE);
            v.hits.clear();return;
        }
        v.width=bannerShowing?islandOpenWidth:islandWidthAt(v.progress);
        v.height=bannerShowing?69+(fullHeight()-9)*v.progress:std::max(2.f,fullHeight()*v.progress);
    }
    if(v.kind==Surface::Panel){ v.width=isSettings?306.f:383.f; v.height=isSettings?248.f:182.f; }
    auto s=v.scale;
    SIZE size{LONG(std::ceil(v.width*s)),LONG(std::ceil(v.height*s))};
    auto& screen=monitor.rcMonitor; auto& work=monitor.rcWork;
    int cx=primaryCenterX();
    int bottom=replacement?screen.bottom:work.bottom;
    POINT dst{cx-size.cx/2,bottom-size.cy};
    if(v.kind==Surface::Island) dst.y=screen.top;
    if(v.kind==Surface::Panel){
        dst.x=isSettings?cx-size.cx/2:std::clamp(int(cx+dock.width*s/2-size.cx),int(work.left),std::max(int(work.left),int(work.right-size.cx)));
        dst.y=isSettings?screen.top+int(island.height*s)+5:bottom-int(49*s)-size.cy-6;
    }
    if(v.kind==Surface::Dock) dst.y+=int((1.f-dockSlide)*(screen.bottom-bottom+size.cy));
    HDC dc=CreateCompatibleDC(nullptr); BITMAPINFO bi{};
    bi.bmiHeader={sizeof(BITMAPINFOHEADER),size.cx,-size.cy,1,32,BI_RGB};
    void* pixels{}; HBITMAP dib=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,nullptr,0);
    if(!pixels){ DeleteDC(dc); return; }
    auto old=SelectObject(dc,dib);
    paintSurface(v,size,static_cast<BYTE*>(pixels));
    POINT src{}; BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    UpdateLayeredWindow(v.hwnd,nullptr,&dst,&size,dc,&src,0,&blend,ULW_ALPHA);
    SelectObject(dc,old); DeleteObject(dib); DeleteDC(dc);
    if(v.kind==Surface::Island && !IsWindowVisible(v.hwnd))ShowWindow(v.hwnd,SW_SHOWNOACTIVATE);
}
void syncElapsed(){
    KillTimer(island.hwnd,Elapsed);
    if(island.progress==1 && page==Page::Music && state.media.playing && !fullscreen) SetTimer(island.hwnd,Elapsed,1000,nullptr);
}
void animate(View& v,float goal){
    if(v.goal==goal && (v.progress==goal || v.started)) return;
    if(&v==&island && goal==0)openedFromEdge=false;
    v.from=v.progress; v.goal=goal; v.started=GetTickCount64(); SetTimer(v.hwnd,Animation,15,nullptr);
}
void dismiss(){
    if(!panel.visible) return;
    panel.visible=false; ShowWindow(panel.hwnd,SW_HIDE);
    if(!island.tracking) SetTimer(island.hwnd,Collapse,240,nullptr);
}
void showPanel(bool settings){
    if(panel.visible && isSettings==settings){dismiss();return;}
    isSettings=settings; panel.visible=true;
    if(settings) animate(island,1); else sendCommand(Command::Controls);
    render(panel); ShowWindow(panel.hwnd,SW_SHOW); SetForegroundWindow(panel.hwnd);
}
void applyPreference(int action){
    switch(action){
    case HoverOption: hoverOpen=!hoverOpen; savePref(L"TopEdgeHover",hoverOpen); break;
    case WaveOption: wave=!wave; savePref(L"Magnify",wave); animate(dock,wave && dock.tracking?1.f:0.f); break;
    case TimeOption: clock24=!clock24; savePref(L"Clock24",clock24); break;
    }
    render(dock); render(island); render(panel);
}
void trayMenuApps(){
    HMENU m=CreatePopupMenu(); for(int i=visibleApps();i<int(apps.size());++i) AppendMenuW(m,MF_STRING,AppFirst+i,apps[i].label.c_str());
    POINT p; GetCursorPos(&p); HWND active=front; SetForegroundWindow(dock.hwnd); menuOpen=true;
    int id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,dock.hwnd,nullptr);
    menuOpen=false; DestroyMenu(m);
    if(id>=AppFirst && size_t(id-AppFirst)<apps.size()) openApp(apps[id-AppFirst],active);
}
void invoke(View& v,int action,float x,float y){
    if(action>=TabFirst && action<TabFirst+int(Page::Count)){selectPage(Page(action-TabFirst));return;}
    if(action>=Palette){cardAction(action,x);return;}
    if(action>=AppFirst){ if(size_t(action-AppFirst)<apps.size()) openApp(apps[action-AppFirst],GetForegroundWindow());return; }
    RECT bounds{};GetWindowRect(v.hwnd,&bounds);
    bool fromTop=v.kind==Surface::Island;
    POINT anchor{(bounds.left+bounds.right)/2,fromTop?bounds.bottom+4:bounds.bottom-LONG(48*v.scale)};
    switch(action){
    case Start:dismiss();closeTrayOverflow();showLauncher(dock.hwnd,anchor,fromTop,apps);break;
    case Music:if(page==Page::Music && island.goal==1)animate(island,0);else selectPage(Page::Music);break;
    case ControlsTab:selectPage(Page::Controls);break;
    case Toggle:if(state.media.active)sendCommand(Command::PlayPause);else selectPage(Page::Music);break;
    case Previous:sendCommand(Command::Previous);break;
    case Next:sendCommand(Command::Next);break;
    case Seek:sendCommand(Command::Seek,std::clamp((x-(v.width-400)/2-24.)/352,0.,1.));break;
    case Tray:
        closeLauncher();dismiss();
        anchor.x=bounds.left+LONG((fromTop?x:v.width-188)*v.scale);
        showTrayOverflow(dock.hwnd,anchor,fromTop);
        break;
    case Bell:selectPage(Page::Notices);break;
    case Clock:shellKeys(VK_LWIN,'N');break;
    case Desktop:shellKeys(VK_LWIN,'D');break;
    case Options:showPanel(true);break;
    case Quick:showPanel(false);break;
    case More:trayMenuApps();break;
    case Brightness:case Volume:sendCommand(action==Brightness?Command::Brightness:Command::Volume,std::clamp((130.+(fromTop?islandControlsY:0)-y)/120.*100,0.,100.));break;
    case Mute:sendCommand(Command::Mute);break;
    case Wifi:sendCommand(Command::Wifi);break;
    case Bluetooth:sendCommand(Command::Bluetooth);break;
    case Night:cardAction(NightToggle,x);break;
    case Focus:cardAction(FocusToggle,x);break;
    case Battery:cardAction(BatteryInfo,x);break;
    case Mode0:case Mode1:case Mode2:sendCommand(Command::Power,action-Mode0);break;
    case ClosePanel:dismiss();break;
    case HoverOption:case WaveOption:case TimeOption:applyPreference(action);break;
    case ReplaceOption:{
        if(replacement){restoreTaskbars();replacement=false;}
        else {prepareTrayOverflow();replacement=replaceTaskbars();}
        savePref(L"ReplaceTaskbar",replacement);
        SetTimer(dock.hwnd,LayoutChanged,420,nullptr);render(panel);break;
    }
    case TaskbarOption:openUri(L"ms-settings:taskbar");break;
    case Quit:PostQuitMessage(0);break;
    }
}
void menu(HWND owner){
    HMENU m=CreatePopupMenu();
    AppendMenuW(m,MF_STRING,Options,L"Island settings"); AppendMenuW(m,MF_STRING,Quick,L"Quick controls");
    AppendMenuW(m,MF_STRING,Music,L"Music"); AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,Quit,L"Exit Edge Island");
    POINT p; GetCursorPos(&p); menuOpen=true;SetForegroundWindow(owner);
    int id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,owner,nullptr);
    menuOpen=false;DestroyMenu(m); if(id) invoke(dock,id,0,0);
}
bool ownForeground(){
    HWND w=GetForegroundWindow(); if(!w) return false;
    wchar_t cls[100]{}; GetClassNameW(w,cls,100);
    return !wcsncmp(cls,L"EdgeIsland.",11);
}
int dockBottom(){ auto& m=monitor.rcMonitor; auto& w=monitor.rcWork; return replacement?m.bottom:w.bottom; }
constexpr int DockButtonWidth=120;
bool atDockButton(POINT pt){
    // Only the center button the dock collapses into brings it back.
    int bottom=dockBottom(), center=primaryCenterX();
    return pt.y>=bottom-2 && pt.y<=bottom && pt.x>=center-DockButtonWidth/2 && pt.x<center+DockButtonWidth/2;
}
bool overDockForKeep(POINT pt){
    if(atDockButton(pt)) return true;
    if(!dockSlideGoal || !dock.hwnd) return false;
    RECT r{}; return GetWindowRect(dock.hwnd,&r) && PtInRect(&r,pt);
}
void resetDockInteraction(){
    dock.tracking=false; dock.pressed=0; dock.hot=0; dock.pointer=-1000;
    if(dock.progress){ dock.progress=dock.goal=0; dock.started=0; KillTimer(dock.hwnd,Animation); }
}
void finishDockHide(){
    if(GetCapture()==dock.hwnd) ReleaseCapture();
    if(IsWindowVisible(dock.hwnd)) ShowWindow(dock.hwnd,SW_HIDE);
    dockPhase=DockPhase::Idle;
    dockSlide=0; dockMorph=0;
    resetDockInteraction();
}
void hideDockNow(){
    KillTimer(dock.hwnd,DockSlide);
    dockSlideGoal=false;
    finishDockHide();
}
float dockEase(float t){return 1-std::pow(1-t,3.f);}
float dockSmooth(float t){return t*t*(3.f-2.f*t);}
void setDockPhase(DockPhase phase){
    dockPhase=phase;
    dockPhaseFrom=(phase==DockPhase::Collapse || phase==DockPhase::Expand)?dockMorph:dockSlide;
    dockPhaseAt=GetTickCount64();
    SetTimer(dock.hwnd,DockSlide,15,nullptr);
}
void beginDockShow(){
    if(dockSlide<.999f){ dockMorph=0; setDockPhase(DockPhase::Rise); }
    else if(dockMorph<.999f) setDockPhase(DockPhase::Expand);
    else dockPhase=DockPhase::Idle;
}
void beginDockHide(){
    if(dockSlide<.999f){ dockMorph=0; setDockPhase(DockPhase::Drop); }
    else if(dockMorph>.001f) setDockPhase(DockPhase::Collapse);
    else setDockPhase(DockPhase::Drop);
}
void showDock(bool show){
    if(!dock.hwnd) return;
    if(show==dockSlideGoal) return;
    if(show && !IsWindowVisible(dock.hwnd)){
        dockSlide=0; dockMorph=0; dockPhase=DockPhase::Idle;
        render(dock);
        ShowWindow(dock.hwnd,SW_SHOWNOACTIVATE);
    }
    if(!show && !IsWindowVisible(dock.hwnd)) return;
    dockSlideGoal=show;
    if(show) beginDockShow(); else beginDockHide();
}
void setDockAutoHide(bool on){
    if(on==dockAutoHidden) return;
    dockAutoHidden=on;
    if(!on){ KillTimer(dock.hwnd,DockAutoHide); showDock(true); return; }
    POINT pt{}; GetCursorPos(&pt);
    bool keep=!fullscreen && overDockForKeep(pt);
    showDock(keep);
    dockFreeSince=GetTickCount64();
    SetTimer(dock.hwnd,DockAutoHide,50,nullptr);
}
void refreshFront(){
    HWND current=GetForegroundWindow(); if(!current) return;
    wchar_t cls[100]{}; GetClassNameW(current,cls,100);
    if(!wcsncmp(cls,L"EdgeIsland.",11)) return;
    front=current;
    RECT r{}; GetWindowRect(current,&r);
    auto& m=monitor.rcMonitor;
    bool desktop= current==GetShellWindow() || wcscmp(cls,L"WorkerW")==0 || wcscmp(cls,L"Progman")==0;
    bool full= !IsZoomed(current) && !desktop &&
        r.left<=m.left && r.right>=m.right && r.top<=m.top && r.bottom>=m.bottom;
    if(full!=fullscreen){
        fullscreen=full;
        // Full screen gets the display immediately; the dock only animates on its normal show/hide and when you return to the desktop.
        if(!full && desktop) showDock(true); else hideDockNow();
        ShowWindow(island.hwnd,full || (!island.progress && !bannerShowing)?SW_HIDE:SW_SHOWNOACTIVATE);
        if(full) dismiss(); syncElapsed(); if(!full) render(island);
    }
    // An app owns the screen: tuck the taskbar away until the pointer finds the center button.
    setDockAutoHide(!desktop);
    render(dock);
}
void CALLBACK onForeground(HWINEVENTHOOK,DWORD,HWND,LONG,LONG,DWORD,DWORD){
    if(dock.hwnd) PostMessageW(dock.hwnd,ForegroundChanged,0,0);
}
bool topCenter(POINT pt){
    // The opened island's window rectangle, so the trigger and the island cannot drift apart.
    int opened=int(std::ceil(islandOpenWidth*island.scale));
    int left=primaryCenterX()-opened/2;
    return pt.y==monitor.rcMonitor.top && pt.x>=left && pt.x<left+opened;
}
void checkTopEdge(POINT pt){
    if(fullscreen || !hoverOpen || modalCard || menuOpen)return;
    // Only the top-center span the island covers opens it; the rest of the edge is left alone.
    bool atTopCenter=topCenter(pt);
    if(atTopCenter && !island.goal){selectPage(page);openedFromEdge=true;}
    else if(!atTopCenter && island.goal && !island.tracking && !island.pressed && !typingCity && !startingDrag && !(panel.visible && isSettings)){
        RECT bounds{};GetWindowRect(island.hwnd,&bounds);
        // Dock commands can open the island with the cursor still at the dock.
        if(openedFromEdge && !PtInRect(&bounds,pt)){openedFromEdge=false;animate(island,0);}
    }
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
    if(shellMessage && msg==shellMessage){
        if(wp==HSHELL_WINDOWCREATED || wp==HSHELL_WINDOWDESTROYED || wp==HSHELL_WINDOWREPLACED)
            SetTimer(hwnd,AppsChanged,200,nullptr);
        return 0;
    }
    if(taskbarCreated && msg==taskbarCreated && v==&dock){ Shell_NotifyIconW(NIM_ADD,&trayIcon); RegisterShellHookWindow(dock.hwnd);prepareTrayOverflow();return 0; }
    float x=GET_X_LPARAM(lp)/v->scale,y=GET_Y_LPARAM(lp)/v->scale;
    switch(msg){
    case LauncherControls:showPanel(false);return 0;
    case WM_MOUSEACTIVATE: return v->kind==Surface::Panel?MA_ACTIVATE:MA_NOACTIVATE;
        case WM_CHAR:if(v==&island && typingCity){cityKey(wchar_t(wp));return 0;}break;
    case WM_MOUSEWHEEL:
        if(v==&island && island.goal==1){int delta=GET_WHEEL_DELTA_WPARAM(wp)>0?-1:1;
            if(page==Page::Clips)clipOffset+=delta;else if(page==Page::Notices)noticeOffset+=delta;
            else if(page==Page::Shelf)shelfIndex+=delta;render(island);}return 0;
    case content::Changed:
        for(auto& n:instruments::takeNotices())content::notice(std::move(n.title),std::move(n.body),std::move(n.logo));
        render(island);return 0;
    case content::NewNotice:{
        auto it=std::find_if(content::notices.begin(),content::notices.end(),[wp](const auto& n){return n.serial==wp;});
        if(it!=content::notices.end() && !fullscreen){
            if(bannerQueue.size()>=8)bannerQueue.erase(bannerQueue.begin()+1);
            bannerQueue.push_back(*it);
            if(!bannerShowing){bannerShowing=true;SetTimer(hwnd,BannerTimeout,4500,nullptr);}
        }
        render(island);return 0;}
    case content::DragShelf:selectPage(Page::Shelf);return 0;
    case WM_CLIPBOARDUPDATE:if(v==&island && !content::clipboardChanged())SetTimer(hwnd,ClipRetry,120,nullptr);return 0;
    case WM_MOUSEMOVE:{
        if(v==&island && v->pressed==ShelfDrag && !startingDrag && !content::shelf.empty() &&
           (abs(GET_X_LPARAM(lp)-pressPoint.x)>6 || abs(GET_Y_LPARAM(lp)-pressPoint.y)>6)){
            auto path=content::shelf[shelfIndex];v->pressed=0;ReleaseCapture();startingDrag=true;content::dragFile(path);startingDrag=false;return 0;
        }
        if(!v->tracking){
            TRACKMOUSEEVENT tr{sizeof(tr),TME_LEAVE,hwnd,0}; TrackMouseEvent(&tr); v->tracking=true;
            KillTimer(hwnd,Collapse);
            if(v==&dock && wave) animate(*v,1);
            if(v==&island && hoverOpen) SetTimer(hwnd,HoverOpen,130,nullptr);
        }
        float last=v->pointer;v->pointer=x;v->hot=v->at(x,y);
        if(v->pressed==Volume || v->pressed==Brightness){
            int level=int(std::lround(std::clamp((130+(v==&island?islandControlsY:0)-y)/120,0.f,1.f)*100));
            if(level!=v->sliderPreview){v->sliderPreview=level;render(*v);}
        }
        if(v==&dock && wave && std::abs(x-last)>.4f && !pointerFramePending && !v->started){
            pointerFramePending=true;SetTimer(hwnd,PointerFrame,15,nullptr);
        }
        SetCursor(LoadCursor(nullptr,v->hot?IDC_HAND:IDC_ARROW)); return 0;
    }
    case WM_MOUSELEAVE:
        v->tracking=false;v->hot=0;KillTimer(hwnd,HoverOpen);
        if(v!=&panel) SetTimer(hwnd,Collapse,200,nullptr);return 0;
    case WM_LBUTTONDOWN:
        pressPoint={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        v->pressed=v->at(x,y); if(v->pressed) SetCapture(hwnd);
        if(v->pressed==Volume || v->pressed==Brightness){
            v->sliderPreview=int(std::lround(std::clamp((130+(v==&island?islandControlsY:0)-y)/120,0.f,1.f)*100));render(*v);
        }
        return 0;
    case WM_LBUTTONUP:{
        int pressed=v->pressed; v->pressed=0; if(GetCapture()==hwnd) ReleaseCapture();
        if(pressed && (pressed==v->at(x,y) || pressed==Volume || pressed==Brightness || pressed==Seek))
            invoke(*v,pressed,x,y);
        return 0;
    }
    case WM_CAPTURECHANGED:v->pressed=0;v->sliderPreview=-1;return 0;
    case WM_CONTEXTMENU:if(v==&island && page==Page::Capture && v->hot>=SlotFirst && v->hot<SlotFirst+6){auto i=v->hot-SlotFirst;slots[i].clear();saveCardValue(L"Shortcuts",std::to_wstring(i),L"");render(island);}else menu(hwnd);return 0;
    case WM_ACTIVATE:if(v==&panel && LOWORD(wp)==WA_INACTIVE && !menuOpen) dismiss();return 0;
    case WM_KEYDOWN:if(typingCity && v==&island)return DefWindowProcW(hwnd,msg,wp,lp);if(wp==VK_ESCAPE){dismiss();animate(island,0);}return 0;
    case WM_TIMER:
        switch(wp){
        case CardPulse:pulseCard();break;
        case FocusEnd:KillTimer(hwnd,FocusEnd);deadline=0;content::notice(breakTime?L"Break complete":L"Focus session complete",breakTime?L"Ready for another session":L"Time for a five-minute break");breakTime=!breakTime;timerSeconds=(breakTime?5:minutes)*60;MessageBeep(MB_OK);render(island);break;
        case ClipRetry:KillTimer(hwnd,ClipRetry);content::clipboardChanged();break;
        case Animation:{
            float t=std::min(1.f,float(GetTickCount64()-v->started)/185);
            v->progress=v->from+(v->goal-v->from)*(1-std::pow(1-t,3.f));
            if(t>=1){v->progress=v->goal;v->started=0;KillTimer(hwnd,Animation);if(v==&island){syncElapsed();updateCardTimer();}}
            render(*v);if(v==&island && panel.visible && isSettings) render(panel);break;
        }
        case HoverOpen:KillTimer(hwnd,HoverOpen);if(v->tracking && hoverOpen){animate(*v,1);if(controlsTab || page==Page::Music)sendCommand(Command::Controls);updateCardTimer();}break;
        case Collapse:KillTimer(hwnd,Collapse);if(v==&island){POINT pt{};if(GetCursorPos(&pt) && topCenter(pt))break;}if(!v->tracking && !menuOpen && !modalCard && !startingDrag && !typingCity && !(v==&island && panel.visible && isSettings))animate(*v,0);break;
        case EdgeWatch:{
            POINT pt{};if(GetCursorPos(&pt))checkTopEdge(pt);
            break;}
        case DockAutoHide:{
            POINT pt{};if(!GetCursorPos(&pt))break;
            if(fullscreen){hideDockNow();break;}
            if(!IsWindowVisible(dock.hwnd)){ if(atDockButton(pt)){ dockFreeSince=GetTickCount64(); showDock(true); } break; }
            bool keep=overDockForKeep(pt) || menuOpen || ownForeground();
            if(keep){ dockFreeSince=GetTickCount64(); if(!dockSlideGoal) showDock(true); }
            else if(GetTickCount64()-dockFreeSince>420) showDock(false);
            break;}
        case DockSlide:{
            ULONGLONG now=GetTickCount64();float t=0;
            switch(dockPhase){
            case DockPhase::Collapse:
                t=std::min(1.f,float(now-dockPhaseAt)/float(DockCollapseMs));
                dockSlide=1;
                dockMorph=dockPhaseFrom*(1-dockSmooth(t));
                if(t>=1){
                    dockMorph=0;
                    if(dockSlideGoal) setDockPhase(DockPhase::Expand); else setDockPhase(DockPhase::Drop);
                }
                break;
            case DockPhase::Drop:
                t=std::min(1.f,float(now-dockPhaseAt)/float(DockDropMs));
                dockMorph=0;
                dockSlide=dockPhaseFrom*(1-t*t);
                if(t>=1){
                    dockSlide=0;
                    if(dockSlideGoal) setDockPhase(DockPhase::Rise);
                    else { KillTimer(hwnd,DockSlide); dockPhase=DockPhase::Idle; finishDockHide(); }
                }
                break;
            case DockPhase::Rise:
                t=std::min(1.f,float(now-dockPhaseAt)/float(DockRiseMs));
                dockMorph=0;
                dockSlide=dockPhaseFrom+(1-dockPhaseFrom)*dockEase(t);
                if(t>=1){
                    dockSlide=1;
                    if(dockSlideGoal) setDockPhase(DockPhase::Expand); else setDockPhase(DockPhase::Drop);
                }
                break;
            case DockPhase::Expand:
                t=std::min(1.f,float(now-dockPhaseAt)/float(DockExpandMs));
                dockSlide=1;
                dockMorph=dockPhaseFrom+(1-dockPhaseFrom)*dockEase(t);
                if(t>=1){
                    dockMorph=1;
                    if(dockSlideGoal){ KillTimer(hwnd,DockSlide); dockPhase=DockPhase::Idle; }
                    else setDockPhase(DockPhase::Collapse);
                }
                break;
            case DockPhase::Idle:
                KillTimer(hwnd,DockSlide);
                break;
            }
            render(dock);
            break;}
        case BannerTimeout:
            KillTimer(hwnd,BannerTimeout);if(!bannerQueue.empty())bannerQueue.pop_front();
            bannerShowing=!bannerQueue.empty();if(bannerShowing)SetTimer(hwnd,BannerTimeout,4500,nullptr);render(island);break;
        case Minute:armMinute();render(dock);render(island);if((panel.visible && !isSettings) || (controlsTab && island.goal==1)) sendCommand(Command::Controls);break;
        case Elapsed:state.media=getSnapshot().media;render(island);break;
        case PointerFrame:KillTimer(hwnd,PointerFrame);pointerFramePending=false;render(dock);break;
        case LayoutChanged:KillTimer(hwnd,LayoutChanged);geometry();render(dock);render(island);render(panel);break;
        case AppsChanged:KillTimer(hwnd,AppsChanged);apps=listApps(apps);render(dock);break;
        }
        return 0;
    case SystemChanged:{auto prev=state.controls.revision;state=getSnapshot();if(prev!=state.controls.revision && !state.controls.message.empty())cardFeedback(state.controls.message);}loadCover();syncElapsed();render(dock);render(island);render(panel);return 0;
    case ForegroundChanged:refreshFront();return 0;
    case TrayMessage:if(lp==WM_RBUTTONUP || lp==WM_LBUTTONUP) menu(dock.hwnd);return 0;
    case WM_DISPLAYCHANGE:
        if((panel.visible && !isSettings) || (controlsTab && island.goal==1))sendCommand(Command::Controls);
        [[fallthrough]];
    case WM_DPICHANGED:case WM_SETTINGCHANGE:
        if(dock.hwnd && island.hwnd){geometry();render(dock);render(island);render(panel);}return 0;
    case WM_TIMECHANGE:armMinute();render(dock);render(island);return 0;
    case WM_POWERBROADCAST:if(panel.visible && !isSettings) sendCommand(Command::Controls);return TRUE;
    case WM_CLOSE:if(v==&panel) dismiss();else PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
}
// Explorer can also start the installed EXE by its filesystem path. Forward that
// launch to Windows so it carries the same notification identity as the Start tile.
static bool activateDesktopInstallation(){
    UINT32 length{};
    if(GetCurrentPackageFullName(&length,nullptr)!=APPMODEL_ERROR_NO_PACKAGE)return false;
    wchar_t path[32768]{};
    if(!GetModuleFileNameW(nullptr,path,ARRAYSIZE(path)))return false;
    PWSTR local{};
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local)))return false;
    auto installed=std::filesystem::path(local)/L"Programs"/L"Edge Island"/L"EdgeIsland.exe";
    CoTaskMemFree(local);
    if(_wcsicmp(path,installed.c_str())!=0)return false;
    HRESULT apartment=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(apartment))return false;
    Microsoft::WRL::ComPtr<IApplicationActivationManager> activation;
    HRESULT result=CoCreateInstance(CLSID_ApplicationActivationManager,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&activation));
    if(SUCCEEDED(result)){
        CoAllowSetForegroundWindow(activation.Get(),nullptr);
        DWORD pid{};
        result=activation->ActivateApplication(L"EdgeIsland.Desktop_ffcw8jxm42ek2!Desktop",nullptr,AO_NONE,&pid);
    }
    activation.Reset();CoUninitialize();
    return SUCCEEDED(result);
}
int WINAPI wWinMain(HINSTANCE h,HINSTANCE,PWSTR arguments,int){
    constexpr wchar_t guardPrefix[]=L"--taskbar-guard ";
    if(wcsncmp(arguments,guardPrefix,std::size(guardPrefix)-1)==0)
        return guardTaskbars(wcstoul(arguments+std::size(guardPrefix)-1,nullptr,10));
    if(activateDesktopInstallation())return 0;
    HANDLE mutex=CreateMutexW(nullptr,FALSE,L"Local\\EdgeIsland.Desktop.v1");
    if(!mutex || GetLastError()==ERROR_ALREADY_EXISTS){if(mutex) CloseHandle(mutex);return 0;}
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);
    GdiplusStartupInput startup; ULONG_PTR gdip{};
    if(GdiplusStartup(&gdip,&startup,nullptr)!=Ok) return 1;
    instance=h; readPrefs(); readCardPreferences(); geometry();
    WNDCLASSW cls{};cls.lpfnWndProc=proc;cls.hInstance=h;cls.lpszClassName=L"EdgeIsland.Native";
    cls.hCursor=LoadCursor(nullptr,IDC_ARROW); RegisterClassW(&cls);
    for(View* v:{&dock,&island,&panel}){
        const wchar_t* name=v==&dock?L"Edge Island Taskbar":v==&island?L"Edge Island Music":L"Edge Island Controls";
        DWORD ex=WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_TOPMOST;
        if(v!=&panel) ex|=WS_EX_NOACTIVATE;
        if(!CreateWindowExW(ex,cls.lpszClassName,name,WS_POPUP,0,0,1,1,nullptr,nullptr,h,v)) return 2;
    }
    shellMessage=RegisterWindowMessageW(L"SHELLHOOK"); taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
    RegisterShellHookWindow(dock.hwnd);
    foregroundHook=SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,nullptr,onForeground,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
    geometry(); apps=listApps({}); front=GetForegroundWindow();
    for(View* v:{&dock,&island}){v->visible=true;render(*v);if(v==&dock)ShowWindow(v->hwnd,SW_SHOWNOACTIVATE);}
    trayIcon.hWnd=dock.hwnd;trayIcon.uID=1;trayIcon.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;
    trayIcon.uCallbackMessage=TrayMessage;trayIcon.hIcon=LoadIcon(nullptr,IDI_APPLICATION);
    wcscpy_s(trayIcon.szTip,L"Edge Island");Shell_NotifyIconW(NIM_ADD,&trayIcon);
    content::init(island.hwnd);prepareTrayOverflow();if(replacement)replacement=replaceTaskbars();
    render(dock);startSystem(dock.hwnd); armMinute(); refreshFront();SetTimer(island.hwnd,EdgeWatch,125,nullptr);instruments::connectNotices(island.hwnd,true);
    MSG msg{};while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    closeTrayOverflow();restoreTaskbars();instruments::stop();content::shutdown();if(nightWindow)DestroyWindow(nightWindow);disposeLauncher();stopSystem(); Shell_NotifyIconW(NIM_DELETE,&trayIcon);
    if(foregroundHook) UnhookWinEvent(foregroundHook); DeregisterShellHookWindow(dock.hwnd);
    for(View* v:{&panel,&island,&dock}){DestroyWindow(v->hwnd);v->hwnd=nullptr;}
    bannerQueue.clear();content::notices.clear();apps.clear();sourceIcon.reset();cover.reset();backdrop.reset();fonts.clear();GdiplusShutdown(gdip);OleUninitialize();CloseHandle(mutex);return 0;
}
