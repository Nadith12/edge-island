void pulseCard(){
    if(content::recording())content::checkRecording();
    if(island.goal==1){
        if((page==Page::Widgets || page==Page::Network) && GetTickCount64()-lastStats>=950){stats=instruments::sample(page==Page::Widgets);lastStats=GetTickCount64();}
        if(page==Page::Calls)devices=instruments::calls();if(page==Page::Notices){static ULONGLONG last{};if(GetTickCount64()-last>10000){last=GetTickCount64();instruments::connectNotices(island.hwnd,false);}}
        if(page==Page::Widgets && !city.empty() && GetTickCount64()-lastWeather>=1800000)weatherRefresh();
        render(island);
    }
    if(GetTickCount64()>=messageUntil)feedback.clear();
    updateCardTimer();
}
void cityKey(wchar_t key){
    if(key==VK_ESCAPE)typingCity=false;
    else if(key==VK_RETURN){if(!draftCity.empty()){city=draftCity;saveCardValue(L"Widgets",L"City",city);weatherRefresh();}typingCity=false;}
    else if(key==VK_BACK){if(!draftCity.empty())draftCity.pop_back();}
    else if(key>=32 && draftCity.size()<80)draftCity+=key;
    if(!typingCity)SetWindowLongPtrW(island.hwnd,GWL_EXSTYLE,GetWindowLongPtrW(island.hwnd,GWL_EXSTYLE)|WS_EX_NOACTIVATE);
    render(island);
}
void cardAction(int id,float x){
    auto pick=[&](bool many){modalCard=true;auto paths=content::pickFiles(island.hwnd,many);modalCard=false;return paths;};
    if(id>=SlotFirst && id<SlotFirst+6){
        auto& path=slots[id-SlotFirst];
        if(path.empty() || GetKeyState(VK_SHIFT)<0){
            auto files=pick(false);if(!files.empty()){path=files[0].wstring();saveCardValue(L"Shortcuts",std::to_wstring(id-SlotFirst),path);}
        }else if((INT_PTR)ShellExecuteW(nullptr,L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL)<=32)cardFeedback(L"Shortcut target is unavailable");
        render(island);return;
    }
    switch(id){
    case Palette:palette=(palette+1)%4;saveCardValue(L"Music",L"Palette",std::to_wstring(palette));break;
    case MusicVolume:sendCommand(Command::Volume,std::clamp((x-(island.width-400)/2-165)/80.f*100,0.f,100.f));break;
    case NoticeClear:content::notices.clear();bannerQueue.clear();bannerShowing=false;KillTimer(island.hwnd,BannerTimeout);noticeOffset=0;break;
    case NoticeAccess:
        if(instruments::noticeStatus()==L"Access is off")openUri(L"ms-settings:privacy-notifications");
        else instruments::connectNotices(island.hwnd,true);
        break;
    case NoticeBack:--noticeOffset;break;case NoticeForward:++noticeOffset;break;
    case ShelfAdd:{auto paths=pick(true);content::addFiles(paths);if(!paths.empty())shelfIndex=int(content::shelf.size())-1;break;}
    case ShelfBack:shelfIndex=std::max(0,shelfIndex-1);break;
    case ShelfForward:shelfIndex=std::min(shelfIndex+1,std::max(0,int(content::shelf.size())-1));break;
    case ShelfCopy:case ShelfDrag:if(!content::shelf.empty()){content::copyFiles({content::shelf[shelfIndex]});cardFeedback(L"File copied");}break;
    case ShelfRemove:if(!content::shelf.empty()){content::shelf.erase(content::shelf.begin()+shelfIndex);shelfIndex=std::max(0,shelfIndex-1);}break;
    case FilterAll:case FilterImage:case FilterFiles:case FilterText:filterIndex=id-FilterAll;clipOffset=0;break;
    case ClipClear:content::clips.clear();clipOffset=0;break;
    case ClipLayout:clipList=!clipList;break;
    case ClipBack:--clipOffset;break;case ClipForward:++clipOffset;break;
    case ClipPick0:case ClipPick1:case ClipPick2:{auto ids=filteredClips();int i=clipOffset+id-ClipPick0;if(i>=0 && size_t(i)<ids.size()){content::restoreClip(ids[i]);cardFeedback(L"Copied to clipboard");}break;}
    case FocusToggle:case TimerToggle:toggleTimer();break;
    case TimerMore:case TimerLess:{int next=std::clamp(minutes+(id==TimerMore?5:-5),5,120);if(!breakTime){timerSeconds=std::max(1,remaining()+(next-minutes)*60);
        if(deadline){deadline=GetTickCount64()+timerSeconds*1000ull;SetTimer(dock.hwnd,FocusEnd,timerSeconds*1000,nullptr);}}minutes=next;break;}
    case WeatherEdit:typingCity=true;draftCity=city;SetWindowLongPtrW(island.hwnd,GWL_EXSTYLE,GetWindowLongPtrW(island.hwnd,GWL_EXSTYLE)&~WS_EX_NOACTIVATE);SetForegroundWindow(island.hwnd);SetFocus(island.hwnd);break;
    case NightToggle:tint();break;
    case BatteryInfo:{auto b=state.controls.battery;cardFeedback(b.BatteryLifePercent<=100?percent(b.BatteryLifePercent)+(b.ACLineStatus==1?L" · Plugged in":L" · On battery"):L"Battery information unavailable");break;}
    case CaptureFull:content::takeShot();break;
    case CaptureSnip:
        island.started=0;island.goal=island.progress=0;KillTimer(island.hwnd,Animation);
        render(island);syncElapsed();updateCardTimer();DwmFlush();
        if((INT_PTR)ShellExecuteW(nullptr,L"open",L"ms-screenclip:",nullptr,nullptr,SW_SHOWNORMAL)<=32)
            cardFeedback(L"Windows Snipping Tool could not open");
        break;
    case CaptureRecord:content::toggleRecording();cardFeedback(content::recording()?L"Recording · click Stop here to finish":L"Check Notices for the capture result");break;
    case SelectMic:case SelectSpeaker:instruments::cycleAudio(id==SelectMic);devices=instruments::calls();break;
    case MicMute:instruments::muteMic();devices=instruments::calls();break;
    case MicTest:case SpeakerTest:instruments::testAudio(id==MicTest);devices=instruments::calls();break;
    case CameraCheck:if(instruments::cameraImage())instruments::clearCamera();else instruments::cameraCheck(island.hwnd);break;
    }
    updateCardTimer();render(island);render(panel);
}

