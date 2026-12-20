// Keep the expensive layout, text and artwork on a full-width layer. Only
// the visible shape and the blend between pages change on animation ticks.
void layoutIsland(View& v,float height){
    auto& f=v.frames;
    const SIZE size{LONG(std::ceil(islandOpenWidth*v.scale)),LONG(std::ceil(height*v.scale))};
    v.width=islandOpenWidth;v.height=height;
    f.page.resize(size.cx,size.cy);
    paintSurface(v,size,reinterpret_cast<BYTE*>(f.page.pixels.data()));
    f.hits=v.hits;
    f.dirty=false;
}

void blendIslandRows(View& v){
    auto& f=v.frames;
    const auto& motion=f.motion;
    const int width=int(std::ceil(islandOpenWidth*v.scale));
    const int height=std::max(1,int(std::ceil(v.height*v.scale)));
    f.blend.resize(width,height);
    for(int y=0;y<height;++y){
        const float logical=(y+.5f)/v.scale;
        const Ink* before=f.previous.row(y);
        const float alpha=motion.incoming(logical);
        const float shift=motion.lead(logical,alpha)*v.scale;
        const int source=y+int(shift);
        const Ink* after=f.page.row(source);
        const Ink* below=f.page.row(source+1);
        Ink* dst=f.blend.pixels.data()+size_t(y)*width;
        const int a=before?int(motion.outgoing(logical)*256+.5f):0;
        const int b=after?std::min(256-a,int(alpha*256+.5f)):0;
        if(a==256 || b==256){std::copy_n(a==256?before:after,width,dst);continue;}
        if(!a && !b){std::fill_n(dst,width,shellBackground);continue;}
        // Opaque content over the black base. Weight red and blue together.
        constexpr Ink rb=0x00ff00ff,green=0x0000ff00;
        const int sub=below?int((shift-int(shift))*b+.5f):0;
        const Ink greenBase=(shellBackground&green)*(256-a-b)+0x00008000;
        const Ink rbBase=(shellBackground&rb)*(256-a-b)+0x00800080;
        for(int x=0;x<width;++x){
            const Ink p=a?before[x]:0, q=b?after[x]:0, r=sub?below[x]:0;
            dst[x]=0xff000000 | ((((p&rb)*a+(q&rb)*(b-sub)+(r&rb)*sub+rbBase)>>8)&rb)
                              | ((((p&green)*a+(q&green)*(b-sub)+(r&green)*sub+greenBase)>>8)&green);
        }
    }
}

// A request can arrive mid-flight. Start from the last presented geometry
// and composite, so it never flashes the old or the new page at full size.
bool prepareIslandFrame(View& v,double now){
    auto& f=v.frames;
    auto& motion=f.motion;
    if(f.scale!=v.scale){
        f={};f.scale=v.scale;f.pending=v.started!=0;
    }
    const bool banner=bannerShown(v);
    const float target=now && !f.pending?motion.end.h:
                       v.goal?fullHeight()+(banner?60.f:0.f):banner?69.f:0.f;
    const bool resize=f.tab==v.pageIndex && motion.end.h!=target && v.goal;
    const islandMotion::Pose end{target?islandOpenWidth:islandHintWidth,target,islandMotion::tabX(v.pageIndex)};
    if(f.pending || resize || (v.started && motion.end.h!=target)){
        const bool hadPage=f.tab>=0 && !f.page.pixels.empty();
        const auto origin=f.page.pixels.empty() && f.blend.pixels.empty()
            ?islandMotion::Pose{islandHintWidth,islandHintHeight,end.tab}:motion.pose;
        f.previous=f.blend.pixels.empty()?std::move(f.page):std::move(f.blend);
        f.page={};f.hits.clear();v.hits.clear();
        const bool samePage=resize && !f.pending && motion.t==1;
        f.pending=false;
        if(target)layoutIsland(v,target);
        const float card=page==Page::Network?music::ui::CardY+music::ui::CardH+1:0;
        motion.begin(origin,end,hadPage,v.goal!=0,samePage,card,now?now:frameTime());
        v.from=v.progress;
        v.started=1;
        v.nextFrame=motion.began+v.frameMs;
    }else if(v.started){
        if(now)motion.advance(now);
        else{
            // Coalesce background updates until the transition settles.
            // Interactive drags still get immediate visual feedback.
            f.dirty=true;
            if(!v.pressed)return false;
        }
        if(motion.t>=1){
            v.started=0;v.reveal=false;
            f.previous={};f.blend={};
            syncElapsed();updateCardTimer();
        }
        if(target && f.dirty && (!v.started || v.pressed))layoutIsland(v,target);
    }else{
        motion.pose=motion.end=end;motion.t=1;
        if(target)layoutIsland(v,target);
    }
    f.tab=v.goal?v.pageIndex:-1;
    v.width=motion.pose.w;v.height=motion.pose.h;
    v.progress=v.started?std::lerp(v.from,v.goal,motion.t):v.goal;
    if(!v.started){v.hits=f.hits;return true;}
    blendIslandRows(v);
    v.hits.clear();
    const float offset=(v.width-islandOpenWidth)*.5f;
    for(auto hit:f.hits){
        const bool tab=hit.action>=TabFirst && hit.action<TabFirst+int(Page::Count);
        const auto& r=hit.rect;
        if(tab ? motion.tabs()<.9f : motion.incoming(r.GetBottom())<.90f)continue;
        if(r.GetBottom()>v.height || r.X+offset<0 || r.GetRight()+offset>v.width)continue;
        hit.rect.X+=offset;
        v.hits.push_back(hit);
    }
    return true;
}

