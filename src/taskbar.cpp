#include "taskbar.h"
#include <UIAutomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <windowsx.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include "paint.h"
#include "os.h"
using Microsoft::WRL::ComPtr;
namespace {
HANDLE guard{},stop{};
DWORD guardThread{};
constexpr UINT RefreshBars=WM_APP+71;
std::wstring stopName(DWORD pid){return L"Local\\EdgeIsland.Taskbar."+std::to_wstring(pid);}
std::wstring crashName(DWORD pid){return L"Local\\EdgeIsland.Crashed."+std::to_wstring(pid);}
std::wstring readyName(DWORD pid){return L"Local\\EdgeIsland.Ready."+std::to_wstring(pid);}
// Both processes can recover this marker, even if one dies between hide and
// cleanup. A new window reusing the same HWND does not inherit properties.
constexpr wchar_t ownerProperty[]=L"EdgeIsland.Taskbar.Owner";
DWORD guardParent{};
bool takeoverFailed{};
bool isBar(HWND w){
    wchar_t cls[64]{};GetClassNameW(w,cls,64);
    return !wcscmp(cls,L"Shell_TrayWnd") || !wcscmp(cls,L"Shell_SecondaryTrayWnd");
}
bool shellBar(HWND w){
    if(!isBar(w))return false;
    DWORD pid{},shell{};GetWindowThreadProcessId(w,&pid);GetWindowThreadProcessId(GetShellWindow(),&shell);
    return shell && pid==shell;
}
BOOL CALLBACK hideBar(HWND w,LPARAM){
    if(!guardParent || !IsWindowVisible(w) || !shellBar(w))return TRUE;
    auto owner=HANDLE(ULONG_PTR(guardParent));
    if(!SetPropW(w,ownerProperty,owner) || !ShowWindowAsync(w,SW_HIDE)){
        if(IsWindow(w))takeoverFailed=true;
        return FALSE;
    }
    return TRUE;
}
BOOL CALLBACK showBar(HWND w,LPARAM parent){
    // Queue a show even if an earlier async hide is still pending.
    if(isBar(w) && GetPropW(w,ownerProperty)==HANDLE(parent) &&
       ShowWindowAsync(w,SW_SHOWNOACTIVATE))RemovePropW(w,ownerProperty);
    return TRUE;
}
void CALLBACK onShow(HWINEVENTHOOK,DWORD,HWND w,LONG object,LONG child,DWORD,DWORD){
    if(object==OBJID_WINDOW && child==CHILDID_SELF) hideBar(w,0);
}
HWND overflow(){
    // Windows 11 hosts hidden icons in a XAML island; Windows 10 uses the
    // classic NotifyIconOverflowWindow. Try the running generation first, then
    // the other class as a fallback for shell updates that change hosts.
    const auto classes=os::trayOverflowClasses();
    struct Search { const wchar_t* name; HWND found; };
    for(const wchar_t* name:classes){
        Search search{name,nullptr};
        EnumWindows([](HWND window,LPARAM data)->BOOL{
            auto& candidate=*reinterpret_cast<Search*>(data);
            if(!IsWindowVisible(window))return TRUE;
            wchar_t name[96]{};
            if(!GetClassNameW(window,name,ARRAYSIZE(name)) || wcscmp(name,candidate.name))return TRUE;
            candidate.found=window;
            return FALSE;
        },reinterpret_cast<LPARAM>(&search));
        if(search.found)return search.found;
    }
    return nullptr;
}
ComPtr<IUIAutomationElement> chevron;
HWND opened{};
RECT original{};
struct TrayButton {
    ComPtr<IUIAutomationElement> element;
    std::wstring name;
    RECT rect{};
    std::unique_ptr<Gdiplus::Bitmap> image;
};
std::vector<TrayButton> buttons;
std::wstring trayProblem=L"No tray icons available";
HWND drawer{};
std::vector<HWND> trayControls;
HWND tooltips{};
int columns=1,unit=46,hovered=-1;
ULONGLONG deepCaptureAt{};
bool invoking{};
HWND traySource{};
struct TrayContext {
    bool waiting{};
    ULONGLONG until{};
    bool keep(bool open,ULONGLONG now){
        if(!waiting)return false;
        // Allow asynchronous UIA dispatch and short gaps between submenus.
        if(open)until=now+120;
        return now<until;
    }
} trayContext;

bool trayPopupOpen(){
    GUITHREADINFO info{sizeof(info)};
    if(GetGUIThreadInfo(0,&info) && (info.flags&(GUI_INMENUMODE|GUI_POPUPMENUMODE)))return true;
    // Non-activating menus need not belong to the foreground thread.
    for(HWND menu=nullptr;(menu=FindWindowExW(nullptr,menu,L"#32768",nullptr));)
        if(IsWindowVisible(menu))return true;
    HWND fg=GetForegroundWindow();
    if(!fg || fg==drawer || fg==opened || fg==traySource || !IsWindowVisible(fg))return false;
    LONG_PTR style=GetWindowLongPtrW(fg,GWL_STYLE);
    if(!(style&WS_POPUP) || (style&WS_CAPTION) || fg==GetShellWindow())return false;
    // Don't mistake a borderless game or a desktop window for a custom menu.
    RECT bounds{};
    MONITORINFO display{sizeof(display)};
    return GetWindowRect(fg,&bounds) &&
           GetMonitorInfoW(MonitorFromWindow(fg,MONITOR_DEFAULTTONEAREST),&display) &&
           bounds.right-bounds.left < display.rcWork.right-display.rcWork.left &&
           bounds.bottom-bounds.top <= display.rcWork.bottom-display.rcWork.top;
}
void invalidateTrayHover(){
    if(drawer)InvalidateRect(drawer,nullptr,FALSE);
    for(auto child:trayControls)InvalidateRect(child,nullptr,FALSE);
}
void setTrayHover(int index){
    if(index<0 || index>=int(buttons.size()))index=-1;
    if(hovered==index)return;
    hovered=index;
    invalidateTrayHover();
}
void clearTrayHover(){setTrayHover(-1);}
void resetTrayControls(){
    clearTrayHover();
    if(tooltips){DestroyWindow(tooltips);tooltips=nullptr;}
    for(auto child:trayControls)DestroyWindow(child);
    trayControls.clear();
}
void beginTrayRefresh(){
    if(drawer){KillTimer(drawer,1);ShowWindow(drawer,SW_HIDE);}
    clearTrayHover();
    resetTrayControls();
    buttons.clear();
}
void hideDrawer(){
    trayContext={};
    clearTrayHover();
    if(drawer){KillTimer(drawer,1);ShowWindow(drawer,SW_HIDE);}
}
bool moveTrayFocus(WPARAM key,int current){
    if(key!=VK_TAB && key!=VK_LEFT && key!=VK_RIGHT && key!=VK_UP && key!=VK_DOWN)
        return false;
    const int count=int(trayControls.size());
    if(!count)return true;
    int next=current<0?0:current;
    if(key==VK_TAB){
        const bool backwards=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        next=current<0?(backwards?count-1:0):(current+count+(backwards?-1:1))%count;
    }else if(current>=0){
        int step=key==VK_UP?-columns:key==VK_DOWN?columns:key==VK_LEFT?-1:1;
        next=std::clamp(current+step,0,count-1);
    }
    if(trayControls[next])SetFocus(trayControls[next]);
    return true;
}
int buttonAt(int x,int y){
    int margin=unit/6;
    if(x<margin || y<margin || x>=margin+columns*unit)return -1;
    int i=(y-margin)/unit*columns+(x-margin)/unit;
    return i<int(buttons.size())?i:-1;
}
int trayIndexAtScreen(POINT pt){
    if(!drawer || !IsWindowVisible(drawer))return -1;
    HWND at=WindowFromPoint(pt);
    if(at && GetParent(at)==drawer){
        int id=GetDlgCtrlID(at)-100;
        if(id>=0 && id<int(buttons.size()))return id;
    }
    return -1;
}
bool trayWindow(HWND window){
    return window && (window==drawer || GetParent(window)==drawer);
}
BOOL CALLBACK captureProbe(HWND window,LPARAM data){
    auto& threads=*reinterpret_cast<std::vector<DWORD>*>(data);
    DWORD thread=GetWindowThreadProcessId(window,nullptr);
    if(thread && thread!=GetCurrentThreadId() && std::find(threads.begin(),threads.end(),thread)==threads.end())
        threads.push_back(thread);
    return TRUE;
}
bool foreignTrayCapture(bool deep=false){
    HWND capture=GetCapture();
    if(capture && !trayWindow(capture))return true;
    // GetCapture is per-thread. A non-activating window can capture on the
    // foreground thread, so ask that thread for its capture as well.
    GUITHREADINFO info{sizeof(info)};
    if(GetGUIThreadInfo(0,&info) && info.hwndCapture && !trayWindow(info.hwndCapture))return true;
    if(!deep)return false;
    // Capture can live on another non-activating thread. Enumerate the GUI
    // threads behind top-level windows; the four-per-second sweep while an
    // icon is hovered makes this authoritative even without a held button.
    std::vector<DWORD> threads;
    EnumWindows(captureProbe,reinterpret_cast<LPARAM>(&threads));
    for(DWORD thread:threads){
        GUITHREADINFO threadInfo{sizeof(threadInfo)};
        if(GetGUIThreadInfo(thread,&threadInfo) && threadInfo.hwndCapture && !trayWindow(threadInfo.hwndCapture))
            return true;
    }
    return false;
}
void syncTrayHover(){
    if(!drawer || !IsWindowVisible(drawer)){clearTrayHover();return;}
    // A full-screen app or another foreground window owns the screen now even
    // if the topmost drawer is still visible. Do not leave its last icon lit.
    HWND foreground=GetForegroundWindow();
    if(foreground && GetAncestor(foreground,GA_ROOT)!=drawer){clearTrayHover();return;}
    bool dragging=(GetAsyncKeyState(VK_LBUTTON)|GetAsyncKeyState(VK_RBUTTON)|GetAsyncKeyState(VK_MBUTTON))&0x8000;
    ULONGLONG now=GetTickCount64();
    bool deep=hovered>=0 && (dragging || now-deepCaptureAt>=250);
    if(deep)deepCaptureAt=now;
    if(foreignTrayCapture(deep)){clearTrayHover();return;}
    POINT pt{};
    if(!GetCursorPos(&pt)){clearTrayHover();return;}
    setTrayHover(trayIndexAtScreen(pt));
}
void activateTrayButton(int i,bool context){
    clearTrayHover();
    if(i<0 || size_t(i)>=buttons.size() || !IsWindow(opened))return;
    invoking=true;
    if(context)trayContext={true,GetTickCount64()+1200};
    auto element=buttons[i].element;
    // The flyout is parked off-screen while its buttons are read; put it back where
    // Explorer expects it before asking the icon to act (menus anchor to it).
    SetWindowPos(opened,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    // Providers may suspend an icon's action patterns when their host is hidden.
    ShowWindow(opened,SW_SHOWNOACTIVATE);
    HRESULT result=E_NOINTERFACE;
    if(context){
        ComPtr<IUIAutomationElement3> e3;if(SUCCEEDED(element.As(&e3)))result=e3->ShowContextMenu();
    }else{
        ComPtr<IUIAutomationInvokePattern> invoke;
        if(SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke))))result=invoke->Invoke();
        if(FAILED(result)){
            ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
            if(SUCCEEDED(element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,IID_PPV_ARGS(&legacy))))result=legacy->DoDefaultAction();
        }
    }
    if(FAILED(result)){
        // Leave the interactive shell buttons exposed so the user's click can go directly to the app.
        hideDrawer();SetForegroundWindow(opened);
    }else{
        // Only put Explorer's backing flyout away. Keep our drawer and its
        // originating dock visible while the icon owner handles the menu.
        ShowWindowAsync(opened,SW_HIDE);
        if(context && IsWindowVisible(drawer))SetTimer(drawer,1,32,nullptr);
        else hideDrawer();
    }
    invoking=false;
}
LRESULT CALLBACK trayButtonProc(HWND w,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR index){
    if(msg==WM_CONTEXTMENU){activateTrayButton(int(index),true);return 0;}
    if(msg==WM_ERASEBKGND)return 1;
    if((msg==WM_PAINT || msg==WM_PRINTCLIENT) && index<buttons.size()){
        using namespace paint;PAINTSTRUCT ps{};
        HDC dc=msg==WM_PAINT?BeginPaint(w,&ps):reinterpret_cast<HDC>(wp);
        {Graphics g(dc);g.SetSmoothingMode(SmoothingModeAntiAlias);g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
         g.SetInterpolationMode(InterpolationModeHighQualityBicubic);g.SetPixelOffsetMode(PixelOffsetModeHalf);g.Clear(Color(shellBackground));Canvas c{g};float u=float(unit);
         float pad=u/18.f;
         if(hovered==int(index))c.box(pad,pad,u-2*pad,u-2*pad,u/4,tile);
         auto& b=buttons[index];if(b.image){
             int side=MulDiv(16,unit,36),offset=(unit-side)/2;
             int width=int(b.image->GetWidth()),height=int(b.image->GetHeight());
             if(width==side && height==side)g.SetInterpolationMode(InterpolationModeNearestNeighbor);
             g.DrawImage(b.image.get(),Rect(offset,offset,side,side),0,0,width,height,UnitPixel);
         }
         else if(StrStrIW(b.name.c_str(),L"Bluetooth")){c.box(u*.30f,u*.26f,u*.40f,u*.48f,6,0xff2479ce);c.glyph(0xe702,0,0,u,u,u*.32f);}
         else if(b.name.starts_with(L"Tray icon "))c.glyph(0xe71d,0,0,u,u,u*.45f,muted);
         else c.text(b.name.substr(0,2),0,0,u,u,u*.36f,white,true,true);
         if(GetFocus()==w && hovered<0){
             GraphicsPath path;roundPath(path,pad,pad,u-2*pad,u-2*pad,u/4);Pen pen(Color(0x9affffff),u/36.f);g.DrawPath(&pen,&path);
         }}
        if(msg==WM_PAINT)EndPaint(w,&ps);return 0;
    }
    if(msg==WM_MOUSEMOVE){
        setTrayHover(int(index));
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,w,0};TrackMouseEvent(&track);
        return 0;
    }
    if(msg==WM_MOUSELEAVE){
        if(hovered==int(index))syncTrayHover();
        return 0;
    }
    if(msg==WM_SETFOCUS || msg==WM_KILLFOCUS){InvalidateRect(w,nullptr,FALSE);return 0;}
    if(msg==WM_KEYDOWN && moveTrayFocus(wp,int(index)))return 0;
    if(msg==WM_KEYDOWN && wp==VK_ESCAPE){hideDrawer();return 0;}
    if(msg==WM_KEYDOWN && wp==VK_RETURN){activateTrayButton(int(index),false);return 0;}
    return DefSubclassProc(w,msg,wp,lp);
}
LRESULT CALLBACK drawerProc(HWND w,UINT msg,WPARAM wp,LPARAM lp){
    int i=buttonAt(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
    switch(msg){
    case WM_COMMAND:
        if(HIWORD(wp)==BN_CLICKED && LOWORD(wp)>=100)activateTrayButton(int(LOWORD(wp))-100,false);
        return 0;
    case WM_CONTEXTMENU:{
        auto child=reinterpret_cast<HWND>(wp);
        if(child!=w && GetParent(child)==w)activateTrayButton(GetDlgCtrlID(child)-100,true);
        return 0;
    }
    case WM_PAINT:{
        PAINTSTRUCT ps{};auto dc=BeginPaint(w,&ps);auto brush=CreateSolidBrush(Gdiplus::Color(paint::shellBackground).ToCOLORREF());
        FillRect(dc,&ps.rcPaint,brush);DeleteObject(brush);
        if(buttons.empty()){using namespace paint;Graphics g(dc);Canvas c{g};RECT rc{};GetClientRect(w,&rc);
            g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            c.text(trayProblem,0,0,float(rc.right),float(unit),11*unit/36.f,muted,false,true);}
        EndPaint(w,&ps);return 0;
    }
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEMOVE:{
        setTrayHover(i);
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,w,0};TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:syncTrayHover();return 0;
    case WM_SETFOCUS:return 0;
    case WM_KILLFOCUS:{
        HWND focus=GetFocus();
        if(!focus || GetAncestor(focus,GA_ROOT)!=w)clearTrayHover();
        return 0;
    }
    case WM_ACTIVATE:
        if(LOWORD(wp)==WA_INACTIVE)clearTrayHover();
        else syncTrayHover();
        return 0;
    case WM_ACTIVATEAPP:
        if(!wp)clearTrayHover();
        else syncTrayHover();
        return 0;
    case WM_LBUTTONUP:case WM_RBUTTONUP:activateTrayButton(i,msg==WM_RBUTTONUP);return 0;
    case WM_TIMER:{
        syncTrayHover();
        if(invoking)return 0;
        if(trayContext.waiting){
            if(trayContext.keep(trayPopupOpen(),GetTickCount64()))return 0;
            hideDrawer();
            return 0;
        }
        // Explorer can change foreground ownership after its XAML host closes.
        // Dismiss on an actual outside press, including clicks on nonactivating windows.
        if((GetAsyncKeyState(VK_LBUTTON)|GetAsyncKeyState(VK_RBUTTON))&0x8000){
            POINT p{};GetCursorPos(&p);HWND at=GetAncestor(WindowFromPoint(p),GA_ROOT);
            wchar_t cls[64]{};GetClassNameW(at,cls,64);
            if(at!=w && wcscmp(cls,L"EdgeIsland.Native")!=0)hideDrawer();
        }
        return 0;
    }
    case WM_KEYDOWN:
        if(wp==VK_ESCAPE)hideDrawer();
        else if(wp==VK_RETURN)activateTrayButton(hovered,false);
        else moveTrayFocus(wp,-1);
        return 0;
    case WM_CLOSE:hideDrawer();return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
struct IconRecord {std::wstring key,tip,exe,guid;FILETIME updated{};};
std::wstring regText(HKEY key,const wchar_t* name){
    DWORD bytes{};if(RegGetValueW(key,nullptr,name,RRF_RT_REG_SZ,nullptr,nullptr,&bytes)!=ERROR_SUCCESS || bytes<2 || bytes>65536)return {};
    std::wstring value(bytes/2,0);
    if(RegGetValueW(key,nullptr,name,RRF_RT_REG_SZ,nullptr,value.data(),&bytes)!=ERROR_SUCCESS)return {};
    value.resize(wcsnlen(value.c_str(),value.size()));return value;
}
std::vector<IconRecord> iconIndex(){
    std::vector<IconRecord> index;
    // Do not even open the Windows 11-only registry store on Windows 10. The
    // caller falls back to UIA/live capture; reading an absent key is not a
    // useful version test and made the gate harder to see.
    if(!os::supportsNotifyIconSnapshots())return index;
    HKEY base{};
    if(RegOpenKeyExW(HKEY_CURRENT_USER,L"Control Panel\\NotifyIconSettings",0,KEY_READ,&base)!=ERROR_SUCCESS)return index;
    for(DWORD i=0;;++i){
        wchar_t name[100]{};DWORD len=100;FILETIME updated{};
        auto result=RegEnumKeyExW(base,i,name,&len,nullptr,nullptr,nullptr,&updated);
        if(result==ERROR_NO_MORE_ITEMS)break;if(result!=ERROR_SUCCESS)break;
        HKEY item{};if(RegOpenKeyExW(base,name,0,KEY_QUERY_VALUE,&item)!=ERROR_SUCCESS)continue;
        auto exe=regText(item,L"ExecutablePath");auto pos=exe.find_last_of(L"\\/");
        if(pos!=exe.npos)exe.erase(0,pos+1);pos=exe.find_last_of(L'.');if(pos!=exe.npos)exe.resize(pos);
        index.push_back({name,regText(item,L"InitialTooltip"),exe,regText(item,L"IconGuid"),updated});RegCloseKey(item);
    }
    RegCloseKey(base);return index;
}
const IconRecord* matchIcon(const std::vector<IconRecord>& index,const std::wstring& name,
                            const std::wstring& automationId,const RECT& bounds){
    const IconRecord* best{};int score=0;
    for(auto& item:index){
        int n=0;
        if(!automationId.empty() && (automationId==item.key || (!item.guid.empty() && StrStrIW(automationId.c_str(),item.guid.c_str()))))n=100;
        else if(!name.empty() && !_wcsicmp(name.c_str(),item.tip.c_str()))n=90;
        else if(item.tip.size()>=3 && name.size()>=3 && (StrStrIW(name.c_str(),item.tip.c_str()) || StrStrIW(item.tip.c_str(),name.c_str())))n=70;
        else if(item.exe.size()>=3 && StrStrIW(name.c_str(),item.exe.c_str()))n=50;
        else if(!_wcsicmp(item.exe.c_str(),L"SecurityHealthSystray") && StrStrIW(name.c_str(),L"Windows Security"))n=85;
        else if(!_wcsicmp(item.exe.c_str(),L"lghub_system_tray") && StrStrIW(name.c_str(),L"G HUB"))n=85;
        else if(!_wcsicmp(item.exe.c_str(),L"EdgeIsland") && StrStrIW(name.c_str(),L"Edge Island"))n=85;
        if(n>score || (best && n==score && CompareFileTime(&item.updated,&best->updated)>0)){
            score=n;best=&item;
        }
    }
    // Anonymous buttons sometimes expose no usable tooltip or automation ID.
    // Only accept a cached GUID that Explorer locates inside this live button.
    if(!best && !IsRectEmpty(&bounds)){
        for(auto& item:index){
            NOTIFYICONIDENTIFIER id{sizeof(id)};RECT icon{};
            if(item.guid.empty() || FAILED(CLSIDFromString(item.guid.c_str(),&id.guidItem)) ||
               IsEqualGUID(id.guidItem,GUID_NULL))continue;
            if(SUCCEEDED(Shell_NotifyIconGetRect(&id,&icon)) && !IsRectEmpty(&icon) &&
               PtInRect(&bounds,{(icon.left+icon.right)/2,(icon.top+icon.bottom)/2}))return &item;
        }
    }
    return best;
}
std::unique_ptr<Gdiplus::Bitmap> savedImage(const std::vector<IconRecord>& index,std::wstring& name,
                                           const std::wstring& automationId,const RECT& bounds){
    auto best=matchIcon(index,name,automationId,bounds);
    if(!best)return {};
    auto sub=L"Control Panel\\NotifyIconSettings\\"+best->key;DWORD n{};
    if(RegGetValueW(HKEY_CURRENT_USER,sub.c_str(),L"IconSnapshot",RRF_RT_REG_BINARY,nullptr,nullptr,&n)!=ERROR_SUCCESS || n<8 || n>1048576)return {};
    std::vector<BYTE> bytes(n);
    if(RegGetValueW(HKEY_CURRENT_USER,sub.c_str(),L"IconSnapshot",RRF_RT_REG_BINARY,nullptr,bytes.data(),&n)!=ERROR_SUCCESS)return {};
    ComPtr<IStream> stream;stream.Attach(SHCreateMemStream(bytes.data(),n));if(!stream)return {};
    Gdiplus::Bitmap raw(stream.Get());
    if(raw.GetLastStatus()!=Gdiplus::Ok || !raw.GetWidth() || raw.GetWidth()>1024 || raw.GetWidth()!=raw.GetHeight())return {};
    auto image=std::unique_ptr<Gdiplus::Bitmap>(raw.Clone(0,0,int(raw.GetWidth()),int(raw.GetHeight()),PixelFormat32bppPARGB));
    if(!image || image->GetLastStatus()!=Gdiplus::Ok)return {};
    if(name.empty())name=best->tip.empty()?best->exe:best->tip;return image;
}
// Explorer can expose its XAML accessibility tree only through a child HWND.
std::vector<HWND> trayRoots(HWND host){
    std::vector<HWND> roots{host};
    EnumChildWindows(host,[](HWND child,LPARAM data)->BOOL{
        wchar_t cls[96]{};GetClassNameW(child,cls,ARRAYSIZE(cls));
        if(!wcscmp(cls,L"Windows.UI.Composition.DesktopWindowContentBridge") ||
           !wcscmp(cls,L"Windows.UI.Input.InputSite.WindowClass"))
            reinterpret_cast<std::vector<HWND>*>(data)->push_back(child);
        return TRUE;
    },reinterpret_cast<LPARAM>(&roots));
    return roots;
}
bool collectTray(HWND fly){

    beginTrayRefresh();ComPtr<IUIAutomation> u;ComPtr<IUIAutomationElement> root;ComPtr<IUIAutomationCondition> cond;
    if(FAILED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&u))))return false;
    VARIANT v{};v.vt=VT_I4;v.lVal=UIA_ButtonControlTypeId;
    if(FAILED(u->CreatePropertyCondition(UIA_ControlTypePropertyId,v,&cond)))return false;
    ComPtr<IUIAutomationElementArray> els;int count{};
    for(HWND host:trayRoots(fly)){
        root.Reset();els.Reset();
        if(SUCCEEDED(u->ElementFromHandle(host,&root)) && root &&
           SUCCEEDED(root->FindAll(TreeScope_Descendants,cond.Get(),&els)) && els &&
           SUCCEEDED(els->get_Length(&count)) && count>0)break;
    }
    if(!els || !count)return false;
    RECT fr{};GetWindowRect(fly,&fr);
    auto index=iconIndex();HDC desktop=os::supportsNotifyIconSnapshots()?nullptr:GetDC(nullptr);
    for(int i=0;i<count;++i){
        TrayButton b;if(FAILED(els->GetElement(i,&b.element)))continue;
        BSTR name{};b.element->get_CurrentName(&name);if(name)b.name=name;SysFreeString(name);
        b.name=text::sanitize(b.name);
        b.element->get_CurrentBoundingRectangle(&b.rect);
        int cx=(b.rect.left+b.rect.right)/2,cy=(b.rect.top+b.rect.bottom)/2;
        // Explorer's own icon snapshot is square and settled; screen-capturing the
        // flyout while its open animation is staggered put some icons off-centre.
        BSTR id{};b.element->get_CurrentAutomationId(&id);
        b.image=savedImage(index,b.name,id?id:L"",b.rect);SysFreeString(id);
        if(!b.image && desktop && !IsRectEmpty(&b.rect)){
            int side=std::min({int(b.rect.right-b.rect.left),int(b.rect.bottom-b.rect.top),MulDiv(16,GetDpiForWindow(fly),96)});
            if(PtInRect(&fr,{cx,cy}) && GetAncestor(WindowFromPoint({cx,cy}),GA_ROOT)==fly){
                auto image=std::make_unique<Gdiplus::Bitmap>(side,side,PixelFormat32bppRGB);
                Gdiplus::Graphics g(image.get());HDC dc=g.GetHDC();
                if(dc && BitBlt(dc,0,0,side,side,desktop,cx-side/2,cy-side/2,SRCCOPY))b.image=std::move(image);
                if(dc)g.ReleaseHDC(dc);
            }
        }
        if(b.name.empty())b.name=L"Tray icon "+std::to_wstring(i+1);
        buttons.push_back(std::move(b));
    }
    if(desktop)ReleaseDC(nullptr,desktop);
    return !buttons.empty();
}
HWND collectHiddenOverflow(){
    if(!os::supportsNotifyIconSnapshots())return nullptr;
    DWORD shell{};
    GetWindowThreadProcessId(GetShellWindow(),&shell);
    if(!shell)return nullptr;
    for(const wchar_t* cls:os::trayOverflowClasses()){
        HWND host{};
        while((host=FindWindowExW(nullptr,host,cls,nullptr))!=nullptr){
            DWORD pid{};GetWindowThreadProcessId(host,&pid);
            if(pid==shell && !IsWindowVisible(host) && collectTray(host))return host;
        }
    }
    return nullptr;
}
}
bool replaceTaskbars(int recoveryAttempt){
    if(guard && WaitForSingleObject(guard,0)==WAIT_TIMEOUT) return true;
    restoreTaskbars();
    auto pid=GetCurrentProcessId();
    stop=CreateEventW(nullptr,TRUE,FALSE,stopName(pid).c_str());
    if(!stop)return false;
    if(GetLastError()==ERROR_ALREADY_EXISTS){CloseHandle(stop);stop=nullptr;return false;}
    HANDLE ready=CreateEventW(nullptr,TRUE,FALSE,readyName(pid).c_str());
    if(!ready || GetLastError()==ERROR_ALREADY_EXISTS){
        if(ready)CloseHandle(ready);
        CloseHandle(stop);stop=nullptr;return false;
    }
    wchar_t path[32768]{};GetModuleFileNameW(nullptr,path,ARRAYSIZE(path));
    std::wstring command=L"\""+std::wstring(path)+L"\" --taskbar-guard "+std::to_wstring(pid)+L" "+std::to_wstring(recoveryAttempt);
    STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
    if(!CreateProcessW(path,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)){
        CloseHandle(ready);CloseHandle(stop);stop=nullptr;return false;
    }
    CloseHandle(pi.hThread);guard=pi.hProcess;guardThread=pi.dwThreadId;
    HANDLE startup[]={guard,ready};
    DWORD result=WaitForMultipleObjects(2,startup,FALSE,3000);
    CloseHandle(ready);
    if(result==WAIT_OBJECT_0+1 && taskbarGuardRunning())return true;
    restoreTaskbars();return false;
}
bool taskbarGuardRunning(){
    return guard && WaitForSingleObject(guard,0)==WAIT_TIMEOUT;
}
void refreshTaskbarGuard(){
    if(guardThread && taskbarGuardRunning())PostThreadMessageW(guardThread,RefreshBars,0,0);
}
void restoreTaskbars(){
    guardThread=0;
    if(!guard && !stop)return;
    if(stop) SetEvent(stop);
    if(guard){WaitForSingleObject(guard,3000);CloseHandle(guard);guard=nullptr;}
    if(stop){CloseHandle(stop);stop=nullptr;}
    // The guard restores bars it hid, but it may already be gone (closed or killed)
    // when the app exits or taskbar replacement is turned off. Never leave the stock
    // taskbar hidden in that case.
    EnumWindows(showBar,GetCurrentProcessId());
}
int guardTaskbars(DWORD parent,int recoveryAttempt){
    HANDLE signals[]={OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,parent),
                      OpenEventW(SYNCHRONIZE,FALSE,stopName(parent).c_str())};
    auto ready=OpenEventW(EVENT_MODIFY_STATE,FALSE,readyName(parent).c_str());
    auto reject=[&]{
        if(ready)CloseHandle(ready);
        for(auto signal:signals)if(signal)CloseHandle(signal);
        return 1;
    };
    if(!signals[0] || !signals[1] || !ready)return reject();
    wchar_t ours[32768]{},theirs[32768]{};DWORD n=ARRAYSIZE(theirs);
    GetModuleFileNameW(nullptr,ours,ARRAYSIZE(ours));
    if(!QueryFullProcessImageNameW(signals[0],0,theirs,&n) || _wcsicmp(ours,theirs) ||
       WaitForMultipleObjects(2,signals,FALSE,0)!=WAIT_TIMEOUT)return reject();
    guardParent=parent;
    auto crash=OpenEventW(SYNCHRONIZE,FALSE,crashName(parent).c_str());
    auto hook=SetWinEventHook(EVENT_OBJECT_SHOW,EVENT_OBJECT_SHOW,nullptr,onShow,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
    if(!EnumWindows(hideBar,0) || !SetEvent(ready))takeoverFailed=true;
    CloseHandle(ready);
    // Explorer can present its taskbar shortly after sign-in or after a restart. Sweep
    // periodically so a missed show notification cannot leave the stock bar exposed.
    auto fastUntil=GetTickCount64()+5000;
    while(!takeoverFailed){
        auto wait=MsgWaitForMultipleObjects(2,signals,FALSE,GetTickCount64()<fastUntil?100:1000,QS_ALLINPUT);
        if(wait==WAIT_TIMEOUT){EnumWindows(hideBar,0);continue;}
        if(wait!=WAIT_OBJECT_0+2)break;
        MSG msg;while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){
            if(!msg.hwnd && msg.message==RefreshBars){
                fastUntil=GetTickCount64()+5000;
                EnumWindows(hideBar,0);
            }else{TranslateMessage(&msg);DispatchMessageW(&msg);}
        }
    }
    if(hook) UnhookWinEvent(hook);
    EnumWindows(showBar,parent);
    // A crash filter marks the event, so a normal Exit or Task Manager kill does not
    // come back. Cap rapid relaunches to avoid a crash loop; a five-minute run resets
    // the count so an occasional crash keeps recovering.
    bool crashed=crash && WaitForSingleObject(crash,0)==WAIT_OBJECT_0;
    bool stopped=WaitForSingleObject(signals[1],0)==WAIT_OBJECT_0;
    FILETIME created{},exited{},kernel{},user{};ULONGLONG uptime{};bool timed=GetProcessTimes(signals[0],&created,&exited,&kernel,&user)!=0;
    if(timed){ULARGE_INTEGER a{},b{};a.LowPart=created.dwLowDateTime;a.HighPart=created.dwHighDateTime;
        b.LowPart=exited.dwLowDateTime;b.HighPart=exited.dwHighDateTime;
        if(b.QuadPart>a.QuadPart)uptime=(b.QuadPart-a.QuadPart)/10000;}
    constexpr ULONGLONG ResetAfter=5*60*1000;
    bool stable=uptime>=ResetAfter;
    if(crashed && !stopped && (recoveryAttempt<3 || stable)){
        auto next=stable?1:recoveryAttempt+1;
        Sleep(350);
        wchar_t path[32768]{};GetModuleFileNameW(nullptr,path,ARRAYSIZE(path));
        std::wstring command=L"\""+std::wstring(path)+L"\" --recovered "+std::to_wstring(next);
        STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
        if(CreateProcessW(path,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)){
            CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
        }
    }
    if(crash)CloseHandle(crash);
    CloseHandle(signals[0]);CloseHandle(signals[1]);return takeoverFailed?1:0;
}
void prepareTrayOverflow(){
    chevron.Reset();
    HWND bar=FindWindowW(L"Shell_TrayWnd",nullptr);
    if(!bar)return;
    ComPtr<IUIAutomation> uia;ComPtr<IUIAutomationElement> root;
    if(FAILED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&uia))))return;
    struct Match {PROPERTYID property;const wchar_t* value;};
    const Match keys[]={{UIA_AutomationIdPropertyId,L"Chevron"},
        {UIA_AutomationIdPropertyId,L"1502"},
        {UIA_ClassNamePropertyId,L"SystemTray.ChevronIconView"},
        {UIA_NamePropertyId,L"Notification Chevron"},
        {UIA_NamePropertyId,L"Show hidden icons"},{UIA_NamePropertyId,L"Show more system tray icons"}};
    for(HWND host:trayRoots(bar)){
        root.Reset();if(FAILED(uia->ElementFromHandle(host,&root)) || !root)continue;
        for(const auto& key:keys){
            VARIANT v{};v.vt=VT_BSTR;v.bstrVal=SysAllocString(key.value);
            ComPtr<IUIAutomationCondition> condition;uia->CreatePropertyConditionEx(key.property,v,PropertyConditionFlags_IgnoreCase,&condition);VariantClear(&v);
            if(condition && SUCCEEDED(root->FindFirst(TreeScope_Descendants,condition.Get(),&chevron)) && chevron)return;
        }
    }
}
bool openChevron(){
    if(!chevron)return false;
    ComPtr<IUIAutomationInvokePattern> invoke;
    if(SUCCEEDED(chevron->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke))) && SUCCEEDED(invoke->Invoke()))return true;
    ComPtr<IUIAutomationExpandCollapsePattern> expand;
    if(SUCCEEDED(chevron->GetCurrentPatternAs(UIA_ExpandCollapsePatternId,IID_PPV_ARGS(&expand))) && SUCCEEDED(expand->Expand()))return true;
    ComPtr<IUIAutomationTogglePattern> toggle;
    if(SUCCEEDED(chevron->GetCurrentPatternAs(UIA_TogglePatternId,IID_PPV_ARGS(&toggle))) && SUCCEEDED(toggle->Toggle()))return true;
    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    return SUCCEEDED(chevron->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,IID_PPV_ARGS(&legacy))) && SUCCEEDED(legacy->DoDefaultAction());
}
HWND waitForOverflow(){
    for(int attempt=0;attempt<24;++attempt){
        if(HWND host=overflow())return host;
        Sleep(15);
    }
    return nullptr;
}
bool trayOverflowActive(HWND source){
    return source && source==traySource && (invoking || (drawer && IsWindowVisible(drawer)));
}
void closeTrayOverflow(){
    traySource=nullptr;
    hideDrawer();resetTrayControls();buttons.clear();
    opened=nullptr;
}
void showTrayOverflow(HWND owner,HWND source,POINT anchor,bool below,float scale,int recoveryAttempt){
    if(drawer && IsWindowVisible(drawer)){closeTrayOverflow();return;}
    closeTrayOverflow();
    traySource=source;
    trayProblem=L"No tray icons available";
    bool resumeReplacement=false;
    HWND w=overflow();
    HWND populated=w?nullptr:collectHiddenOverflow();
    if(!w && !populated){
        if(openChevron())w=waitForOverflow();
        // A cached UIA element can accept Invoke even after Explorer has
        // recreated its tray. Refresh unless the flyout actually appeared.
        if(!w){
            prepareTrayOverflow();
            if((w=overflow())==nullptr && openChevron())w=waitForOverflow();
        }
        if(!w)populated=collectHiddenOverflow();
        if(!w && !populated && taskbarGuardRunning()){
            // Explorer can leave the hidden taskbar's XAML chevron inactive.
            // Restore only bars we hid, then retry with the native tray visible.
            restoreTaskbars();
            resumeReplacement=true;
            for(int attempt=0;attempt<12;++attempt){
                HWND bar=FindWindowW(L"Shell_TrayWnd",nullptr);
                if(bar && IsWindowVisible(bar))break;
                Sleep(25);
            }
            prepareTrayOverflow();
            if((w=overflow())==nullptr && openChevron())w=waitForOverflow();
        }
        if(!w && !populated)populated=collectHiddenOverflow();
        if(!w && !populated)trayProblem=L"Could not open the Windows tray";
    }
    if(populated){opened=populated;GetWindowRect(opened,&original);}
    MONITORINFO mi{sizeof(mi)};GetMonitorInfoW(MonitorFromPoint(anchor,MONITOR_DEFAULTTONEAREST),&mi);
    auto& r=mi.rcMonitor;
    if(w && IsWindowVisible(w)){
        opened=w;GetWindowRect(w,&original);
        // Windows 11 has registry snapshots, so its flyout can be parked while the
        // UIA tree is read. Windows 10 has no snapshots and captures pixels from
        // the live flyout, so leave it on-screen or every icon would be blank.
        const bool snapshots=os::supportsNotifyIconSnapshots();
        bool parked=snapshots && !resumeReplacement &&
            SetWindowPos(w,nullptr,-32000,-32000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        bool collected=false;
        for(int n=0;n<3 && !(collected=collectTray(w));++n)Sleep(40);
        if(!collected && parked){
            // A shell that only exposes its tree on the monitor gets the old path.
            SetWindowPos(w,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
            Sleep(120);
            for(int n=0;n<3 && !(collected=collectTray(w));++n)Sleep(50);
        }
        if(!collected)trayProblem=L"Could not read the Windows tray";
        ShowWindow(w,SW_HIDE);
        // Never leave Explorer's own flyout off-screen after collection.
        if(parked)SetWindowPos(w,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    }
    // DockWatch handles a failed restart and leaves the stock taskbar available.
    if(resumeReplacement)replaceTaskbars(recoveryAttempt);
    if(!drawer){
        WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"EdgeIsland.TrayDrawer";cls.lpfnWndProc=drawerProc;
        cls.hCursor=LoadCursorW(nullptr,IDC_HAND);RegisterClassW(&cls);
        drawer=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls.lpszClassName,L"Hidden icons",WS_POPUP,0,0,1,1,owner,nullptr,cls.hInstance,nullptr);
    }
    if(!drawer)return;
    tooltips=CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,0,0,0,0,drawer,nullptr,GetModuleHandleW(nullptr),nullptr);
    unit=std::max(1,int(36*scale+.5f));columns=std::clamp(int(buttons.size()),1,5);
    trayControls.resize(buttons.size());
    int rows=std::max(1,(int(buttons.size())+columns-1)/columns);int margin=unit/6;
    int dw=std::max(columns,4)*unit+2*margin,dh=rows*unit+2*margin;
    for(int i=0;i<int(buttons.size());++i){
        HWND button=CreateWindowExW(0,L"BUTTON",buttons[i].name.c_str(),WS_CHILD|WS_TABSTOP|WS_VISIBLE|BS_PUSHBUTTON,
            margin+(i%columns)*unit,margin+(i/columns)*unit,unit,unit,drawer,reinterpret_cast<HMENU>(INT_PTR(100+i)),GetModuleHandleW(nullptr),nullptr);
        if(button){SetWindowSubclass(button,trayButtonProc,1,DWORD_PTR(i));trayControls[i]=button;TOOLINFOW info{sizeof(info)};info.hwnd=drawer;info.uId=reinterpret_cast<UINT_PTR>(button);
            info.uFlags=TTF_IDISHWND|TTF_SUBCLASS;info.lpszText=buttons[i].name.data();SendMessageW(tooltips,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&info));}
    }
    int x=std::clamp(int(anchor.x-dw/2),int(r.left),std::max(int(r.left),int(r.right-dw)));
    int y=std::clamp(int(below?anchor.y:anchor.y-dh),int(r.top),std::max(int(r.top),int(r.bottom-dh)));
    setTrayHover(-1);
    HRGN shape=CreateRoundRectRgn(0,0,dw+1,dh+1,unit/2,unit/2);
    if(shape && !SetWindowRgn(drawer,shape,FALSE))DeleteObject(shape);
    SetWindowPos(drawer,HWND_TOPMOST,x,y,dw,dh,SWP_SHOWWINDOW);SetForegroundWindow(drawer);
    InvalidateRect(drawer,nullptr,FALSE);SetTimer(drawer,1,120,nullptr);
}
