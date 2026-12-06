#pragma once
#include "paint.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <windows.h>

using namespace Gdiplus;

// Horizontal geometry for the dock's right-hand system cluster. The visible
// space between two adjacent contents is DockGap; every hit box grows by
// DockHitPad around its content, so hit boxes stay DockGap - 2*DockHitPad
// apart instead of touching or stealing a neighbour's pixels.
namespace docklayout {
constexpr float DockGap=12.f;
constexpr float DockHitPad=4.f;
constexpr float DockHitGap=DockGap-2.f*DockHitPad;
static_assert(DockHitGap>0.f,"DockGap must exceed the two hit paddings");
constexpr float DockRightMargin=10.f;
constexpr float DockTextSlack=2.f;
constexpr float MusicArt=28.f;
constexpr float MusicPlay=13.f;
constexpr float TrayIcon=22.f;
constexpr float QuickIcon=20.f;
constexpr float QuickInner=2.f;
constexpr float BellIcon=24.f;
constexpr float DesktopMark=1.f;

struct Span { float x{},w{}; float right() const { return x+w; } float center() const { return x+w*.5f; } };
struct Metrics { float timeWidth{},dateWidth{},clockWidth{}; };

inline float textWidth(const std::wstring& text,float size,bool bold){
    return std::ceil(text::measure(text,size,bold));
}

inline Metrics measure(const std::wstring& time,const std::wstring& date){
    Metrics m;
    m.timeWidth=textWidth(time,13.f,true);
    m.dateWidth=textWidth(date,11.f,false);
    m.clockWidth=std::max(m.timeWidth,m.dateWidth)+DockTextSlack;
    return m;
}

struct Parts {
    float music{},play{},tray{},quick{},clock{},bell{},desktop{};
};
inline Parts parts(const Metrics& m){
    return {MusicArt+2*DockHitPad,MusicPlay+2*DockHitPad,TrayIcon+2*DockHitPad,
            3*QuickIcon+2*QuickInner+2*DockHitPad,m.clockWidth+2*DockHitPad,
            BellIcon+2*DockHitPad,DesktopMark+2*DockHitPad};
}
inline float systemSpan(const Metrics& m){
    auto p=parts(m);
    return (DockGap-DockHitPad)+p.music+p.play
        +DockHitGap+p.tray
        +DockHitGap+p.quick
        +DockHitGap+p.clock
        +DockHitGap+p.bell
        +DockHitGap+p.desktop
        +DockRightMargin;
}

struct Layout {
    float separatorX{},span{};
    Span music{},play{},tray{},quick{},clock{},bell{},desktop{};
    Span musicContent{},playContent{},trayContent{},quickContent{},clockContent{},bellContent{},desktopContent{};
    std::array<Span,3> quickIcons{};
};

inline Span contentOf(const Span& hit,float contentWidth){
    return {hit.x+DockHitPad,contentWidth};
}

inline Layout layout(float width,const Metrics& m){
    Layout l;
    auto p=parts(m);
    l.span=systemSpan(m);
    l.separatorX=width-l.span;
    float x=l.separatorX+(DockGap-DockHitPad);
    l.music={x,p.music}; x=l.music.right();
    l.play={x,p.play}; x=l.play.right()+DockHitGap;
    l.tray={x,p.tray}; x=l.tray.right()+DockHitGap;
    l.quick={x,p.quick}; x=l.quick.right()+DockHitGap;
    l.clock={x,p.clock}; x=l.clock.right()+DockHitGap;
    l.bell={x,p.bell}; x=l.bell.right()+DockHitGap;
    l.desktop={x,p.desktop};
    l.musicContent=contentOf(l.music,MusicArt);
    l.playContent=contentOf(l.play,MusicPlay);
    l.trayContent=contentOf(l.tray,TrayIcon);
    l.quickContent=contentOf(l.quick,3*QuickIcon+2*QuickInner);
    l.clockContent=contentOf(l.clock,m.clockWidth);
    l.bellContent=contentOf(l.bell,BellIcon);
    l.desktopContent=contentOf(l.desktop,DesktopMark);
    for(int i=0;i<3;++i)
        l.quickIcons[i]={l.quickContent.x+i*(QuickIcon+QuickInner),QuickIcon};
    return l;
}

// Center inside a monitor's work area, but never let the dock's bitmap leave
// that area on a narrower secondary display or behind a display cutout inset.
inline int leftFor(int widthPx,const RECT& work){
    int centered=work.left+(work.right-work.left-widthPx)/2;
    return std::clamp(centered,int(work.left),std::max(int(work.left),int(work.right-widthPx)));
}
}
