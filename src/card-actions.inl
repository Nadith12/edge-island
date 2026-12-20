void pulseCard(){
    if(content::recording())content::checkRecording();
    if(anyIslandOpen()){
        // The Network page is the player. Tick it independently of Widgets so a
        // second island showing Widgets cannot starve its one-second refresh.
        if(anyIslandPage(Page::Widgets) && GetTickCount64()-lastStats>=950){stats=instruments::sample(true);lastStats=GetTickCount64();}
        if(page==Page::Network || anyIslandPage(Page::Network))music::ui::tick();
        if(anyIslandPage(Page::Calls))devices=instruments::calls();
        if(anyIslandPage(Page::Notices)){static ULONGLONG last{};if(GetTickCount64()-last>10000){last=GetTickCount64();instruments::connectNotices(island.hwnd,false);}}
        if(anyIslandPage(Page::Widgets) && !city.empty() && GetTickCount64()-lastWeather>=1800000)weatherRefresh();
        renderIslands();
    }
    const bool hadFeedback=!feedback.empty();
    if(GetTickCount64()>=messageUntil){
        feedback.clear();
        // closeBanner started the next notice's timer before this explanation
        // was visible. Give that notice its full dwell after the line expires.
        if(bannerFeedback){
            bannerFeedback=false;
            if(bannerShowing && !bannerQueue.empty()){
                KillTimer(island.hwnd,BannerTimeout);
                SetTimer(island.hwnd,BannerTimeout,4500,nullptr);
            }
        }
    }
    // The floating panels draw the same transient line. Repaint while a message
    // is live and once more when it expires; do not repaint a dead panel forever.
    if(panel.visible && (hadFeedback || GetTickCount64()<messageUntil))render(panel);
    updateCardTimer();
}
void cityKey(wchar_t key){
    if(key==VK_ESCAPE)typingCity=false;
    else if(key==VK_RETURN){if(!draftCity.empty()){city=draftCity;saveCardValue(L"Widgets",L"City",city);weatherRefresh();}typingCity=false;}
    else if(key==VK_BACK){if(!draftCity.empty())draftCity.pop_back();}
    else if(key>=32 && draftCity.size()<80)draftCity+=key;
    if(!typingCity && activeIsland && activeIsland->pageIndex!=int(Page::Network))
        SetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE,GetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE)|WS_EX_NOACTIVATE);
    renderIslands();
}
void chooseCaptureFolder(bool screenshots,HWND owner){
    auto current=screenshots?content::screenshotFolder():content::videoFolder();
    modalCard=true;
    auto chosen=content::pickFolder(owner,current);
    modalCard=false;
    if(chosen.empty()){render(panel);renderIslands();return;}
    auto shots=content::screenshotFolder(),videos=content::videoFolder();
    if(screenshots)shots=chosen;else videos=chosen;
    if(savePrefString(screenshots?L"ScreenshotFolder":L"VideoFolder",chosen.wstring())){
        content::setSaveFolders(shots,videos);
        cardFeedback((screenshots?L"Screenshots save to ":L"Videos save to ")+folderLabel(chosen));
    }
    render(panel);renderIslands();
}
void captureScreenshot(int display){
    auto closeForCapture=[&](View& v){v.started=0;v.goal=v.progress=0;v.frames={};
        if(v.topHoverPending){v.topHoverPending=false;KillTimer(v.hwnd,TopHover);}
        v.tracking=false;v.hint=false;v.reveal=false;};
    closeForCapture(island);for(auto& i:extraIslands)closeForCapture(*i);dismiss();
    // With replacement off the stock taskbar is visible, so hide the dock for a clean
    // desktop. With it on the dock is the taskbar, and the stock bar is hidden already.
    bool hideDock=!replacement && IsWindowVisible(dock.hwnd);
    if(hideDock)hideDockNow(dock);
    renderIslands();DwmFlush();Sleep(50);
    auto image=content::captureScreen(display);
    if(hideDock)showDock(dock,true);
    if(image)editor::openShot(std::move(image),activeIsland->monitor);
    else cardFeedback(L"Could not capture the screen");
}
void startRecording(int display){
    content::toggleRecording(display);
    if(content::recording())cardFeedback(captureTargetName(display)+(content::recordingAudio()?L" · system sound":L" · no system sound"));
    else cardFeedback(L"Recording could not start");
}
const content::Notice* findNotice(unsigned serial){
    auto it=std::find_if(content::notices.begin(),content::notices.end(),[serial](const auto& n){return n.serial==serial;});
    return it==content::notices.end()?nullptr:&*it;
}
void closeBanner(unsigned serial){
    bool frontShowing=bannerShowing && !bannerQueue.empty() && bannerQueue.front().serial==serial;
    bannerQueue.erase(std::remove_if(bannerQueue.begin(),bannerQueue.end(),[serial](const auto& n){return n.serial==serial;}),bannerQueue.end());
    if(frontShowing){
        // Removing the front must not strand the next queued banner. Keep the banner
        // showing and give its new front a fresh dwell, exactly as the timeout does.
        bannerShowing=!bannerQueue.empty();
        if(!bannerShowing)bannerOwner=&island;
        KillTimer(island.hwnd,BannerTimeout);
        if(bannerShowing)SetTimer(island.hwnd,BannerTimeout,4500,nullptr);
        renderIslands();
    }
}
void forgetNotice(unsigned serial){
    closeBanner(serial);
    content::notices.erase(std::remove_if(content::notices.begin(),content::notices.end(),[serial](const auto& n){return n.serial==serial;}),content::notices.end());
    noticeOffset=std::clamp(noticeOffset,0,std::max(0,int(content::notices.size())-3));
}
enum class NoticeClick {Opened,WindowsCenter,NoTarget,Failed};
using NoticeOpener = bool(*)(const notices::Info&,std::wstring*);
bool showWindowsNotice(){
    return notificationCentreVisible() || openNotificationCentre()!=NoticeRoute::None;
}
NoticeClick activateNotice(const notices::Info& action,NoticeOpener opener=notices::open,
                           bool (*openCenter)()=showWindowsNotice,
                           bool (*invokeNative)(const notices::Info::NativeCard&)=toasts::invokeNativeCard){
    if(!action.actionable())return NoticeClick::NoTarget;
    std::wstring error;
    const bool centerOpened=action.nativeToast && openCenter();
    if(centerOpened && invokeNative(action.card))return NoticeClick::Opened;
    if(action.kind!=notices::Kind::None && opener(action,&error))return NoticeClick::Opened;
    return centerOpened?NoticeClick::WindowsCenter:NoticeClick::Failed;
}
void finishNoticeClick(unsigned serial,NoticeClick result){
    if(result==NoticeClick::Opened)forgetNotice(serial);
    else if(result==NoticeClick::WindowsCenter)cardFeedback(L"Select the original notification in Windows");
    else if(result==NoticeClick::NoTarget)cardFeedback(L"This notice has nothing to open");
    else cardFeedback(L"Could not open this notice");
}
void finishBannerClick(unsigned serial,NoticeClick result){
    if(result==NoticeClick::Opened){forgetNotice(serial);return;}
    if(result==NoticeClick::WindowsCenter){closeBanner(serial);return;}
    // Keep an unclickable notice in the list, close the banner, and open the
    // owner island so the explanation is visible even when the click landed on
    // a closed island's banner. A queued banner waits until the line expires.
    View* owner=bannerOwner;
    closeBanner(serial);
    bannerFeedback=true;
    cardFeedback(result==NoticeClick::NoTarget?L"This notice has nothing to open":L"Could not open this notice");
    if(owner && owner->hwnd && !owner->fullscreen){
        focusIsland(*owner);owner->hint=false;owner->reveal=false;animate(*owner,1);
    }
}
void openClipboardNotice(unsigned serial,View& owner){
    forgetNotice(serial);
    focusIsland(owner);
    filterIndex=0;clipOffset=0;
    owner.hint=false;owner.reveal=true;owner.openedFromEdge=false;
    selectPage(Page::Clips);
}
void clickNotice(unsigned serial,NoticeOpener opener=notices::open){
    auto notice=findNotice(serial);
    if(!notice)return;
    // ShellExecuteEx can pump messages, so copy the per-notice action before it
    // runs; the notice list may change while the target is opening.
    auto action=notice->action;
    if(action.kind==notices::Kind::Clipboard){openClipboardNotice(serial,*activeIsland);return;}
    auto result=activateNotice(action,opener);
    finishNoticeClick(serial,result);
}
void clickBanner(unsigned serial,NoticeOpener opener=notices::open){
    auto it=std::find_if(bannerQueue.begin(),bannerQueue.end(),[serial](const auto& n){return n.serial==serial;});
    if(it==bannerQueue.end())return;
    auto action=it->action;
    if(action.kind==notices::Kind::Clipboard){openClipboardNotice(serial,bannerOwner?*bannerOwner:*activeIsland);return;}
    auto result=activateNotice(action,opener);
    finishBannerClick(serial,result);
}
void beginCapture(CapturePick kind){
    capturePick=CapturePick::None;
    if(screen::displays().size()<=1){
        if(kind==CapturePick::Record)startRecording(-1);else captureScreenshot(-1);
        return;
    }
    feedback.clear();messageUntil=0;
    capturePick=kind;renderIslands();
}
bool chooseDownloadFolder(View& view){
    for(const auto& copy:music::downloads::snapshot()){
        if(copy.busy || copy.paused){
            music::ui::message(L"Finish or cancel downloads before changing folders.");
            return false;
        }
    }
    modalCard=true;
    const auto folder=content::pickFolder(view.hwnd,music::downloads::root(),
        L"Choose where Edge Island saves and looks for playlists");
    modalCard=false;
    if(folder.empty())return false;
    if(!music::downloads::setRoot(folder.wstring())){
        music::ui::message(L"Can’t save here. Choose a writable folder.");
        return false;
    }
    music::ui::refreshDownloads();
    return true;
}
void manageDownload(View& v,music::Playlist playlist){
    if(playlist.id.empty())return;
    if(music::downloads::root().empty() && !chooseDownloadFolder(v))return;
    v.downloadPlaylist=std::move(playlist);
    v.downloadIssue=-1;
    v.choosingFormat=false;
    v.playerFocus=0;
}
void downloadCommand(View& view,int id){
    if(id==DownloadLocation){
        if(chooseDownloadFolder(view)){
            view.downloadPlaylist={};
            view.playerFocus=0;
            music::ui::message(L"Checking your download folder…");
        }
        return;
    }
    const auto playlist=view.downloadPlaylist;
    if(playlist.id.empty())return;
    const auto player=music::ui::state();
    const auto* saved=player.copy(playlist.id);
    view.playerFocus=0;
    switch(id){
    case DownloadDetails:view.downloadIssue=0;break;
    case DownloadPriorIssue:view.downloadIssue=std::max(0,view.downloadIssue-1);break;
    case DownloadNextIssue:++view.downloadIssue;break;
    case DownloadBack:
        if(view.downloadIssue>=0){view.downloadIssue=-1;return;}
        if(view.choosingFormat && saved){view.choosingFormat=false;return;}
        view.downloadPlaylist={};
        break;
    case DownloadChangeFormat:view.choosingFormat=true;break;
    case DownloadOnline:
        view.downloadPlaylist={};
        music::ui::playOnlineOnce(playlist);
        break;
    case DownloadRecheck:
        if(saved && !saved->busy && !saved->paused){
            music::downloads::checkUpdates(playlist.id);
            music::ui::message(L"Checking track availability…");
        }
        break;
    case DownloadAudio:case DownloadVideo:case DownloadRetry:case DownloadUpdate:
        if(saved && (saved->busy || saved->paused))break;
        if((id==DownloadRetry || id==DownloadUpdate) && !saved)break;
        music::downloads::start(playlist,id==DownloadVideo || (id!=DownloadAudio && saved && saved->video));
        view.choosingFormat=false;
        music::ui::refreshDownloads();
        break;
    case DownloadPause:case DownloadResume:music::downloads::pause(playlist.id,id==DownloadPause);break;
    case DownloadCancel:music::downloads::cancel(playlist.id);break;
    case DownloadOpen:
        if(!saved || saved->folder.empty() || reinterpret_cast<INT_PTR>(ShellExecuteW(view.hwnd,L"explore",
                saved->folder.c_str(),nullptr,nullptr,SW_SHOWNORMAL))<=32)
            music::ui::message(L"Folder unavailable. Use Change folder to locate it.");
        break;
    }
}
void cardAction(int id){
    if(page==Page::Network && id==PlayerArchive){
        music::ui::toggleArchive();
        activeIsland->hot=activeIsland->playerFocus=0;
        renderIslands();return;
    }
    if(page==Page::Network && playlistHandle(id)){
        if(const auto* row=drawnPlaylist(*activeIsland,id)){
            if(music::ui::state().showingArchive)
                music::ui::editPlaylist(row->id,music::ui::PlaylistEdit::Restore);
            else {
                POINT pt{};GetCursorPos(&pt);
                playlistMenu(*activeIsland,*row,pt);
            }
        }
        renderIslands();return;
    }
    auto pick=[&](bool many){modalCard=true;auto paths=content::pickFiles(activeIsland->hwnd,many);modalCard=false;return paths;};
    if(id>=SlotFirst && id<SlotFirst+6){
        auto& path=slots[id-SlotFirst];
        if(path.empty() || GetKeyState(VK_SHIFT)<0){
            auto files=pick(false);if(!files.empty()){path=files[0].wstring();saveCardValue(L"Shortcuts",std::to_wstring(id-SlotFirst),path);}
        }else if((INT_PTR)ShellExecuteW(nullptr,L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL)<=32)cardFeedback(L"Shortcut target is unavailable");
        renderIslands();return;
    }
    if(page==Page::Network && downloadAction(id)){
        if(const auto* row=drawnPlaylist(*activeIsland,id))manageDownload(*activeIsland,*row);
        renderIslands();return;
    }
    if(page==Page::Network && id>=DownloadBack && id<=DownloadNextIssue){
        downloadCommand(*activeIsland,id);
        renderIslands();return;
    }
    if(id>=PlayerRowFirst && page==Page::Network){
        music::ui::playIndex(id-PlayerRowFirst);renderIslands();return;
    }
    if(id>=CaptureTargetFirst && id<CaptureTargetFirst+64){
        int target=id-CaptureTargetFirst-1;
        auto monitors=screen::displays();
        if(target<0 || size_t(target)>=monitors.size())target=-1;
        captureDevice=target<0?L"":monitors[target].device;
        saveCardValue(L"Capture",L"Screen",target<0?L"all":captureDevice);
        auto kind=capturePick;
        capturePick=CapturePick::None;
        if(kind==CapturePick::Record)startRecording(target);else captureScreenshot(target);
        updateCardTimer();renderIslands();return;
    }
    switch(id){
    case Palette:palette=(palette+1)%4;saveCardValue(L"Music",L"Palette",std::to_wstring(palette));break;
    case NoticeClear:content::notices.clear();bannerQueue.clear();bannerShowing=false;bannerOwner=&island;KillTimer(island.hwnd,BannerTimeout);noticeOffset=0;break;
    case NoticeAccess:
        if(instruments::noticeStatus()==L"Access is off"){
            if(!openUri(L"ms-settings:privacy-notifications"))cardFeedback(L"Windows notification settings could not open");
        }else instruments::connectNotices(island.hwnd,true);
        break;
    case NoticeBack:--noticeOffset;break;case NoticeForward:++noticeOffset;break;
    case NoticeOpenFirst:case NoticeOpenFirst+1:case NoticeOpenFirst+2:{
        int slot=id-NoticeOpenFirst;
        clickNotice(pressedNoticeSerial?pressedNoticeSerial:noticeHitSerial[slot]);
        break;}
    case NoticeBannerOpen:{
        unsigned serial=pressedNoticeSerial?pressedNoticeSerial:(bannerQueue.empty()?0:bannerQueue.front().serial);
        if(serial)clickBanner(serial);
        break;}
    case ShelfAdd:{auto paths=pick(true);content::addFiles(paths);if(!paths.empty())shelfIndex=int(content::shelf.size())-1;break;}
    case ShelfBack:shelfIndex=std::max(0,shelfIndex-1);break;
    case ShelfForward:shelfIndex=std::min(shelfIndex+1,std::max(0,int(content::shelf.size())-1));break;
    case ShelfCopy:case ShelfDrag:if(!content::shelf.empty()){bool copied=content::copyFiles({content::shelf[shelfIndex]});cardFeedback(copied?L"File copied":L"Could not copy file");}break;
    case ShelfRemove:if(!content::shelf.empty()){content::shelf.erase(content::shelf.begin()+shelfIndex);shelfIndex=std::max(0,shelfIndex-1);}break;
    case FilterAll:case FilterImage:case FilterFiles:case FilterText:filterIndex=id-FilterAll;clipOffset=0;break;
    case ClipClear:content::clips.clear();clipOffset=0;break;
    case ClipLayout:clipList=!clipList;break;
    case ClipBack:--clipOffset;break;case ClipForward:++clipOffset;break;
    case ClipPick0:case ClipPick1:case ClipPick2:{auto ids=filteredClips();int i=clipOffset+id-ClipPick0;if(i>=0 && size_t(i)<ids.size()){bool copied=content::restoreClip(ids[i]);cardFeedback(copied?L"Copied to clipboard":L"Could not copy item");}break;}
    case FocusToggle:case TimerToggle:toggleTimer();break;
    case TimerMore:case TimerLess:{int next=std::clamp(minutes+(id==TimerMore?5:-5),5,120);if(!breakTime){timerSeconds=std::max(1,remaining()+(next-minutes)*60);
        if(deadline){deadline=GetTickCount64()+timerSeconds*1000ull;SetTimer(dock.hwnd,FocusEnd,timerSeconds*1000,nullptr);}}minutes=next;break;}
    case WeatherEdit:typingCity=true;draftCity=city;SetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE,GetWindowLongPtrW(activeIsland->hwnd,GWL_EXSTYLE)&~WS_EX_NOACTIVATE);SetForegroundWindow(activeIsland->hwnd);SetFocus(activeIsland->hwnd);break;
    case NightToggle:tint();break;
    case BatteryInfo:{
        const auto& b=state.controls.battery;
        const int level=statusIcons::percent(b);
        cardFeedback(level>=0?percent(level)+L" · "+statusIcons::powerLabel(b):
                     statusIcons::noBattery(b)?L"AC power · No battery":L"Battery information unavailable");
        break;}
    case CaptureFull:beginCapture(CapturePick::Screenshot);break;
    case CaptureSnip:
        activeIsland->started=0;activeIsland->goal=activeIsland->progress=0;activeIsland->frames={};
        if(activeIsland->topHoverPending){activeIsland->topHoverPending=false;KillTimer(activeIsland->hwnd,TopHover);}
        activeIsland->hint=false;activeIsland->reveal=false;
        renderIslands();syncElapsed();updateCardTimer();DwmFlush();
        if((INT_PTR)ShellExecuteW(nullptr,L"open",L"ms-screenclip:",nullptr,nullptr,SW_SHOWNORMAL)<=32)
            cardFeedback(L"Windows Snipping Tool could not open");
        break;
    case CaptureRecord:
        if(content::recording()){content::toggleRecording();cardFeedback(L"Check Notices for the capture result");}
        else beginCapture(CapturePick::Record);
        break;
    case CapturePickCancel:capturePick=CapturePick::None;break;
    case CaptureTrim:{
        if(content::recording()){cardFeedback(L"Stop the recording before trimming");break;}
        auto last=content::lastRecording();
        if(last.empty()){cardFeedback(L"Record a clip first");break;}
        trim::open(last,activeIsland->monitor);break;}
    case ScreenshotFolder:chooseCaptureFolder(true,activeIsland->hwnd);break;
    case VideoFolder:chooseCaptureFolder(false,activeIsland->hwnd);break;
    case SelectMic:case SelectSpeaker:instruments::cycleAudio(id==SelectMic);devices=instruments::calls();break;
    case MicMute:instruments::muteMic();devices=instruments::calls();break;
    case MicTest:case SpeakerTest:instruments::testAudio(id==MicTest);devices=instruments::calls();break;
    case CameraCheck:if(instruments::cameraImage())instruments::clearCamera();else instruments::cameraCheck(activeIsland->hwnd);break;
    case PlayerPrevious:music::ui::transport(music::Transport::Previous);break;
    case PlayerPlay:music::ui::transport(music::Transport::Toggle);break;
    case PlayerNext:music::ui::transport(music::Transport::Next);break;
    case PlayerShuffle:music::ui::toggleShuffle();break;
    case PlayerLoop:music::ui::cycleLoop();break;
    case PlayerSync:music::ui::syncNow();break;
    case PlayerPane:case PlayerOpenBrowser:case PlayerSignInMusic:case PlayerSignInVideo:
        if(id==PlayerPane && music::ui::state().localPlayback){
            music::local::toggleVideo(activeIsland->hwnd);
            break;
        }
        music::setPaneIsland(activeIsland->hwnd);
        activeIsland->playerPanePinned=true;
        if(id==PlayerPane)music::ui::togglePane();
        else if(id==PlayerOpenBrowser)music::ui::openPane();
        else music::ui::signIn(id==PlayerSignInMusic?L"music":L"video");
        break;
    case PlayerCancelSignIn:music::ui::cancelSignIn();break;
    case PlayerShowCached:music::ui::showCached();break;
    case PlayerRetry:music::ui::syncNow();break;
    case PlayerGetBrave:music::ui::openBrave();break;
    case PlayerQuitBrowser:music::ui::quitBrowser();break;
    }
    updateCardTimer();renderIslands();render(panel);
}

