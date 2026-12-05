#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <map>
#include <memory>

namespace paint {
using namespace Gdiplus;
using Ink = unsigned;
constexpr Ink black=0xff0b0b0b, tile=0xff1d1d1d, line=0xff303030, white=0xfff0ede7, muted=0xffb1b1b5, blue=0xff192f46, accent=0xff0989ff;
inline std::map<unsigned,std::unique_ptr<Font>> fonts;
inline void roundPath(GraphicsPath& p, float x,float y,float w,float h,float r) {
    float d = std::min({r*2,w,h}); if (d<=0) return;
    p.AddArc(x,y,d,d,180,90); p.AddArc(x+w-d,y,d,d,270,90);
    p.AddArc(x+w-d,y+h-d,d,d,0,90); p.AddArc(x,y+h-d,d,d,90,90); p.CloseFigure();
}
struct Canvas {
    Graphics& g;
    void box(float x,float y,float w,float h,float r,Ink color) {
        if(w<=0 || h<=0) return;
        SolidBrush b{Color(color)}; GraphicsPath p;
        if (r>0) {roundPath(p,x,y,w,h,r); g.FillPath(&b,&p);} else g.FillRectangle(&b,x,y,w,h);
    }
    void stroke(float x,float y,float x2,float y2,Ink color,float width=1) {
        Pen p(Color(color),width); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound); g.DrawLine(&p,x,y,x2,y2);
    }
    void text(std::wstring const& s,float x,float y,float w,float h,float size,Ink color=white,
              bool bold=false,bool centered=false,const wchar_t* family=L"Segoe UI") {
        unsigned key=unsigned(std::lround(size*100))*4+(bold?1:0)+(wcscmp(family,L"Segoe UI")==0?0:2);
        auto& font=fonts[key];
        if(!font) font=std::make_unique<Font>(family,size,bold ? FontStyleBold : FontStyleRegular,UnitPixel);
        SolidBrush brush{Color(color)}; StringFormat fmt(StringFormat::GenericTypographic());
        fmt.SetFormatFlags(StringFormatFlagsNoWrap); fmt.SetTrimming(StringTrimmingEllipsisCharacter);
        fmt.SetLineAlignment(StringAlignmentCenter); if(centered) fmt.SetAlignment(StringAlignmentCenter);
        g.DrawString(s.c_str(),int(s.size()),font.get(),RectF(x,y,w,h),&fmt,&brush);
    }
    void glyph(wchar_t ch,float x,float y,float w,float h,float size,Ink color=white) {
        text(std::wstring(1,ch),x,y,w,h,size,color,false,true,L"Segoe MDL2 Assets");
    }
};
}
