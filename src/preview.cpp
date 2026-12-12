#include "preview.h"
#include "paint.h"
#include "text.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <string>

// The preview is a normal, DWM-composited top-level window. It is deliberately
// not layered: DwmRegisterThumbnail cannot composite a live thumbnail into a
// window that paints itself with UpdateLayeredWindow.
#pragma comment(lib,"dwmapi.lib")

namespace preview {
namespace {
using namespace paint;
constexpr int MaxCards=5, Pad=10, Gap=8, Header=34, Footer=20;
constexpr float CardW=232.f, ThumbH=124.f, PopupRadius=18.f, CardRadius=12.f;
constexpr UINT_PTR DelayTimer=1, PollTimer=2;
constexpr DWORD HoverDelay=350, LeaveGrace=240;
constexpr int ButtonBase=100;
constexpr Ink HoverCard=0xff242427, HoverClose=0xff3a3a3f, ScreenInk=0xff111112, HotLine=0xff46464c;
// A close never runs inside the button's own BN_CLICKED dispatch: rebuilding the
// cards there would destroy the button whose window procedure is still on the stack.
constexpr UINT CloseCardMessage=WM_APP+20;

struct Card {
    HWND window{};
    std::wstring title;
    HTHUMBNAIL thumb{};
    bool live{};
};
HWND popup{}, host{}, ownerWindow{};
std::vector<Card> cards;
Layout layout;
RECT anchorRect{}, workArea{};
float scale=1.f;
std::wstring shownKey, pendingKey, appLabel;
std::shared_ptr<Gdiplus::Bitmap> appIcon;
std::vector<HWND> pendingWindows;
ULONGLONG awaySince{}, lastTitleAt{}, closeGraceUntil{};
HWND foregroundAtShow{};
int hotCard{-1}, hotClose{-1};
std::vector<HWND> closeButtons;

void closePopup();
void openPendingAt(POINT pt);

void trace(const wchar_t* format,...){
    static int enabled=-1;
    if(enabled<0){
        wchar_t value[8]{};
        enabled=GetEnvironmentVariableW(L"EDGEISLAND_PREVIEW_TRACE",value,8)?1:0;
    }
    if(!enabled)return;
    wchar_t base[MAX_PATH]{};
    if(!GetEnvironmentVariableW(L"LOCALAPPDATA",base,MAX_PATH))return;
    std::wstring path=std::wstring(base)+L"\\EdgeIsland\\preview-trace.txt";
    wchar_t message[1024]{};
    va_list args;va_start(args,format);_vsnwprintf_s(message,_TRUNCATE,format,args);va_end(args);
    int bytes=WideCharToMultiByte(CP_UTF8,0,message,-1,nullptr,0,nullptr,nullptr);
    if(bytes<=1)return;
    std::string utf8(size_t(bytes),'\0');
    WideCharToMultiByte(CP_UTF8,0,message,-1,utf8.data(),bytes,nullptr,nullptr);
    utf8.resize(size_t(bytes-1));
    FILE* file{};
    if(_wfopen_s(&file,path.c_str(),L"ab")!=0 || !file)return;
    fwrite(utf8.data(),1,utf8.size(),file);fputc('\n',file);
    fclose(file);
}

std::wstring windowTitle(HWND window){
    wchar_t title[512]{};
    GetWindowTextW(window,title,ARRAYSIZE(title));
    return text::sanitize(title);
}
bool usable(HWND window){
    return window && IsWindow(window) && IsWindowVisible(window) &&
           !(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_LAYERED);
}
// Windows cloaks UWP frames and windows on another virtual desktop. A thumbnail
// can be registered for a cloaked window and still draw nothing, so it must be
// treated as "no live pixels", not as a live card.
bool cloakedWindow(HWND window){
    DWORD cloaked{};
    return SUCCEEDED(DwmGetWindowAttribute(window,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && cloaked;
}
// A minimised window still has DWM content: Windows keeps its last frame and a
// thumbnail of it shows that frame. Only a cloaked window draws nothing, so only
// that case must be kept away from DwmRegisterThumbnail.
bool liveAllowed(HWND window){
    return usable(window) && !cloakedWindow(window);
}
RECT workFor(RECT anchor){
    RECT work{};
    MONITORINFO info{sizeof(info)};
    if(GetMonitorInfoW(MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST),&info))work=info.rcWork;
    return work;
}
HRGN roundedRegion(int width,int height,float radius){
    int d=std::max(2,int(std::lround(radius*2)));
    return CreateRoundRectRgn(0,0,width+1,height+1,d,d);
}

// The close square is an owner-drawn button: the button class never paints a
// frame or a focus edge, so the glyph sits directly on the card surface.
void drawClose(const DRAWITEMSTRUCT& item,int index){
    HDC dc=item.hDC;
    int width=item.rcItem.right-item.rcItem.left,height=item.rcItem.bottom-item.rcItem.top;
    if(width<=0 || height<=0)return;
    bool hot=(item.itemState&(ODS_HOTLIGHT|ODS_SELECTED))!=0 || hotClose==index;
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.SetCompositingMode(CompositingModeSourceCopy);
    g.Clear(Color(hotCard==index?HoverCard:tile));
    g.SetCompositingMode(CompositingModeSourceOver);
    if(hot){
        float side=float(std::min(width,height));
        GraphicsPath path;roundPath(path,1,1,float(width-2),float(height-2),side*.34f);
        SolidBrush brush{Color(HoverClose)};g.FillPath(&brush,&path);
    }
    Canvas c{g};
    c.glyph(0xe711,0,0,float(width),float(height),float(std::min(width,height))*.54f,hot?white:muted);
}
LRESULT CALLBACK closeProc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR,UINT_PTR){
    int index=GetDlgCtrlID(window)-ButtonBase;
    switch(message){
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_SETCURSOR:if(LOWORD(lp)==HTCLIENT){SetCursor(LoadCursorW(nullptr,IDC_HAND));return TRUE;}break;
    case WM_MOUSEMOVE:{
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,window,0};TrackMouseEvent(&track);
        if(hotClose!=index){hotClose=index;InvalidateRect(window,nullptr,FALSE);}
        return 0;}
    case WM_MOUSELEAVE:
        if(hotClose==index){hotClose=-1;InvalidateRect(window,nullptr,FALSE);}
        return 0;
    }
    return DefSubclassProc(window,message,wp,lp);
}
void detachThumb(Card& card){
    if(card.thumb){DwmUnregisterThumbnail(card.thumb);card.thumb=nullptr;}
    card.live=false;
}
bool attachThumb(Card& card,RECT destination){
    card.live=false;
    if(!liveAllowed(card.window)){
        trace(L"thumb not live win=%p iconic=%d cloaked=%d",(void*)card.window,
              IsIconic(card.window)?1:0,cloakedWindow(card.window)?1:0);
        return false;
    }
    HRESULT registered=DwmRegisterThumbnail(popup,card.window,&card.thumb);
    if(FAILED(registered)){
        trace(L"thumb register failed win=%p hr=0x%08lx",(void*)card.window,long(registered));
        card.thumb=nullptr;return false;
    }
    DWM_THUMBNAIL_PROPERTIES props{};
    props.dwFlags=DWM_TNP_RECTDESTINATION|DWM_TNP_VISIBLE|DWM_TNP_OPACITY|DWM_TNP_SOURCECLIENTAREAONLY;
    props.fVisible=TRUE;props.opacity=255;props.fSourceClientAreaOnly=TRUE;
    props.rcDestination=destination;
    if(FAILED(DwmUpdateThumbnailProperties(card.thumb,&props))){
        DwmUnregisterThumbnail(card.thumb);card.thumb=nullptr;return false;
    }
    card.live=true;
    return true;
}
void unregisterThumbs(){for(auto& card:cards)detachThumb(card);}
// One owner for what a card shows: a live DWM thumbnail, or the icon + title
// fallback when the window cannot give one. Both the initial layout and the poll
// go through this, so the two states cannot drift apart.
bool syncCard(Card& card,RECT destination){
    bool wanted=liveAllowed(card.window);
    if(wanted==card.live)return false;
    detachThumb(card);
    if(wanted)attachThumb(card,destination);
    return true;
}
void registerThumbs(){
    for(int i=0;i<layout.shown && i<int(cards.size());++i)syncCard(cards[i],layout.thumbs[i]);
    trace(L"thumbnail live=%d of %d %ls",[&]{int n=0;for(auto& c:cards)if(c.live)++n;return n;}(),layout.shown,
          cards.empty()?L"":cards.front().title.c_str());
}
void buildButtons(){
    for(HWND button:closeButtons)if(IsWindow(button))DestroyWindow(button);
    closeButtons.clear();hotClose=-1;
    for(int i=0;i<layout.shown;++i){
        RECT rc=layout.closes[i];
        std::wstring name=L"Close "+cards[i].title;
        // BS_OWNERDRAW keeps the button class out of the painting: no themed
        // frame, no 1 px highlight and no focus rectangle around the glyph.
        HWND button=CreateWindowExW(0,L"BUTTON",name.c_str(),WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            rc.left,rc.top,rc.right-rc.left,rc.bottom-rc.top,popup,
            reinterpret_cast<HMENU>(INT_PTR(ButtonBase+i)),GetModuleHandleW(nullptr),nullptr);
        if(!button)continue;
        SetWindowSubclass(button,closeProc,1,0);
        InvalidateRect(button,nullptr,FALSE);
        closeButtons.push_back(button);
    }
}
void applyLayout(){
    if(!popup)return;
    unregisterThumbs();
    layout=layoutFor(anchorRect,workArea,int(cards.size()),scale);
    HRGN region=roundedRegion(layout.width,layout.height,PopupRadius*scale);
    if(region && !SetWindowRgn(popup,region,TRUE))DeleteObject(region);
    SetWindowPos(popup,HWND_TOPMOST,layout.window.left,layout.window.top,layout.width,layout.height,
                 SWP_NOACTIVATE|SWP_SHOWWINDOW);
    buildButtons();
    registerThumbs();
    InvalidateRect(popup,nullptr,FALSE);
}
void moveToAnchor(){
    if(!popup)return;
    Layout next=layoutFor(anchorRect,workArea,int(cards.size()),scale);
    if(next.width!=layout.width || next.height!=layout.height){applyLayout();return;}
    if(EqualRect(&next.window,&layout.window))return;
    layout=next;
    SetWindowPos(popup,HWND_TOPMOST,layout.window.left,layout.window.top,0,0,
                 SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW);
}
void activate(int index){
    if(index<0 || index>=int(cards.size()))return;
    HWND window=cards[index].window;
    closePopup();
    if(!window)return;
    if(IsIconic(window))ShowWindowAsync(window,SW_RESTORE);
    SetForegroundWindow(window);
    trace(L"activate %p",(void*)window);
}
void closeCard(int index){
    if(index<0 || index>=int(cards.size()))return;
    HWND window=cards[index].window;
    // A normal close request, never a kill: the app may show its save prompt.
    if(window)PostMessageW(window,WM_CLOSE,0,0);
    if(auto thumb=cards[index].thumb)DwmUnregisterThumbnail(thumb);
    cards.erase(cards.begin()+index);
    trace(L"close %p remaining=%d",(void*)window,int(cards.size()));
    if(cards.empty()){closePopup();return;}
    applyLayout();
    // Closing the foreground window moves the foreground, but only after the
    // window is gone. A short grace adopts that late change instead of treating
    // it as a stray click and dropping the cards that remain.
    foregroundAtShow=GetForegroundWindow();
    closeGraceUntil=GetTickCount64()+1500;
    awaySince=0;
}
void dropDead(){
    bool changed=false;
    for(auto it=cards.begin();it!=cards.end();){
        if(!it->window || !IsWindow(it->window) || !IsWindowVisible(it->window)){
            if(it->thumb)DwmUnregisterThumbnail(it->thumb);
            it=cards.erase(it);changed=true;
        }else ++it;
    }
    if(!changed)return;
    trace(L"dropped dead window remaining=%d",int(cards.size()));
    if(cards.empty()){closePopup();return;}
    applyLayout();
}
void refreshTitles(){
    bool changed=false;
    for(auto& card:cards){
        auto title=windowTitle(card.window);
        if(title!=card.title){card.title=title;changed=true;}
    }
    if(!changed)return;
    for(int i=0;i<layout.shown && i<int(closeButtons.size());++i){
        // Keep the accessible name equal to the title the card now shows.
        SetWindowTextW(closeButtons[size_t(i)],(L"Close "+cards[size_t(i)].title).c_str());
        InvalidateRect(closeButtons[size_t(i)],nullptr,FALSE);
    }
    InvalidateRect(popup,nullptr,FALSE);
}
// A window can be minimised or restored while its card is open. The card must
// switch between its live thumbnail and the held frame, and never go blank.
void refreshLive(){
    bool changed=false;
    for(int i=0;i<layout.shown && i<int(cards.size());++i)
        changed=syncCard(cards[i],layout.thumbs[i]) || changed;
    if(changed)InvalidateRect(popup,nullptr,FALSE);
}

void watch(){
    if(!popup){if(host)KillTimer(host,PollTimer);return;}
    if(!IsWindow(ownerWindow)){closePopup();return;}
    POINT pt{};
    if(!GetCursorPos(&pt)){closePopup();return;}
    RECT box{};GetWindowRect(popup,&box);
    bool inside=PtInRect(&box,pt)!=FALSE;
    if((GetAsyncKeyState(VK_LBUTTON)&0x8000) && !inside){closePopup();return;}
    ULONGLONG now=GetTickCount64();
    if(inside || PtInRect(&anchorRect,pt)){awaySince=0;}
    else{
        if(!awaySince)awaySince=now;
        if(now-awaySince>LeaveGrace){closePopup();return;}
    }
    HWND foregroundWindow=GetForegroundWindow();
    if(foregroundWindow!=foregroundAtShow){
        if(now<closeGraceUntil)foregroundAtShow=foregroundWindow;
        else{closePopup();return;}
    }
    dropDead();
    if(!popup)return;
    if(now-lastTitleAt>=500){lastTitleAt=now;refreshLive();refreshTitles();}
}

LRESULT CALLBACK hostProc(HWND window,UINT message,WPARAM wp,LPARAM lp){
    if(message==WM_TIMER){
        if(wp==DelayTimer){
            POINT pt{};
            if(GetCursorPos(&pt))openPendingAt(pt);else left();
        }
        else if(wp==PollTimer)watch();
        return 0;
    }
    if(message==WM_NCDESTROY && window==host){KillTimer(host,DelayTimer);KillTimer(host,PollTimer);host=nullptr;}
    return DefWindowProcW(window,message,wp,lp);
}
LRESULT CALLBACK popupProc(HWND window,UINT message,WPARAM wp,LPARAM lp){
    switch(message){
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_SETCURSOR:
        if(LOWORD(lp)==HTCLIENT){
            POINT pt{};GetCursorPos(&pt);ScreenToClient(window,&pt);
            SetCursor(LoadCursorW(nullptr,cardAt(layout,pt)>=0?IDC_HAND:IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSELEAVE:
        if(hotCard!=-1){
            hotCard=-1;InvalidateRect(window,nullptr,FALSE);
            for(HWND button:closeButtons)InvalidateRect(button,nullptr,FALSE);
        }
        return 0;
    case WM_MOUSEMOVE:{
        if(!popup)return 0;
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,window,0};TrackMouseEvent(&track);
        POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        int hot=cardAt(layout,pt);
        if(hot!=hotCard){
            hotCard=hot;InvalidateRect(window,nullptr,FALSE);
            for(HWND button:closeButtons)InvalidateRect(button,nullptr,FALSE);
        }
        return 0;}
    case WM_LBUTTONUP:{
        if(!popup)return 0;
        POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        int index=cardAt(layout,pt);
        if(index>=0)activate(index);
        return 0;}
    case WM_DRAWITEM:{
        auto* item=reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if(!item)return FALSE;
        int index=int(item->CtlID)-ButtonBase;
        if(index<0 || index>=int(cards.size()))return TRUE;
        drawClose(*item,index);
        return TRUE;}
    case WM_COMMAND:{
        const int index=int(LOWORD(wp))-ButtonBase;
        if(HIWORD(wp)==BN_CLICKED && index>=0 && index<layout.shown && index<int(cards.size()))
            PostMessageW(window,CloseCardMessage,reinterpret_cast<WPARAM>(cards[index].window),0);
        return 0;}
    case CloseCardMessage:{
        // A preceding close or poll may have shifted the cards since BN_CLICKED.
        const HWND target=reinterpret_cast<HWND>(wp);
        auto found=std::find_if(cards.begin(),cards.end(),[&](const Card& card){return card.window==target;});
        if(found!=cards.end() && IsWindow(target))closeCard(int(found-cards.begin()));
        return 0;}
    case WM_PAINT:{
        PAINTSTRUCT ps{};HDC dc=BeginPaint(window,&ps);
        RECT rc{};GetClientRect(window,&rc);
        HDC memory=CreateCompatibleDC(dc);
        HBITMAP bitmap=memory?CreateCompatibleBitmap(dc,std::max<LONG>(1,rc.right),std::max<LONG>(1,rc.bottom)):nullptr;
        HGDIOBJ old=bitmap?SelectObject(memory,bitmap):nullptr;
        if(memory && bitmap){
            Graphics g(memory);
            g.SetSmoothingMode(SmoothingModeAntiAlias);g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);g.SetPixelOffsetMode(PixelOffsetModeHalf);
            g.Clear(Color(0));g.SetPageUnit(UnitPixel);g.ScaleTransform(scale,scale);
            Canvas c{g};
            float w=float(layout.width)/scale,h=float(layout.height)/scale;
            auto dip=[](RECT r){return RectF(float(r.left)/scale,float(r.top)/scale,
                                             float(r.right-r.left)/scale,float(r.bottom-r.top)/scale);};
            c.box(0,0,w,h,PopupRadius,line);
            c.box(1,1,w-2,h-2,PopupRadius-1,shellBackground);
            for(int i=0;i<layout.shown && i<int(cards.size());++i){
                RectF card=dip(layout.cards[i]);
                c.box(card.X,card.Y,card.Width,card.Height,CardRadius,hotCard==i?HoverCard:tile);
                GraphicsPath border;roundPath(border,card.X,card.Y,card.Width,card.Height,CardRadius);
                Pen outline(Color(hotCard==i?HotLine:line),1);c.g.DrawPath(&outline,&border);
                RectF thumb=dip(layout.thumbs[i]);
                c.box(thumb.X,thumb.Y,thumb.Width,thumb.Height,8,ScreenInk);
                auto& cardState=cards[i];
                float icon=15.f,top=card.Y+(Header-17.f)*.5f;
                if(appIcon)c.g.DrawImage(appIcon.get(),RectF(card.X+10,top,icon,icon),
                                         0,0,float(appIcon->GetWidth()),float(appIcon->GetHeight()),UnitPixel);
                else c.glyph(0xe737,card.X+10,top,icon,icon,12,muted);
                float titleW=std::max(20.f,card.Width-10.f-icon-6.f-34.f);
                c.text(text::truncate(cardState.title,titleW,11.5f),card.X+10+icon+6,card.Y+2,titleW,Header-4,11.5f,white);
                if(!cardState.live){
                    // DWM refused the thumbnail: the app icon and the window
                    // title still identify the card, and nothing is left blank.
                    float cx=thumb.X+thumb.Width*.5f;
                    float bodyIcon=34.f;
                    if(appIcon)c.g.DrawImage(appIcon.get(),RectF(cx-bodyIcon*.5f,thumb.Y+thumb.Height*.5f-bodyIcon-8,bodyIcon,bodyIcon),
                                             0,0,float(appIcon->GetWidth()),float(appIcon->GetHeight()),UnitPixel);
                    else c.glyph(0xe737,cx-bodyIcon*.5f,thumb.Y+thumb.Height*.5f-bodyIcon-8,bodyIcon,bodyIcon,28,muted);
                    c.text(text::truncate(cardState.title,thumb.Width-16,9.5f),thumb.X+8,
                           thumb.Y+thumb.Height*.5f+bodyIcon-4,thumb.Width-16,18,9.5f,muted,false,true);
                }
            }
            if(layout.hidden>0){
                RectF footer=dip(layout.footer);
                c.text(L"+"+std::to_wstring(layout.hidden)+L" more",footer.X,footer.Y,footer.Width,Footer-4,10,muted,false,true);
            }
        }
        if(memory){
            BitBlt(dc,0,0,rc.right,rc.bottom,memory,0,0,SRCCOPY);
            if(old)SelectObject(memory,old);
            if(bitmap)DeleteObject(bitmap);
            DeleteDC(memory);
        }
        EndPaint(window,&ps);
        return 0;}
    }
    return DefWindowProcW(window,message,wp,lp);
}

HWND createPopup(){
    WNDCLASSW cls{};cls.style=CS_DROPSHADOW;cls.lpfnWndProc=popupProc;cls.hInstance=GetModuleHandleW(nullptr);
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);cls.lpszClassName=L"EdgeIsland.Preview";
    RegisterClassW(&cls);
    HWND window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE,cls.lpszClassName,
        L"Window previews",WS_POPUP|WS_CLIPCHILDREN,0,0,1,1,nullptr,nullptr,cls.hInstance,nullptr);
    if(window){
#ifdef DWMWA_EXCLUDED_FROM_PEEK
        BOOL excluded=TRUE;DwmSetWindowAttribute(window,DWMWA_EXCLUDED_FROM_PEEK,&excluded,sizeof(excluded));
#endif
    }
    return window;
}

