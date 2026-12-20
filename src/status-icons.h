#pragma once
#include "paint.h"
#include "system.h"

namespace statusIcons {
using paint::Canvas;
using paint::Ink;

inline wchar_t speaker(int volume,bool muted){
    if(muted || volume<0)return 0xe74f;
    return volume==0?0xe992:volume<=33?0xe993:volume<=66?0xe994:0xe995;
}
inline bool noBattery(const SYSTEM_POWER_STATUS& b){
    return b.BatteryFlag!=255 && (b.BatteryFlag & 128);
}
inline bool charging(const SYSTEM_POWER_STATUS& b){
    return !noBattery(b) && b.BatteryFlag!=255 && (b.BatteryFlag & 8);
}
inline int percent(const SYSTEM_POWER_STATUS& b){
    return noBattery(b) || b.BatteryLifePercent>100?-1:b.BatteryLifePercent;
}
inline const wchar_t* powerLabel(const SYSTEM_POWER_STATUS& b){
    if(noBattery(b))return L"AC power";
    if(charging(b))return L"Charging";
    if(b.ACLineStatus==1)return L"Plugged in";
    if(b.ACLineStatus==0)return L"On battery";
    return L"Unknown";
}
inline void battery(Canvas& c,const SYSTEM_POWER_STATUS& b,float x,float y,Ink ink,Ink background){
    using namespace Gdiplus;
    if(noBattery(b)){
        // A mains-powered desktop has a plug, never a fictitious full battery.
        for(float dx:{-2.5f,2.5f})c.stroke(x+dx,y-6,x+dx,y-2,ink,1.55f);
        c.box(x-5,y-2.5f,10,6,2.3f,ink);
        c.stroke(x,y+2,x,y+6,ink,1.65f);
        return;
    }
    const int level=percent(b);
    if(level<0){c.glyph(0xe996,x-10,y-11,20,22,15,ink);return;}
    const Ink alpha=ink&0xff000000;
    const Ink fill=charging(b)?alpha|0x5cdd99:b.ACLineStatus==1?ink:
                   level<=10?alpha|0xff6962:level<=20?alpha|0xffbf56:ink;
    GraphicsPath outline;
    paint::roundPath(outline,x-8,y-4,14.5f,8,1.8f);
    Pen border(Color(level<=20?fill:ink),1.15f);
    c.g.DrawPath(&border,&outline);
    c.box(x+7.7f,y-1.8f,1.4f,3.6f,.7f,ink);
    c.box(x-6.6f,y-2.6f,11.7f*level/100.f,5.2f,.6f,fill);
    if(charging(b)){
        PointF bolt[]={{x+.45f,y-5},{x-4,y+.7f},{x-1.25f,y+.7f},{x-2,y+5},{x+2.8f,y-.9f},{x,y-.9f}};
        Pen edge(Color(background),1.65f);
        edge.SetLineJoin(LineJoinRound);
        c.g.DrawPolygon(&edge,bolt,6);
        SolidBrush light{Color(ink)};
        c.g.FillPolygon(&light,bolt,6);
    }
}
inline void network(Canvas& c,const Indicators& status,float x,float y,Ink ink){
    using namespace Gdiplus;
    wchar_t icon=0xe774;
    switch(status.connection){
    case ConnectionKind::Ethernet:icon=0xe839;break;
    case ConnectionKind::Offline:icon=0xf384;break;
    case ConnectionKind::Cellular:
        if(status.signalBars<0){icon=0xe870;break;}
        for(int i=0;i<5;++i){
            const Ink shade=i<status.signalBars?ink:((ink&0xffffff)|(((ink>>24)/4)<<24));
            const float height=2.5f+i*2.5f;
            c.box(x-7.1f+i*3.f,y+6-height,2.2f,height,.45f,shade);
        }
        return;
    case ConnectionKind::Wifi:
        if(status.signalBars<0){icon=0xe701;break;}
        // Match Windows' zero-to-five strength reading, keeping the silhouette
        // recognizable even when only the centre point is lit.
        for(int i=0;i<5;++i){
            const Ink shade=i<status.signalBars?ink:((ink&0xffffff)|(((ink>>24)/4)<<24));
            if(!i){c.box(x-1.15f,y+3.95f,2.3f,2.3f,1.15f,shade);continue;}
            const float radius=1.1f+2.35f*i;
            Pen pen(Color(shade),1.38f);
            pen.SetStartCap(LineCapRound);pen.SetEndCap(LineCapRound);
            c.g.DrawArc(&pen,x-radius,y+5-radius,radius*2,radius*2,222.f,96.f);
        }
        return;
    default:break;
    }
    c.glyph(icon,x-10,y-11,20,22,15,ink);
    if(status.connection==ConnectionKind::Limited || status.connection==ConnectionKind::Unknown){
        c.box(x+1,y-1,8,9,3,(ink&0xff000000)|(paint::shellBackground&0xffffff));
        c.text(status.connection==ConnectionKind::Limited?L"!":L"?",x+1,y-2,8,11,9,ink,true,true);
    }
}
}
