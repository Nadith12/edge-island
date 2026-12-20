#pragma once
#include <windows.h>
#include <gdiplus.h>
#include "text.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

namespace paint {
using namespace Gdiplus;
using Ink = unsigned;
constexpr Ink shellBackground=0xff080808, tile=0xff171717, hover=0xff242424;
constexpr Ink black=0xff0b0b0b, line=0xff303030, white=0xfff0ede7, muted=0xffb1b1b5, blue=0xff192f46, accent=0xff0989ff;
namespace menu {
constexpr Ink background=0xff1e1e1e, highlight=0xff343434, border=0xff414141;
constexpr Ink foreground=0xfff5f5f5, secondary=0xffb9b9b9, disabled=0xff939393;
constexpr float rowHeight=32.f, radius=6.f, fontSize=13.5f;
}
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
        ::text::draw(g,s,x,y,w,h,size,color,bold,centered,family);
    }
    void glyph(wchar_t ch,float x,float y,float w,float h,float size,Ink color=white) {
        text(std::wstring(1,ch),x,y,w,h,size,color,false,true,L"Segoe MDL2 Assets");
    }
};
}
