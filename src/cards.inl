// Included next to the dock's shared Canvas and hit-testing code.
enum class Page { Music,Network,Notices,Shelf,Clips,Widgets,Controls,Capture,Calls,Settings,Count };
Page page=Page::Music;
constexpr int TabFirst=3000;
enum CardAction { Palette=4000, MusicVolume, MusicMute, NoticeClear, NoticeAccess, NoticeBack, NoticeForward,
    ShelfAdd,ShelfBack,ShelfForward,ShelfCopy,ShelfRemove,ShelfDrag,
    FilterAll,FilterImage,FilterFiles,FilterText,ClipClear,ClipBack,ClipForward,ClipLayout,
    ClipPick0,ClipPick1,ClipPick2,TimerToggle,TimerLess,TimerMore,WeatherEdit,
    CaptureFull,CaptureSnip,CaptureRecord,CaptureTrim,ScreenshotFolder,VideoFolder,
    CapturePickCancel,
    SelectSpeaker,SelectMic,SpeakerTest,MicTest,MicMute,CameraCheck,
    NightToggle,FocusToggle,BatteryInfo,SlotFirst=4100,CaptureTargetFirst=4300,
    NoticeOpenFirst=4400,NoticeBannerOpen=4410,
    // The Network page's player. The row range is separate from the fixed
    // transport/sync/pane actions so a click maps to the playlist at hand.
    PlayerGripFirst=4440,PlayerMoreFirst=4445,PlayerArchive=4450,
    PlayerPrevious=4460,PlayerPlay,PlayerNext,PlayerShuffle,PlayerLoop,PlayerSync,PlayerPane,PlayerVolume,
    PlayerSignInMusic,PlayerSignInVideo,PlayerShowCached,PlayerRetry,PlayerGetBrave,PlayerQuitBrowser,
    PlayerOpenBrowser,PlayerCancelSignIn,PlayerSeek,PlayerScrollbar,
    DownloadBack,DownloadAudio,DownloadVideo,DownloadPause,DownloadResume,DownloadCancel,
    DownloadRetry,DownloadUpdate,DownloadChangeFormat,DownloadOpen,DownloadLocation,DownloadOnline,
    DownloadRecheck,DownloadDetails,DownloadPriorIssue,DownloadNextIssue,PlayerDownloadFirst=4495,PlayerRowFirst=4700 };
static_assert(DownloadNextIssue<PlayerDownloadFirst && PlayerDownloadFirst+4<int(ToastAllowFirst));
bool downloadAction(int id){return id>=PlayerDownloadFirst && id<PlayerDownloadFirst+5;}
bool playlistHandle(int id){return id>=PlayerGripFirst && id<PlayerArchive;}
constexpr UINT_PTR PlaylistScrollTimer=37;
const music::Playlist* drawnPlaylist(const View& v,int id){
    const int slot=playlistHandle(id)?(id-PlayerGripFirst)%5:
        downloadAction(id)?id-PlayerDownloadFirst:id>=PlayerRowFirst?id-PlayerRowFirst-v.drawnSelection+2:-1;
    return slot>=0 && slot<5 && !v.drawnPlaylists[slot].id.empty()?&v.drawnPlaylists[slot]:nullptr;
}
enum class CapturePick { None,Screenshot,Record };
CapturePick capturePick{CapturePick::None};
std::wstring captureDevice;
constexpr UINT_PTR CardPulse=21,FocusEnd=22,ClipCapture=24;
int shelfIndex{},noticeOffset{},filterIndex{},clipOffset{},palette{},minutes=25;
POINT pressPoint{};
unsigned noticeHitSerial[3]{},pressedNoticeSerial{};
unsigned noticePressSerial(View& v){
    if(v.pressed>=NoticeOpenFirst && v.pressed<NoticeOpenFirst+3)return noticeHitSerial[v.pressed-NoticeOpenFirst];
    if(v.pressed==NoticeBannerOpen && bannerShowing && !bannerQueue.empty())return bannerQueue.front().serial;
    return 0;
}
bool noticeDragged(int action,int x,int y){
    if(action!=NoticeBannerOpen && (action<NoticeOpenFirst || action>=NoticeOpenFirst+3))return false;
    // The card is a large target; require a real click rather than a drag that ends on it.
    return std::abs(x-pressPoint.x)>6 || std::abs(y-pressPoint.y)>6;
}
int captureTargetIndex(){
    if(captureDevice.empty())return -1;
    auto monitors=screen::displays();
    for(int i=0;i<int(monitors.size());++i)if(!_wcsicmp(monitors[i].device.c_str(),captureDevice.c_str()))return i;
    return -1;
}
std::wstring captureTargetName(int index){
    if(index<0)return L"All screens";
    auto monitors=screen::displays();
    if(size_t(index)>=monitors.size())return L"All screens";
    return screen::displayLabel(monitors[index],index+1);
}
bool clipList{},breakTime{},typingCity{},modalCard{},startingDrag{};
int timerSeconds=25*60;ULONGLONG deadline{},lastStats{},lastWeather{};
HWND nightWindow{};
std::wstring city,draftCity;
instruments::Stats stats;
instruments::Calls devices;
std::array<std::wstring,6> slots{};
void syncElapsed();
void applyPreference(int);
bool anyIslandPage(Page wanted);
struct SettingsRow { const wchar_t* label; bool value; };
std::array<SettingsRow,7> settingsRows(){return {{{L"Top-center hover",hoverOpen},{L"Magnify dock icons",wave},
    {L"24-hour clock",clock24},{L"Replace Windows taskbar",replacement},{L"Start at sign-in",startWithWindows},
    {L"Top island on all displays",islandOnAllDisplays},{L"Don't show Windows toasts",silenceWindowsToasts}}};}
