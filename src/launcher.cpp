#include "launcher.h"
#include "display-metrics.h"
#include "content.h"
#include "paint.h"
#include "popup.h"
#include "system.h"
#include "os.h"
#include <shlobj.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <commctrl.h>
#include <wrl/client.h>
#include <thread>
#include <mutex>
using namespace paint;
using Microsoft::WRL::ComPtr;
namespace {
constexpr UINT Loaded=WM_APP+23;
enum LauncherButton { AccountButton=5000, ExplorerButton, SettingsButton, PowerButton, PowerSleep, PowerRestart, PowerShutdown };
constexpr float PowerMenuWidth=190, PowerMenuRow=36, PowerMenuPad=6;
struct Item {
    std::wstring name,shortcut;
    std::vector<BYTE> id;
    std::shared_ptr<Bitmap> icon;
    int iconPixels{};
};
HWND window{},edit{},ownerWindow{};
HFONT font{};
HBRUSH inputBrush{};
std::vector<Item> pins,catalog,staged;
std::vector<size_t> matches;
std::wstring query,account;
std::thread loader;
std::mutex catalogMutex;
bool all{},ready{},loading{};
float scale=1,width=590,height=640;
int selected=-1,firstRow{},hot=-1,powerSelected=-1;
bool powerMenu{};
bool placing{},opensBelow{};
constexpr int Columns=6;
const std::vector<Item>& items(){return all || !query.empty()?catalog:pins;}
int rows(){return std::max(1,int((height-205)/94));}
std::vector<Item> enumerate(){
    std::vector<Item> result;
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> entries;
    if(FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder,KF_FLAG_DEFAULT,nullptr,IID_PPV_ARGS(&folder))) ||
       FAILED(folder->BindToHandler(nullptr,BHID_EnumItems,IID_PPV_ARGS(&entries))))return result;
    ComPtr<IShellItem> entry;
    while(entries->Next(1,&entry,nullptr)==S_OK){
        PWSTR name{};PIDLIST_ABSOLUTE absolute{};
        if(SUCCEEDED(entry->GetDisplayName(SIGDN_NORMALDISPLAY,&name)) &&
           SUCCEEDED(SHGetIDListFromObject(entry.Get(),&absolute))){
            auto bytes=reinterpret_cast<BYTE*>(absolute);
            result.push_back({name,{},std::vector<BYTE>(bytes,bytes+ILGetSize(absolute)),{}});
        }
        CoTaskMemFree(name);CoTaskMemFree(absolute);entry.Reset();
    }
    std::sort(result.begin(),result.end(),[](const auto& a,const auto& b){return _wcsicmp(a.name.c_str(),b.name.c_str())<0;});
    return result;
}
void filter(){
    matches.clear();
    auto& list=items();
    for(size_t i=0;i<list.size();++i)
        if(query.empty() || FindNLSStringEx(LOCALE_NAME_USER_DEFAULT,FIND_FROMSTART|NORM_IGNORECASE,list[i].name.c_str(),-1,query.c_str(),-1,nullptr,nullptr,nullptr,0)>=0)
            matches.push_back(i);
    firstRow=0;selected=query.empty() || matches.empty()?-1:0;
    InvalidateRect(window,nullptr,FALSE);
}
void load(){
    if(ready || loading) return;
    loading=true;HWND dest=window;
    loader=std::thread([dest]{
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        auto data=enumerate();
        {std::lock_guard lock(catalogMutex);staged=std::move(data);}
        PostMessageW(dest,Loaded,0,0);CoUninitialize();
    });
}
void openSelected(int index){
    if(index<0 || size_t(index)>=matches.size())return;
    auto& item=items()[matches[index]];
    SHELLEXECUTEINFOW exec{sizeof(exec)};exec.hwnd=window;exec.nShow=SW_SHOWNORMAL;
    if(item.id.empty()){exec.lpFile=item.shortcut.c_str();}
    else{exec.fMask=SEE_MASK_IDLIST;exec.lpIDList=const_cast<BYTE*>(item.id.data());}
    closeLauncher();
    if(!ShellExecuteExW(&exec))
        content::notice(L"App could not start",item.name+L" could not be opened.");
}
float cellW(){return (width-36)/Columns;}
int cell(float x,float y){
    if(x<18 || x>=width-18 || y<112 || y>=112+rows()*94 || y>=height-61)return -1;
    int n=(firstRow+int((y-112)/94))*Columns+int((x-18)/cellW());
    return size_t(n)<matches.size()?n:-1;
}
struct PowerMenuBounds { float x,y,w,h; };
PowerMenuBounds powerMenuBounds(){
    float h=PowerMenuRow*3+PowerMenuPad*2;
    return {width-14-PowerMenuWidth,height-61-8-h,PowerMenuWidth,h};
}
float footerLeft(int action){return width+(action==ExplorerButton?-132.f:action==SettingsButton?-92.f:-52.f);}
int footerAt(float x,float y){
    if(y<height-60)return -1;
    if(x>=footerLeft(PowerButton)-2)return PowerButton;
    if(x>=footerLeft(SettingsButton)-2)return SettingsButton;
    if(x>=footerLeft(ExplorerButton)-2)return ExplorerButton;
    if(x<160)return AccountButton;
    return -1;
}
int powerItemAt(float x,float y){
    auto menu=powerMenuBounds();
    if(x<menu.x || x>menu.x+menu.w || y<menu.y+PowerMenuPad || y>=menu.y+menu.h-PowerMenuPad)return -1;
    int row=int((y-menu.y-PowerMenuPad)/PowerMenuRow);
    return row>=0 && row<3?PowerSleep+row:-1;
}
void scroll(int delta){
    firstRow=std::clamp(firstRow+delta,0,std::max(0,(int(matches.size())+Columns-1)/Columns-rows()));
    InvalidateRect(window,nullptr,FALSE);
}
void powerFailed(const wchar_t* action){
    std::wstring message=L"Windows could not "+std::wstring(action)+L". Your account may not have permission to change this PC's power state.";
    MessageBoxW(window,message.c_str(),L"Edge Island",MB_OK|MB_ICONWARNING|MB_TOPMOST);
}
void runPower(int action){
    powerMenu=false;powerSelected=-1;closeLauncher();
    auto target=action==PowerSleep?PowerAction::Sleep:action==PowerRestart?PowerAction::Restart:PowerAction::Shutdown;
    if(systemPower(target))return;
    powerFailed(action==PowerSleep?L"put this PC to sleep":action==PowerRestart?L"restart this PC":L"shut down this PC");
}
void paintWindow(HDC dc,int px,int py){
    Bitmap back(px,py,PixelFormat32bppPARGB);
    Graphics g(&back);g.ScaleTransform(scale,scale);g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);g.Clear(Color(shellBackground));Canvas c{g};
    c.box(22,22,width-38,36,19,tile);c.glyph(0xe721,28,22,34,36,15);

    c.text(!query.empty()?L"Search results":all?L"All apps":L"Pinned",26,70,240,35,14,white,true);
    c.box(width-97,75,77,28,14,line);c.box(width-96,76,75,26,13,shellBackground);
    c.text(all || !query.empty()?L"Pinned":L"All apps",width-97,75,77,28,12,white,true,true);
    auto& list=all || !query.empty()?catalog:pins;
    if(matches.empty()){
        std::wstring hint=loading && (all || !query.empty())?L"Loading apps…":query.empty()?L"No pinned apps":L"No matching apps";
        c.text(hint,26,115,width-50,28,13,muted);
    }
    for(int slot=0;slot<rows()*Columns;++slot){
        int idx=firstRow*Columns+slot;if(size_t(idx)>=matches.size())break;
        auto& item=list[matches[idx]];
        const int pixels=int(std::ceil(32*scale));
        if(!item.id.empty() && item.iconPixels<pixels){
            if(auto icon=launcherIcon(item.id,pixels))item.icon=std::move(icon);
            item.iconPixels=pixels;
        }
        float x=18+(slot%Columns)*cellW(),y=112.f+(slot/Columns)*94;
        if(hot==idx || selected==idx)c.box(x+2,y,cellW()-4,83,8,tile);
        if(item.icon)g.DrawImage(item.icon.get(),x+(cellW()-32)/2,y+10,32.f,32.f);
        else c.glyph(0xe71d,x,y+8,cellW(),37,27);
        StringFormat fmt;fmt.SetAlignment(StringAlignmentCenter);fmt.SetTrimming(StringTrimmingEllipsisWord);
        Font label(L"Segoe UI",12,FontStyleRegular,UnitPixel);SolidBrush ink(Color(0xfff1f1f1));
        std::wstring name=text::sanitize(item.name);
        g.DrawString(name.c_str(),int(name.size()),&label,RectF(x+5,y+47,cellW()-10,32),&fmt,&ink);
    }
    float f=height-61;c.stroke(0,f,width,f,line);
    c.box(28,f+17,28,28,14,tile);std::wstring initial=account.substr(0,1);CharUpperBuffW(initial.data(),DWORD(initial.size()));c.text(initial,28,f+17,28,28,12,white,true,true);
    c.text(account,65,f+10,width-240,43,13);
    auto footerButton=[&](int action,wchar_t glyph){
        float x=footerLeft(action);
        if(hot==action || (action==PowerButton && powerMenu))c.box(x+3,f+14,32,32,9,tile);
        c.glyph(glyph,x,f+10,38,43,16);
    };
    footerButton(ExplorerButton,0xe8b7);
    footerButton(SettingsButton,0xe9e9);
    footerButton(PowerButton,0xe7e8);
    if(powerMenu){
        auto menu=powerMenuBounds();
        c.box(menu.x,menu.y,menu.w,menu.h,14,tile);
        GraphicsPath border;roundPath(border,menu.x+.5f,menu.y+.5f,menu.w-1,menu.h-1,14);
        Pen pen(Color(line),1);c.g.DrawPath(&pen,&border);
        const struct { wchar_t icon; const wchar_t* label; } options[]={{0xe708,L"Sleep"},{0xe72c,L"Restart"},{0xe7e8,L"Shut down"}};
        for(int i=0;i<3;++i){
            float row=menu.y+PowerMenuPad+i*PowerMenuRow;
            if(hot==PowerSleep+i || powerSelected==i)c.box(menu.x+6,row+1,menu.w-12,PowerMenuRow-2,8,hover);
            c.glyph(options[i].icon,menu.x+13,row,28,PowerMenuRow,16);
            c.text(options[i].label,menu.x+51,row,menu.w-64,PowerMenuRow,13);
        }
    }
    Graphics output(dc);output.DrawImage(&back,0,0,px,py);
}
bool key(WPARAM code){
    if(powerMenu){
        if(code==VK_ESCAPE){powerMenu=false;powerSelected=-1;InvalidateRect(window,nullptr,FALSE);return true;}
        if(code==VK_UP || code==VK_DOWN){
            int step=code==VK_DOWN?1:2;
            powerSelected=powerSelected<0?(code==VK_DOWN?0:2):(powerSelected+step)%3;
            hot=-1;InvalidateRect(window,nullptr,FALSE);return true;
        }
        if(code==VK_RETURN){if(powerSelected>=0)runPower(PowerSleep+powerSelected);return true;}
        return false;
    }
    if(code==VK_ESCAPE){closeLauncher();return true;}
    if(code==VK_RETURN){openSelected(std::max(0,selected));return true;}
    if(code!=VK_UP && code!=VK_DOWN && !(query.empty()&&(code==VK_LEFT || code==VK_RIGHT)))return false;
    if(matches.empty())return true;
    int step=code==VK_DOWN?Columns:code==VK_UP?-Columns:code==VK_LEFT?-1:1;
    selected=selected<0?0:std::clamp(selected+step,0,int(matches.size())-1);
    if(selected/Columns<firstRow)firstRow=selected/Columns;
    if(selected/Columns>=firstRow+rows())firstRow=selected/Columns-rows()+1;
    InvalidateRect(window,nullptr,FALSE);return true;
}
// The built-in EDIT popup suppresses WM_INITMENUPOPUP. Route the common
// commands through the launcher, leaving IME and Unicode options to Windows.
LRESULT searchMenu(HWND w,WPARAM wp,LPARAM lp){
    HMENU menu=CreatePopupMenu();
    if(!menu)return DefSubclassProc(w,WM_CONTEXTMENU,wp,lp);
    DWORD first{},last{};
    SendMessageW(w,EM_GETSEL,WPARAM(&first),LPARAM(&last));
    const bool selection=first!=last;
    auto add=[&](UINT id,const wchar_t* label,bool enabled){
        AppendMenuW(menu,MF_STRING|(enabled?MF_ENABLED:MF_GRAYED),id,label);
    };
    add(WM_UNDO,L"&Undo",SendMessageW(w,EM_CANUNDO,0,0)!=0);
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    add(WM_CUT,L"Cu&t",selection);
    add(WM_COPY,L"&Copy",selection);
    add(WM_PASTE,L"&Paste",IsClipboardFormatAvailable(CF_UNICODETEXT)!=FALSE);
    add(WM_CLEAR,L"&Delete",selection);
    add(EM_SETSEL,L"Select &all",last-first<DWORD(GetWindowTextLengthW(w)));
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    constexpr UINT more=1;
    add(more,L"&More text options…",true);
    POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
    if(lp==-1){
        GetCaretPos(&point);
        RECT bounds{};GetClientRect(w,&bounds);
        point.y=bounds.bottom;
        ClientToScreen(w,&point);
    }
    const UINT command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,point.x,point.y,0,window,nullptr);
    DestroyMenu(menu);
    if(command==more)return DefSubclassProc(w,WM_CONTEXTMENU,wp,lp);
    if(command)SendMessageW(w,command,0,command==EM_SETSEL?-1:0);
    return 0;
}
LRESULT CALLBACK editProc(HWND w,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR){
    if(msg==WM_CONTEXTMENU)return searchMenu(w,wp,lp);
    if(msg==WM_KEYDOWN && wp=='A' && GetKeyState(VK_CONTROL)<0 && GetKeyState(VK_MENU)>=0){
        SendMessageW(w,EM_SETSEL,0,-1);
        return 0;
    }
    // TranslateMessage also posts the Ctrl+A control character.
    if(msg==WM_CHAR && wp==1)return 0;
    if(msg==WM_PAINT && GetWindowTextLengthW(w)==0){
        auto result=DefSubclassProc(w,msg,wp,lp);
        HDC dc=GetDC(w);
        if(dc){
            auto prior=SelectObject(dc,font);
            SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(208,208,211));
            RECT bounds{};GetClientRect(w,&bounds);bounds.left+=2;
            DrawTextW(dc,L"Search apps",-1,&bounds,DT_SINGLELINE|DT_TOP|DT_NOPREFIX);
            SelectObject(dc,prior);ReleaseDC(w,dc);
        }
        return result;
    }
    if(msg==WM_KEYDOWN && key(wp))return 0;
    if(msg==WM_CHAR && (wp==VK_RETURN || wp==VK_ESCAPE))return 0;
    return DefSubclassProc(w,msg,wp,lp);
}
void placeLauncher(POINT anchor,bool below,bool opening){
    HMONITOR target=MonitorFromPoint(anchor,MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    if(placing || !GetMonitorInfoW(target,&info))return;
    placing=true;opensBelow=below;
    RECT room=info.rcMonitor;
    if(below)room.top=anchor.y;else room.bottom=anchor.y;
    scale=displayMetrics::fit(displayMetrics::scale(target),room,410,310);
    width=std::min(590.f,(room.right-room.left)/scale-8);
    height=std::min(640.f,(room.bottom-room.top)/scale-8);
    const int px=int(std::lround(width*scale)),py=int(std::lround(height*scale));
    const int left=std::clamp(int(anchor.x-px/2),int(room.left),int(room.right-px));
    SetWindowPos(window,HWND_TOPMOST,left,below?anchor.y:anchor.y-py,px,py,SWP_NOACTIVATE);
    if(font){SendMessageW(edit,WM_SETFONT,0,FALSE);DeleteObject(font);}
    font=CreateFontW(-int(std::lround(14*scale)),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    SetWindowPos(edit,nullptr,int(67*scale),int(31*scale),int((width-100)*scale),int(22*scale),SWP_NOZORDER|SWP_NOACTIVATE);
    applyWindowShape(window,px,py);
    if(opening)ShowWindow(window,SW_SHOW);
    InvalidateRect(window,nullptr,FALSE);
    placing=false;
}
LRESULT CALLBACK procedure(HWND w,UINT msg,WPARAM wp,LPARAM lp){
    if(auto result=popup::handle(msg,wp,lp,scale))return *result;
    float x=GET_X_LPARAM(lp)/scale,y=GET_Y_LPARAM(lp)/scale;
    switch(msg){
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        refreshLauncherLayout();return 0;
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:{PAINTSTRUCT ps;HDC dc=BeginPaint(w,&ps);RECT r;GetClientRect(w,&r);
        if(r.right && r.bottom)paintWindow(dc,r.right,r.bottom);EndPaint(w,&ps);return 0;}
    case WM_CTLCOLOREDIT:SetTextColor(reinterpret_cast<HDC>(wp),RGB(240,240,240));SetBkColor(reinterpret_cast<HDC>(wp),Color(tile).ToCOLORREF());return reinterpret_cast<LRESULT>(inputBrush);
    case WM_COMMAND:if(reinterpret_cast<HWND>(lp)==edit && HIWORD(wp)==EN_CHANGE){
        if(powerMenu){powerMenu=false;powerSelected=-1;}
        std::wstring s(GetWindowTextLengthW(edit)+1,L'\0');GetWindowTextW(edit,s.data(),int(s.size()));s.resize(wcslen(s.c_str()));query=std::move(s);
        if(!query.empty())load();filter();
    }return 0;
    case Loaded:if(loader.joinable())loader.join();{std::lock_guard lock(catalogMutex);catalog=std::move(staged);}ready=true;loading=false;filter();return 0;
    case WM_ACTIVATE:if(LOWORD(wp)==WA_INACTIVE)closeLauncher();return 0;
    case WM_MOUSEWHEEL:if(!powerMenu)scroll(GET_WHEEL_DELTA_WPARAM(wp)>0?-1:1);return 0;
    case WM_MOUSEMOVE:{int n=powerMenu?powerItemAt(x,y):cell(x,y);if(!powerMenu && n<0)n=footerAt(x,y);if(powerMenu && n>=PowerSleep && n<=PowerShutdown)powerSelected=n-PowerSleep;if(n!=hot){hot=n;InvalidateRect(w,nullptr,FALSE);}SetCursor(LoadCursor(nullptr,hot>=0?IDC_HAND:IDC_ARROW));return 0;}
    case WM_LBUTTONUP:
        if(powerMenu){
            int item=powerItemAt(x,y);
            if(item>=0)runPower(item);
            else{powerMenu=false;powerSelected=-1;InvalidateRect(w,nullptr,FALSE);}
            return 0;
        }
        if(y>=70 && y<106 && x>width-104){all=query.empty()?!all:false;SetWindowTextW(edit,L"");if(all)load();filter();SetFocus(edit);return 0;}
        if(y>height-60){
            int action=footerAt(x,y);
            if(action==PowerButton){powerMenu=true;powerSelected=-1;hot=-1;InvalidateRect(w,nullptr,FALSE);return 0;}
            if(action>=0){
                closeLauncher();
                const wchar_t* target=action==SettingsButton?L"ms-settings:":action==ExplorerButton?L"explorer.exe":L"ms-settings:yourinfo";
                if((INT_PTR)ShellExecuteW(nullptr,L"open",target,nullptr,nullptr,SW_SHOWNORMAL)<=32)
                    content::notice(L"Could not open that window",std::wstring(target)==L"explorer.exe"?L"File Explorer could not be started.":L"Windows Settings could not open.");
            }
        }else if(y<65)SetFocus(edit);else openSelected(cell(x,y));
        return 0;
    case WM_KEYDOWN:if(key(wp))return 0;break;
    case WM_CLOSE:closeLauncher();return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
}
WindowShape applyWindowShape(HWND target,int shapeWidth,int shapeHeight){
    if(!target || shapeWidth<=0 || shapeHeight<=0)return WindowShape::None;
    if(os::supportsRoundedCorners()){
        DWORD corner=DWMWCP_ROUNDSMALL;
        if(SUCCEEDED(DwmSetWindowAttribute(target,DWMWA_WINDOW_CORNER_PREFERENCE,&corner,sizeof(corner))))
            return WindowShape::DwmCorners;
        // A compositor/policy refusal falls through to the same region fallback
        // rather than leaving square corners.
    }
    int radius=MulDiv(18,GetDpiForWindow(target),96);
    HRGN region=CreateRoundRectRgn(0,0,shapeWidth+1,shapeHeight+1,radius,radius);
    if(!region)return WindowShape::None;
    if(!SetWindowRgn(target,region,TRUE)){DeleteObject(region);return WindowShape::None;}
    return WindowShape::RoundedRegion;
}
void closeLauncher(){
    bool wasOpen=window && IsWindowVisible(window);
    powerMenu=false;powerSelected=-1;if(wasOpen)ShowWindow(window,SW_HIDE);
    if(wasOpen && ownerWindow)PostMessageW(ownerWindow,LauncherClosed,0,0);
}
bool launcherOpen(){return window && IsWindowVisible(window);}
void refreshLauncherLayout(){
    RECT owner{};
    if(placing || !launcherOpen() || !GetWindowRect(ownerWindow,&owner))return;
    const int gap=MulDiv(opensBelow?4:8,GetDpiForWindow(ownerWindow),96);
    placeLauncher({(owner.left+owner.right)/2,opensBelow?owner.bottom+gap:owner.top-gap},opensBelow,false);
}
void showLauncher(HWND owner,POINT anchor,bool below,const std::vector<DockApp>& apps){
    ownerWindow=owner;
    if(window && IsWindowVisible(window)){closeLauncher();return;}
    if(!window){
        WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpfnWndProc=procedure;cls.lpszClassName=L"EdgeIsland.Launcher";
        cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
        window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,cls.lpszClassName,L"Edge Island Start",WS_POPUP|WS_CLIPCHILDREN,0,0,1,1,nullptr,nullptr,cls.hInstance,nullptr);
        inputBrush=CreateSolidBrush(Color(tile).ToCOLORREF());
        edit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,0,0,1,1,window,nullptr,cls.hInstance,nullptr);
        SetWindowSubclass(edit,editProc,1,0);
        wchar_t username[256]{};DWORD n=ARRAYSIZE(username);GetUserNameW(username,&n);account=username;
    }
    pins.clear();for(auto& app:apps)if(!app.shortcut.empty())pins.push_back({app.label,app.shortcut,{},app.icon});
    query.clear();all=false;hot=-1;powerMenu=false;powerSelected=-1;SetWindowTextW(edit,L"");filter();
    placeLauncher(anchor,below,true);
    SetForegroundWindow(window);
    if(GetForegroundWindow()!=window){
        // A background process can be refused activation; share the foreground queue briefly to take it.
        HWND prior=GetForegroundWindow();
        DWORD us=GetCurrentThreadId(),them=prior?GetWindowThreadProcessId(prior,nullptr):0;
        bool attached=them && them!=us && AttachThreadInput(us,them,TRUE);
        SetForegroundWindow(window);
        if(attached)AttachThreadInput(us,them,FALSE);
    }
    SetFocus(edit);
}
void disposeLauncher(){
    if(loader.joinable())loader.join();
    if(window)DestroyWindow(window);if(font)DeleteObject(font);if(inputBrush)DeleteObject(inputBrush);
    catalog.clear();pins.clear();
}
