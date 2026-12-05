#include "launcher.h"
#include "paint.h"
#include <shlobj.h>
#include <shldisp.h>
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
struct Item {
    std::wstring name,shortcut;
    std::vector<BYTE> id;
    std::shared_ptr<Bitmap> icon;
};
HWND window{},edit{},dockOwner{};
HFONT font{};
HBRUSH inputBrush{};
std::vector<Item> pins,catalog,staged;
std::vector<size_t> matches;
std::wstring query,account;
std::thread loader;
std::mutex catalogMutex;
bool all{},ready{},loading{};
float scale=1,width=590,height=640;
int selected=-1,firstRow{},hot=-1;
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
    closeLauncher();ShellExecuteExW(&exec);
}
float cellW(){return (width-36)/Columns;}
int cell(float x,float y){
    if(x<18 || x>=width-18 || y<112 || y>=112+rows()*94 || y>=height-61)return -1;
    int n=(firstRow+int((y-112)/94))*Columns+int((x-18)/cellW());
    return size_t(n)<matches.size()?n:-1;
}
void scroll(int delta){
    firstRow=std::clamp(firstRow+delta,0,std::max(0,(int(matches.size())+Columns-1)/Columns-rows()));
    InvalidateRect(window,nullptr,FALSE);
}
void paintWindow(HDC dc,int px,int py){
    Bitmap back(px,py,PixelFormat32bppPARGB);
    Graphics g(&back);g.ScaleTransform(scale,scale);g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);g.Clear(Color(black));Canvas c{g};
    c.box(22,22,width-38,36,19,0xff121214);c.glyph(0xe721,28,22,34,36,15);

    c.text(!query.empty()?L"Search results":all?L"All apps":L"Pinned",26,70,240,35,14,white,true);
    c.box(width-97,75,77,28,14,line);c.box(width-96,76,75,26,13,black);
    c.text(all || !query.empty()?L"Pinned":L"All apps",width-97,75,77,28,12,white,true,true);
    auto& list=all || !query.empty()?catalog:pins;
    if(matches.empty()){
        std::wstring hint=loading && (all || !query.empty())?L"Loading apps…":query.empty()?L"No pinned apps":L"No matching apps";
        c.text(hint,26,115,width-50,28,13,muted);
    }
    for(int slot=0;slot<rows()*Columns;++slot){
        int idx=firstRow*Columns+slot;if(size_t(idx)>=matches.size())break;
        auto& item=list[matches[idx]];
        if(!item.icon && !item.id.empty()){
            SHFILEINFOW info{};
            if(SHGetFileInfoW(reinterpret_cast<LPCWSTR>(item.id.data()),0,&info,sizeof(info),SHGFI_PIDL|SHGFI_ICON|SHGFI_LARGEICON)){
                item.icon=copyAppIcon(info.hIcon);DestroyIcon(info.hIcon);
            }
        }
        float x=18+(slot%Columns)*cellW(),y=112.f+(slot/Columns)*94;
        if(hot==idx || selected==idx)c.box(x+2,y,cellW()-4,83,8,tile);
        if(item.icon)g.DrawImage(item.icon.get(),x+(cellW()-32)/2,y+10,32.f,32.f);
        else c.glyph(0xe71d,x,y+8,cellW(),37,27);
        StringFormat fmt;fmt.SetAlignment(StringAlignmentCenter);fmt.SetTrimming(StringTrimmingEllipsisWord);
        Font label(L"Segoe UI",12,FontStyleRegular,UnitPixel);SolidBrush ink(Color(0xfff1f1f1));
        g.DrawString(item.name.c_str(),-1,&label,RectF(x+5,y+47,cellW()-10,32),&fmt,&ink);
    }
    float f=height-61;c.stroke(0,f,width,f,line);
    c.box(28,f+17,28,28,14,tile);std::wstring initial=account.substr(0,1);CharUpperBuffW(initial.data(),DWORD(initial.size()));c.text(initial,28,f+17,28,28,12,white,true,true);
    c.text(account,65,f+10,width-240,43,13);
    c.glyph(0xe8b7,width-132,f+10,38,43,16);c.glyph(0xe9e9,width-92,f+10,38,43,16);c.glyph(0xe7e8,width-52,f+10,38,43,16);
    Graphics output(dc);output.DrawImage(&back,0,0,px,py);
}
bool key(WPARAM code){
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
LRESULT CALLBACK editProc(HWND w,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR){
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
LRESULT CALLBACK procedure(HWND w,UINT msg,WPARAM wp,LPARAM lp){
    float x=GET_X_LPARAM(lp)/scale,y=GET_Y_LPARAM(lp)/scale;
    switch(msg){
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:{PAINTSTRUCT ps;HDC dc=BeginPaint(w,&ps);RECT r;GetClientRect(w,&r);
        if(r.right && r.bottom)paintWindow(dc,r.right,r.bottom);EndPaint(w,&ps);return 0;}
    case WM_CTLCOLOREDIT:SetTextColor(reinterpret_cast<HDC>(wp),RGB(240,240,240));SetBkColor(reinterpret_cast<HDC>(wp),RGB(18,18,20));return reinterpret_cast<LRESULT>(inputBrush);
    case WM_COMMAND:if(reinterpret_cast<HWND>(lp)==edit && HIWORD(wp)==EN_CHANGE){
        std::wstring s(GetWindowTextLengthW(edit)+1,L'\0');GetWindowTextW(edit,s.data(),int(s.size()));s.resize(wcslen(s.c_str()));query=std::move(s);
        if(!query.empty())load();filter();
    }return 0;
    case Loaded:if(loader.joinable())loader.join();{std::lock_guard lock(catalogMutex);catalog=std::move(staged);}ready=true;loading=false;filter();return 0;
    case WM_ACTIVATE:if(LOWORD(wp)==WA_INACTIVE)closeLauncher();return 0;
    case WM_MOUSEWHEEL:scroll(GET_WHEEL_DELTA_WPARAM(wp)>0?-1:1);return 0;
    case WM_MOUSEMOVE:{int n=cell(x,y);if(n!=hot){hot=n;InvalidateRect(w,nullptr,FALSE);}return 0;}
    case WM_LBUTTONUP:
        if(y>=70 && y<106 && x>width-104){all=query.empty()?!all:false;SetWindowTextW(edit,L"");if(all)load();filter();SetFocus(edit);return 0;}
        if(y>height-60){
            closeLauncher();
            if(x>width-54){ComPtr<IShellDispatch> shell;if(SUCCEEDED(CoCreateInstance(CLSID_Shell,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&shell))))shell->ShutdownWindows();}
            else if(x>width-95)PostMessageW(dockOwner,LauncherControls,0,0);
            else if(x>width-135)ShellExecuteW(nullptr,L"open",L"explorer.exe",nullptr,nullptr,SW_SHOWNORMAL);
            else if(x<160)ShellExecuteW(nullptr,L"open",L"ms-settings:yourinfo",nullptr,nullptr,SW_SHOWNORMAL);
        }else if(y<65)SetFocus(edit);else openSelected(cell(x,y));
        return 0;
    case WM_KEYDOWN:if(key(wp))return 0;break;
    case WM_CLOSE:closeLauncher();return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
}
void closeLauncher(){if(window && IsWindowVisible(window))ShowWindow(window,SW_HIDE);}
void showLauncher(HWND owner,POINT anchor,bool below,const std::vector<DockApp>& apps){
    if(window && IsWindowVisible(window)){closeLauncher();return;}
    dockOwner=owner;scale=GetDpiForWindow(owner)/96.f;
    MONITORINFO mi{sizeof(mi)};GetMonitorInfoW(MonitorFromPoint(anchor,MONITOR_DEFAULTTONEAREST),&mi);
    auto r=mi.rcMonitor;
    width=std::min(590.f,(r.right-r.left)/scale-8);height=std::min(640.f,(below?r.bottom-anchor.y:anchor.y-r.top)/scale-8);
    if(!window){
        WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpfnWndProc=procedure;cls.lpszClassName=L"EdgeIsland.Launcher";
        cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
        window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,cls.lpszClassName,L"Edge Island Start",WS_POPUP|WS_CLIPCHILDREN,0,0,1,1,nullptr,nullptr,cls.hInstance,nullptr);
        inputBrush=CreateSolidBrush(RGB(18,18,20));
        edit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,0,0,1,1,window,nullptr,cls.hInstance,nullptr);
        SetWindowSubclass(edit,editProc,1,0);
        DWORD corner=DWMWCP_ROUNDSMALL;DwmSetWindowAttribute(window,DWMWA_WINDOW_CORNER_PREFERENCE,&corner,sizeof(corner));
        wchar_t username[256]{};DWORD n=ARRAYSIZE(username);GetUserNameW(username,&n);account=username;
    }
    if(font){SendMessageW(edit,WM_SETFONT,0,FALSE);DeleteObject(font);}
    font=CreateFontW(-int(14*scale),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    SetWindowPos(edit,nullptr,int(67*scale),int(31*scale),int((width-100)*scale),int(22*scale),SWP_NOZORDER);
    pins.clear();for(auto& app:apps)if(!app.shortcut.empty())pins.push_back({app.label,app.shortcut,{},app.icon});
    query.clear();all=false;hot=-1;SetWindowTextW(edit,L"");filter();
    int px=int(width*scale),py=int(height*scale);
    int left=std::clamp(int(anchor.x-px/2),int(r.left),int(r.right-px));
    SetWindowPos(window,HWND_TOPMOST,left,below?anchor.y:anchor.y-py,px,py,SWP_SHOWWINDOW);
    SetForegroundWindow(window);SetFocus(edit);
}
void disposeLauncher(){
    if(loader.joinable())loader.join();
    if(window)DestroyWindow(window);if(font)DeleteObject(font);if(inputBrush)DeleteObject(inputBrush);
    catalog.clear();pins.clear();
}
