// Integration test for the real Music page, index, and local decoder.
// Use a disposable profile. The optional online check opens a separate muted
// browser with the fixture's own profile, never an installed account.
#include "music/page.h"
#include "music/local-player.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace music;
namespace {
std::string label(const std::wstring& text){
    std::string result;
    for(auto c:text)result+=c<128?char(c):'?';
    return result;
}
void check(bool ok,const char* what) {
    if(!ok) throw std::runtime_error(what);
    std::cout<<"PASS "<<what<<std::endl;
}
template<class Predicate>
bool until(Predicate done,int ms=25000) {
    const auto deadline=GetTickCount64()+ms;
    std::wstring previous;
    auto probe=GetTickCount64()+4000;
    do {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(msg.message==downloads::ChangedMessage)ui::refreshDownloads();
            TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        ui::tick();
        const auto snapshot=ui::state();
        if(previous!=snapshot.notice){
            previous=snapshot.notice;
            if(!previous.empty())std::cout<<"Notice: "<<label(previous)<<std::endl;
        }
        if(done(snapshot))return true;
        if(GetTickCount64()>probe && runtime::paneAlivePublished()){
            probe=GetTickCount64()+5000;
            std::unique_lock lock(cdpGate(),std::try_to_lock);
            if(lock.owns_lock()){
                std::wstring info,error;
                runtime::session().evaluate(LR"JS((() => {
                    const p=document.querySelector('#movie_player'), v=document.querySelector('video');
                    return [location.hostname, location.pathname, document.readyState, document.querySelectorAll('a[href*="list="]').length,
                      p?.getPlayerState?.(), p?.getVideoData?.().video_id, p?.getPlaylistId?.(), p?.getVideoData?.().list,
                      v?.muted, !!window.__eimReleaseAudio,
                      v?.readyState, v?.networkState, v?.currentTime, v?.paused, !!v?.currentSrc,
                      !!p?.classList.contains('ad-showing'), document.visibilityState,
                      [...document.querySelectorAll('video')].map(x=>[x.className,x.currentTime,x.paused]).join(';'),
                      [...document.querySelectorAll('tp-yt-paper-dialog, [role="alertdialog"], [role="dialog"]')].filter(x=>
                        x.getClientRects().length && getComputedStyle(x).visibility==='visible').map(x=>x.localName+'.'+x.id),
                      document.querySelector('.ytp-error-content-wrap,yt-playability-error-supported-renderers')?.innerText?.slice(0,80)].join('|');
                })())JS",&info,error,1000);
                std::cout<<"Fixture tab: "<<label(info)<<" "<<label(error)<<" active="<<snapshot.track.playing
                         <<" local="<<snapshot.localPlayback<<" id="<<label(snapshot.track.playlistId)
                         <<" issue="<<label(snapshot.track.playbackIssue)<<std::endl;
            }
        }
        Sleep(25);
    }while(GetTickCount64()<deadline);
    const auto s=ui::state();
    std::wcerr<<L"Last state: "<<s.track.title<<L" / "<<s.track.playlistId<<L" / "<<s.notice<<std::endl;
    return false;
}
void fixture(const fs::path& root,const char* name,const fs::path& media,bool partial=false) {
    const bool video=media.extension()==L".mp4";
    const auto folder=root/L"Edge Island"/name;
    fs::create_directories(folder/L"media");
    const auto path=folder/L"media"/(video?L"test.mp4":L"test.m4a");
    fs::copy_file(media,path);
    std::ofstream doc(folder/L"playlist.json");
    doc<<"{\"version\":1,\"id\":\""<<name<<"\",\"title\":\""<<name<<"\",\"origin\":\"video\",\"video\":"
       <<(video?"true":"false")<<",\"entries\":[{\"id\":\"aqz-KE-bpKQ\",\"title\":\"Test track\",\"file\":\""
       <<path.filename().string()<<"\",\"bytes\":"<<fs::file_size(path)<<"}";
    if(partial)doc<<R"(,{"id":"hidden","title":"Unavailable","unavailable":true,"status":"unavailable"},
                       {"id":"missing","title":"Missing","status":"saved","file":"missing.m4a","bytes":4096},
                       {"id":"retry","title":"Failed","status":"failed","error":"Network request timed out."})";
    doc<<"]}";
}
void mixedFixture(const fs::path& root,const fs::path& audio) {
    const auto folder=root/L"Edge Island"/L"mixed";
    fs::create_directories(folder/L"media");
    for (auto name:{"first.m4a","retained.m4a","last.m4a"})
        fs::copy_file(audio,folder/L"media"/name);
    const auto size=fs::file_size(audio);
    // The middle file was saved before that track disappeared online. The
    // other unavailable rows have no local media, including both bookends.
    std::ofstream doc(folder/L"playlist.json");
    doc<<R"({"version":1,"id":"mixed","title":"Mixed","origin":"music","video":false,"entries":[
        {"id":"intro","title":"Intro","unavailable":true,"status":"unavailable"},
        {"id":"first","title":"First","file":"first.m4a","status":"saved","bytes":)"<<size<<R"(},
        {"id":"gap1","title":"Gap one","unavailable":true,"status":"unavailable"},
        {"id":"retained","title":"Retained","file":"retained.m4a","unavailable":true,"status":"saved","bytes":)"<<size<<R"(},
        {"id":"gap2","title":"Gap two","unavailable":true,"status":"unavailable"},
        {"id":"last","title":"Last","file":"last.m4a","status":"saved","bytes":)"<<size<<R"(},
        {"id":"outro","title":"Outro","unavailable":true,"status":"unavailable"}]})";
}
void checkOrder(bool restart) {
    using ui::PlaylistEdit;
    auto ids=[] {
        auto page=ui::state();
        std::wstring result;
        for(const auto& row:page.library.lists())result+=row.id;
        return result;
    };
    if(!restart) {
        check(ids()==L"ABCD","initial order follows the source");
        check(ui::editPlaylist(L"D",PlaylistEdit::Move,L"B") &&
              ui::editPlaylist(L"C",PlaylistEdit::Pin) &&
              ui::editPlaylist(L"A",PlaylistEdit::Archive) && ids()==L"CDB",
              "save local order, pin and archive by playlist ID");
        return;
    }
    check(ids()==L"CDBE" && ui::state().archivedCount==1 && ui::state().pinnedCount==1 &&
          ui::state().library.lists()[1].title==L"Renamed",
          "fresh process keeps order across a reordered library, rename and new playlist");
    ui::toggleArchive();
    check(ids()==L"A" && ui::editPlaylist(L"A",PlaylistEdit::Restore) && ids()==L"CADBE",
          "restore returns the original row without changing pin order");
    check(ui::editPlaylist(L"C",PlaylistEdit::Unpin) && ids()==L"ADBCE",
          "unpin returns the row to its place");
    for(auto id:{L"A",L"B",L"C",L"D",L"E"})check(ui::editPlaylist(id,PlaylistEdit::Archive),"archive row");
    check(ids().empty() && ui::state().archivedCount==5,"all archived leaves a recoverable library");
    ui::toggleArchive();
    check(ids()==L"ADBCE","archive retains the local order");
}
void run(bool online) {
    if(!online)runtime::install()={};
    ui::open();
    check(until([](const ui::State& s){return s.library.lists().size()==5 && s.copy(L"video") && s.copy(L"audio")
        && s.copy(L"mixed") && s.copy(L"partial");}),
          "merged offline index and cached playlist on first launch");
    check(!runtime::paneAlivePublished() && !runtime::playbackPending(),"opening Music did not start Brave");
    auto play=[](const std::wstring& id) {
        const auto page=ui::state();
        const auto& rows=page.library.lists();
        for(size_t i=0;i<rows.size();++i)if(rows[i].id==id){ui::playIndex(int(i));return;}
        throw std::runtime_error("missing playlist row");
    };
    auto playing=[](const std::wstring& id){
        return [id](const ui::State& s){return s.localPlayback && !s.starting && s.track.playing &&
            s.track.playlistId==id && s.track.position>0.1 && !s.paneAlive;};
    };
    // Allow a cold first load of the bundled decoder plugins on a busy PC.
    play(L"audio");check(until(playing(L"audio"),60000),"audio row reached libVLC with a moving clock");
    ui::transport(Transport::Toggle);
    check(until([](const ui::State& s){return !s.track.playing;}),"pause routes to local player");
    ui::transport(Transport::Toggle);
    play(L"video");play(L"audio");play(L"video");
    check(until(playing(L"video")) && ui::state().localVideo,"only the last rapid selection became current");
    if(online) {
        play(L"PL4cUxeGkcC9gQeDH6xYhmO-db2mhoTSrT");
        check(until([](const ui::State& s){return s.localPlayback && s.track.playing && runtime::playbackPending();}),
              "local playback survives browser preparation");
        check(until([](const ui::State& s){return !s.localPlayback && !s.starting && s.paneAlive &&
                   s.track.playing && s.track.playlistId==L"PL4cUxeGkcC9gQeDH6xYhmO-db2mhoTSrT";},320000),
              "verified browser playback took over from the saved queue");
        play(L"video");
        check(until(playing(L"video"),18000),"a local click shut down the dedicated browser before playing");
    }
    // Exercise the fallback without disconnecting the user's network.
    runtime::install()={};
    const auto page=ui::state();
    const auto mixed=page.copy(L"mixed"), partial=page.copy(L"partial");
    check(mixed && mixed->complete && !mixed->failed && mixed->saved==3 && mixed->unavailable==4 && mixed->total==7,
          "all eligible tracks saved, including the retained local copy");
    check(partial && !partial->complete && partial->saved==1 && partial->unavailable==1 && partial->missing()==2 &&
          partial->issues.size()==3 && partial->issues[0].unavailable &&
          !partial->issues[1].unavailable && !partial->issues[2].unavailable,
          "missing media and a generic transfer failure still count as incomplete");
    const auto playingMixed=playing(L"mixed");
    auto mixedPlaying=[&](const wchar_t* id) {
        return until([&](const ui::State& s) {
            const auto copy=s.copy(L"mixed");
            if(s.paneAlive || runtime::playbackPending() || !copy || copy->busy || copy->paused)
                throw std::runtime_error("local playback unexpectedly needed a browser or transfer");
            return playingMixed(s) && s.track.videoId==id && copy->complete &&
                   copy->saved==3 && copy->unavailable==4 && s.track.duration>0;
        });
    };
    play(L"mixed");
    check(mixedPlaying(L"first"),"playlist click starts the first saved track after an unavailable intro");
    ui::transport(Transport::Next);
    check(mixedPlaying(L"retained"),"Next crosses a gap and plays the file whose source became unavailable");
    ui::transport(Transport::Next);
    check(mixedPlaying(L"last"),"Next preserves order across the second gap");
    ui::transport(Transport::Previous);
    check(mixedPlaying(L"retained"),"Previous crosses the second gap to the retained file");
    ui::transport(Transport::Previous);
    check(mixedPlaying(L"first"),"Previous crosses the first gap to the original track");
    // Let the decoder reach end-of-media itself to test unattended advance.
    const double duration=ui::state().track.duration;
    ui::seek(duration>2 ? 1.0-1.0/duration : .5);
    check(mixedPlaying(L"retained"),"natural playback advances across a gap without Brave or re-downloading");
    auto routeTrace=[] {
        std::ifstream log(fs::path(appDataDir())/"trace.txt");
        return std::string(std::istreambuf_iterator<char>(log),{});
    };
    if(!online) {
        const auto trace=routeTrace();
        check(trace.find("selection.commit")!=trace.npos && trace.find("selection.check-online")==trace.npos,
              "the mixed playlist starts through the local path before any connectivity check");
    }
    play(L"partial");check(until(playing(L"partial")),"partial copy used playable entries without Brave");
    if(!online)check(routeTrace().find("selection.check-online")!=std::string::npos,
                     "a genuine partial copy still takes the offline fallback path");
    play(L"PL4cUxeGkcC9gQeDH6xYhmO-db2mhoTSrT");
    check(until([](const ui::State& s){return !s.starting && s.notice.find(L"Brave")!=s.notice.npos &&
               s.track.playing && s.track.playlistId==L"partial";}),"unavailable selection left the current track playing");
    ui::quitBrowser();
    check(until([](const ui::State& s){return !s.localPlayback && !s.paneAlive && !s.track.has;}),"power stops the current player");
}
}
int wmain(int argc,wchar_t** argv) {
    if(argc<3){std::cerr<<"Supply an MP4 and an M4A file, optionally --online.\n";return 2;}
    const bool restart=std::wstring(argv[1])==L"--order-reload";
    const bool order=restart || std::wstring(argv[1])==L"--order-save";
    if(order && std::wstring(argv[2]).find_first_not_of(L"0123456789")!=std::wstring::npos)return 2;
    const auto dir=fs::absolute(L"work")/(order?L"playlist-order-"+std::wstring(argv[2]):
        L"playlist-test-"+std::to_wstring(GetTickCount64()));
    const auto root=dir/L"Music";
    if(restart?!fs::exists(dir/L"playlist-order.tsv"):!fs::create_directories(root))return 2;
    SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_APPDATA",dir.c_str());
    SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_MUTE",L"1");
    SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_TRACE",L"1");
    SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_PROFILE",(dir/L"brave-profile").c_str());
    SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_FLAGS",nullptr);
    if(order) {
        std::ofstream(dir/L"playlists.tsv")<<(restart?
            "New\tE\tvideo\nTwo\tB\tmusic\nOne\tA\tvideo\nRenamed\tD\tmusic\nThree\tC\tmusic\n":
            "One\tA\tvideo\nTwo\tB\tmusic\nThree\tC\tmusic\nFour\tD\tmusic\n");
    } else {
        fixture(root,"video",argv[1]);fixture(root,"audio",argv[2]);fixture(root,"partial",argv[2],true);
        mixedFixture(root,argv[2]);
        std::ofstream(dir/L"playlists.tsv")<<"Online\tPL4cUxeGkcC9gQeDH6xYhmO-db2mhoTSrT\tvideo\n";
    }
    if(!downloads::setRoot(root.wstring()))return 3;
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    // Supply the same anchor geometry as an open Music card. Never let a test
    // attach its controls to a live island on the user's desktop.
    HWND receiver=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"Music test",WS_POPUP,
        (GetSystemMetrics(SM_CXSCREEN)-416)/2,0,416,376,nullptr,nullptr,nullptr,nullptr);
    wchar_t anchor[32]{};
    swprintf_s(anchor,L"%llx",static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(receiver)));
    SetEnvironmentVariableW(L"EDGEISLAND_MUSIC_ISLAND",anchor);
    ui::initialize(receiver);
    int result=0;
    try{if(order)checkOrder(restart);else run(argc==4 && std::wstring(argv[3])==L"--online");}
    catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<std::endl;result=1;}
    if(runtime::playbackPending() || runtime::paneAlivePublished() || local::state().active) {
        ui::quitBrowser();
        until([](const ui::State& s){return !s.localPlayback && !s.paneAlive && !s.starting;});
    }
    ui::shutdown();DestroyWindow(receiver);CoUninitialize();
    return result;
}