void openPendingAt(POINT pt){
    if(host)KillTimer(host,DelayTimer);
    if(pendingKey.empty() || !IsWindow(ownerWindow)){left();return;}
    RECT reach=anchorRect;
    // The dock magnifies around the pointer while the delay runs; a few pixels of
    // drift must not cancel a deliberate hover.
    InflateRect(&reach,int(std::lround(10*scale)),int(std::lround(10*scale)));
    if(!PtInRect(&reach,pt)){left();return;}
    shownKey=pendingKey;
    cards.clear();
    for(HWND window:pendingWindows)cards.push_back({window,windowTitle(window),nullptr,false});
    if(cards.empty())return;
    if(!popup)popup=createPopup();
    if(!popup){closePopup();return;}
    foregroundAtShow=GetForegroundWindow();
    closeGraceUntil=0;
    lastTitleAt=GetTickCount64();
    hotCard=-1;hotClose=-1;
    applyLayout();
    if(host)SetTimer(host,PollTimer,80,nullptr);
    trace(L"open app=%ls windows=%d at %ld,%ld size %dx%d scale %.2f live=%d",appLabel.c_str(),
          int(cards.size()),layout.window.left,layout.window.top,layout.width,layout.height,scale,
          [&]{int n=0;for(auto& c:cards)if(c.live)++n;return n;}());
}
void closePopup(){
    pendingKey.clear();
    pendingWindows.clear();appIcon.reset();appLabel.clear();
    if(host){KillTimer(host,DelayTimer);KillTimer(host,PollTimer);}
    if(!popup)return;
    unregisterThumbs();
    cards.clear();closeButtons.clear();shownKey.clear();hotCard=-1;hotClose=-1;awaySince=0;
    HWND window=popup;popup=nullptr;
    DestroyWindow(window);
    trace(L"dismiss");
}
} // namespace

