#include "editor.h"
#include "display-metrics.h"
#include "content.h"
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
using namespace Gdiplus;
using paint::Ink;

namespace editor {
namespace {
constexpr int PenTool=1, ArrowTool=2, BoxTool=3;
constexpr int BtnPen=1, BtnArrow=2, BtnBox=3, BtnUndo=4, BtnClear=5, BtnFull=6, BtnCrop=7,
                BtnRed=10, BtnYellow=11, BtnBlue=12, BtnWhite=13,
                BtnCopy=20, BtnSave=21, BtnCancel=22;
constexpr Ink red=0xffe24454, yellow=0xffffd60a, blue=0xff4cc2ff, white=0xffffffff,
              ink=0xff0b0b0b, panel=0xf21d1d1d, line=0xff303030, muted=0xffb1b1b5;
struct Annotation {int tool{};std::vector<PointF> points;unsigned color{};float width{1};};
struct Hit {int id{};RectF rect;};
struct Layout {RectF image{};float fit{};RectF bar{};};
HWND window{};
std::shared_ptr<Bitmap> source;
struct Surface {
    HDC dc{};HBITMAP bitmap{};HGDIOBJ old{};int width{},height{};
    ~Surface(){Release();}
    void Release(){
        if(dc && old)SelectObject(dc,old);
        if(bitmap)DeleteObject(bitmap);
        if(dc)DeleteDC(dc);
        dc=nullptr;bitmap=nullptr;old=nullptr;width=height=0;
    }
    bool Ready(int w,int h){
        if(dc && width==w && height==h)return true;
        Release();
        HDC screen=GetDC(nullptr);
        dc=CreateCompatibleDC(screen);
        if(screen)ReleaseDC(nullptr,screen);
        if(!dc)return false;
        BITMAPINFO info{};
        info.bmiHeader={sizeof(BITMAPINFOHEADER),w,-h,1,32,BI_RGB};
        void* pixels{};
        bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if(!bitmap){Release();return false;}
        old=SelectObject(dc,bitmap);
        width=w;height=h;return true;
    }
};
Surface baseSurface,frameSurface;
std::shared_ptr<Bitmap> baseSource;
RectF baseImage;
RectF crop;
std::vector<Annotation> annotations;
std::vector<Hit> hits;
Layout current;
int tool=PenTool;
unsigned color=red;
bool drawing{}, cropMode{true}, selectingCrop{};
Annotation sketch;
int dragHandle{-1};
PointF cropAnchor;
RectF cropBefore;
std::wstring status;
ULONGLONG statusUntil{};
float dpiScale{1};

float S(float v){return v*dpiScale;}
PointF ImagePoint(PointF p){
    if(!current.fit)return {};
    return PointF((p.X-current.image.X)/current.fit,(p.Y-current.image.Y)/current.fit);
}
RectF ScreenCrop(){
    return RectF(current.image.X+crop.X*current.fit,current.image.Y+crop.Y*current.fit,
                 crop.Width*current.fit,crop.Height*current.fit);
}
Layout ComputeLayout(float width,float height){
    Layout out;
    float margin=S(26),top=S(54),bottom=S(82);
    float availableW=std::max(1.f,width-margin*2),availableH=std::max(1.f,height-top-bottom);
    if(source && source->GetWidth() && source->GetHeight()){
        float fit=std::min(availableW/source->GetWidth(),availableH/source->GetHeight());
        fit=std::max(fit,.01f);
        float w=source->GetWidth()*fit,h=source->GetHeight()*fit;
        out.image=RectF((width-w)/2,top+(availableH-h)/2,w,h);out.fit=fit;
    }
    float barW=std::min(std::max(0.f,width-margin*2),S(672));
    out.bar=RectF((width-barW)/2,height-S(62),barW,S(46));
    return out;
}
void BuildHits(){
    hits.clear();
    if(!window)return;
    RECT rc{};GetClientRect(window,&rc);
    current=ComputeLayout(float(rc.right),float(rc.bottom));
    float x=current.bar.X+S(9),y=current.bar.Y+S(7),h=S(32),gap=S(5);
    auto add=[&](int id,float w){hits.push_back({id,RectF(x,y,w,h)});x+=w+gap;};
    add(BtnCrop,S(44));add(BtnPen,S(48));add(BtnArrow,S(52));add(BtnBox,S(44));add(BtnUndo,S(50));add(BtnClear,S(46));add(BtnFull,S(42));
    x+=S(2);
    for(int i=0;i<4;++i){hits.push_back({BtnRed+i,RectF(x,y,S(22),h)});x+=S(24);}
    x+=S(3);
    float right=current.bar.X+current.bar.Width-S(9);
    float cancelW=S(60),saveW=S(56),copyW=S(56);
    hits.push_back({BtnCancel,RectF(right-cancelW,y,cancelW,h)});right-=cancelW+gap;
    hits.push_back({BtnSave,RectF(right-saveW,y,saveW,h)});right-=saveW+gap;
    hits.push_back({BtnCopy,RectF(right-copyW,y,copyW,h)});
}
int HitAt(PointF p){
    for(auto& h:hits)if(h.rect.Contains(p))return h.id;
    return 0;
}
PointF HandlePoint(int i){
    RectF r=ScreenCrop();
    float cx=r.X+r.Width/2,cy=r.Y+r.Height/2;
    switch(i){
    case 0:return {r.X,r.Y};case 1:return {cx,r.Y};case 2:return {r.X+r.Width,r.Y};
    case 3:return {r.X+r.Width,cy};case 4:return {r.X+r.Width,r.Y+r.Height};
    case 5:return {cx,r.Y+r.Height};case 6:return {r.X,r.Y+r.Height};default:return {r.X,cy};
    }
}
int HandleAt(PointF p){
    float reach=S(10);
    for(int i=0;i<8;++i){auto h=HandlePoint(i);if(std::fabs(p.X-h.X)<=reach && std::fabs(p.Y-h.Y)<=reach)return i;}
    return -1;
}
void DragCrop(int handle,PointF image){
    float l=crop.X,t=crop.Y,r=crop.X+crop.Width,b=crop.Y+crop.Height;
    float minSize=std::min(S(18),std::min(float(source->GetWidth()),float(source->GetHeight())));
    if(handle==0||handle==6||handle==7)l=std::clamp(image.X,0.f,r-minSize);
    if(handle==2||handle==3||handle==4)r=std::clamp(image.X,l+minSize,float(source->GetWidth()));
    if(handle==0||handle==1||handle==2)t=std::clamp(image.Y,0.f,b-minSize);
    if(handle==4||handle==5||handle==6)b=std::clamp(image.Y,t+minSize,float(source->GetHeight()));
    crop=RectF(l,t,r-l,b-t);
}
void SetStatus(std::wstring text){status=std::move(text);statusUntil=GetTickCount64()+2400;InvalidateRect(window,nullptr,FALSE);}
std::shared_ptr<Bitmap> RenderCrop(){
    if(!source)return {};
    int x=std::clamp(int(std::floor(crop.X)),0,int(source->GetWidth())-1);
    int y=std::clamp(int(std::floor(crop.Y)),0,int(source->GetHeight())-1);
    int w=std::clamp(int(std::ceil(crop.X+crop.Width))-x,1,int(source->GetWidth())-x);
    int h=std::clamp(int(std::ceil(crop.Y+crop.Height))-y,1,int(source->GetHeight())-y);
    auto out=std::make_shared<Bitmap>(w,h,PixelFormat32bppPARGB);
    if(out->GetLastStatus()!=Ok)return {};
    Graphics g(out.get());
    g.SetCompositingMode(CompositingModeSourceCopy);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.DrawImage(source.get(),Rect(0,0,w,h),x,y,w,h,UnitPixel);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.TranslateTransform(float(-x),float(-y));
    for(auto& a:annotations){
        Pen pen{Color(a.color),a.width};pen.SetStartCap(LineCapRound);pen.SetEndCap(LineCapRound);
        if(a.tool==PenTool){
            if(a.points.size()==1){SolidBrush b{Color(a.color)};g.FillEllipse(&b,a.points[0].X-a.width/2,a.points[0].Y-a.width/2,a.width,a.width);}
            else for(size_t i=1;i<a.points.size();++i)g.DrawLine(&pen,a.points[i-1],a.points[i]);
        }else if(a.tool==BoxTool && a.points.size()>1){
            float l=std::min(a.points[0].X,a.points[1].X),t=std::min(a.points[0].Y,a.points[1].Y);
            g.DrawRectangle(&pen,l,t,std::fabs(a.points[1].X-a.points[0].X),std::fabs(a.points[1].Y-a.points[0].Y));
        }else if(a.tool==ArrowTool && a.points.size()>1){
            g.DrawLine(&pen,a.points[0],a.points[1]);
            float dx=a.points[1].X-a.points[0].X,dy=a.points[1].Y-a.points[0].Y;
            float len=std::sqrt(dx*dx+dy*dy);
            if(len>2){float head=std::clamp(a.width*4.6f,5.f,60.f),ux=dx/len,uy=dy/len;
                PointF p1(a.points[1].X-ux*head-uy*head*.55f,a.points[1].Y-uy*head+ux*head*.55f);
                PointF p2(a.points[1].X-ux*head+uy*head*.55f,a.points[1].Y-uy*head-ux*head*.55f);
                SolidBrush b{Color(a.color)};PointF pts[]={a.points[1],p1,p2};g.FillPolygon(&b,pts,3);}
        }
    }
    return out;
}
void CopyShot(){
    auto shot=RenderCrop();if(!shot){SetStatus(L"Could not render the image");return;}
    if(content::copyImage(shot)){content::clipboardNotice(L"Screenshot copied to clipboard");close();}
    else SetStatus(L"Could not copy to the clipboard");
}
void SaveShot(){
    auto shot=RenderCrop();if(!shot){SetStatus(L"Could not render the image");return;}
    auto path=content::saveImage(shot);
    if(!path.empty()){content::notice(L"Screenshot saved",path.filename().wstring());close();}
    else SetStatus(L"Could not save the screenshot");
}
void SelectTool(int next){
    cropMode=false;
    if(next==BtnPen)tool=PenTool;else if(next==BtnArrow)tool=ArrowTool;else tool=BoxTool;
    InvalidateRect(window,nullptr,FALSE);
}
void UpdateSelection(PointF image){
    if(!source)return;
    float w=float(source->GetWidth()),h=float(source->GetHeight());
    image.X=std::clamp(image.X,0.f,w);image.Y=std::clamp(image.Y,0.f,h);
    float l=std::min(cropAnchor.X,image.X),t=std::min(cropAnchor.Y,image.Y);
    float r=std::max(cropAnchor.X,image.X),b=std::max(cropAnchor.Y,image.Y);
    float minSize=std::min(S(18),std::min(w,h));
    if(r-l<minSize){if(image.X<cropAnchor.X)l=std::max(0.f,r-minSize);else r=std::min(w,l+minSize);}
    if(b-t<minSize){if(image.Y<cropAnchor.Y)t=std::max(0.f,b-minSize);else b=std::min(h,t+minSize);}
    crop=RectF(l,t,std::max(1.f,r-l),std::max(1.f,b-t));
    InvalidateRect(window,nullptr,FALSE);
}
void AddSketch(PointF image){
    if(tool==PenTool){
        if(sketch.points.empty() || std::hypot(image.X-sketch.points.back().X,image.Y-sketch.points.back().Y)>=1.2f/current.fit)
            sketch.points.push_back(image);
    }else{
        if(sketch.points.size()<2)sketch.points.push_back(image);else sketch.points[1]=image;
    }
    InvalidateRect(window,nullptr,FALSE);
}
void DrawAnnotation(Graphics& g,const Annotation& a,bool transform){
    if(a.points.empty())return;
    Pen pen{Color(a.color),a.width};pen.SetStartCap(LineCapRound);pen.SetEndCap(LineCapRound);
    auto drawCommon=[&]{
        if(a.tool==PenTool){
            if(a.points.size()==1){SolidBrush b{Color(a.color)};g.FillEllipse(&b,a.points[0].X-a.width/2,a.points[0].Y-a.width/2,a.width,a.width);}
            else for(size_t i=1;i<a.points.size();++i)g.DrawLine(&pen,a.points[i-1],a.points[i]);
        }else if(a.tool==BoxTool && a.points.size()>1){
            float l=std::min(a.points[0].X,a.points[1].X),t=std::min(a.points[0].Y,a.points[1].Y);
            g.DrawRectangle(&pen,l,t,std::fabs(a.points[1].X-a.points[0].X),std::fabs(a.points[1].Y-a.points[0].Y));
        }else if(a.tool==ArrowTool && a.points.size()>1){
            g.DrawLine(&pen,a.points[0],a.points[1]);
            float dx=a.points[1].X-a.points[0].X,dy=a.points[1].Y-a.points[0].Y,len=std::sqrt(dx*dx+dy*dy);
            if(len>2){float head=std::clamp(a.width*4.6f,5.f,60.f),ux=dx/len,uy=dy/len;
                PointF p1(a.points[1].X-ux*head-uy*head*.55f,a.points[1].Y-uy*head+ux*head*.55f);
                PointF p2(a.points[1].X-ux*head+uy*head*.55f,a.points[1].Y-uy*head-ux*head*.55f);
                SolidBrush b{Color(a.color)};PointF pts[]={a.points[1],p1,p2};g.FillPolygon(&b,pts,3);}
        }
    };
    if(transform){auto state=g.Save();g.TranslateTransform(current.image.X,current.image.Y);g.ScaleTransform(current.fit,current.fit);
        g.SetClip(RectF(crop.X,crop.Y,crop.Width,crop.Height),CombineModeIntersect);drawCommon();g.Restore(state);}
    else drawCommon();
}
void Paint(){
    if(!window || !source)return;
    PAINTSTRUCT ps{};HDC dc=BeginPaint(window,&ps);
    RECT rc{};GetClientRect(window,&rc);
    int width=std::max(1L,rc.right),height=std::max(1L,rc.bottom);
    BuildHits();
    // Keep the expensive high-quality desktop resample out of the drag loop. The
    // base and frame DIBs are reused until the window or image layout changes. A
    // crop drag becomes two GDI blits plus the overlay instead of a full GDI+
    // resample and buffer allocation for every mouse move.
    bool baseSizeChanged=baseSurface.width!=width || baseSurface.height!=height;
    if(!baseSurface.Ready(width,height) || !frameSurface.Ready(width,height)){EndPaint(window,&ps);return;}
    bool stale=baseSizeChanged || baseSource!=source ||
        baseImage.X!=current.image.X || baseImage.Y!=current.image.Y ||
        baseImage.Width!=current.image.Width || baseImage.Height!=current.image.Height;
    if(stale){
        Graphics bg(baseSurface.dc);
        bg.SetCompositingMode(CompositingModeSourceCopy);
        bg.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        bg.SetPixelOffsetMode(PixelOffsetModeHalf);
        bg.Clear(Color(ink));
        bg.SetCompositingMode(CompositingModeSourceOver);
        bg.DrawImage(source.get(),current.image);
        baseSource=source;baseImage=current.image;
    }
    BitBlt(frameSurface.dc,0,0,width,height,baseSurface.dc,0,0,SRCCOPY);
    {
    Graphics g(frameSurface.dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    for(auto& a:annotations)DrawAnnotation(g,a,true);
    if(drawing)DrawAnnotation(g,sketch,true);
    RectF sc=ScreenCrop();
    SolidBrush veil{Color(125,0,0,0)};
    g.FillRectangle(&veil,RectF(current.image.X,current.image.Y,current.image.Width,std::max(0.f,sc.Y-current.image.Y)));
    g.FillRectangle(&veil,RectF(current.image.X,sc.Y+sc.Height,current.image.Width,std::max(0.f,current.image.Y+current.image.Height-(sc.Y+sc.Height))));
    g.FillRectangle(&veil,RectF(current.image.X,sc.Y,std::max(0.f,sc.X-current.image.X),sc.Height));
    g.FillRectangle(&veil,RectF(sc.X+sc.Width,sc.Y,std::max(0.f,current.image.X+current.image.Width-(sc.X+sc.Width)),sc.Height));
    // Crop frame and the eight handles.
    Pen frame{Color(white),S(1.4f)};g.DrawRectangle(&frame,sc);
    SolidBrush knob{Color(white)};
    for(int i=0;i<8;++i){auto p=HandlePoint(i);float z=S(4);g.FillRectangle(&knob,p.X-z,p.Y-z,z*2,z*2);}
    // Top line.
    Font title(L"Segoe UI",S(15),FontStyleBold,UnitPixel),uiFont(L"Segoe UI",S(11),FontStyleRegular,UnitPixel);
    SolidBrush text{Color(white)},dim{Color(muted)};
    g.DrawString(L"Screenshot",-1,&title,PointF(S(26),S(16)),&text);
    std::wstring hint=cropMode?L"Drag to select or use handles  ·  Esc to cancel":L"Drag inside the crop to annotate  ·  Esc to cancel";
    RectF hintBox(S(26),S(16),width-S(52),S(24));
    StringFormat right;right.SetAlignment(StringAlignmentFar);right.SetLineAlignment(StringAlignmentCenter);
    g.DrawString(hint.c_str(),-1,&uiFont,hintBox,&right,&dim);
    if(GetTickCount64()<statusUntil){
        StringFormat centered;centered.SetAlignment(StringAlignmentCenter);centered.SetLineAlignment(StringAlignmentCenter);
        SolidBrush pill{Color(0xe01d1d1d)};g.FillRectangle(&pill,RectF((width-S(240))/2,S(45),S(240),S(24)));
        g.DrawString(status.c_str(),-1,&uiFont,RectF((width-S(240))/2,S(45),S(240),S(24)),&centered,&text);
    }
    // Toolbar.
    SolidBrush bar{Color(panel)};g.FillRectangle(&bar,current.bar);
    Pen edge{Color(line),1};g.DrawRectangle(&edge,current.bar);
    POINT mouse{};GetCursorPos(&mouse);ScreenToClient(window,&mouse);PointF pointer((float)mouse.x,(float)mouse.y);
    int hot=HitAt(pointer);
    auto label=[&](const wchar_t* value,const RectF& r,unsigned bg,unsigned fg){
        if(bg){SolidBrush brush{Color(bg)};g.FillRectangle(&brush,r);}
        StringFormat centered;centered.SetAlignment(StringAlignmentCenter);centered.SetLineAlignment(StringAlignmentCenter);
        SolidBrush brush{Color(fg)};g.DrawString(value,-1,&uiFont,r,&centered,&brush);
    };
    const RectF* rects[7]{};
    for(auto& h:hits){switch(h.id){
        case BtnCrop:rects[0]=&h.rect;break;case BtnPen:rects[1]=&h.rect;break;case BtnArrow:rects[2]=&h.rect;break;
        case BtnBox:rects[3]=&h.rect;break;case BtnUndo:rects[4]=&h.rect;break;case BtnClear:rects[5]=&h.rect;break;case BtnFull:rects[6]=&h.rect;break;}}
    const wchar_t* names[]={L"Crop",L"Pen",L"Arrow",L"Box",L"Undo",L"Clear",L"Full"};
    const int ids[]={BtnCrop,BtnPen,BtnArrow,BtnBox,BtnUndo,BtnClear,BtnFull};
    const int selectedTools[]={0,PenTool,ArrowTool,BoxTool,0,0,0};
    for(int i=0;i<7;++i)if(rects[i]){
        bool selected=i==0?cropMode:(!cropMode && selectedTools[i]==tool);
        label(names[i],*rects[i],selected?0xff0989ff:(hot==ids[i]?0xff2a2a2a:0),selected?white:(hot==ids[i]?white:0xffd5d5d5));
    }
    for(auto& h:hits)if(h.id>=BtnRed && h.id<=BtnWhite){
        unsigned colors[]={red,yellow,blue,white};unsigned c=colors[h.id-BtnRed];
        if(color==c){Pen ring{Color(white),S(1.5f)};g.DrawEllipse(&ring,h.rect.X+S(4),h.rect.Y+S(6),S(14),S(14));}
        SolidBrush dot{Color(c)};g.FillEllipse(&dot,h.rect.X+S(6),h.rect.Y+S(8),S(10),S(10));
    }
    for(auto& h:hits)if(h.id==BtnCopy||h.id==BtnSave||h.id==BtnCancel){
        const wchar_t* caption=h.id==BtnCopy?L"Copy":h.id==BtnSave?L"Save":L"Cancel";
        bool primary=h.id!=BtnCancel;
        label(caption,h.rect,primary?(hot==h.id?0xffe8e8e8:white):(hot==h.id?0xff2a2a2a:0),
              primary?ink:(hot==h.id?white:0xffd5d5d5));
    }
    }
    BitBlt(dc,0,0,width,height,frameSurface.dc,0,0,SRCCOPY);
    EndPaint(window,&ps);
}
void DoAction(int id){
    switch(id){
    case BtnCrop:cropMode=true;selectingCrop=false;InvalidateRect(window,nullptr,FALSE);break;
    case BtnPen:case BtnArrow:case BtnBox:SelectTool(id);break;
    case BtnUndo:if(!annotations.empty())annotations.pop_back();InvalidateRect(window,nullptr,FALSE);break;
    case BtnClear:annotations.clear();InvalidateRect(window,nullptr,FALSE);break;
    case BtnFull:crop=RectF(0,0,float(source->GetWidth()),float(source->GetHeight()));InvalidateRect(window,nullptr,FALSE);break;
    case BtnRed:color=red;InvalidateRect(window,nullptr,FALSE);break;
    case BtnYellow:color=yellow;InvalidateRect(window,nullptr,FALSE);break;
    case BtnBlue:color=blue;InvalidateRect(window,nullptr,FALSE);break;
    case BtnWhite:color=white;InvalidateRect(window,nullptr,FALSE);break;
    case BtnCopy:CopyShot();break;
    case BtnSave:SaveShot();break;
    case BtnCancel:close();break;
    }
}
LRESULT CALLBACK Proc(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam){
    switch(message){
    case WM_DPICHANGED:case WM_DISPLAYCHANGE:{
        if(!window)break;
        const auto display=MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(info)};
        if(GetMonitorInfoW(display,&info)){
            dpiScale=displayMetrics::scale(display);
            const auto& r=info.rcMonitor;
            SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
            baseSource.reset();BuildHits();InvalidateRect(hwnd,nullptr,FALSE);
        }
        return 0;}
    case WM_PAINT:Paint();return 0;
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEMOVE:{
        PointF p(float(GET_X_LPARAM(lParam)),float(GET_Y_LPARAM(lParam)));
        if(selectingCrop && source)UpdateSelection(ImagePoint(p));
        else if(dragHandle>=0 && source){DragCrop(dragHandle,ImagePoint(p));InvalidateRect(hwnd,nullptr,FALSE);}
        else if(drawing && source){PointF image=ImagePoint(p);image.X=std::clamp(image.X,0.f,float(source->GetWidth()));image.Y=std::clamp(image.Y,0.f,float(source->GetHeight()));AddSketch(image);}
        else InvalidateRect(hwnd,nullptr,FALSE);
        return 0;}
    case WM_LBUTTONDOWN:{
        PointF p(float(GET_X_LPARAM(lParam)),float(GET_Y_LPARAM(lParam)));
        BuildHits();
        if(int id=HitAt(p)){DoAction(id);return 0;}
        if(!source || !current.image.Contains(p))return 0;
        int handle=HandleAt(p);
        if(handle>=0){dragHandle=handle;SetCapture(hwnd);return 0;}
        if(cropMode){
            selectingCrop=true;cropAnchor=ImagePoint(p);cropBefore=crop;
            crop=RectF(cropAnchor.X,cropAnchor.Y,0,0);
            SetCapture(hwnd);InvalidateRect(hwnd,nullptr,FALSE);return 0;
        }
        RectF sc=ScreenCrop();
        if(!sc.Contains(p))return 0;
        drawing=true;sketch=Annotation{};sketch.tool=tool;sketch.color=color;
        sketch.width=std::max(1.6f,S(3.2f)/std::max(current.fit,.01f));
        sketch.points.push_back(ImagePoint(p));
        SetCapture(hwnd);InvalidateRect(hwnd,nullptr,FALSE);return 0;}
    case WM_LBUTTONUP:{
        if(selectingCrop){
            selectingCrop=false;
            float minSize=source?std::min(S(18),std::min(float(source->GetWidth()),float(source->GetHeight()))):0.f;
            if(crop.Width<minSize || crop.Height<minSize)crop=cropBefore;
            if(GetCapture()==hwnd)ReleaseCapture();InvalidateRect(hwnd,nullptr,FALSE);return 0;
        }
        if(dragHandle>=0){dragHandle=-1;if(GetCapture()==hwnd)ReleaseCapture();return 0;}
        if(drawing){
            drawing=false;
            bool keep=sketch.points.size()>1;
            if(keep && sketch.tool!=PenTool){
                auto& a=sketch.points.front();auto& b=sketch.points.back();
                keep=std::hypot(a.X-b.X,a.Y-b.Y)>S(3)/std::max(current.fit,.01f);
            }
            if(keep)annotations.push_back(sketch);
            sketch=Annotation{};if(GetCapture()==hwnd)ReleaseCapture();InvalidateRect(hwnd,nullptr,FALSE);
        }
        return 0;}
    case WM_SETCURSOR:{
        if(LOWORD(lParam)==HTCLIENT){
            POINT p{};GetCursorPos(&p);ScreenToClient(hwnd,&p);
            int handle=HandleAt(PointF(float(p.x),float(p.y)));
            const wchar_t* cursor=handle==0||handle==4?IDC_SIZENWSE:handle==2||handle==6?IDC_SIZENESW:
                                  handle==1||handle==5?IDC_SIZENS:handle==3||handle==7?IDC_SIZEWE:
                                  (cropMode && current.image.Contains(PointF(float(p.x),float(p.y))))?IDC_CROSS:IDC_ARROW;
            SetCursor(LoadCursor(nullptr,cursor));return TRUE;
        }
        break;}
    case WM_KEYDOWN:{
        bool control=GetKeyState(VK_CONTROL)<0;
        if(wParam==VK_ESCAPE)close();
        else if(control && wParam=='C')CopyShot();
        else if(control && wParam=='S')SaveShot();
        else if(control && wParam=='Z' && !annotations.empty()){annotations.pop_back();InvalidateRect(hwnd,nullptr,FALSE);}
        return 0;}
    case WM_CLOSE:close();return 0;
    case WM_DESTROY:window=nullptr;source.reset();baseSurface.Release();frameSurface.Release();baseSource.reset();annotations.clear();hits.clear();return 0;
    }
    return DefWindowProcW(hwnd,message,wParam,lParam);
}
}
void openShot(std::shared_ptr<Bitmap> image,HMONITOR monitor){
    if(!image)return;
    close();
    source=std::move(image);
    crop=RectF(0,0,float(source->GetWidth()),float(source->GetHeight()));
    annotations.clear();sketch=Annotation{};drawing=false;dragHandle=-1;selectingCrop=false;cropMode=true;tool=PenTool;color=red;status.clear();statusUntil=0;
    HINSTANCE instance=GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    if(!GetClassInfoW(instance,L"EdgeIsland.ShotEditor",&cls)){
        cls.style=CS_HREDRAW|CS_VREDRAW;cls.lpfnWndProc=Proc;cls.hInstance=instance;
        cls.hCursor=LoadCursor(nullptr,IDC_ARROW);cls.lpszClassName=L"EdgeIsland.ShotEditor";
        RegisterClassW(&cls);
    }
    if(!monitor){POINT p{};GetCursorPos(&p);monitor=MonitorFromPoint(p,MONITOR_DEFAULTTONEAREST);}
    MONITORINFO info{sizeof(info)};
    if(!GetMonitorInfoW(monitor,&info)){info.rcMonitor={0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};}
    window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,L"EdgeIsland.ShotEditor",L"Edge Island Screenshot",
        WS_POPUP,info.rcMonitor.left,info.rcMonitor.top,info.rcMonitor.right-info.rcMonitor.left,
        info.rcMonitor.bottom-info.rcMonitor.top,nullptr,nullptr,instance,nullptr);
    if(!window){source.reset();return;}
    dpiScale=std::max(.75f,float(GetDpiForWindow(window))/96.f);
    BuildHits();
    ShowWindow(window,SW_SHOW);
    SetWindowPos(window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
    SetForegroundWindow(window);SetFocus(window);
    InvalidateRect(window,nullptr,FALSE);
}
void close(){
    if(window){HWND hwnd=window;window=nullptr;DestroyWindow(hwnd);}
    source.reset();baseSurface.Release();frameSurface.Release();baseSource.reset();annotations.clear();hits.clear();drawing=false;dragHandle=-1;selectingCrop=false;
}
}