void paintIslandFrame(View& v,SIZE size,BYTE* pixels){
    auto& f=v.frames;
    const auto& pose=f.motion.pose;
    auto& layer=v.started?f.blend:f.page;
    const float s=v.scale;
    const int left=layer.stride/2-size.cx/2;
    // Match the displayed centre even on frames with an odd pixel width.
    const float mid=float(size.cx/2), x=mid-v.width*s*.5f, right=mid+v.width*s*.5f;
    const float bottom=std::max(.5f,v.height*s-s);
    const float neck=std::min(8*s,bottom*.30f);
    const float bow=std::min(pose.bow*s,bottom*.16f);
    const float r=std::min(34*s+bow*.45f,bottom*.45f);
    const float l=x+neck, b=bottom-bow, h=right-neck;
    GraphicsPath path;
    path.AddBezier(x,0.f,x+.63f*neck,0.f,l,.25f*neck,l,neck);
    path.AddLine(l,neck,l,b-r);
    const float bend=bow*r/std::max(1.f,mid-l-r);
    path.AddBezier(l,b-r,l,b-r*.43f,l+r*.43f,b-bend,l+r,b);
    path.AddBezier(l+r,b,mid-.12f*(h-l),bottom+bow*.33f,mid+.12f*(h-l),bottom+bow*.33f,h-r,b);
    path.AddBezier(h-r,b,h-r*.43f,b-bend,h,b-r*.43f,h,b-r);
    path.AddLine(h,b-r,h,neck);
    path.AddBezier(h,neck,h,.25f*neck,right-.63f*neck,0.f,right,0.f);
    path.CloseFigure();
    {
        Bitmap image(size.cx,size.cy,size.cx*4,PixelFormat32bppPARGB,pixels);
        Graphics g(&image);g.Clear(Color(0));g.SetPageUnit(UnitPixel);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);g.SetSmoothingMode(SmoothingModeAntiAlias);
        SolidBrush brush{Color(shellBackground)};g.FillPath(&brush,&path);
        Pen pen(Color(line),s);g.DrawPath(&pen,&path);
    }
    // Keep the antialiased outer rim intact. A 1:1 pixel copy inside the
    // mask avoids texture resampling and keeps glyphs fixed on the pixel grid.
    for(int y=0;y<size.cy;++y){
        const Ink* src=layer.row(y)+left;
        Ink* dst=reinterpret_cast<Ink*>(pixels)+y*size.cx;
        for(int i=0;i<size.cx;++i)if(dst[i]==shellBackground)dst[i]=src[i];
    }
    const float alpha=v.started?f.motion.tabs()*(f.motion.toPage?1.f:f.motion.outgoing(0)):float(v.goal);
    const float handle=v.reveal && v.started && !f.motion.fromPage && f.motion.toPage
        ?1-islandMotion::ramp(0,.16f,f.motion.t):0;
    if(alpha>0 || handle>0){
        Bitmap image(size.cx,size.cy,size.cx*4,PixelFormat32bppPARGB,pixels);
        Graphics g(&image);g.SetPageUnit(UnitPixel);g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        Canvas c{g};
        if(handle>0)c.box(mid-28*s,0,56*s,2*s,s,0x006e6e73u|(Ink(handle*255)<<24));
        if(alpha>0)c.box(mid+(pose.tab-2)*s,16*s,4*s,2*s,s,(white&0xffffffu)|(Ink(alpha*255)<<24));
    }
}
