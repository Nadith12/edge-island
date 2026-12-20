#pragma once
#include <algorithm>
#include <cmath>

// Logical pixels and monotonic milliseconds. One clock controls the outline,
// the tab indicator and the coverage of each row, independent of refresh rate.
namespace islandMotion {
constexpr float width=416, handleWidth=120, handleHeight=6;
inline float ramp(float a,float b,float x){
    const float t=std::clamp((x-a)/(b-a),0.f,1.f);
    return t*t*(3-2*t);
}
inline float tabX(int index){return index*22.f+(index==9?4.f:0.f)-101.f;}
struct Pose {
    float w=handleWidth,h=handleHeight,tab{},bow{};
};
struct Transition {
    Pose start{},end{},pose{};
    double began{},duration{};
    float t=1;
    bool closing{},fromPage{},toPage{},samePage{};
    float cardBottom{};

    void begin(Pose origin,Pose target,bool wasPage,bool isPage,bool resize,float card,double now){
        pose=start=origin;end=target;
        closing=target.h<origin.h;
        fromPage=wasPage;toPage=isPage;samePage=resize;cardBottom=card;
        began=now;t=0;
        const float distance=std::max(std::abs(end.h-start.h),.65f*std::abs(end.w-start.w));
        duration=(!toPage?190:fromPage?215:265)+std::min(105.f,distance*.24f);
    }
    void advance(double now){
        t=std::clamp(float((now-began)/duration),0.f,1.f);
        if(t==1){pose=end;return;}
        // Spread at the attached edge first. The lower edge follows with a
        // slight bow, then settles flat. Both endpoints have zero velocity.
        const float u=1-t, u3=u*u*u;
        const float wide=closing?ramp(.22f,1,t):1-u3*u3*u3*(1+9*t);
        const float tall=closing?ramp(.06f,1,t):1-u3*(1+3*t);
        pose.w=std::lerp(start.w,end.w,wide);
        pose.h=std::lerp(start.h,end.h,tall);
        pose.tab=std::lerp(start.tab,end.tab,ramp(0,.75f,t));
        const float pulse=16*t*t*u*u;
        pose.bow=start.bow*(1-ramp(0,.5f,t))+std::min(10.f,std::abs(end.h-start.h)*.035f)*pulse;
    }
    float tabs() const {
        return ramp(238,340,pose.w)*ramp(21,56,pose.h);
    }
    float incoming(float y) const {
        if(t>=1)return 1;
        if(!toPage)return end.h>0?ramp(.35f,.88f,t)*ramp(398,415,pose.w):0;
        if(samePage && y<std::min(start.h,end.h)-8)return ramp(0,.55f,t);
        const float header=tabs()*(fromPage?ramp(0,.52f,t):1.f);
        if(y<18)return header;
        // The player card is one object. Its top, art, controls and bottom
        // enter together only when the real shell has room for all of them.
        const float edge=std::max(cardBottom,y);
        const float depth=std::clamp((edge-20)/(end.h-20),0.f,1.f);
        const float lag=fromPage?.11f:.21f;
        const float timing=ramp(lag+depth*.28f,lag+.32f+depth*.41f,t);
        const float room=pose.h-pose.bow;
        const float needed=std::min(edge+9,end.h-1);
        const float body=timing*ramp(396,415,pose.w)*ramp(needed,std::min(needed+36,end.h),room);
        // Some pages share a full-bleed background with their tabs. Feather
        // the boundary in that artwork, finishing above a discrete card.
        return std::lerp(header,body,ramp(18,cardBottom?21.f:34.f,y));
    }
    float outgoing(float y) const {
        if(t>=1)return 0;
        if(samePage && y<std::min(start.h,end.h)-8)return 1-incoming(y);
        const float depth=std::clamp(y/std::max(1.f,start.h),0.f,1.f);
        const float body=1-ramp(0,(toPage?.36f:.43f)-depth*.21f,t);
        if(fromPage && toPage && y<34)return std::lerp(1-incoming(0),body,ramp(18,34,y));
        return body;
    }
    float lead(float y,float opacity) const {
        // The trailing rows follow the moving edge a little longer than the
        // transport. Keep the header still and settle exactly on its hit grid.
        if(y<20 || samePage || !toPage)return 0;
        return (3+4*ramp(165,350,y))*(1-opacity)*(1-opacity)*ramp(20,24,y);
    }
};
}
