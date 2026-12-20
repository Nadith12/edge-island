#include "trim.h"
#include "display-metrics.h"
#include "content.h"
#include "recorder.h"
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
using namespace Gdiplus;
using paint::Ink;

namespace trim {
namespace {
constexpr Ink ink=0xff0b0b0b, tile=0xff1d1d1d, line=0xff303030, white=0xfff0ede7, muted=0xffb1b1b5, accent=0xff0989ff;
HWND window{};
std::filesystem::path file;
double total{};
double begin{};
double finish{};
int dragging{};
std::wstring status;
std::thread worker;
bool busy{};
struct Result {bool ok{};std::filesystem::path output;};
constexpr UINT TrimDone=WM_APP+1;
float scale{1};
RectF bar{};
RectF saveRect{};
RectF cancelRect{};
float S(float value){return value*scale;}
std::wstring startText();
std::wstring clockText(double seconds){
    int minutes=int(seconds/60);double rest=seconds-minutes*60;
    wchar_t text[32]{};swprintf_s(text,L"%d:%04.1f",minutes,rest);
    return text;
}
void Layout(float width,float height){
    bar=RectF(S(38),S(133),std::max(S(40),width-S(76)),S(6));
    saveRect=RectF(width-S(180),height-S(58),S(76),S(32));
    cancelRect=RectF(width-S(94),height-S(58),S(76),S(32));
}
void ApplyDrag(float x){
    if(total<=0 || bar.Width<=0)return;
    double at=std::clamp(double((x-bar.X)/bar.Width)*total,0.0,total);
    constexpr double least=.4;
    if(dragging==1)begin=std::clamp(at,0.0,std::max(0.0,finish-least));
    else if(dragging==2)finish=std::clamp(at,std::min(total,begin+least),total);
    InvalidateRect(window,nullptr,FALSE);
}
void Paint(){
    if(!window)return;
    PAINTSTRUCT paint{};HDC dc=BeginPaint(window,&paint);
    RECT client{};GetClientRect(window,&client);
    int width=std::max(1L,client.right),height=std::max(1L,client.bottom);
    Layout(float(width),float(height));
    Bitmap buffer(width,height,PixelFormat32bppPARGB);
    Graphics g(&buffer);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(tile));
    Font title(L"Segoe UI",S(16),FontStyleBold,UnitPixel),body(L"Segoe UI",S(11),FontStyleRegular,UnitPixel);
    SolidBrush text{Color(white)},dim{Color(muted)};
    StringFormat left;left.SetLineAlignment(StringAlignmentCenter);left.SetTrimming(StringTrimmingEllipsisCharacter);left.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(L"Trim recording",-1,&title,PointF(S(38),S(22)),&text);
    std::wstring name=file.filename().wstring();
    g.DrawString(name.c_str(),-1,&body,RectF(S(38),S(52),width-S(76),S(22)),&left,&text);
    g.DrawString((L"Duration "+clockText(total)).c_str(),-1,&body,RectF(S(38),S(74),width-S(76),S(20)),&left,&dim);
    SolidBrush track{Color(line)};g.FillRectangle(&track,bar);
    if(total>0){
        float x0=bar.X+float(begin/total)*bar.Width,x1=bar.X+float(finish/total)*bar.Width;
        SolidBrush selected{Color(accent)};g.FillRectangle(&selected,RectF(x0,bar.Y,std::max(1.f,x1-x0),bar.Height));
        SolidBrush knob{Color(white)};
        for(float x:{x0,x1}){
            g.FillRectangle(&knob,RectF(x-S(3),bar.Y-S(10),S(6),S(26)));
            g.FillEllipse(&knob,x-S(7),bar.Y-S(16),S(14),S(14));
        }
        g.DrawString(clockText(begin).c_str(),-1,&body,RectF(x0-S(22),bar.Y+S(18),S(60),S(18)),&left,&text);
        g.DrawString(clockText(finish).c_str(),-1,&body,RectF(x1-S(22),bar.Y+S(18),S(60),S(18)),&left,&text);
    }
    g.DrawString((startText()).c_str(),-1,&body,RectF(S(38),S(182),width-S(76),S(20)),&left,&dim);
    if(!status.empty())g.DrawString(status.c_str(),-1,&body,RectF(S(38),S(207),width-S(76),S(20)),&left,&dim);
    POINT mouse{};GetCursorPos(&mouse);ScreenToClient(window,&mouse);PointF pointer((float)mouse.x,(float)mouse.y);
    auto button=[&](const RectF& rect,const wchar_t* caption,bool primary){
        bool hot=rect.Contains(pointer);
        SolidBrush fill{Color(primary?(hot?0xffe8e8e8:white):(hot?0xff2a2a2a:0))};
        if(primary || hot)g.FillRectangle(&fill,rect);
        StringFormat centered;centered.SetAlignment(StringAlignmentCenter);centered.SetLineAlignment(StringAlignmentCenter);
        SolidBrush color{Color(primary?ink:white)};
        g.DrawString(caption,-1,&body,rect,&centered,&color);
    };
    button(saveRect,busy?L"Trimming…":total>0?L"Save trim":L"Unavailable",true);
    button(cancelRect,L"Cancel",false);
    Graphics screen(dc);screen.DrawImage(&buffer,0,0);
    EndPaint(window,&paint);
}
std::wstring startText(){
    if(total<=0)return L"No recording is available.";
    return L"Drag the handles, then save a new clip.";
}
void Save(){
    if(busy || total<=0 || finish<=begin+.05)return;
    busy=true;status=L"Trimming the selected range…";InvalidateRect(window,nullptr,FALSE);UpdateWindow(window);
    HWND target=window;
    auto source=file;double from=begin,to=finish;
    try{
        worker=std::thread([target,source,from,to]{
            HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            auto result=std::make_unique<Result>();
            result->ok=recorder::trim(source,from,to,result->output);
            if(SUCCEEDED(com))CoUninitialize();
            if(!PostMessageW(target,TrimDone,result->ok?1:0,LPARAM(result.get())))return;
            result.release();
        });
    }catch(...){
        busy=false;status=L"Could not start the trim.";InvalidateRect(window,nullptr,FALSE);
    }
}
LRESULT CALLBACK Proc(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam){
    switch(message){
    case WM_DPICHANGED:{
        const RECT& r=*reinterpret_cast<const RECT*>(lParam);
        scale=HIWORD(wParam)/96.f;
        SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
        InvalidateRect(hwnd,nullptr,FALSE);return 0;}
    case WM_PAINT:Paint();return 0;
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEMOVE:{
        if(dragging)ApplyDrag(float(GET_X_LPARAM(lParam)));
        else InvalidateRect(hwnd,nullptr,FALSE);
        return 0;}
    case WM_LBUTTONDOWN:{
        if(busy)return 0;
        float x=float(GET_X_LPARAM(lParam)),y=float(GET_Y_LPARAM(lParam));
        if(saveRect.Contains(x,y)){Save();return 0;}
        if(cancelRect.Contains(x,y)){close();return 0;}
        if(total<=0)return 0;
        float x0=bar.X+float(begin/total)*bar.Width,x1=bar.X+float(finish/total)*bar.Width;
        if(std::fabs(x-x0)<=S(14)){dragging=1;SetCapture(hwnd);ApplyDrag(x);return 0;}
        if(std::fabs(x-x1)<=S(14)){dragging=2;SetCapture(hwnd);ApplyDrag(x);return 0;}
        if(x>=bar.X && x<=bar.X+bar.Width){
            dragging=std::fabs(x-x0)<std::fabs(x-x1)?1:2;SetCapture(hwnd);ApplyDrag(x);
        }
        return 0;}
    case WM_LBUTTONUP:
        if(dragging){dragging=0;if(GetCapture()==hwnd)ReleaseCapture();return 0;}
        return 0;
    case WM_KEYDOWN:if(wParam==VK_ESCAPE && !busy)close();return 0;
    case WM_CLOSE:if(!busy)close();return 0;
    case TrimDone:{
        std::unique_ptr<Result> result(reinterpret_cast<Result*>(lParam));
        if(worker.joinable())worker.join();
        busy=false;
        if(result && result->ok){content::notice(L"Trimmed recording saved",result->output.filename().wstring());close();}
        else{status=L"Could not trim this recording.";InvalidateRect(hwnd,nullptr,FALSE);}
        return 0;}
    case WM_DESTROY:window=nullptr;return 0;
    }
    return DefWindowProcW(hwnd,message,wParam,lParam);
}
}
void open(const std::filesystem::path& source,HMONITOR monitor){
    if(source.empty() || busy)return;
    close();
    file=source;total=recorder::duration(source);begin=0;finish=total;dragging=0;status.clear();
    if(total<=0)status=L"This recording could not be opened.";
    HINSTANCE instance=GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    if(!GetClassInfoW(instance,L"EdgeIsland.Trim",&cls)){
        cls.style=CS_HREDRAW|CS_VREDRAW;cls.lpfnWndProc=Proc;cls.hInstance=instance;
        cls.hCursor=LoadCursor(nullptr,IDC_ARROW);cls.lpszClassName=L"EdgeIsland.Trim";
        RegisterClassW(&cls);
    }
    if(!monitor){POINT p{};GetCursorPos(&p);monitor=MonitorFromPoint(p,MONITOR_DEFAULTTONEAREST);}
    MONITORINFO info{sizeof(info)};
    if(!GetMonitorInfoW(monitor,&info))info.rcMonitor={0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
    scale=displayMetrics::fit(displayMetrics::scale(monitor),info.rcMonitor,620,300);
    int width=int(S(620)),height=int(S(300));
    int x=info.rcMonitor.left+(info.rcMonitor.right-info.rcMonitor.left-width)/2;
    int y=info.rcMonitor.top+(info.rcMonitor.bottom-info.rcMonitor.top-height)/2;
    window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,L"EdgeIsland.Trim",L"Trim recording",WS_POPUP,
        x,y,width,height,nullptr,nullptr,instance,nullptr);
    if(!window)return;
    ShowWindow(window,SW_SHOW);SetForegroundWindow(window);SetFocus(window);
    InvalidateRect(window,nullptr,FALSE);
}
void close(){
    if(busy)return;
    if(window){HWND hwnd=window;window=nullptr;DestroyWindow(hwnd);}
}
void shutdown(){
    if(worker.joinable())worker.join();
    busy=false;
    if(window){HWND hwnd=window;window=nullptr;DestroyWindow(hwnd);}
}
}
