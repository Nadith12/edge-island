#include "private_desktop.h"
// The guard can only target the process owning the fixture window. The
// production code for validating the parent, events, hide and restore is intact.
static HWND fixtureShell(){return FindWindowW(L"EdgeIsland.TestShell",nullptr);}
#define GetShellWindow fixtureShell
#include "../src/taskbar.cpp"
#undef GetShellWindow

static int failed{},passed{};
static void check(bool good,const char* what){
    if(good)++passed;
    else{++failed;std::printf("FAIL: %s\n",what);}
}
static HWND fixture(const wchar_t* name,bool visible){
    WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);
    cls.lpfnWndProc=DefWindowProcW;cls.lpszClassName=name;RegisterClassW(&cls);
    return CreateWindowExW(0,name,L"",WS_POPUP|(visible?WS_VISIBLE:0),
                            0,0,64,32,nullptr,nullptr,cls.hInstance,nullptr);
}
static bool visible(HWND window,bool wanted){
    auto until=GetTickCount64()+2500;
    do{
        MSG msg;
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE))DispatchMessageW(&msg);
        if((IsWindowVisible(window)!=FALSE)==wanted)return true;
        Sleep(10);
    }while(GetTickCount64()<until);
    return false;
}
static DWORD runPortable(const wchar_t* args){
    wchar_t path[32768]{};
    if(!GetFullPathNameW(L"bin\\EdgeIsland.exe",ARRAYSIZE(path),path,nullptr))return MAXDWORD;
    std::wstring command=L"\""+std::wstring(path)+L"\" "+args;
    STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
    if(!CreateProcessW(path,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi))return MAXDWORD;
    DWORD result=MAXDWORD;
    if(WaitForSingleObject(pi.hProcess,5000)==WAIT_OBJECT_0)GetExitCodeProcess(pi.hProcess,&result);
    else TerminateProcess(pi.hProcess,2);
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
    return result;
}
static void testArtwork(){
    Gdiplus::GdiplusStartupInput input;ULONG_PTR token{};
    if(Gdiplus::GdiplusStartup(&token,&input,nullptr)!=Gdiplus::Ok){check(false,"GDI+ startup");return;}
    // Read only exact cache keys. No UIA, native flyout, icon clicks or screen capture.
    auto records=iconIndex();
    int decoded{},transparent{};
    for(auto& item:records){
        std::wstring name;
        auto icon=savedImage(records,name,item.key,{});
        if(!icon)continue;
        ++decoded;
        Gdiplus::Color corner;
        if(icon->GetPixel(0,0,&corner)==Gdiplus::Ok && corner.GetAlpha()==0)++transparent;
    }
    std::printf("tray snapshots: %d decoded, %d with transparent corner\n",decoded,transparent);
    if(!records.empty())check(decoded>0,"Explorer PNGs survive stream release");
    for(int size:{36,45,54,72}){
        unit=size;
        TrayButton b;
        b.image=std::make_unique<Gdiplus::Bitmap>(16,16,PixelFormat32bppPARGB);
        {Gdiplus::Graphics g(b.image.get());g.Clear(Gdiplus::Color(0u));
         Gdiplus::SolidBrush green(Gdiplus::Color(0xff00ff00u));g.FillRectangle(&green,2,2,12,12);}
        buttons.push_back(std::move(b));
        HDC dc=CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};bi.bmiHeader={sizeof(BITMAPINFOHEADER),size,-size,1,32,BI_RGB};
        void* pixels{};HBITMAP bitmap=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,nullptr,0);
        HGDIOBJ old=SelectObject(dc,bitmap);
        trayButtonProc(nullptr,WM_PRINTCLIENT,WPARAM(dc),0,1,0);
        const COLORREF background=Gdiplus::Color(paint::shellBackground).ToCOLORREF();
        check(GetPixel(dc,size/2,size/2)==RGB(0,255,0) && GetPixel(dc,size/4,size/4)==background,
              "rendered tray art has a centered glyph and transparent margins");
        SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);buttons.clear();
    }
    Gdiplus::GdiplusShutdown(token);
}
int wmain(int argc,wchar_t** argv){
    if(argc==1)return onPrivateDesktop();
    if(!privateDesktop())return 2;
    if(!wcscmp(argv[1],L"--taskbar-guard") && argc==4)
        return guardTaskbars(wcstoul(argv[2],nullptr,10),_wtoi(argv[3]));
    if(!wcscmp(argv[1],L"--parent")){
        if(!replaceTaskbars())return 3;
        Sleep(1500);
        // Simulate the app disappearing without a WM_CLOSE or stop signal.
        ExitProcess(0);
    }
    HWND shell=fixture(L"EdgeIsland.TestShell",false);
    HWND primary=fixture(L"Shell_TrayWnd",true);
    HWND secondary=fixture(L"Shell_SecondaryTrayWnd",true);
    HWND prehidden=fixture(L"Shell_SecondaryTrayWnd",false);
    if(!shell || !primary || !secondary || !prehidden)return 2;
    check(runPortable(L"--taskbar-guard 0 0")==1,"release entry point refuses invalid parent");
    check(runPortable(L"--early-start")==0,"a logon launch ignores a different installation's startup entry");
    HANDLE singleton=CreateMutexW(nullptr,FALSE,L"Local\\EdgeIsland.Desktop.v1");
    check(singleton && runPortable(L"")==0,"release entry point exits on existing instance");
    if(singleton)CloseHandle(singleton);
    restoreTaskbars();
    check(!IsWindowVisible(prehidden),"idle restore leaves hidden bar alone");
    HANDLE conflict=CreateEventW(nullptr,TRUE,FALSE,readyName(GetCurrentProcessId()).c_str());
    check(conflict && !replaceTaskbars() && !taskbarGuardRunning(),"failed startup leaves no helper");
    if(conflict)CloseHandle(conflict);
    check(visible(primary,true) && visible(secondary,true),"startup failure leaves bars visible");
    check(replaceTaskbars() && taskbarGuardRunning(),"guard signals ready");
    check(visible(primary,false) && visible(secondary,false),"both visible bars hidden");
    check(!GetPropW(prehidden,ownerProperty),"no ownership of previously hidden bar");
    ShowWindow(secondary,SW_SHOWNOACTIVATE);
    refreshTaskbarGuard();
    check(visible(secondary,false),"reshown secondary bar is hidden again");
    DestroyWindow(secondary);secondary=fixture(L"Shell_SecondaryTrayWnd",true);
    check(visible(secondary,false),"recreated bar is supervised");
    restoreTaskbars();
    check(visible(primary,true) && visible(secondary,true) && !IsWindowVisible(prehidden),"normal restore only owned bars");
    check(!GetPropW(primary,ownerProperty) && !taskbarGuardRunning(),"normal exit clears marker and helper");
    check(replaceTaskbars() && visible(primary,false),"second takeover");
    if(guard){TerminateProcess(guard,5);WaitForSingleObject(guard,3000);}
    restoreTaskbars();
    check(visible(primary,true) && visible(secondary,true) && !IsWindowVisible(prehidden),"guard death fallback");
    std::wstring command=L"\""+std::wstring(argv[0])+L"\" --parent";
    STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
    if(!CreateProcessW(argv[0],command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi))return 2;
    check(visible(primary,false),"child parent took over");
    check(visible(primary,true) && visible(secondary,true) && !IsWindowVisible(prehidden),"parent loss restores owned bars");
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
    std::vector<IconRecord> icons={{L"10",L"",L"Discord",L""},{L"11",L"",L"EdgeIsland",L""},
                                   {L"12",L"",L"lghub_system_tray",L""}};
    check(matchIcon(icons,L" Discord",L"",{})==&icons[0],"tooltip whitespace");
    check(matchIcon(icons,L"Edge Island 1.5.2",L"",{})==&icons[1],"versioned app tooltip");
    check(matchIcon(icons,L"Logitech G HUB",L"",{})==&icons[2],"tray helper alias");
    check(matchIcon(icons,L"Discord",L"11",{})==&icons[1],"automation ID precedes name");
    check(!matchIcon(icons,L"",L"",{}),"no guessing for anonymous buttons");
    icons.push_back({L"13",L"",L"Discord",L"",{1,0}});
    check(matchIcon(icons,L"Discord",L"",{})==&icons.back(),"newer snapshot wins a tied label");
    testArtwork();
    const auto overflowClasses=os::trayOverflowClasses();
    HWND fallback=fixture(overflowClasses[1],true);
    HWND expected=fixture(overflowClasses[0],true);
    HWND stale=fixture(overflowClasses[0],false);
    if(!fallback || !expected || !stale)return 2;
    check(overflow()==expected,"a hidden overflow host cannot mask the visible host of the same class");
    ShowWindow(expected,SW_HIDE);
    check(overflow()==fallback,"a stale preferred host cannot mask another visible overflow class");
    ShowWindow(fallback,SW_HIDE);
    check(!overflow(),"hidden overflow hosts are not treated as open");
    DestroyWindow(stale);DestroyWindow(expected);DestroyWindow(fallback);
    HWND keyboard=fixture(L"EdgeIsland.TestTrayKeyboard",true);
    if(!keyboard)return 2;
    columns=2;
    for(int i=0;i<4;++i){
        HWND button=CreateWindowExW(0,L"BUTTON",L"Fixture",WS_CHILD|WS_VISIBLE|WS_TABSTOP,
                                    0,0,16,16,keyboard,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!button)return 2;
        SetWindowSubclass(button,trayButtonProc,1,DWORD_PTR(i));
        trayControls.push_back(button);
    }
    moveTrayFocus(VK_TAB,-1);
    check(GetFocus()==trayControls[0],"Tab enters the tray button grid");
    SendMessageW(trayControls[0],WM_KEYDOWN,VK_TAB,0);
    check(GetFocus()==trayControls[1],"Tab advances from a tray button");
    SendMessageW(trayControls[1],WM_KEYDOWN,VK_DOWN,0);
    check(GetFocus()==trayControls[3],"Down advances one tray row");
    SendMessageW(trayControls[3],WM_KEYDOWN,VK_TAB,0);
    check(GetFocus()==trayControls[0],"Tab wraps across the tray grid");
    resetTrayControls();
    drawer=keyboard;
    traySource=keyboard;
    trayContext={true,1200};
    check(trayOverflowActive(keyboard) && !trayOverflowActive(nullptr),"only the source dock stays open for the drawer");
    check(trayContext.keep(false,250),"a delayed UIA menu has time to appear");
    check(trayContext.keep(true,10000) && trayContext.keep(false,10060) && trayContext.keep(true,10100),
          "an open menu and submenu transition retain the drawer without a time limit");
    check(!trayContext.keep(false,10250),"the hold ends once the menu closes");
    // Drive a real Windows popup on the private desktop. The menu loop
    // dispatches this timer before it returns from TrackPopupMenu.
    HMENU menu=CreatePopupMenu();
    AppendMenuW(menu,MF_STRING,1,L"Fixture action");
    static bool heldDuringMenu=false;
    SetForegroundWindow(keyboard);
    trayContext={true,0};
    UINT_PTR probe=SetTimer(nullptr,0,70,[](HWND,UINT,UINT_PTR id,DWORD){
        KillTimer(nullptr,id);
        drawerProc(drawer,WM_TIMER,1,0);
        heldDuringMenu=trayOverflowActive(drawer) && trayContext.waiting;
        EndMenu();
    });
    if(probe)TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,10,10,0,keyboard,nullptr);
    DestroyMenu(menu);
    check(heldDuringMenu,"a real popup suppresses tray dismissal even after the opening grace expires");
    trayContext.until=0;
    drawerProc(drawer,WM_TIMER,1,0);
    check(!trayOverflowActive(keyboard) && !trayContext.waiting,"dismissing the drawer clears the dock hold");
    drawer=traySource=nullptr;
    DestroyWindow(keyboard);
    std::printf("guard and tray: %d passed, %d failed\n",passed,failed);
    return failed?1:0;
}
