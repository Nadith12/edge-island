#include "taskbar.h"
#include <UIAutomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <string>
#include <vector>
#include <windowsx.h>
#include <commctrl.h>
#include <shlwapi.h>
#include "paint.h"
using Microsoft::WRL::ComPtr;
namespace {
HANDLE guard{},stop{};
std::wstring stopName(DWORD pid){return L"Local\\EdgeIsland.Taskbar."+std::to_wstring(pid);}
struct Hidden {HWND window;DWORD pid;};
std::vector<Hidden> hidden;
bool isBar(HWND w){
    wchar_t cls[64]{};GetClassNameW(w,cls,64);
    return !wcscmp(cls,L"Shell_TrayWnd") || !wcscmp(cls,L"Shell_SecondaryTrayWnd");
}
BOOL CALLBACK hideBar(HWND w,LPARAM){
    if(!isBar(w) || !IsWindowVisible(w)) return TRUE;
    DWORD pid{},shell{};GetWindowThreadProcessId(w,&pid);GetWindowThreadProcessId(GetShellWindow(),&shell);
    if(!shell || pid!=shell) return TRUE;
    if(std::none_of(hidden.begin(),hidden.end(),[&](auto& h){return h.window==w && h.pid==pid;}))
        hidden.push_back({w,pid});
    ShowWindowAsync(w,SW_HIDE);return TRUE;
}
void CALLBACK onShow(HWINEVENTHOOK,DWORD,HWND w,LONG object,LONG child,DWORD,DWORD){
    if(object==OBJID_WINDOW && child==CHILDID_SELF) hideBar(w,0);
}
HWND overflow(){
    HWND w=FindWindowW(L"TopLevelWindowForOverflowXamlIsland",nullptr);
    return w?w:FindWindowW(L"NotifyIconOverflowWindow",nullptr);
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
HWND drawer{};
constexpr int ExitButtonId=90;
std::vector<HWND> trayControls;
HWND tooltips{};
int columns=1,unit=46,hovered=-1;
bool invoking{};
void resetTrayControls(){
    if(tooltips){DestroyWindow(tooltips);tooltips=nullptr;}
    for(auto child:trayControls)DestroyWindow(child);
    trayControls.clear();
}
void hideDrawer(){
    if(drawer){KillTimer(drawer,1);ShowWindow(drawer,SW_HIDE);}
}
int buttonAt(int x,int y){
    int margin=unit/6;
    if(x<margin || y<margin || x>=margin+columns*unit)return -1;
    int i=(y-margin)/unit*columns+(x-margin)/unit;
    return i<int(buttons.size())?i:-1;
}
void activateTrayButton(int i,bool context){
    if(i<0 || size_t(i)>=buttons.size() || !IsWindow(opened))return;
    invoking=true;
    auto element=buttons[i].element;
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
    }else{hideDrawer();ShowWindowAsync(opened,SW_HIDE);}
    invoking=false;
}
LRESULT CALLBACK trayButtonProc(HWND w,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR index){
    if(msg==WM_CONTEXTMENU){activateTrayButton(int(index),true);return 0;}
    if(msg==WM_ERASEBKGND)return 1;
    if((msg==WM_PAINT || msg==WM_PRINTCLIENT) && index<buttons.size()){
        using namespace paint;PAINTSTRUCT ps{};
        HDC dc=msg==WM_PAINT?BeginPaint(w,&ps):reinterpret_cast<HDC>(wp);
        {Graphics g(dc);g.SetSmoothingMode(SmoothingModeAntiAlias);g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
         g.SetInterpolationMode(InterpolationModeHighQualityBicubic);g.SetPixelOffsetMode(PixelOffsetModeHalf);g.Clear(Color(black));Canvas c{g};float u=float(unit);
         POINT pt{};GetCursorPos(&pt);
         if(WindowFromPoint(pt)==w || GetFocus()==w)c.box(2,2,u-4,u-4,9,tile);
         auto& b=buttons[index];if(b.image)g.DrawImage(b.image.get(),u*.26f,u*.26f,u*.48f,u*.48f);
         else if(StrStrIW(b.name.c_str(),L"Bluetooth")){c.box(u*.30f,u*.26f,u*.40f,u*.48f,6,0xff2479ce);c.glyph(0xe702,0,0,u,u,u*.32f);}
         else c.text(b.name.substr(0,2),0,0,u,u,13,white,true,true);}
        if(msg==WM_PAINT)EndPaint(w,&ps);return 0;
    }
    if(msg==WM_KEYDOWN && wp==VK_ESCAPE){hideDrawer();return 0;}
    if(msg==WM_MOUSEMOVE || msg==WM_MOUSELEAVE || msg==WM_SETFOCUS || msg==WM_KILLFOCUS)InvalidateRect(w,nullptr,FALSE);
    return DefSubclassProc(w,msg,wp,lp);
}
LRESULT CALLBACK drawerProc(HWND w,UINT msg,WPARAM wp,LPARAM lp){
    int i=buttonAt(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
    switch(msg){
    case WM_DRAWITEM:{
        auto item=reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if(item->CtlID!=ExitButtonId)break;
        using namespace paint; Graphics g(item->hDC);g.Clear(Color(black));g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        float width=float(item->rcItem.right),height=float(item->rcItem.bottom),scale=unit/36.f;
        Canvas c{g};c.box(0,0,width,height,7*scale,(item->itemState&ODS_SELECTED)?line:tile);
        c.text(L"Exit Edge Island",0,0,width,height,12*scale,white,false,true);
        if(item->itemState&ODS_FOCUS)DrawFocusRect(item->hDC,&item->rcItem);
        return TRUE;}
    case WM_COMMAND:
        if(HIWORD(wp)==BN_CLICKED && LOWORD(wp)==ExitButtonId){hideDrawer();PostQuitMessage(0);return 0;}
        if(HIWORD(wp)==BN_CLICKED && LOWORD(wp)>=100)activateTrayButton(int(LOWORD(wp))-100,false);
        return 0;
    case WM_CONTEXTMENU:{
        auto child=reinterpret_cast<HWND>(wp);
        if(child!=w && GetParent(child)==w)activateTrayButton(GetDlgCtrlID(child)-100,true);
        return 0;
    }
    case WM_PAINT:{
        PAINTSTRUCT ps{};auto dc=BeginPaint(w,&ps);auto brush=CreateSolidBrush(RGB(11,11,11));
        FillRect(dc,&ps.rcPaint,brush);DeleteObject(brush);
        if(buttons.empty()){using namespace paint;Graphics g(dc);Canvas c{g};RECT rc{};GetClientRect(w,&rc);
            g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            c.text(L"No tray icons available",0,0,float(rc.right),float(unit),11*unit/36.f,muted,false,true);}
        EndPaint(w,&ps);return 0;
    }
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEMOVE:if(hovered!=i){hovered=i;InvalidateRect(w,nullptr,FALSE);}return 0;
    case WM_LBUTTONUP:case WM_RBUTTONUP:activateTrayButton(i,msg==WM_RBUTTONUP);return 0;
    case WM_TIMER:{
        // Explorer can change foreground ownership after its XAML host closes.
        // Dismiss on an actual outside press, including clicks on nonactivating windows.
        if(!invoking && ((GetAsyncKeyState(VK_LBUTTON)|GetAsyncKeyState(VK_RBUTTON))&0x8000)){
            POINT p{};GetCursorPos(&p);HWND at=GetAncestor(WindowFromPoint(p),GA_ROOT);
            wchar_t cls[64]{};GetClassNameW(at,cls,64);
            if(at!=w && wcscmp(cls,L"EdgeIsland.Native")!=0)hideDrawer();
        }
        return 0;
    }
    case WM_KEYDOWN:if(wp==VK_ESCAPE)hideDrawer();else if(wp==VK_RETURN)activateTrayButton(hovered,false);
        else if(!buttons.empty()){int step=wp==VK_UP?-columns:wp==VK_DOWN?columns:wp==VK_LEFT?-1:1;
            hovered=std::clamp(hovered+step,0,int(buttons.size())-1);InvalidateRect(w,nullptr,FALSE);}return 0;
    case WM_CLOSE:hideDrawer();return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
struct IconRecord {std::wstring key,tip,exe,guid;};
std::wstring regText(HKEY key,const wchar_t* name){
    DWORD bytes{};if(RegGetValueW(key,nullptr,name,RRF_RT_REG_SZ,nullptr,nullptr,&bytes)!=ERROR_SUCCESS || bytes<2 || bytes>65536)return {};
    std::wstring value(bytes/2,0);
    if(RegGetValueW(key,nullptr,name,RRF_RT_REG_SZ,nullptr,value.data(),&bytes)!=ERROR_SUCCESS)return {};
    value.resize(wcsnlen(value.c_str(),value.size()));return value;
}
std::vector<IconRecord> iconIndex(){
    std::vector<IconRecord> index;HKEY base{};
    if(RegOpenKeyExW(HKEY_CURRENT_USER,L"Control Panel\\NotifyIconSettings",0,KEY_READ,&base)!=ERROR_SUCCESS)return index;
    for(DWORD i=0;;++i){
        wchar_t name[100]{};DWORD len=100;auto result=RegEnumKeyExW(base,i,name,&len,nullptr,nullptr,nullptr,nullptr);
        if(result==ERROR_NO_MORE_ITEMS)break;if(result!=ERROR_SUCCESS)break;
        HKEY item{};if(RegOpenKeyExW(base,name,0,KEY_QUERY_VALUE,&item)!=ERROR_SUCCESS)continue;
        auto exe=regText(item,L"ExecutablePath");auto pos=exe.find_last_of(L"\\/");
        if(pos!=exe.npos)exe.erase(0,pos+1);pos=exe.find_last_of(L'.');if(pos!=exe.npos)exe.resize(pos);
        index.push_back({name,regText(item,L"InitialTooltip"),exe,regText(item,L"IconGuid")});RegCloseKey(item);
    }
    RegCloseKey(base);return index;
}
std::unique_ptr<Gdiplus::Bitmap> savedImage(const std::vector<IconRecord>& index,std::wstring& name,const std::wstring& automationId){
    const IconRecord* best{};int score=0;
    for(auto& item:index){
        int n=0;
        if(!automationId.empty() && (automationId==item.key || (!item.guid.empty() && StrStrIW(automationId.c_str(),item.guid.c_str()))))n=100;
        else if(!name.empty() && !_wcsicmp(name.c_str(),item.tip.c_str()))n=90;
        else if(item.tip.size()>=3 && name.size()>=3 && (StrStrIW(name.c_str(),item.tip.c_str()) || StrStrIW(item.tip.c_str(),name.c_str())))n=70;
        else if(item.exe.size()>=3 && StrStrIW(name.c_str(),item.exe.c_str()))n=50;
        else if(!_wcsicmp(item.exe.c_str(),L"SecurityHealthSystray") && StrStrIW(name.c_str(),L"Windows Security"))n=85;
        if(n>score){score=n;best=&item;}
    }
    if(!best)return {};
    auto sub=L"Control Panel\\NotifyIconSettings\\"+best->key;DWORD n{};
    if(RegGetValueW(HKEY_CURRENT_USER,sub.c_str(),L"IconSnapshot",RRF_RT_REG_BINARY,nullptr,nullptr,&n)!=ERROR_SUCCESS || n<8 || n>1048576)return {};
    std::vector<BYTE> bytes(n);
    if(RegGetValueW(HKEY_CURRENT_USER,sub.c_str(),L"IconSnapshot",RRF_RT_REG_BINARY,nullptr,bytes.data(),&n)!=ERROR_SUCCESS)return {};
    ComPtr<IStream> stream;stream.Attach(SHCreateMemStream(bytes.data(),n));if(!stream)return {};
    Gdiplus::Bitmap raw(stream.Get());if(raw.GetLastStatus()!=Gdiplus::Ok || !raw.GetWidth() || raw.GetWidth()>1024 || raw.GetHeight()>1024)return {};
    auto image=std::make_unique<Gdiplus::Bitmap>(32,32,PixelFormat32bppPARGB);
    Gdiplus::Graphics g(image.get());g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);g.DrawImage(&raw,0,0,32,32);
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

    buttons.clear();ComPtr<IUIAutomation> u;ComPtr<IUIAutomationElement> root;ComPtr<IUIAutomationCondition> cond;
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
    auto index=iconIndex();HDC desktop=GetDC(nullptr);
    for(int i=0;i<count;++i){
        TrayButton b;if(FAILED(els->GetElement(i,&b.element)))continue;
        BSTR name{};b.element->get_CurrentName(&name);if(name)b.name=name;SysFreeString(name);
        b.element->get_CurrentBoundingRectangle(&b.rect);
        int cx=(b.rect.left+b.rect.right)/2,cy=(b.rect.top+b.rect.bottom)/2;
        
        int side=std::max(1,std::min({int(b.rect.right-b.rect.left),int(b.rect.bottom-b.rect.top),int(GetDpiForWindow(fly)*30/96)}));
        if(PtInRect(&fr,{cx,cy}) && GetAncestor(WindowFromPoint({cx,cy}),GA_ROOT)==fly){
            b.image=std::make_unique<Gdiplus::Bitmap>(side,side,PixelFormat32bppRGB);
            Gdiplus::Graphics g(b.image.get());HDC dc=g.GetHDC();BitBlt(dc,0,0,side,side,desktop,cx-side/2,cy-side/2,SRCCOPY);g.ReleaseHDC(dc);
        }
        if(!b.image){
            BSTR id{};b.element->get_CurrentAutomationId(&id);
            b.image=savedImage(index,b.name,id?id:L"");SysFreeString(id);
        }
        if(b.name.empty())b.name=L"Tray icon "+std::to_wstring(i+1);
        buttons.push_back(std::move(b));
    }
    ReleaseDC(nullptr,desktop);return !buttons.empty();
}
}
bool replaceTaskbars(){
    if(guard && WaitForSingleObject(guard,0)==WAIT_TIMEOUT) return true;
    restoreTaskbars();
    auto pid=GetCurrentProcessId();
    stop=CreateEventW(nullptr,TRUE,FALSE,stopName(pid).c_str());
    if(!stop) return false;
    wchar_t path[32768]{};GetModuleFileNameW(nullptr,path,ARRAYSIZE(path));
    std::wstring command=L"\""+std::wstring(path)+L"\" --taskbar-guard "+std::to_wstring(pid);
    STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
    if(!CreateProcessW(path,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)){
        CloseHandle(stop);stop=nullptr;return false;
    }
    CloseHandle(pi.hThread);guard=pi.hProcess;return true;
}
void restoreTaskbars(){
    if(stop) SetEvent(stop);
    if(guard){WaitForSingleObject(guard,3000);CloseHandle(guard);guard=nullptr;}
    if(stop){CloseHandle(stop);stop=nullptr;}
}
int guardTaskbars(DWORD parent){
    HANDLE signals[]={OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,parent),
                      OpenEventW(SYNCHRONIZE,FALSE,stopName(parent).c_str())};
    if(!signals[0] || !signals[1]) return 1;
    wchar_t ours[32768]{},theirs[32768]{};DWORD n=ARRAYSIZE(theirs);
    GetModuleFileNameW(nullptr,ours,ARRAYSIZE(ours));
    if(!QueryFullProcessImageNameW(signals[0],0,theirs,&n) || _wcsicmp(ours,theirs)) return 1;
    auto hook=SetWinEventHook(EVENT_OBJECT_SHOW,EVENT_OBJECT_SHOW,nullptr,onShow,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
    EnumWindows(hideBar,0);
    while(MsgWaitForMultipleObjects(2,signals,FALSE,INFINITE,QS_ALLINPUT)==WAIT_OBJECT_0+2){
        MSG msg;while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}
    }
    if(hook) UnhookWinEvent(hook);
    for(auto h:hidden){
        DWORD pid{};GetWindowThreadProcessId(h.window,&pid);
        if(pid==h.pid && isBar(h.window)) ShowWindowAsync(h.window,SW_SHOWNOACTIVATE);
    }
    CloseHandle(signals[0]);CloseHandle(signals[1]);return 0;
}
void prepareTrayOverflow(){
    chevron.Reset();
    HWND bar=FindWindowW(L"Shell_TrayWnd",nullptr);
    if(!bar)return;
    ComPtr<IUIAutomation> uia;ComPtr<IUIAutomationElement> root;
    if(FAILED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&uia))))return;
    struct Match {PROPERTYID property;const wchar_t* value;};
    const Match keys[]={{UIA_AutomationIdPropertyId,L"Chevron"},{UIA_ClassNamePropertyId,L"SystemTray.ChevronIconView"},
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
void closeTrayOverflow(){
    hideDrawer();resetTrayControls();buttons.clear();
    if(opened && opened==overflow()){
        ShowWindowAsync(opened,SW_HIDE);
        SetWindowPos(opened,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    }
    opened=nullptr;
}
void showTrayOverflow(HWND owner,POINT anchor,bool below){
    if(drawer && IsWindowVisible(drawer)){closeTrayOverflow();return;}
    closeTrayOverflow();
    HWND w=overflow();
    if(!w || !IsWindowVisible(w)){
        if(!openChevron()){prepareTrayOverflow();openChevron();}
        for(int i=0;i<24;++i){w=overflow();if(w && IsWindowVisible(w))break;Sleep(15);}
    }
    MONITORINFO mi{sizeof(mi)};GetMonitorInfoW(MonitorFromPoint(anchor,MONITOR_DEFAULTTONEAREST),&mi);
    auto& r=mi.rcMonitor;
    if(w){
        opened=w;GetWindowRect(w,&original);
        for(int n=0;n<4 && !collectTray(w);++n)Sleep(40);
        ShowWindow(w,SW_HIDE);
    }
    if(!drawer){
        WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"EdgeIsland.TrayDrawer";cls.lpfnWndProc=drawerProc;
        cls.hCursor=LoadCursorW(nullptr,IDC_HAND);RegisterClassW(&cls);
        drawer=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls.lpszClassName,L"Hidden icons",WS_POPUP,0,0,1,1,owner,nullptr,cls.hInstance,nullptr);
    }
    if(!drawer)return;
    tooltips=CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,0,0,0,0,drawer,nullptr,GetModuleHandleW(nullptr),nullptr);
    unit=MulDiv(36,GetDpiForWindow(owner),96);columns=std::clamp(int(buttons.size()),1,5);
    int rows=std::max(1,(int(buttons.size())+columns-1)/columns);
    int dw=std::max(columns,4)*unit+2*(unit/6),footerY=unit/6+rows*unit,dh=footerY+unit;
    for(int i=0;i<int(buttons.size());++i){
        HWND button=CreateWindowExW(0,L"BUTTON",buttons[i].name.c_str(),WS_CHILD|WS_TABSTOP|WS_VISIBLE|BS_PUSHBUTTON,
            unit/6+(i%columns)*unit,unit/6+(i/columns)*unit,unit,unit,drawer,reinterpret_cast<HMENU>(INT_PTR(100+i)),GetModuleHandleW(nullptr),nullptr);
        if(button){SetWindowSubclass(button,trayButtonProc,1,DWORD_PTR(i));trayControls.push_back(button);TOOLINFOW info{sizeof(info)};info.hwnd=drawer;info.uId=reinterpret_cast<UINT_PTR>(button);
            info.uFlags=TTF_IDISHWND|TTF_SUBCLASS;info.lpszText=buttons[i].name.data();SendMessageW(tooltips,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&info));}
    }
    HWND exitButton=CreateWindowExW(0,L"BUTTON",L"Exit Edge Island",WS_CHILD|WS_TABSTOP|WS_VISIBLE|BS_OWNERDRAW,
        unit/6,footerY,dw-unit/3,unit*5/6,drawer,reinterpret_cast<HMENU>(INT_PTR(ExitButtonId)),GetModuleHandleW(nullptr),nullptr);
    if(exitButton)trayControls.push_back(exitButton);
    int x=std::clamp(int(anchor.x-dw/2),int(r.left),std::max(int(r.left),int(r.right-dw)));
    int y=std::clamp(int(below?anchor.y:anchor.y-dh),int(r.top),std::max(int(r.top),int(r.bottom-dh)));
    hovered=-1;SetWindowRgn(drawer,CreateRoundRectRgn(0,0,dw+1,dh+1,18,18),FALSE);
    SetWindowPos(drawer,HWND_TOPMOST,x,y,dw,dh,SWP_SHOWWINDOW);SetForegroundWindow(drawer);
    InvalidateRect(drawer,nullptr,FALSE);SetTimer(drawer,1,120,nullptr);
}