Layout layoutFor(RECT anchor, RECT work, int total, float viewScale){
    Layout l;l.scale=std::max(.5f,viewScale);l.total=std::max(0,total);
    l.shown=std::min(l.total,MaxCards);l.hidden=l.total-l.shown;
    float s=l.scale;
    int pad=std::max(1,int(std::lround(Pad*s))),gap=int(std::lround(Gap*s));
    int cardW=0,cardH=int(std::lround((Header+ThumbH)*s));
    if(l.shown>0){
        int available=std::max(1,int(work.right-work.left)-int(std::lround(16*s)));
        int minimum=int(std::lround(130*s));
        int capacity=std::max(1,(available-2*pad+gap)/(minimum+gap));
        l.shown=std::min(l.shown,capacity);
        l.hidden=l.total-l.shown;
        int fitting=(available-2*pad-gap*(l.shown-1))/l.shown;
        cardW=std::clamp(fitting,1,int(std::lround(CardW*s)));
    }
    int width=2*pad+l.shown*cardW+std::max(0,l.shown-1)*gap;
    int height=2*pad+(l.shown>0?cardH:0)+(l.hidden>0?int(std::lround(Footer*s)):0);
    int edge=int(std::lround(8*s));
    int centre=(anchor.left+anchor.right)/2;
    int left=centre-width/2;
    int minX=int(work.left)+edge,maxX=std::max(minX,int(work.right)-edge-width);
    l.window.left=std::clamp(left,minX,maxX);
    l.window.right=l.window.left+width;
    int above=anchor.top-int(std::lround(12*s))-height;
    int below=anchor.bottom+int(std::lround(12*s));
    int top=above;
    if(top<int(work.top)+edge){top=below;l.below=true;}
    int minY=int(work.top)+edge,maxY=std::max(minY,int(work.bottom)-edge-height);
    l.window.top=std::clamp(top,minY,maxY);
    l.window.bottom=l.window.top+height;
    l.width=width;l.height=height;
    for(int i=0;i<l.shown;++i){
        RECT card{pad+i*(cardW+gap),pad,0,0};
        card.right=card.left+cardW;card.bottom=card.top+cardH;
        l.cards.push_back(card);
        RECT close{card.right-int(std::lround(34*s)),card.top+int(std::lround(4*s)),0,0};
        close.right=close.left+int(std::lround(30*s));close.bottom=close.top+int(std::lround(26*s));
        l.closes.push_back(close);
        RECT thumb{card.left+int(std::lround(7*s)),card.top+int(std::lround(Header*s)),
                   card.right-int(std::lround(7*s)),card.bottom-int(std::lround(7*s))};
        if(thumb.right<=thumb.left)thumb.right=thumb.left+1;
        if(thumb.bottom<=thumb.top)thumb.bottom=thumb.top+1;
        l.thumbs.push_back(thumb);
    }
    l.footer={pad,pad+cardH,width-pad,height-pad};
    return l;
}
int cardAt(const Layout& shape,POINT client){
    for(int i=0;i<int(shape.cards.size()) && i<int(shape.closes.size());++i){
        if(PtInRect(&shape.closes[i],client))continue;
        if(PtInRect(&shape.cards[i],client))return i;
    }
    return -1;
}
int closeAt(const Layout& shape,POINT client){
    for(int i=0;i<int(shape.closes.size());++i)
        if(PtInRect(&shape.closes[i],client))return i;
    return -1;
}
void hover(HWND owner,const std::wstring& key,const std::wstring& app,
           const std::shared_ptr<Gdiplus::Bitmap>& icon,
           const std::vector<HWND>& windows,RECT anchor,float viewScale){
    if(windows.empty()){closePopup();return;}
    ownerWindow=owner;
    anchorRect=anchor;scale=viewScale;
    if(!workArea.right){workArea=workFor(anchor);}
    else{
        RECT work=workFor(anchor);
        if(!EqualRect(&work,&workArea))workArea=work;
    }
    if(!host){
        WNDCLASSW cls{};cls.lpfnWndProc=hostProc;cls.hInstance=GetModuleHandleW(nullptr);
        cls.lpszClassName=L"EdgeIsland.PreviewHost";
        RegisterClassW(&cls);
        host=CreateWindowExW(0,cls.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,cls.hInstance,nullptr);
    }
    if(!host)return;
    if(popup && shownKey==key){moveToAnchor();return;}
    if(pendingKey!=key){
        // Dismissing the old strip clears pendingKey. Do so before arming
        // the next one, even when the pointer stops moving after the switch.
        if(popup)closePopup();
        pendingKey=key;pendingWindows=windows;
        appIcon=icon;appLabel=app;
        KillTimer(host,DelayTimer);
        SetTimer(host,DelayTimer,HoverDelay,nullptr);
    }else pendingWindows=windows;
}
void left(){
    pendingKey.clear();
    pendingWindows.clear();
    if(!popup){appIcon.reset();appLabel.clear();}
    if(host)KillTimer(host,DelayTimer);
}
void dismiss(){closePopup();}
#ifdef EDGE_ISLAND_TEST_HOOKS
std::wstring testOpenAt(POINT pt){
    openPendingAt(pt);
    return popup?shownKey:L"";
}
#endif
} // namespace preview