void cardFeedback(std::wstring s){feedback=std::move(s);messageUntil=GetTickCount64()+2600;SetTimer(island.hwnd,CardPulse,500,nullptr);renderIslands();render(panel);}
void reportSettingsSaveFailure(){
    cardFeedback(L"Settings could not be saved");
}
void readCardPreferences(){
    wchar_t buf[32768];GetPrivateProfileStringW(L"Widgets",L"City",L"",buf,256,ini.c_str());city=buf;
    GetPrivateProfileStringW(L"Capture",L"Screen",L"",buf,256,ini.c_str());
    captureDevice=buf;
    if(captureDevice==L"all")captureDevice.clear();
    palette=GetPrivateProfileIntW(L"Music",L"Palette",0,ini.c_str())%4;
    for(int i=0;i<6;++i){GetPrivateProfileStringW(L"Shortcuts",std::to_wstring(i).c_str(),L"",buf,32768,ini.c_str());slots[i]=buf;}
}
void saveCardValue(const wchar_t* section,const std::wstring& key,const std::wstring& value){
    writePreference(section,key.c_str(),value.c_str());
}
void updateCardTimer(){
    // A full-screen app on the primary must not stop a secondary island's cards.
    bool active=anyIslandOpen();
    // The visible page can be the global player page even when the island's own
    // pageIndex is stale after a second-display reveal. Drive publishing from
    // both, or that page shows its first "checking" frame forever.
    bool playerPage=page==Page::Network || anyIslandPage(Page::Network);
    bool visibleTick=active && (anyIslandPage(Page::Widgets) || playerPage || anyIslandPage(Page::Calls));
    bool pulse=visibleTick || content::recording() || GetTickCount64()<messageUntil;
    // Every island gets the timer. The player page can be open on a secondary
    // island while the primary one is hidden; timers belong to windows, so the
    // primary timer alone would leave that page checking forever.
    auto arm=[&](View& v){
        if(!v.hwnd)return;
        if(pulse)SetTimer(v.hwnd,CardPulse,active && page==Page::Calls && devices.testing?150:1000,nullptr);
        else KillTimer(v.hwnd,CardPulse);
    };
    arm(island);
    for(auto& i:extraIslands)arm(*i);
    // The Network page is the player now, so only Widgets needs the performance
    // sampler kept alive. The player has its own one-second tick.
    if(!active || !anyIslandPage(Page::Widgets))instruments::idleStats();
}
void weatherRefresh(){if(!city.empty()){lastWeather=GetTickCount64();instruments::fetchWeather(island.hwnd,city);}}
void focusIsland(View& v){
    if(v.kind!=Surface::Island)return;
    activeIsland=&v;
    page=Page(v.pageIndex);
    controlsTab=v.controlsPage;
}
bool anyIslandPage(Page wanted){
    if(Page(island.pageIndex)==wanted)return true;
    for(auto& i:extraIslands)if(Page(i->pageIndex)==wanted)return true;
    return false;
}
void selectPage(Page next){
    focusIsland(*activeIsland);
    const bool changePage=page!=next;
    // Leave the handle visible until the first expanded frame replaces it.
    activeIsland->hint=false;
    hideIslandHints();
    if(next==Page::Settings)reconcileStartup();
    if(page==Page::Calls && next!=page)instruments::clearCamera();
    // A Music-page island must be able to take focus for arrow keys; every
    // other page keeps the old never-steal-focus style.
    if(next==Page::Network)
        SetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE,GetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE)&~WS_EX_NOACTIVATE);
    else
        SetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE,GetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE)|WS_EX_NOACTIVATE);
    activeIsland->playerFocus=0;activeIsland->wheelRemainder=0;
    if(next!=Page::Network)activeIsland->downloadPlaylist={};
    typingCity=false;capturePick=CapturePick::None;page=next;controlsTab=page==Page::Controls;
    activeIsland->pageIndex=int(next);activeIsland->controlsPage=controlsTab;
    dismiss();animate(*activeIsland,1,changePage);feedback.clear();messageUntil=0;
    if(page==Page::Controls){
        activeIsland->brightness=-1;
        setBrightnessTarget(activeIsland->device);
        sendCommand(Command::Controls);
    } else if(page==Page::Music)sendCommand(Command::Refresh);
    if(page==Page::Network)music::ui::open();
    if(page==Page::Calls){instruments::enumerateAudio();devices=instruments::calls();}
    if(page==Page::Widgets){stats=instruments::sample(true);lastStats=GetTickCount64();}
    if(page==Page::Widgets && !city.empty() && (!lastWeather || GetTickCount64()-lastWeather>1800000))weatherRefresh();
    if(page==Page::Notices)noticeOffset=0;
    syncElapsed();updateCardTimer();renderIslands();
}
float fullHeight(){
    switch(page){
    case Page::Notices:return 231;
    case Page::Music:return 166;
    case Page::Shelf:return 155;
    case Page::Clips:return 195;
    case Page::Widgets:return 185;
    case Page::Network:return music::ui::PageHeight;
    case Page::Controls:return 201;
    case Page::Capture:{
        if(capturePick!=CapturePick::None){
            float rows=1.f+float(std::min(8,int(screen::displays().size())));
            return std::max(154.f,50.f+rows*46.f+(capturePick==CapturePick::Record?26.f:14.f));
        }
        return 154;
    }
    case Page::Calls:return instruments::cameraImage()?250.f:176.f;
    case Page::Settings:return 460;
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

// Seek commits on release. Volume follows the pointer while the same audio
// session is selected. Escape restores the level and mute state at press time.
enum class MusicDrag {None,Progress,Volume,Mute};
MusicDrag musicDrag{MusicDrag::None};
constexpr float MusicSeekX=24.f,MusicSeekW=352.f,MusicSeekTrackY=117.f,MusicSeekHitY=107.f,MusicSeekHitH=22.f;
constexpr float MusicVolumeX=137.f,MusicVolumeW=120.f,MusicVolumeY=144.f;
constexpr UINT_PTR MusicDragPoll=36;
double musicSeekStartFraction{},musicSeekPreviewFraction{};
SourceVolume musicVolumeStart;
std::wstring musicVolumeSource;
// The Music page's YouTube-volume drag. It never goes through the Windows
// volume command; the page's own player is the target.
int playerVolumePreview{-1};
// The player page's time line. A press starts a local preview; the single seek
// is sent to the pane's own player when the button comes up.
bool playerSeekDrag{};
double playerSeekPreview{-1};
bool playerSeekEnabled(const music::ui::State& p){
    return (p.paneAlive || p.localPlayback) && !p.starting && p.track.has && p.track.duration>0.05;
}
float playerSeekFractionAt(float x,float width){
    return std::clamp((x-(width-music::ui::PageWidth)*.5f-music::ui::ProgressX)/music::ui::ProgressW,0.f,1.f);
}
bool beginPlayerSeek(float x){
    auto p=music::ui::state();
    if(!playerSeekEnabled(p))return false;
    playerSeekDrag=true;
    playerSeekPreview=playerSeekFractionAt(x,activeIsland->width);
    render(*activeIsland);
    return true;
}
void updatePlayerSeek(float x){
    if(!playerSeekDrag)return;
    if(!playerSeekEnabled(music::ui::state())){playerSeekDrag=false;playerSeekPreview=-1;return;}
    playerSeekPreview=playerSeekFractionAt(x,activeIsland->width);
    render(*activeIsland);
}
void finishPlayerSeek(bool cancel){
    if(!playerSeekDrag)return;
    playerSeekDrag=false;
    const double target=playerSeekPreview;playerSeekPreview=-1;
    if(GetCapture()==activeIsland->hwnd)ReleaseCapture();
    // The page layer claims the target position before it returns, so the
    // card and the time never snap back to the old spot first.
    if(!cancel && target>=0)music::ui::seek(target);
    render(*activeIsland);
}
void cancelPlayerSeek(){finishPlayerSeek(true);}
int playerVolumeValueAt(float x){
    return std::clamp(int(std::lround((x-music::ui::VolumeX)/music::ui::VolumeW*100.f)),0,100);
}
float cardLeft(){return (activeIsland->width-music::ui::PageWidth)*.5f;}
double musicCurrentFraction(const Media& m){
    double duration=std::max(0.,m.duration);
    if(duration<=0)return 0;
    double pos=std::clamp(m.position+(m.playing?double(GetTickCount64()-m.updated)/1000*m.rate:0),0.,duration);
    return pos/duration;
}
bool musicSeekEnabled(){return state.media.active && state.media.canSeek && state.media.duration>0.05;}
bool musicVolumeEnabled(){return state.media.active && state.media.volume.available();}
bool sameMusicVolume(){
    return musicVolumeEnabled() && state.media.source==musicVolumeSource &&
           state.media.volume.instance==musicVolumeStart.instance;
}
float musicSeekFractionAt(float x){return std::clamp((x-cardLeft()-MusicSeekX)/MusicSeekW,0.f,1.f);}
bool musicSeekOnHandle(float x,const Media& m){
    float handle=MusicSeekX+float(musicCurrentFraction(m))*MusicSeekW;
    return std::abs(x-cardLeft()-handle)<=9.f;
}
double musicSeekPressFraction(float x,const Media& m){
    return musicSeekOnHandle(x,m)?musicCurrentFraction(m):musicSeekFractionAt(x);
}
int musicVolumeAt(float x){
    return std::clamp(int(std::lround((x-cardLeft()-MusicVolumeX)/MusicVolumeW*100.f)),0,100);
}
void changeMusicVolume(int value,bool silence=false){
    if(!musicVolumeEnabled())return;
    auto& volume=state.media.volume;
    value=std::clamp(value,0,100);
    const bool muteOnly=volume.level==value;
    if(muteOnly && volume.muted==silence)return;
    volume.level=value;
    volume.muted=silence;
    setSourceVolume(state.media.source,volume,muteOnly);
    renderIslands();
}
bool musicSeekShouldCommit(double start,double preview){return std::abs(preview-start)>0.002;}
using MusicSend = void(*)(Command,double);
MusicSend musicSend=sendCommand;
void sendMusic(Command command,double value){musicSend(command,value);}
void settleMusicDragHover(){
    auto& v=*activeIsland;
    if(!v.hwnd)return;
    POINT cursor{};RECT bounds{};
    if(!GetCursorPos(&cursor) || !GetWindowRect(v.hwnd,&bounds))return;
    if(PtInRect(&bounds,cursor)){
        v.tracking=true;
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,v.hwnd,0};TrackMouseEvent(&track);
        KillTimer(v.hwnd,Collapse);
    }else{
        v.tracking=false;
        SetTimer(v.hwnd,Collapse,200,nullptr);
    }
}
bool beginMusicDrag(int action,float x){
    if(page!=Page::Music)return false;
    if(action==Seek){
        if(!musicSeekEnabled())return false;
        musicDrag=MusicDrag::Progress;
        musicSeekStartFraction=musicCurrentFraction(state.media);
        musicSeekPreviewFraction=musicSeekOnHandle(x,state.media)?musicSeekStartFraction:musicSeekPressFraction(x,state.media);
    }else if(action==MusicVolume || action==MusicMute){
        if(!musicVolumeEnabled())return false;
        musicVolumeStart=state.media.volume;
        musicVolumeSource=state.media.source;
        musicDrag=action==MusicMute?MusicDrag::Mute:MusicDrag::Volume;
        if(musicDrag==MusicDrag::Volume)changeMusicVolume(musicVolumeAt(x));
    }else return false;
    SetTimer(activeIsland->hwnd,MusicDragPoll,40,nullptr);
    render(*activeIsland);
    return true;
}
void finishMusicDrag(bool cancel){
    auto drag=musicDrag;if(drag==MusicDrag::None)return;
    if(drag==MusicDrag::Progress){
        if(!cancel && musicSeekEnabled() && musicSeekShouldCommit(musicSeekStartFraction,musicSeekPreviewFraction))
            sendMusic(Command::Seek,musicSeekPreviewFraction);
    }else if(sameMusicVolume()){
        if(cancel && drag==MusicDrag::Volume)changeMusicVolume(musicVolumeStart.level,musicVolumeStart.muted);
        if(!cancel && drag==MusicDrag::Mute)changeMusicVolume(state.media.volume.level,!state.media.volume.muted);
    }
    musicDrag=MusicDrag::None;
    musicSeekStartFraction=musicSeekPreviewFraction=0;
    musicVolumeStart={};
    musicVolumeSource.clear();
    activeIsland->pressed=0;pressedNoticeSerial=0;
    KillTimer(activeIsland->hwnd,MusicDragPoll);
    if(GetCapture()==activeIsland->hwnd)ReleaseCapture();
    settleMusicDragHover();
    render(*activeIsland);
}
void cancelMusicDrag(){finishMusicDrag(true);}
void updateMusicDrag(float x){
    if(musicDrag==MusicDrag::Progress){
        if(!musicSeekEnabled()){cancelMusicDrag();return;}
        musicSeekPreviewFraction=musicSeekFractionAt(x);
    }else if(musicDrag==MusicDrag::Volume){
        if(!sameMusicVolume()){cancelMusicDrag();return;}
        changeMusicVolume(musicVolumeAt(x));
        return;
    }else return;
    render(*activeIsland);
}
void pollMusicDrag(){
    if(musicDrag==MusicDrag::None){KillTimer(activeIsland->hwnd,MusicDragPoll);return;}
    if(page!=Page::Music || (GetAsyncKeyState(VK_ESCAPE)&0x8000))cancelMusicDrag();
    else if(musicDrag==MusicDrag::Progress?!musicSeekEnabled():!sameMusicVolume())cancelMusicDrag();
}
std::wstring downloadCounts(const music::downloads::Status& saved){
    if(!saved.total)return {};
    if(!saved.unavailable)return std::to_wstring(saved.saved)+L" / "+std::to_wstring(saved.total)+L" saved";
    auto counts=std::to_wstring(saved.saved)+L" downloaded · "+std::to_wstring(saved.unavailable)+L" unavailable";
    if(saved.missing() && !saved.busy && !saved.paused)counts+=L" · "+std::to_wstring(saved.missing())+L" missing";
    return counts;
}
int downloadSheetAction(const music::downloads::Status& saved){
    if(saved.update)return DownloadUpdate;
    if(saved.unavailable && !saved.missing())return DownloadRecheck;
    if(saved.failed || !saved.complete)return DownloadRetry;
    return DownloadOpen;
}
std::wstring playerControlLabel(int action,const music::ui::State& p){
    if(playlistHandle(action))return p.showingArchive?L"Restore playlist":L"Drag to move · Click for options";
    if(action==PlayerArchive)return p.showingArchive?L"Back to playlists":L"View archived playlists";
    if(downloadAction(action)){
        const int row=p.selected+action-PlayerDownloadFirst-2;
        if(row<0 || row>=int(p.library.lists().size()))return {};
        auto saved=p.copy(p.library.lists()[row].id);
        if(!saved)return L"Download playlist";
        if(saved->paused || saved->busy)return saved->paused?L"Download paused":L"Download progress";
        switch(downloadSheetAction(*saved)){
        case DownloadUpdate:return L"Update playlist";
        case DownloadRecheck:return downloadCounts(*saved);
        case DownloadRetry:return L"Retry missing tracks";
        default:return L"Manage download";
        }
    }
    switch(action){
    case PlayerShuffle:return p.shufflePending?L"Changing shuffle…":!p.flags.shuffleKnown?L"Shuffle unavailable":p.flags.shuffle?L"Shuffle on":L"Shuffle off";
    case PlayerLoop:return p.repeatPending?L"Changing repeat…":p.flags.loop==2?L"Repeat one":p.flags.loop==1?L"Repeat all":p.flags.loop==0?L"Repeat off":L"Repeat unavailable";
    case PlayerPlay:return p.track.playing?L"Pause":L"Play";
    case PlayerPrevious:return L"Previous track";
    case PlayerNext:return L"Next track";
    case PlayerPane:return p.localPlayback?(p.paneVisible?L"Hide video":L"Show video"):p.paneVisible?L"Minimize Brave":L"Open Brave";
    case PlayerSync:case PlayerRetry:return L"Refresh playlists";
    case PlayerSeek:return L"Seek";
    case PlayerVolume:return L"Volume";
    case PlayerQuitBrowser:return p.localPlayback?L"Stop playback":L"Quit Brave";
    case DownloadBack:return L"Back to playlists";
    case DownloadAudio:return L"Save audio";
    case DownloadVideo:return L"Save video with sound";
    case DownloadPause:return L"Pause download";
    case DownloadResume:return L"Resume download";
    case DownloadCancel:return L"Cancel remaining";
    case DownloadRetry:return L"Retry missing";
    case DownloadRecheck:return L"Check availability";
    case DownloadUpdate:return L"Update playlist";
    case DownloadChangeFormat:return L"Change format";
    case DownloadOpen:return L"Open folder";
    case DownloadLocation:return p.folderChosen?L"Change folder":L"Locate downloads";
    case DownloadOnline:return L"Play in Brave once";
    case DownloadDetails:return L"View track details";
    case DownloadPriorIssue:return L"Previous track details";
    case DownloadNextIssue:return L"Next track details";
    case PlayerSignInMusic:return L"Sign in to YouTube Music";
    case PlayerSignInVideo:return L"Sign in to YouTube";
    case PlayerCancelSignIn:return L"Cancel sign-in";
    case PlayerOpenBrowser:return L"Open browser";
    case PlayerGetBrave:return L"Get Brave";
    case PlayerShowCached:return L"Cached playlists";
    default:return {};
    }
}
void drawCard(Canvas& c){
    auto& v=*activeIsland;float dx=(v.width-music::ui::PageWidth)/2;
    auto save=c.g.Save();c.g.TranslateTransform(dx,0);
    auto hit=[&](int id,float x,float y,float w,float h){v.hit(id,x+dx,y,w,h);};
    auto button=[&](int id,std::wstring s,float x,float y,float w,float h,bool light=false){
        c.box(x,y,w,h,std::min(11.f,h/2),light?white:tile);c.text(s,x+2,y,w-4,h,11,light?black:white,false,true);hit(id,x,y,w,h);
    };
    auto icon=[&](int id,wchar_t glyph,float x,float y,float w,float h,int size=15,Ink color=white){
        c.glyph(glyph,x,y,w,h,float(size),color);hit(id,x,y,w,h);
    };
    // One skip shape for both transports: a solid triangle against a thin bar.
    auto skipIcon=[&](float cx,float cy,bool next,Ink ink){
        const float dir=next?1.f:-1.f;
        PointF tri[]={{cx-7*dir,cy-7},{cx-7*dir,cy+7},{cx+4*dir,cy}};
        SolidBrush b{Color(ink)};c.g.FillPolygon(&b,tri,3);
        c.box(next?cx+6.5f:cx-9,cy-7,2.5f,14,1.25f,ink);
    };
    switch(page){
    case Page::Music:{
        auto& m=state.media;drawCover(c,25,36,65);
        // The island cover is a player entry point too: it opens the one
        // Network player page, never a second window or the Music page again.
        hit(Music,25,36,65,65);
        c.text(m.active?m.title:L"No media playing",109,39,144,25,16,white,true);
        c.text(m.active?m.artist:L"Waiting for a player",109,65,144,21,13,0xffded9d5);
        c.box(77,86,23,23,7,tile);if(sourceIcon)c.g.DrawImage(sourceIcon.get(),81,89,17,17);else c.glyph(0xe8d6,78,86,22,22,12,muted);
        // The same skip shape and circled play as the player page. Each skip
        // group sits 17 px from the circle, so the row is even.
        skipIcon(268,66,false,white);
        skipIcon(354,66,true,white);
        hit(Previous,250,45,39,42);
        c.box(292,47,38,38,19,white);
        if(m.playing){c.box(304,57,5,18,1,black);c.box(313,57,5,18,1,black);}
        else{PointF playShape[]={{305,58},{305,74},{318,66}};SolidBrush playInk{Color(black)};c.g.FillPolygon(&playInk,playShape,3);}
        hit(Toggle,290,43,45,47);
        hit(Next,339,45,37,42);
        auto dur=std::max(0.,m.duration);
        bool seekOn=musicSeekEnabled();
        double pos=musicDrag==MusicDrag::Progress&&seekOn?musicSeekPreviewFraction*dur:
            std::clamp(m.position+(m.playing?double(GetTickCount64()-m.updated)/1000*m.rate:0),0.,dur);
        float end=MusicSeekX+(dur?float(pos/dur)*MusicSeekW:0);
        c.box(MusicSeekX,MusicSeekTrackY,MusicSeekW,3,1.5f,backdrop?0x65ffffff:line);
        if(seekOn){c.box(MusicSeekX,MusicSeekTrackY,end-MusicSeekX,3,1.5f,musicInk());c.box(end-3,MusicSeekTrackY-5,6,13,3,musicInk());hit(Seek,MusicSeekX,MusicSeekHitY,MusicSeekW,MusicSeekHitH);}
        else c.box(MusicSeekX,MusicSeekTrackY,MusicSeekW,3,1.5f,0x35ffffff);
        c.text(elapsed(pos),MusicSeekX,134,65,20,11,seekOn?muted:0xff96969a);
        c.text(L"−"+elapsed(dur-pos),319,134,66,20,11,seekOn?muted:0xff96969a,false,true);
        const auto& volume=m.volume;
        const bool enabled=musicVolumeEnabled();
        const bool adjusting=enabled && (v.hot==MusicVolume || musicDrag==MusicDrag::Volume);
        const float thickness=adjusting?5.f:3.f;
        const float fill=enabled?MusicVolumeW*volume.level/100.f:0.f;
        const Ink ink=enabled && !volume.muted?musicInk():0xff96969a;
        const wchar_t speaker=volume.muted?0xe74f:volume.level<=0?0xe992:volume.level<34?0xe993:volume.level<67?0xe994:0xe995;
        c.glyph(speaker,105,131,26,26,14,enabled && v.hot==MusicMute?white:ink);
        c.box(MusicVolumeX,MusicVolumeY-thickness/2,MusicVolumeW,thickness,thickness/2,enabled?0x55ffffff:0x28ffffff);
        c.box(MusicVolumeX,MusicVolumeY-thickness/2,fill,thickness,thickness/2,ink);
        if(adjusting)c.box(MusicVolumeX+fill-4,MusicVolumeY-4,8,8,4,white);
        c.text(enabled?percent(volume.level):L"—",264,134,36,20,10.5f,adjusting?white:muted,false,true);
        if(enabled){
            hit(MusicMute,103,130,28,28);
            hit(MusicVolume,131,130,132,28);
        }
        c.box(362,3,24,21,9,tile);icon(Palette,0xe790,362,3,24,21,13);
        break;}
    case Page::Notices:{
        int total=int(content::notices.size());noticeOffset=std::clamp(noticeOffset,0,std::max(0,total-3));
        for(int i=0;i<3 && i+noticeOffset<total;++i){auto& n=content::notices[i+noticeOffset];float y=29.f+i*51;
            noticeHitSerial[i]=n.serial;
            c.box(16,y,368,45,14,tile);c.box(24,y+7,29,29,9,line);if(n.logo)c.g.DrawImage(n.logo.get(),26.f,y+9,25.f,25.f);else c.glyph(0xea8f,24,y+7,29,29,14);
            c.text(n.title,62,y+2,254,21,13,white,true);c.text(n.detail,62,y+21,286,18,11.5f,muted);
            if(n.action.actionable())c.glyph(0xe76c,352,y+22,20,18,10,muted);
            auto minutesAgo=(GetTickCount64()-n.when)/60000;c.text(minutesAgo?std::to_wstring(minutesAgo)+L"m":L"now",339,y+3,34,17,10,muted,false,true);
            // The whole card, including its timestamp, is the target; font, Unicode
            // and ellipsis therefore cannot shift or shrink the click area.
            hit(NoticeOpenFirst+i,16,y,368,45);}
        if(!total){c.glyph(0xea8f,165,65,70,45,24,muted);c.text(L"No notices yet",40,112,320,22,13,muted,false,true);}
        if(total>3){icon(NoticeBack,0xe70e,48,201,25,24,12);icon(NoticeForward,0xe70d,74,201,25,24,12);}
        c.text(std::to_wstring(total)+L" notices",127,201,95,22,11,muted,false,true);c.text(L"Clear all",216,201,60,22,11,muted);hit(NoticeClear,210,198,76,27);
        c.text(L"Click a notice with an arrow to open it",16,186,368,11,8.5f,muted,false,true);break;}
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
        if(capturePick!=CapturePick::None){
            bool record=capturePick==CapturePick::Record;
            auto monitors=screen::displays();
            int count=std::min(8,int(monitors.size()));
            int chosen=captureTargetIndex();
            c.text(record?L"Record which screen":L"Screenshot which screen",20,22,300,22,13,white,true);
            c.glyph(0xe711,356,18,26,26,11,muted);hit(CapturePickCancel,344,8,44,36);
            float y=50;
            auto row=[&](int index,const wchar_t* name,const std::wstring& detail){
                bool selected=index==chosen;
                c.box(16,y,368,42,12,selected?hover:tile);
                c.glyph(0xe7f4,24,y,34,42,16,selected?white:muted);
                c.text(name,64,y,184,42,12,white,true);
                c.text(detail,248,y,126,42,10,selected?white:muted,false,true);
                hit(CaptureTargetFirst+index+1,16,y,368,42);
                y+=46;
            };
            screen::Bounds all;screen::bounds(all);
            row(-1,L"All screens",std::to_wstring(all.width)+L" × "+std::to_wstring(all.height));
            for(int i=0;i<count;++i){
                auto& d=monitors[i];
                auto name=screen::displayLabel(d,i+1);
                auto detail=std::to_wstring(d.area.width)+L" × "+std::to_wstring(d.area.height)+(d.primary?L" · Primary":L"");
                row(i,name.c_str(),detail);
            }
            if(record)c.text(L"System sound is recorded · microphone stays off",20,y-2,360,18,10,muted);
            break;
        }
        button(CaptureFull,L"      Screenshot",15,29,112,36);c.glyph(0xe722,22,29,27,36,13);button(CaptureSnip,L"     Snip",135,29,90,36);c.glyph(0xe8c6,143,29,27,36,13);button(CaptureRecord,content::recording()?L"Stop":L"Record",233,29,90,36);
        c.box(247,42,8,8,4,0xffe24454);
        bool canTrim=!content::recording() && !content::lastRecording().empty();
        c.box(331,29,52,36,11,tile);c.text(L"Trim",333,29,48,36,11,canTrim?white:muted,false,true);hit(CaptureTrim,331,29,52,36);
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
    case Page::Network:{
        // The player page. The tab slot, order and 0xe774 icon are unchanged;
        // the page body has no "Network" heading and calls itself Music wherever
        // it needs a name. No network stat is read or painted here.
        const auto& player=music::ui::state();
        const bool artMatches=playerArtwork.matches(player.track);

        // Whole-card blurred artwork. The dock's first slot uses the same
        // backdrop bitmap; the scrim keeps the title and controls readable.
        {
            auto saved=c.g.Save();
            GraphicsPath card; roundPath(card,music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH,16);
            c.g.SetClip(&card,CombineModeIntersect);
            if(artMatches && playerArtwork.backdrop){
                const auto& art=playerArtwork.backdrop;
                drawBackdrop(c,art.get(),RectF(music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH));
                SolidBrush veil{Color(115,8,8,8)};
                c.g.FillRectangle(&veil,RectF(music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH));
                LinearGradientBrush side{RectF(music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH),
                                         Color(220,8,8,8),Color(45,8,8,8),LinearGradientModeHorizontal};
                c.g.FillRectangle(&side,RectF(music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH));
            }else{
                LinearGradientBrush quiet{RectF(music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH),
                                          Color(hover),Color(tile),LinearGradientModeVertical};
                c.g.FillRectangle(&quiet,RectF(music::ui::CardX,music::ui::CardY,music::ui::CardW,music::ui::CardH));
            }
            c.g.Restore(saved);
        }

        // The actual album art; no music-note placeholder tile.
        if(artMatches){
            if(playerArtwork.cover) drawCover(c,music::ui::ArtX,music::ui::ArtY,music::ui::ArtSize,1.f,playerArtwork.cover.get());
            else{
                auto saved=c.g.Save();
                GraphicsPath artTile; roundPath(artTile,music::ui::ArtX,music::ui::ArtY,music::ui::ArtSize,music::ui::ArtSize,12);
                c.g.SetClip(&artTile,CombineModeIntersect);
                LinearGradientBrush art{RectF(music::ui::ArtX,music::ui::ArtY,music::ui::ArtSize,music::ui::ArtSize),
                                        Color(hover),Color(tile),LinearGradientModeVertical};
                c.g.FillRectangle(&art,RectF(music::ui::ArtX,music::ui::ArtY,music::ui::ArtSize,music::ui::ArtSize));
                c.g.Restore(saved);
            }
        }

        auto playerIcon=[&](int id,wchar_t glyph,float x,Ink ink=white){
            if(v.hot==id)c.box(x,music::ui::HeaderY,music::ui::HeaderSize,music::ui::HeaderSize,13,hover);
            c.glyph(glyph,x,music::ui::HeaderY,music::ui::HeaderSize,music::ui::HeaderSize,12,ink);
            hit(id,x,music::ui::HeaderY,music::ui::HeaderSize,music::ui::HeaderSize);
        };
        playerIcon(PlayerSync,0xe72c,music::ui::SyncX,player.syncing?0xffcba8ff:0xffe8e5df);
        if(!player.localPlayback || player.localVideo)
            playerIcon(PlayerPane,player.paneVisible?0xed1a:0xe7b3,music::ui::PaneX);
        else c.glyph(0xe7b3,music::ui::PaneX,music::ui::HeaderY,26,26,12,0xff626267);
        // Closing the browser is an icon, not a footer phrase: the power button
        // sits left of Sync exactly while a pane process exists. The strip's own
        // dash still only hides the pane.
        if(player.localPlayback || player.paneAlive || player.starting || music::runtime::playbackPending())
            playerIcon(PlayerQuitBrowser,0xe7e8,music::ui::PowerX);
        else if(!player.track.has)playerIcon(DownloadLocation,0xe8b7,music::ui::PowerX);

        // The progress bar is an interactive time line: press and drag preview a
        // position, and the card's time follows the drag before one seek is sent.
        const bool seekable=playerSeekEnabled(player);
        const double shownPosition=seekable && playerSeekDrag && playerSeekPreview>=0
            ? playerSeekPreview*player.track.duration : player.track.position;
        const float ratio=player.track.duration>0?float(std::clamp(shownPosition/player.track.duration,0.0,1.0)):0.f;

        if(player.track.has){
            // The text column stops 2 px before the power icon.
            c.text(player.track.title,music::ui::TextX,32,music::ui::TextW,22,13.5f,white,true);
            const int labelAction=v.playerFocus?v.playerFocus:v.hot;
            const std::wstring control=playerControlLabel(labelAction,player);
            if(!player.notice.empty()){
                c.text(player.notice,music::ui::TextX,55,music::ui::TextW,32,9.5f,0xffcba8ff);
            }else if(!player.track.playbackIssue.empty()){
                c.text(player.track.playbackIssue==L"confirm"?L"Press Play to confirm and continue listening.":
                       player.track.playbackIssue==L"pane"?L"Press Play to check YouTube Music in Brave.":
                       L"Playback stalled. Press Play to open Brave.",music::ui::TextX,55,music::ui::TextW,32,9.5f,0xffcba8ff);
            }else{
                c.text(player.track.artist.empty()?L"Unknown artist":player.track.artist,
                       music::ui::TextX,54,music::ui::TextW,17,10.5f,0xffded9d5);
                c.text(control.empty()?(player.localPlayback?L"Offline  ·  ":L"")+elapsed(shownPosition)+L" / "+elapsed(player.track.duration):control,
                       music::ui::TextX,72,music::ui::TextW,15,9.5f,0xffb9b5af);
            }
        }else{
            c.text(L"Nothing playing",30,34,320,24,15,white,true);
            const std::wstring hint=playerControlLabel(v.playerFocus?v.playerFocus:v.hot,player);
            c.text(!player.notice.empty()?player.notice:!hint.empty()?hint:
                   (player.starting?L"Starting player…":!player.library.lists().empty()?L"Select a playlist to play, or use the arrow to save it.":
                    !player.folderChosen?L"Sign in below or use the folder icon to find saved playlists.":
                    (player.paneAlive?L"Pick a playlist below, or use the window button at top right to sign in.":
                     L"Use the window button at top right to start Brave, then pick a playlist below.")),
                   30,60,340,40,10.5f,0xffb9b5af);
        }

        const bool seekHot=v.hot==PlayerSeek||playerSeekDrag;
        c.box(music::ui::ProgressX,music::ui::ProgressY,music::ui::ProgressW,3,1.5f,seekHot?0x65ffffff:0x45ffffff);
        if(ratio>0)c.box(music::ui::ProgressX,music::ui::ProgressY,music::ui::ProgressW*ratio,3,1.5f,0xfff0ede7);
        // A handle appears on hover and during the drag, so the bar reads as a
        // control and not only as a picture.
        if(seekable && seekHot)c.box(music::ui::ProgressX+music::ui::ProgressW*ratio-3,music::ui::ProgressY-5,6,13,3,white);

        // The reference transport: crossed-arrow shuffle, bar-and-triangle
        // skips, a filled play/pause in a white circle, and a single-arrow
        // repeat loop with the one-track marker.
        const float cy=music::ui::TransportY;
        auto fill=[&](Ink ink,PointF* points,int count){SolidBrush b{Color(ink)};c.g.FillPolygon(&b,points,count);};
        auto shuffleIcon=[&](float cx,Ink ink){
            Pen p{Color(ink),1.6f};
            p.SetStartCap(LineCapRound);p.SetEndCap(LineCapRound);
            c.g.DrawBezier(&p,cx-9,cy+5,cx-2,cy+5,cx-3,cy-5,cx+5,cy-5);
            c.g.DrawBezier(&p,cx-9,cy-5,cx-2,cy-5,cx-3,cy+5,cx+5,cy+5);
            PointF upper[]={{cx+9,cy-5},{cx+4,cy-8},{cx+4,cy-2}};
            PointF lower[]={{cx+9,cy+5},{cx+4,cy+2},{cx+4,cy+8}};
            fill(ink,upper,3);
            fill(ink,lower,3);
        };
        auto playIcon=[&](float cx,Ink ink){PointF tri[]={{cx-4.5f,cy-7},{cx-4.5f,cy+7},{cx+6,cy}};fill(ink,tri,3);};
        auto pauseIcon=[&](float cx,Ink ink){c.box(cx-6,cy-7,3.6f,14,1.2f,ink);c.box(cx+2.4f,cy-7,3.6f,14,1.2f,ink);};
        auto repeatIcon=[&](float cx,Ink ink,bool one){
            Pen p{Color(ink),1.6f};p.SetStartCap(LineCapRound);p.SetEndCap(LineCapRound);p.SetLineJoin(LineJoinRound);
            // One clockwise arrow enters a gap in the top-right corner. A closed
            // box with two arrowheads read as a stray bracket at this size.
            GraphicsPath loop;
            loop.AddLine(cx+4,cy-6,cx-5,cy-6);
            loop.AddArc(cx-8,cy-6,6.f,6.f,270.f,-90.f);
            loop.AddLine(cx-8,cy-3,cx-8,cy+3);
            loop.AddArc(cx-8,cy,6.f,6.f,180.f,-90.f);
            loop.AddLine(cx-5,cy+6,cx+5,cy+6);
            loop.AddArc(cx+2,cy,6.f,6.f,90.f,-90.f);
            loop.AddLine(cx+8,cy+3,cx+8,cy-2);
            c.g.DrawPath(&p,&loop);
            PointF arrow[]={{cx+9,cy-6},{cx+4,cy-9},{cx+4,cy-3}};
            fill(ink,arrow,3);
            if(one)c.text(L"1",cx-3.6f,cy-6.4f,8,13,7.5f,ink,true,true);
        };
        auto hitAround=[&](int id,float cx,float half){if(v.hot==id)c.box(cx-half,cy-half,half*2,half*2,14,hover);hit(id,cx-half,cy-half,half*2,half*2);};
        const Ink on=0xfff0ede7,off=0xff7f7d84;
        const bool ready=(player.paneAlive || player.localPlayback) && player.track.has && !player.starting;
        const bool canShuffle=ready && player.flags.shuffleKnown;
        const bool canRepeat=ready && player.flags.loop>=0;
        const Ink disabled=0xff626267,pending=0xffcba8ff;
        if(canShuffle&&!player.shufflePending)hitAround(PlayerShuffle,112,16);
        shuffleIcon(112,player.shufflePending?pending:!canShuffle?disabled:player.flags.shuffle?on:off);
        if(ready)hitAround(PlayerPrevious,154,16);
        skipIcon(154,cy,false,ready?on:disabled);
        if(v.hot==PlayerPlay)c.box(181,106,38,38,19,0xfff7f5f0);
        c.box(181,107,38,38,19,!ready?disabled:v.hot==PlayerPlay?0xfff7f5f0:white);
        if(player.track.playing)pauseIcon(200,black);else playIcon(200,black);
        if(ready)hit(PlayerPlay,181,107,38,38);
        if(ready)hitAround(PlayerNext,246,16);
        skipIcon(246,cy,true,ready?on:disabled);
        if(canRepeat&&!player.repeatPending)hitAround(PlayerLoop,288,16);
        repeatIcon(288,player.repeatPending?pending:!canRepeat?disabled:player.flags.loop>0?on:off,canRepeat&&player.flags.loop==2);
        // Added after the transport targets: the time line's band starts below
        // their hit boxes, and the last target wins any shared edge.
        if(seekable)hit(PlayerSeek,music::ui::ProgressX-8,music::ui::ProgressY-4,music::ui::ProgressW+16,15);

        // YouTube volume. This is the page's own player volume, not the Windows
        // endpoint and not the per-app mixer. The number is the page's readback.
        if(v.hot==PlayerVolume)c.box(music::ui::VolumeHitX,music::ui::VolumeHitY,music::ui::VolumeHitW,music::ui::VolumeHitH,12,0x18ffffff);
        const int volume=playerVolumePreview>=0?playerVolumePreview:player.flags.volume;
        {
            Pen p{Color(0xffd8d4ce),1.7f};p.SetStartCap(LineCapRound);p.SetEndCap(LineCapRound);
            SolidBrush b{Color(0xffd8d4ce)};
            PointF speaker[]={{24,176},{29,176},{35,171},{35,189},{29,184},{24,184}};
            c.g.FillPolygon(&b,speaker,6);
            c.g.DrawArc(&p,33,174,10,12,-55,110);
            if(volume>50)c.g.DrawArc(&p,37,171,14,18,-50,100);
        }
        const bool volumeOn=volume>=0;
        const float volumeFraction=volumeOn?float(volume)/100.f:0.f;
        c.box(music::ui::VolumeX,music::ui::VolumeY,music::ui::VolumeW,4,2,0x45ffffff);
        if(volumeFraction>0)c.box(music::ui::VolumeX,music::ui::VolumeY,music::ui::VolumeW*volumeFraction,4,2,0xfff0ede7);
        if(volumeOn)c.box(music::ui::VolumeX+music::ui::VolumeW*volumeFraction-4,music::ui::VolumeY-4,8,12,4,white);
        c.text(volumeOn?percent(volume):L"—",336,171,48,20,9.5f,volumeOn?0xffd8d4ce:0xff6e6e73,false,true);
        if((player.localPlayback || player.paneAlive)&&volumeOn)hit(PlayerVolume,music::ui::VolumeHitX,music::ui::VolumeHitY,music::ui::VolumeHitW,music::ui::VolumeHitH);

        v.drawnPlaylists={};
        if(!v.downloadPlaylist.id.empty()){
            v.playlistCount=0;
            const auto* saved=player.copy(v.downloadPlaylist.id);
            const bool choosing=!saved || v.choosingFormat;
            const bool busy=saved && (saved->busy || saved->paused);
            auto choice=[&](int id,const std::wstring& text,float left,float y,float width,bool primary=false){
                const bool hot=v.hot==id;
                c.box(left,y,width,29,10,primary?(hot?0xffeadfff:0xffd9c5f7):(hot?hover:tile));
                c.text(text,left+3,y,width-6,29,10.5f,primary?black:white,primary,true);
                hit(id,left,y,width,29);
            };
            if(v.hot==DownloadBack)c.box(16,203,28,28,14,hover);
            icon(DownloadBack,0xe72b,16,203,28,28,13);
            c.text(v.downloadPlaylist.title,52,204,322,25,13,white,true);
            if(saved && !busy && !saved->issues.empty() && v.downloadIssue>=0){
                const int total=int(saved->issues.size());
                v.downloadIssue=std::min(v.downloadIssue,total-1);
                const auto& issue=saved->issues[v.downloadIssue];
                c.text(std::wstring(issue.unavailable?L"Unavailable  ·  ":L"Missing  ·  ")+
                       std::to_wstring(v.downloadIssue+1)+L" of "+std::to_wstring(total),
                       24,232,352,20,10.5f,0xffcdb7e6,true);
                c.text(issue.title,24,257,352,25,12,white,true);
                c.text(issue.reason,24,283,352,30,10.5f,0xfff2be80);
                if(v.downloadIssue>0)choice(DownloadPriorIssue,L"Previous",24,324,108);
                choice(DownloadBack,L"Done",144,324,112,true);
                if(v.downloadIssue+1<total)choice(DownloadNextIssue,L"Next",268,324,108);
            }else if(choosing && !busy){
                c.text(L"Save this playlist for offline playback",24,231,352,21,10.5f,0xffc8c4ce);
                auto format=[&](int id,float x,wchar_t glyph,const wchar_t* label,const wchar_t* hint){
                    c.box(x,258,172,64,13,v.hot==id?hover:tile);
                    c.glyph(glyph,x+12,267,24,23,16,0xffd5bdf5);
                    c.text(label,x+43,267,119,22,12,white,true);
                    c.text(hint,x+15,290,149,21,10,0xffc8c4ce);
                    hit(id,x,258,172,64);
                };
                format(DownloadVideo,24,0xe714,L"Video",L"Picture with sound");
                format(DownloadAudio,204,0xe8d6,L"Audio",L"Listen with artwork");
                choice(DownloadLocation,L"Change folder",24,330,172);
                choice(DownloadOnline,L"Play in Brave once",204,330,172);
            }else if(saved){
                std::wstring detail=saved->detail;
                const auto label=std::wstring(saved->video?L"Video":L"Audio")+(saved->total?L"  ·  "+downloadCounts(*saved):L"");
                c.text(label,24,231,busy?276.f:320.f,20,10.5f,0xffcdb7e6,true);
                if(busy && saved->progress>=0)c.text(percent(saved->progress),304,231,68,20,10.5f,white,false,true);
                const bool details=!busy && !saved->issues.empty();
                c.text(detail,24,252,details?275.f:352.f,25,10,saved->failed?0xfff2be80:0xffc8c4ce);
                if(details){
                    if(v.hot==DownloadDetails)c.box(303,252,73,25,10,hover);
                    c.text(L"Details  ›",303,252,73,25,10.5f,0xffd5bdf5,true,true);
                    hit(DownloadDetails,303,252,73,25);
                }
                if(busy){
                    c.box(24,282,352,3,1.5f,0x35ffffff);
                    if(saved->progress>0)c.box(24,282,352.f*saved->progress/100.f,3,1.5f,0xffd5bdf5);
                    choice(saved->paused?DownloadResume:DownloadPause,saved->paused?L"Resume":L"Pause",24,295,172,true);
                    choice(DownloadCancel,L"Cancel remaining",204,295,172);
                    if(!saved->folder.empty())choice(DownloadOpen,L"Open folder",24,331,172);
                    choice(DownloadOnline,L"Play in Brave once",204,331,172);
                }else{
                    const int action=downloadSheetAction(*saved);
                    choice(action,playerControlLabel(action,player),24,283,172,action!=DownloadOpen);
                    choice(DownloadChangeFormat,L"Change format",204,283,172);
                    choice(DownloadLocation,L"Change folder",24,319,172);
                    choice(DownloadOnline,L"Play in Brave once",204,319,172);
                    if(action!=DownloadOpen && !saved->folder.empty())icon(DownloadOpen,0xe8b7,348,228,28,24,13);
                }
            }
        }else{
        // The local index stays available even when Brave cannot sign in.
        const auto auth=player.library.auth;
        const bool signedOut=auth==music::library::AuthState::SignedOut;
        const bool signedIn=auth==music::library::AuthState::SignedIn;
        const bool authUnknown=auth==music::library::AuthState::Unknown;
        const bool brave=music::runtime::install().found();
        const bool cacheAvailable=!player.library.lists().empty() || player.archivedCount;
        // A proven signed-out session must not hide playlists already on disk.
        const bool showCachedList=(player.folderChosen || player.showCached)&&cacheAvailable;
        int attention=0;
        auto attentionRow=[&](const wchar_t* origin){
            const auto* read=player.library.read(origin);
            if(!signedIn||!player.library.everSynced||!read)return;
            const bool signIn=read->marker==L"out";
            if(!signIn&&read->ok)return;
            const wchar_t* label=signIn?(std::wstring(origin)==L"video"?L"YouTube is not signed in here":L"YouTube Music is not signed in here")
                                       :(std::wstring(origin)==L"video"?L"YouTube library could not be read":L"YouTube Music library could not be read");
            const int action=signIn?(std::wstring(origin)==L"video"?PlayerSignInVideo:PlayerSignInMusic):PlayerRetry;
            const wchar_t* tag=signIn?L"Sign in":L"Retry";
            float y=music::ui::RollerTop+attention*(music::ui::SignInRowHeight+2);
            if(v.hot==action)c.box(16,y,368,music::ui::SignInRowHeight,11,hover);
            c.text(label,30,y+3,270,18,10.5f,0xffe0a33a,true);
            c.text(tag,330,y+4,46,16,9.5f,0xffcba8ff,false,true);
            hit(action,16,y,368,music::ui::SignInRowHeight);
            ++attention;
        };
        if(player.showingArchive && !player.signingIn){
            const float y=music::ui::RollerTop;
            if(v.hot==PlayerArchive)c.box(20,y,32,24,10,hover);
            c.glyph(0xe72b,20,y,32,24,12,white);
            c.text(L"Archived playlists · "+std::to_wstring(player.archivedCount),56,y,300,24,12,white,true);
            hit(PlayerArchive,20,y,330,24);
            ++attention;
        }else if(signedIn&&!player.signingIn){
            attentionRow(L"video");
            attentionRow(L"music");
        }else if(signedOut && !player.signingIn && showCachedList && player.folderChosen && brave){
            button(PlayerSignInMusic,L"Sign in to refresh your library",24,music::ui::RollerTop,352,24);
            ++attention;
        }

        const int total=!player.signingIn&&((signedIn&&player.library.everSynced)||showCachedList)?int(player.library.lists().size()):0;
        v.playlistCount=total;
        const float listTop=music::ui::RollerTop+attention*(music::ui::SignInRowHeight+2)+4.f;
        if(player.signingIn||((!signedIn||!player.library.everSynced)&&!showCachedList)){
            const float titleY=listTop+22.f, textY=listTop+48.f, actionY=listTop+88.f;
            if(player.signingIn){
                c.text(L"Sign-in in progress",30,titleY,340,24,13,white,true);
                c.text(L"Finish signing in in the sign-in window. This page will update when it's done.",
                       30,textY,340,32,10,0xffb9b5af,false,true);
                button(PlayerCancelSignIn,L"Cancel",70,actionY,120,28);
            }else if(signedOut){
                c.text(L"Sign in to YouTube Music",30,titleY,340,24,13,white,true);
                c.text(L"Sign in in the window that opens; your playlists will appear here automatically.",
                       30,textY,340,34,10,0xffb9b5af,false,true);
                if(cacheAvailable){
                    button(PlayerSignInMusic,L"Sign in",24,actionY,160,28);
                    button(PlayerShowCached,L"Cached playlists",208,actionY,160,28);
                }else{
                    button(PlayerSignInMusic,L"Sign in to YouTube Music",70,actionY,260,28);
                }
                c.text(L"Create, edit or add to playlists in the pane; the player itself needs no browser.",
                       30,actionY+50,340,24,8.5f,0xff918e96,false,true);
            }else if(authUnknown){
                const bool checking=music::ui::checking(player);
                c.text(checking?L"Checking YouTube Music…":L"Couldn't check YouTube Music",
                       30,titleY,340,24,13,white,true);
                c.text(checking?L"Looking for your signed-in session. This can take a few seconds.":
                       (cacheAvailable?L"Check again, sign in, or open the browser. Your cached playlists are still here.":
                                      L"Check again, sign in, or open the browser."),
                       30,textY,340,34,10,0xffb9b5af,false,true);
                if(!checking){
                    // The action row is deliberately inside the measured 376 px
                    // page, not below the roller: every state ends with at least
                    // one visible, hit-testable way forward.
                    if(brave){
                        button(PlayerSync,L"Check again",24,actionY,160,28);
                        button(PlayerSignInMusic,L"Sign in",208,actionY,160,28);
                        button(PlayerOpenBrowser,L"Open browser",24,actionY+34,160,24);
                        if(cacheAvailable)button(PlayerShowCached,L"Cached playlists",208,actionY+34,160,24);
                    }else{
                        button(PlayerGetBrave,L"Get Brave",70,actionY,260,28);
                        if(cacheAvailable)button(PlayerShowCached,L"Cached playlists",70,actionY+34,260,24);
                    }
                }
            }else{
                // Signed in, but this launch has not read the library yet. The
                // read gets the same deadline as an auth check: a locked profile
                // must end in a retry card, not a permanent "Reading…".
                const bool reading=music::ui::checking(player);
                c.text(reading?L"Signed in":L"Couldn't read your library",30,titleY,340,24,13,white,true);
                c.text(reading?L"Reading your playlists…":
                       L"Check again, or open the browser and finish signing in there.",
                       30,textY,340,34,10,0xffb9b5af,false,true);
                if(!reading){
                    if(brave){
                        button(PlayerSync,L"Check again",24,actionY,160,28);
                        button(PlayerOpenBrowser,L"Open browser",208,actionY,160,28);
                        if(cacheAvailable)button(PlayerShowCached,L"Cached playlists",70,actionY+34,260,24);
                    }else{
                        button(PlayerGetBrave,L"Get Brave",70,actionY,260,28);
                    }
                }
            }
        }else if(total==0 && player.archivedCount){
            c.text(L"All playlists archived",30,listTop+18,340,24,13,white,true);
            button(PlayerArchive,L"View archive",70,listTop+52,260,28);
        }else if(total==0){
            const bool reading=music::ui::checking(player);
            c.text(reading?L"Reading your playlists…":L"No playlists yet",30,listTop+22,340,24,13,white,true);
            c.text(reading?L"This can take a few seconds.":
                   L"Create, edit or add to playlists in the pane; the player itself needs no browser.",
                   30,listTop+50,340,34,10,0xffb9b5af,false,true);
            if(!reading){
                if(brave)button(PlayerSync,L"Check again",70,listTop+96,260,28);
                else button(PlayerGetBrave,L"Get Brave",70,listTop+96,260,28);
            }
        }else{
            const int selected=std::clamp(player.selected,0,total-1);
            v.drawnSelection=selected;
            if(showCachedList && !player.folderChosen){
                c.text(L"Cached playlists · not refreshed",30,listTop-16,340,14,9,0xffcba8ff,false,true);
            }
            const bool shortRoller=attention>0;
            const int count=shortRoller?3:5;
            const bool scrollable=total>count;
            v.rollerSlots=count;
            v.rollerTop=listTop;
            v.rollerHeight=shortRoller?102.f:146.f;
            if(scrollable){
                v.thumbHeight=std::max(18.f,v.rollerHeight*count/total);
                v.thumbTop=listTop+(v.rollerHeight-v.thumbHeight)*selected/(total-1);
                c.box(379,listTop,4,v.rollerHeight,2,0xff343437);
                const bool hot=v.hot==PlayerScrollbar || v.pressed==PlayerScrollbar;
                c.box(hot?377.f:378.f,v.thumbTop,hot?8.f:6.f,v.thumbHeight,3,hot?white:0xff99999f);
                hit(PlayerScrollbar,370,listTop,22,v.rollerHeight);
            }
            const float tops5[]={0.f,24.f,54.f,92.f,122.f};
            const float tops3[]={0.f,32.f,72.f};
            for(int offset=-count/2;offset<=count/2;++offset){
                const int index=selected+offset;
                if(index<0||index>=total)continue;
                const int distance=std::abs(offset);
                const float h=distance==0?38.f:(distance==1?30.f:24.f);
                const float w=(distance==0?368.f:(distance==1?332.f:300.f))-(scrollable?18.f:0.f);
                const float x=(music::ui::PageWidth-w-(scrollable?18.f:0.f))*.5f;
                const float top=listTop+(shortRoller?tops3[offset+1]:tops5[offset+2]);
                const auto& rows=player.library.lists();
                const bool moving=v.moveFrom>=0 && v.moveFrom<total && v.moveTo>=0 && v.moveTo<total &&
                    rows[v.moveFrom].id==v.pressedPlaylistId && rows[v.moveTo].id==v.moveTarget;
                int source=index;
                if(moving){
                    if(index==v.moveTo)source=v.moveFrom;
                    else if(index>=v.moveFrom && index<v.moveTo)++source;
                    else if(index<=v.moveFrom && index>v.moveTo)--source;
                }
                const auto& playlist=rows[source];
                const bool pinned=source<player.pinnedCount;
                const bool active=player.track.has && player.track.playing &&
                    !playlist.id.empty() && playlist.id==player.track.playlistId;
                if(moving && index==v.moveTo)c.box(x,top,w,h,13,0xff463956);
                else if(v.hot==PlayerRowFirst+index)c.box(x,top,w,h,13,hover);
                else if(distance==0)c.box(x,top,w,h,14,tile);
                const Ink ink=active?0xffcdb7e6:distance==0?white:(distance==1?0xffc8c4be:0xff918e96);
                const float size=distance==0?12.5f:(distance==1?11.f:10.f);
                const int slot=offset+2,action=PlayerDownloadFirst+slot;
                v.drawnPlaylists[slot]=playlist;
                const auto* saved=player.copy(playlist.id);
                const bool busy=saved && (saved->busy || saved->paused);
                const bool showCount=saved && saved->total>saved->unavailable && (busy || !saved->complete);
                const float mid=top+h*.5f,more=x+w-30,left=more-32;
                const int grip=PlayerGripFirst+slot,options=PlayerMoreFirst+slot;
                auto dots=[&](float cx,bool handle,Ink color){
                    SolidBrush brush{Color(color)};
                    if(handle){
                        for(int col:{-1,1})for(int dot=-1;dot<=1;++dot)
                            c.g.FillEllipse(&brush,cx+col*2.3f-1.15f,mid+dot*4.25f-1.15f,2.3f,2.3f);
                    }else for(int col=-1;col<=1;++col)
                        c.g.FillEllipse(&brush,cx+col*4.6f-1.3f,mid-1.3f,2.6f,2.6f);
                };
                if(!player.showingArchive){
                    if(v.hot==grip)c.box(x+3,mid-11,22,22,8,hover);
                    dots(x+14,true,v.hot==grip || (moving && index==v.moveTo)?white:0xff918b99);
                    hit(grip,x,top,28,h);
                }
                if(pinned){
                    // Angled pushpin, with a fine stem distinguishable at 100% DPI.
                    const float px=x+36;
                    PointF head[]={{px-1,mid-4},{px+1,mid-6},{px+6,mid-1},{px+4,mid+1},
                                   {px+3,mid+.4f},{px+1,mid+3},{px+.6f,mid+5},{px-5,mid-.6f},
                                   {px-3,mid-1},{px-.4f,mid-3}};
                    SolidBrush pin{Color(0xffd5bdf5)};c.g.FillPolygon(&pin,head,10);
                    Pen stem(Color(0xffd5bdf5),1.25f);
                    c.g.DrawLine(&stem,px-1,mid+1,px-5.5f,mid+5.5f);
                }
                const float titleX=x+(player.showingArchive?14.f:pinned?48.f:34.f);
                const float titleW=left-titleX-(showCount?60.f:3.f);
                if(active)c.text(playlist.title,titleX,top+(h-19)*.5f+.65f,titleW,19,size,0x459768bf,distance==0);
                c.text(playlist.title,titleX,top+(h-19)*.5f,titleW,19,size,ink,distance==0);
                if(v.hot==action)c.box(left,mid-std::min(h,28.f)*.5f,32,std::min(h,28.f),11,0x28ffffff);
                if(showCount)c.text(std::to_wstring(saved->saved)+L"/"+std::to_wstring(saved->total-saved->unavailable),
                                   left-56,mid-9,56,18,9,0xffc8c4ce,false,true);
                if(busy && !saved->paused){
                    Pen base(Color(0x45ffffff),1.6f),arc(Color(0xffdbc1ff),1.8f);
                    c.g.DrawEllipse(&base,left+9,mid-7,14.f,14.f);
                    c.g.DrawArc(&arc,left+9,mid-7,14.f,14.f,-90.f,saved->progress<0?90.f:std::max(5.f,3.6f*saved->progress));
                }else{
                    const wchar_t glyph=!saved?0xe896:saved->paused?0xe769:saved->update?0xe72c:
                        saved->complete && !saved->failed?0xe73e:0xe72c;
                    c.glyph(glyph,left,top,32,h,distance==0?15.f:14.f,v.hot==action?white:
                            !saved?ink:saved->failed?0xfff2be80:saved->update?0xffd5bdf5:0xffa7ddc3);
                }
                const float titleHit=x+(player.showingArchive?0.f:28.f);
                hit(PlayerRowFirst+index,titleHit,top,left-titleHit,h);
                hit(action,left,top,32,h);
                if(v.hot==options)c.box(more,mid-11,24,22,8,hover);
                if(player.showingArchive)c.glyph(0xe7a7,more,top,24,h,12,0xffd5bdf5);
                else dots(more+12,false,v.hot==options?white:ink);
                hit(options,more,top,30,h);
            }
            if(player.archivedCount && !player.showingArchive){
                const float y=std::max(354.f,listTop+v.rollerHeight);
                const auto label=L"Archived · "+std::to_wstring(player.archivedCount);
                if(v.hot==PlayerArchive)c.box(132,y,136,376-y,8,hover);
                c.text(label,132,y,136,376-y,10,0xffd5bdf5,true,true);
                hit(PlayerArchive,132,y,136,376-y);
            }
        }
        }
        if(v.playerFocus){
            const int focused=v.playerFocus==PlayerRowFirst?PlayerRowFirst+player.selected:v.playerFocus;
            const auto found=std::find_if(v.hits.begin(),v.hits.end(),[&](const Hit& h){return h.action==focused;});
            if(found!=v.hits.end()){
                const auto& r=found->rect;
                GraphicsPath ring;roundPath(ring,r.X-dx+1,r.Y+1,r.Width-2,r.Height-2,8);
                Pen pen(Color(0xffcfb9ef),1.5f);c.g.DrawPath(&pen,&ring);
            }
        }
        break;}
    case Page::Settings:{
        c.text(L"Island settings",24,23,328,27,16,white,true);
        auto rows=settingsRows();for(int i=0;i<7;++i){auto& row=rows[i];float y=52.f+i*33;c.text(row.label,26,y,303,28,13);c.box(328,y+4,40,20,10,row.value?white:line);
            c.box(331.f+(row.value?19.f:0.f),y+7,14,14,7,row.value?black:muted);hit(HoverOption+i,20,y,360,31);}
        auto folderRow=[&](const wchar_t* label,const content::Path& folder,int action,float y){
            c.box(20,y,360,32,10,tile);
            c.text(label,28,y+1,100,30,12);
            c.text(folderLabel(folder),130,y+1,198,30,10,muted);
            c.text(L"Change",334,y+1,44,30,9,muted);
            hit(action,20,y,360,32);
        };
        folderRow(L"Screenshots",content::screenshotFolder(),ScreenshotFolder,290);
        folderRow(L"Videos",content::videoFolder(),VideoFolder,326);
        c.text(L"Windows notifications",26,367,182,28,13);button(NoticeAccess,text::truncate(instruments::noticeStatus(),145,10,false),204,368,163,26);
        c.text(L"Allowed apps",26,404,182,28,13);button(AllowedAppsOption,L"Choose",204,405,163,26);break;}
    default:break;
    }
    if(!feedback.empty() && GetTickCount64()<messageUntil){float y=fullHeight()-28;c.box(34,y,332,23,11,0xff363538);c.text(feedback,40,y,320,23,11,white,false,true);}
    c.g.Restore(save);
}

