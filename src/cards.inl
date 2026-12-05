// Included next to the dock's shared Canvas and hit-testing code.
enum class Page { Music,Network,Notices,Shelf,Clips,Widgets,Controls,Capture,Calls,Settings,Count };
Page page=Page::Music;
constexpr int TabFirst=3000;
enum CardAction { Palette=4000, MusicVolume, NoticeClear, NoticeAccess, NoticeBack, NoticeForward,
    ShelfAdd,ShelfBack,ShelfForward,ShelfCopy,ShelfRemove,ShelfDrag,
    FilterAll,FilterImage,FilterFiles,FilterText,ClipClear,ClipBack,ClipForward,ClipLayout,
    ClipPick0,ClipPick1,ClipPick2,TimerToggle,TimerLess,TimerMore,WeatherEdit,
    CaptureFull,CaptureSnip,CaptureRecord,
    SelectSpeaker,SelectMic,SpeakerTest,MicTest,MicMute,CameraCheck,
    NightToggle,FocusToggle,BatteryInfo,NetRefresh,SlotFirst=4100 };
constexpr UINT_PTR CardPulse=21,FocusEnd=22,ClipRetry=23;
int shelfIndex{},noticeOffset{},filterIndex{},clipOffset{},palette{},minutes=25;
bool clipList{},breakTime{},typingCity{},modalCard{},startingDrag{};
int timerSeconds=25*60;ULONGLONG deadline{},lastStats{},lastWeather{};
HWND nightWindow{};
std::wstring city,draftCity,feedback;
ULONGLONG messageUntil{};
instruments::Stats stats;
instruments::Calls devices;
std::array<std::wstring,6> slots{};
POINT pressPoint{};
void syncElapsed();
void applyPreference(int);
void cardFeedback(std::wstring s){feedback=std::move(s);messageUntil=GetTickCount64()+2600;SetTimer(island.hwnd,CardPulse,500,nullptr);render(island);}
void readCardPreferences(){
    wchar_t buf[32768];GetPrivateProfileStringW(L"Widgets",L"City",L"",buf,256,ini.c_str());city=buf;
    palette=GetPrivateProfileIntW(L"Music",L"Palette",0,ini.c_str())%4;
    for(int i=0;i<6;++i){GetPrivateProfileStringW(L"Shortcuts",std::to_wstring(i).c_str(),L"",buf,32768,ini.c_str());slots[i]=buf;}
}
void saveCardValue(const wchar_t* section,const std::wstring& key,const std::wstring& value){
    std::error_code ec;std::filesystem::create_directories(std::filesystem::path(ini).parent_path(),ec);
    WritePrivateProfileStringW(section,key.c_str(),value.c_str(),ini.c_str());
}
void updateCardTimer(){
    bool active=island.goal==1 && !fullscreen;
    bool visibleTick=active && (page==Page::Widgets || page==Page::Network || page==Page::Calls);
    if(visibleTick || content::recording() || GetTickCount64()<messageUntil)
        SetTimer(island.hwnd,CardPulse,active && page==Page::Calls && devices.testing?150:1000,nullptr);
    else KillTimer(island.hwnd,CardPulse);
    if(!active || (page!=Page::Widgets && page!=Page::Network))instruments::idleStats();
}
void weatherRefresh(){if(!city.empty()){lastWeather=GetTickCount64();instruments::fetchWeather(island.hwnd,city);}}
void selectPage(Page next){
    if(page==Page::Calls && next!=page)instruments::clearCamera();
    if(typingCity)SetWindowLongPtrW(island.hwnd,GWL_EXSTYLE,GetWindowLongPtrW(island.hwnd,GWL_EXSTYLE)|WS_EX_NOACTIVATE);
    typingCity=false;page=next;controlsTab=page==Page::Controls;
    dismiss();animate(island,1);feedback.clear();messageUntil=0;
    if(page==Page::Controls || page==Page::Music)sendCommand(Command::Controls);
    if(page==Page::Calls){instruments::enumerateAudio();devices=instruments::calls();}
    if(page==Page::Widgets || page==Page::Network){stats=instruments::sample(page==Page::Widgets);lastStats=GetTickCount64();}
    if(page==Page::Widgets && !city.empty() && (!lastWeather || GetTickCount64()-lastWeather>1800000))weatherRefresh();
    if(page==Page::Notices)noticeOffset=0;
    syncElapsed();updateCardTimer();render(island);
}
float fullHeight(){
    switch(page){
    case Page::Notices:return 231;
    case Page::Music:return 166;
    case Page::Shelf:return 155;
    case Page::Clips:return 195;
    case Page::Widgets:return 185;
    case Page::Controls:return 201;
    case Page::Capture:return 154;
    case Page::Calls:return instruments::cameraImage()?250.f:176.f;
    case Page::Settings:return 241;
    default:return 154;
    }
}
std::wstring speed(double n){if(n<1024)return std::to_wstring(int(n))+L" B/s";if(n<1048576)return std::to_wstring(int(n/1024))+L" KB/s";return std::to_wstring(int(n/1048576))+L" MB/s";}
int remaining(){auto now=GetTickCount64();return deadline?int((std::max(deadline,now)-now+999)/1000):timerSeconds;}
void toggleTimer(){
    if(deadline){timerSeconds=remaining();deadline=0;KillTimer(dock.hwnd,FocusEnd);}
    else{if(timerSeconds<=0)timerSeconds=60*(breakTime?5:minutes);deadline=GetTickCount64()+timerSeconds*1000ull;SetTimer(dock.hwnd,FocusEnd,timerSeconds*1000,nullptr);}
}
void tint(){
    if(nightWindow){DestroyWindow(nightWindow);nightWindow=nullptr;return;}
    static HBRUSH amber=CreateSolidBrush(RGB(253,150,48));WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=instance;wc.hbrBackground=amber;wc.lpszClassName=L"EdgeIsland.WarmTint";RegisterClassW(&wc);
    nightWindow=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_TOPMOST,wc.lpszClassName,L"",WS_POPUP,
        GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),GetSystemMetrics(SM_CXVIRTUALSCREEN),GetSystemMetrics(SM_CYVIRTUALSCREEN),nullptr,nullptr,instance,nullptr);
    if(nightWindow){SetLayeredWindowAttributes(nightWindow,0,36,LWA_ALPHA);ShowWindow(nightWindow,SW_SHOWNOACTIVATE);SetWindowPos(island.hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);}
}
std::vector<int> filteredClips(){
    std::vector<int> ids;for(int i=0;i<int(content::clips.size());++i){auto k=content::clips[i].kind;
        if(!filterIndex || (filterIndex==1 && k==content::Kind::Image) || (filterIndex==2 && k==content::Kind::Files) || (filterIndex==3 && k==content::Kind::Text))ids.push_back(i);}
    return ids;
}
void dashed(Canvas& c,float x,float y,float w,float h,float radius){
    GraphicsPath path;roundPath(path,x,y,w,h,radius);Pen pen(Color(0xff555258),1);pen.SetDashStyle(DashStyleDash);c.g.DrawPath(&pen,&path);
}
Ink musicInk(){constexpr Ink colors[]={white,0xffcba8ff,0xffa1dbba,0xff9ac8ff};return colors[palette%4];}
void drawCard(Canvas& c){
    auto& v=island;float dx=(v.width-400)/2;
    auto save=c.g.Save();c.g.TranslateTransform(dx,0);
    auto hit=[&](int id,float x,float y,float w,float h){v.hit(id,x+dx,y,w,h);};
    auto button=[&](int id,std::wstring s,float x,float y,float w,float h,bool light=false){
        c.box(x,y,w,h,std::min(11.f,h/2),light?white:tile);c.text(s,x+2,y,w-4,h,11,light?black:white,false,true);hit(id,x,y,w,h);
    };
    auto icon=[&](int id,wchar_t glyph,float x,float y,float w,float h,int size=15,Ink color=white){
        c.glyph(glyph,x,y,w,h,float(size),color);hit(id,x,y,w,h);
    };
    switch(page){
    case Page::Music:{
        auto& m=state.media;drawCover(c,25,36,65);
        c.text(m.active?m.title:L"No media playing",109,39,144,25,16,white,true);
        c.text(m.active?m.artist:L"Waiting for a player",109,65,144,21,13,0xffded9d5);
        c.box(77,86,23,23,7,tile);if(sourceIcon)c.g.DrawImage(sourceIcon.get(),81,89,17,17);else c.glyph(0xe8d6,78,86,22,22,12,muted);
        auto triangle=[&](float x,float y,float size,bool reverse){float d=reverse?-size:size;PointF pts[]={{x,y-size*.65f},{x+d,y},{x,y+size*.65f}};SolidBrush b{Color(white)};c.g.FillPolygon(&b,pts,3);};
        triangle(268,66,8,true);triangle(276,66,8,true);hit(Previous,250,45,39,42);
        if(m.playing){c.box(302,54,6,23,1,white);c.box(313,54,6,23,1,white);}else triangle(302,66,18,false);hit(Toggle,290,43,45,47);
        triangle(348,66,8,false);triangle(356,66,8,false);hit(Next,339,45,37,42);
        auto dur=std::max(0.,m.duration),pos=std::clamp(m.position+(m.playing?double(GetTickCount64()-m.updated)/1000*m.rate:0),0.,dur);
        float end=24+(dur?float(pos/dur)*352:0);c.box(24,122,352,3,1.5f,backdrop?0x65ffffff:line);c.box(24,122,end-24,3,1.5f,musicInk());c.box(end-2,119,4,9,2,musicInk());hit(Seek,24,113,352,20);
        c.text(elapsed(pos),24,139,65,19,11,muted);c.text(L"−"+elapsed(dur-pos),322,139,58,19,11,muted,false,true);
        c.glyph(0xe767,140,138,22,20,13,muted);c.box(165,147,80,3,1.5f,line);c.box(165,147,80*std::max(0,state.controls.volume)/100.f,3,1.5f,white);hit(MusicVolume,164,136,83,24);
        c.box(362,3,24,21,9,tile);icon(Palette,0xe790,362,3,24,21,13);
        break;}
    case Page::Notices:{
        int total=int(content::notices.size());noticeOffset=std::clamp(noticeOffset,0,std::max(0,total-3));
        for(int i=0;i<3 && i+noticeOffset<total;++i){auto& n=content::notices[i+noticeOffset];float y=29.f+i*51;
            c.box(16,y,368,45,14,tile);c.box(24,y+7,29,29,9,line);if(n.logo)c.g.DrawImage(n.logo.get(),26.f,y+9,25.f,25.f);else c.glyph(0xea8f,24,y+7,29,29,14);
            c.text(n.title,62,y+2,254,21,13,white,true);c.text(n.detail,62,y+21,302,18,11.5f,muted);
            auto minutesAgo=(GetTickCount64()-n.when)/60000;c.text(minutesAgo?std::to_wstring(minutesAgo)+L"m":L"now",339,y+3,34,17,10,muted,false,true);}
        if(!total){c.glyph(0xea8f,165,65,70,45,24,muted);c.text(L"No notices yet",40,112,320,22,13,muted,false,true);}
        if(total>3){icon(NoticeBack,0xe70e,48,201,25,24,12);icon(NoticeForward,0xe70d,74,201,25,24,12);}
        c.text(std::to_wstring(total)+L" notices",127,201,95,22,11,muted,false,true);c.text(L"Clear all",216,201,60,22,11,muted);hit(NoticeClear,210,198,76,27);break;}
    case Page::Shelf:{
        c.text(L"Shelf",20,24,120,24,14,white,true);icon(ShelfAdd,0xe896,352,24,30,26);
        dashed(c,20,58,360,80,17);
        if(content::shelf.empty()){c.glyph(0xe8b7,31,63,104,62,38,line);c.glyph(0xe896,139,70,25,25,15,muted);
            c.text(L"Drop files here",144,92,220,20,13,white,true);c.text(L"They wait here until you need them",144,112,224,17,11,muted);hit(ShelfAdd,20,58,360,80);}
        else{shelfIndex=std::clamp(shelfIndex,0,int(content::shelf.size())-1);auto& f=content::shelf[shelfIndex];
            c.glyph(0xe8a5,26,68,45,45,27);c.text(f.filename().wstring(),78,68,230,25,14,white,true);c.text(L"Drag out · "+std::to_wstring(shelfIndex+1)+L" / "+std::to_wstring(content::shelf.size()),78,95,192,20,11,muted);
            hit(ShelfDrag,22,60,240,72);icon(ShelfCopy,0xe8c8,265,76,28,32);icon(ShelfRemove,0xe74d,294,76,27,32);icon(ShelfBack,0xe76b,325,76,24,32);icon(ShelfForward,0xe76c,350,76,25,32);}
        break;}
    case Page::Clips:{
        const wchar_t* names[]={L"All",L"Images",L"Files",L"Snippets"};float x=17;
        for(int i=0;i<4;++i){float w=std::array<float,4>{32,55,43,61}[i];button(FilterAll+i,names[i],x,26,w,22,i==filterIndex);x+=w+4;}
        c.text(L"Clear",309,26,39,22,12,white,false,true);hit(ClipClear,304,24,50,26);icon(ClipLayout,0xf0e2,353,25,30,24,14);
        auto ids=filteredClips();clipOffset=std::clamp(clipOffset,0,std::max(0,int(ids.size())-1));
        if(ids.empty()){c.glyph(0xe77f,173,68,54,35,24,muted);c.text(L"Copied items appear here",30,110,340,22,13,muted,false,true);}
        for(int i=0;i<3 && i+clipOffset<int(ids.size());++i){auto& item=content::clips[ids[i+clipOffset]];float xx=clipList?17.f:17.f+i*122,yy=clipList?56.f+i*38:56.f;
            float cw=clipList?366.f:114.f,ch=clipList?34.f:124.f;c.box(xx,yy,cw,ch,13,tile);
            auto label=item.kind==content::Kind::Image?L"▧  Image":item.kind==content::Kind::Files?L"▱  Files":L"≡  Snippet";
            c.text(label,xx+7,yy+1,85,20,11,0xff64cd7d,true);
            if(!clipList)c.text(GetTickCount64()-item.when<60000?L"now":std::to_wstring((GetTickCount64()-item.when)/60000)+L"m",xx+cw-38,yy+1,32,20,10,muted,false,true);if(clipList)c.text(item.title,xx+90,yy+4,255,24,12);
            else if(item.image){auto iw=item.image->GetWidth(),ih=item.image->GetHeight();float ratio=std::min((cw-6)/iw,76.f/ih);
                c.g.DrawImage(item.image.get(),xx+(cw-float(iw)*ratio)/2,yy+24+(76-float(ih)*ratio)/2,float(iw)*ratio,float(ih)*ratio);
                c.text(std::to_wstring(iw)+L" × "+std::to_wstring(ih),xx+7,yy+101,cw-14,18,11,muted);}
            else{c.glyph(item.kind==content::Kind::Files?0xe8b7:0xe8c1,xx+6,yy+24,cw-12,41,23,muted);c.text(item.title,xx+7,yy+67,cw-14,35,12);}
            hit(ClipPick0+i,xx,yy,cw,ch);}
        if(clipOffset)icon(ClipBack,0xe76b,4,98,23,33);if(clipOffset+3<int(ids.size())){c.box(360,100,26,28,13,line);icon(ClipForward,0xe76c,361,100,25,28);}
        break;}
    case Page::Widgets:{
        c.box(15,28,178,72,17,tile);c.box(202,28,182,72,17,tile);c.box(15,108,178,67,17,tile);c.box(202,108,182,67,17,tile);
        SYSTEMTIME st{};GetLocalTime(&st);wchar_t day[30]{},month[30]{};GetDateFormatEx(LOCALE_NAME_USER_DEFAULT,0,&st,L"ddd",day,30,nullptr);GetDateFormatEx(LOCALE_NAME_USER_DEFAULT,0,&st,L"MMM",month,30,nullptr);
        c.text(std::to_wstring(st.wDay),24,32,36,29,23,white,true);c.text(day,57,32,55,16,11,white,true);c.text(month,57,45,54,13,10,muted);
        std::tm tm{};tm.tm_year=st.wYear-1900;tm.tm_mon=st.wMonth-1;tm.tm_mday=st.wDay;tm.tm_hour=12;tm.tm_isdst=-1;auto nowTime=std::mktime(&tm);
        wchar_t week[8]{};std::wcsftime(week,8,L"%V",&tm);c.text(L"Week "+std::wstring(week),132,32,60,18,10,muted);
        for(int i=0;i<7;++i){std::time_t stamp=nowTime+(i-int((st.wDayOfWeek+6)%7))*86400;std::tm d{};localtime_s(&d,&stamp);float xx=22.f+i*23;
            if(d.tm_mday==st.wDay)c.box(xx,63,20,31,9,line);c.text(std::wstring(1,L"MTWTFSS"[i]),xx,62,20,16,10,muted,true,true);c.text(std::to_wstring(d.tm_mday),xx,77,20,16,11,white,false,true);}
        c.box(211,37,53,53,27,line);c.box(215,41,45,45,23,tile);c.text(elapsed(remaining()),213,49,49,29,11,white,true,true);
        c.text(breakTime?L"Break timer":L"Focus timer",274,33,102,20,13,white,true);c.text(std::to_wstring(minutes)+L" + 5 min",274,51,106,15,11,muted);
        button(TimerToggle,deadline?L"Ⅱ":L"▶",274,71,23,22,true);button(TimerLess,L"−",302,71,23,22);button(TimerMore,L"+",330,71,23,22);
        auto weather=instruments::weather();c.text(typingCity?draftCity+L"▏":weather.available?std::to_wstring(weather.degrees)+L"°":weather.busy?L"Updating…":L"Set city",25,113,152,29,weather.available && !typingCity?22.f:14.f,white,true);
        c.stroke(24,149,183,149,line);c.text(typingCity?L"Enter city · Enter to save":weather.description.empty()?L"Weather · Open-Meteo":weather.description,24,151,155,20,10,muted);if(weather.available)c.text(weather.range,112,151,78,20,9,muted);hit(WeatherEdit,16,109,176,64);
        const wchar_t* labels[]={L"CPU",L"GPU",L"RAM"};int vals[]={stats.cpu,stats.gpu,stats.ram};Ink inks[]={0xffe4bb64,0xffb281e7,0xff8bbda9};
        for(int i=0;i<3;++i){float y=114.f+i*13;c.text(labels[i],212,y,32,14,10,muted,true);c.box(245,y+8,69,2,1,line);c.box(245,y+8,std::clamp(vals[i],0,100)*.69f,2,1,inks[i]);c.text(percent(vals[i]),314,y,37,14,10,white,true,true);int temp=i==0?stats.cpuTemp:i==1?stats.gpuTemp:-1;if(temp>=0)c.text(std::to_wstring(temp)+L"°",350,y,27,14,10,muted,true,true);}
        c.text(L"↓ "+speed(stats.down)+L"   ↑ "+speed(stats.up),212,154,165,16,10,muted);break;}
    case Page::Capture:{
        button(CaptureFull,L"      Screenshot",15,29,112,36);c.glyph(0xe722,22,29,27,36,13);button(CaptureSnip,L"     Snip",135,29,112,36);c.glyph(0xe8c6,152,29,27,36,13);button(CaptureRecord,content::recording()?L"Stop":L"Record",255,29,128,36);
        c.box(269,42,8,8,4,0xffe24454);
        for(int i=0;i<6;++i){float xx=19.f+i*61;dashed(c,xx,80,41,43,12);c.glyph(slots[i].empty()?0xe710:0xe8a7,xx,80,41,43,15,muted);
            c.text(slots[i].empty()?L"Add":std::filesystem::path(slots[i]).stem().wstring(),xx-7,124,55,17,10,muted,false,true);hit(SlotFirst+i,xx-3,76,48,67);}
        break;}
    case Page::Calls:{
        bool mic=!devices.mics.empty(),speaker=!devices.speakers.empty();c.box(20,47,67,67,34,devices.muted?0xff573029:tile);icon(MicMute,devices.muted?0xec54:0xe720,20,47,67,67,24);
        c.text(!mic?L"No mic":devices.muted?L"Mic off":L"Mic on",14,118,80,19,11,white,true,true);c.text(L"Click to mute",10,135,90,17,10,muted,false,true);
        c.text(L"Ready for calls",131,24,233,23,14,white,true);c.text(L"Test your mic and speaker before you join.",131,46,250,18,11,muted);
        for(int i=0;i<2;++i){float y=72.f+i*35;c.box(131,y,248,29,12,tile);auto name=i?(mic?devices.mics[devices.mic]:L"No microphone"):(speaker?devices.speakers[devices.speaker]:L"No speaker");
            c.glyph(i?0xe720:0xe7f6,138,y,18,29,13);c.text(name,158,y,151,29,11,white,true);hit(i?SelectMic:SelectSpeaker,133,y,179,29);
            button(i?MicTest:SpeakerTest,i && devices.testing?std::to_wstring(int(devices.level*100))+L"%":L"Test",326,y+4,47,21);}
        button(CameraCheck,instruments::cameraImage()?L"Close preview":L"▣  Check camera",131,141,126,25);c.text(instruments::cameraStatus(),265,142,110,22,10,muted);
        if(auto img=instruments::cameraImage())c.g.DrawImage(img.get(),131,170,128,72);
        break;}
    case Page::Network:
        c.text(L"Network",23,29,300,26,16,white,true);c.box(20,63,360,69,15,tile);c.glyph(0xe774,30,73,53,46,25);
        c.text(stats.network.empty()?L"No active connection":stats.network,92,68,269,24,14,white,true);c.text(L"↓ "+speed(stats.down)+L"     ↑ "+speed(stats.up),92,99,255,20,12,muted);break;
    case Page::Settings:{
        c.text(L"Island settings",24,23,328,27,16,white,true);
        const wchar_t* labels[]={L"Open at the top center",L"Magnify dock icons",L"24-hour clock",L"Replace Windows taskbar"};
        bool values[]={hoverOpen,wave,clock24,replacement};for(int i=0;i<4;++i){float y=54.f+i*35;c.text(labels[i],26,y,303,28,13);c.box(328,y+4,40,20,10,values[i]?white:line);
            c.box(331.f+(values[i]?19.f:0.f),y+7,14,14,7,values[i]?black:muted);hit(HoverOption+i,20,y,360,31);}
        c.text(L"Windows notifications",26,193,182,28,13);button(NoticeAccess,instruments::noticeStatus(),204,194,163,26);break;}
    default:break;
    }
    if(!feedback.empty() && GetTickCount64()<messageUntil){float y=fullHeight()-28;c.box(34,y,332,23,11,0xff363538);c.text(feedback,40,y,320,23,11,white,false,true);}
    c.g.Restore(save);
}

