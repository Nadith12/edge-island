// The harness is its own fake yt-dlp. Exercise the real subprocess, job,
// filesystem and restart paths without a network or the user's music.ini.
#include "../src/music/downloads.cpp"
#include <iostream>

namespace fs = std::filesystem;
using namespace music::downloads;
using namespace std::string_literals;
fs::path fixture;
std::wstring music::appDataDir() { return (fixture/L"profile").wstring(); }
std::wstring music::library::urlFor(const music::Playlist& list) {
    return L"https://www.youtube.com/playlist?list="+list.id;
}
bool signedListAvailable{};
std::atomic<bool> fullLikedMusic{};
bool music::library::readPlaylistRows(const music::Playlist& list, bool, const std::function<bool()>& cancelled,
                                     std::string& json, std::wstring&) {
    if (list.id==L"LM" && !cancelled()) {
        json=fullLikedMusic ?
            R"({"id":"LM","playlist_count":4,"entries":[{"id":"A"},{"id":"C"},{"id":"B"},{"id":"A"}]})" :
            R"({"id":"LM","playlist_count":3,"unlisted":1,"entries":[{"id":"A"},{"id":"B"},{"id":"A"}]})";
        return true;
    }
    if (!signedListAvailable || cancelled()) return false;
    json = R"({"id":")" + winrt::to_string(list.id) +
        R"(","playlist_count":3,"entries":[{"id":"A"},{"id":"B"},{"id":"A"}]})";
    return true;
}

void check(bool test, const char* message) {
    if (!test) throw std::runtime_error(message);
    std::cout << "PASS " << message << '\n';
}

std::string read(const fs::path& file) {
    std::ifstream stream(file,std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream),{});
}

bool hiddenRow(int row) { return row==25 || row==29 || row==35 || row==68; }

int fakeTool(int argc, wchar_t** argv) {
    std::wstring command = GetCommandLineW();
    fs::path root = fs::path(argv[0]).parent_path().parent_path();
    auto mode = read(root/"mode");
    auto url = std::wstring(argv[argc-1]);
    auto id = url.substr(url.rfind(L'=')+1);
    const bool terminal = mode=="terminal" || mode=="terminal-sync";
    if (command.find(L" --simulate ")!=command.npos) {
        if (mode!="restored" || id!=L"B") return 1;
        std::cout << "B\n";
        return 0;
    }
    if (command.find(L"--dump-single-json") != command.npos) {
        if (mode == "unavailable") return 1;
        if (mode == "inaccessible") {
            std::cerr << "ERROR: [youtube:tab] PLabc: YouTube said: The playlist does not exist.\n";
            return 1;
        }
        if (id==L"PLhidden") {
            const bool visible = command.find(L"no-youtube-unavailable-videos")!=command.npos;
            std::cerr << "WARNING: [youtube:tab] YouTube said: INFO - 1 unavailable video is hidden\n";
            std::cout << R"({"id":"PLhidden","playlist_count":1,"entries":[)";
            if (!visible) std::cout << R"({"id":"t1","title":"Unavailable"})";
            std::cout << "]}\n";
            return 0;
        }
        if (id==L"PLrecap") {
            const bool visible = command.find(L"no-youtube-unavailable-videos")!=command.npos;
            const bool extra = mode=="later" || mode=="moved";
            const int count = mode=="moved" ? 101 : 100;
            std::cerr << "WARNING: [youtube:tab] YouTube said: INFO - " << (extra ? count-95 : 4)
                      << " unavailable videos are hidden\n";
            std::cout << R"({"id":"PLrecap","playlist_count":)" << count << R"(,"entries":[)";
            for (int n=1;n<=count;n++) {
                if (visible && (hiddenRow(n) || (extra && (n==26 || n==101)) || (n==99 && mode=="truncated"))) continue;
                if (n>1) std::cout << ',';
                std::cout << R"({"id":"t)" << n << R"(","title":"Song )" << n << R"(","availability":null})";
            }
            std::cout << "]}\n";
            return 0;
        }
        if (terminal) {
            // Both flat views include B even though its individual request fails.
            std::cout << R"({"id":")" << winrt::to_string(id) << R"(","playlist_count":3,"entries":[)";
            const std::string order = mode=="terminal-sync" ? "CBA" : "ABC";
            for (char track : order) {
                if (track!=order.front()) std::cout << ',';
                std::cout << R"({"id":")" << track << R"(","title":")"
                          << (track=='A' ? "[Deleted video]" : "Song") << R"(","availability":null})";
            }
            std::cout << "]}\n";
            return 0;
        }
        std::cout << R"({"id":")" << winrt::to_string(id) << R"(","playlist_count":null,"entries":[)";
        std::string order = mode=="add" ? "ABAC" : mode=="reorder" ? "AAB" : "ABA";
        for (size_t i=0;i<order.size();i++) {
            if (i) std::cout << ',';
            std::cout << R"({"id":")" << order[i] << R"(","title":"Same % / song","artist":null,)"
                         R"("duration":null,"uploader":"Artist","availability":null})";
        }
        std::cout << "]}\n";
        return 0;
    }
    bool video = command.find(L"best[ext=mp4]") != command.npos;
    if (id.starts_with(L"t")) std::ofstream(root/"recap-attempts",std::ios::app) << winrt::to_string(id);
    std::wstring name = (video ? L"ei-video-"s : L"ei-audio-"s) + id + (video ? L".18.mp4" : L".140.m4a");
    if (terminal) {
        std::ofstream(root/"source-attempts",std::ios::app) << winrt::to_string(id);
        if (id==L"B") {
            std::cerr << "ERROR: [youtube] B: Video unavailable. This video is not available\n";
            return 1;
        }
    }
    if (id == L"B" && mode == "partial") { std::cerr << "Sign in\n"; return 1; }
    if (id == L"B" && mode == "slow") {
        std::ofstream(fs::path(name+L".part")) << "unfinished";
        Sleep(30000);
    }
    if (mode == "failed-upgrade" && id == L"B") return 1;
    std::ofstream(root/"transfers",std::ios::app) << winrt::to_string(id);
    std::ofstream(fs::path(name),std::ios::binary) << "\x00\x00\x00\x18" "ftypisom"s << "media bytes";
    std::ofstream(fs::path(L"../media")/(L"cover-"+id+L".jpg")) << "cover";
    std::cout << "EI_PERCENT:100%\nEI_HEIGHT:" << (video ? "360" : "NA") << "\nEI_BYTES:"
              << fs::file_size(fs::path(name)) << "\nEI_SAVED:" << winrt::to_string(name) << "\n";
    return 0;
}

template<class F> Status waitFor(const music::Playlist& list, F ready) {
    for (int n=0;n<300;++n) {
        for (auto& status : snapshot()) if (status.playlist.id==list.id && ready(status)) {
            std::cout << winrt::to_string(status.playlist.id) << " " << winrt::to_string(status.detail)
                      << " " << status.saved << "/" << status.total << '\n';
            return status;
        }
        Sleep(40);
    }
    for (auto& status : snapshot())
        std::cerr << winrt::to_string(status.playlist.id) << " " << winrt::to_string(status.detail)
                  << " " << status.saved << "/" << status.total << '\n';
    throw std::runtime_error("status timed out");
}

void testSourceErrors(const fs::path& base) {
    const auto folder = fixture/L"Source errors";
    fs::create_directory(folder);
    check(setRoot(folder.wstring()),"isolate source error checks");
    const auto settled = [](const Status& item) { return !item.busy && !item.paused; };
    music::Playlist source{L"Visible but unavailable",L"PLterminal",L"video"};
    std::ofstream(base/"source-attempts").close();
    std::ofstream(base/"mode") << "terminal";
    start(source,false);
    auto status = waitFor(source,settled);
    check(status.complete && !status.failed && status.saved==2 && status.total==3 &&
          status.unavailable==1 && !status.missing() && status.issues.size()==1 &&
          status.issues.front().unavailable,"explicit terminal video error completes the eligible subset");
    bool complete{};
    auto tracks = resolve(source.id,complete);
    check(complete && tracks.size()==2 && tracks[0].id==L"A" && tracks[0].title==L"[Deleted video]" &&
          tracks[1].id==L"C","a title resembling a deleted video is still playable");

    // The changed order proves the automatic check finished before we assert.
    std::ofstream(base/"mode") << "terminal-sync";
    checkUpdates();
    status = waitFor(source,[](const Status& item) { return item.update; });
    tracks = resolve(source.id,complete);
    check(status.complete && status.unavailable==1 && !status.missing() && complete &&
          tracks.size()==2 && tracks[0].id==L"A" && tracks[1].id==L"C" &&
          read(base/"source-attempts")=="ABC","routine library refresh preserves terminal evidence and local order without transfers");

    std::ofstream(base/"mode") << "restored";
    checkUpdates(source.id);
    status = waitFor(source,[](const Status& item) { return !item.unavailable; });
    check(!status.complete && status.missing()==1 && read(base/"source-attempts")=="ABC",
          "an explicit positive source check allows repair without automatically downloading");

    music::Playlist retry{L"Sign-in failure",L"PLretry",L"video"};
    std::ofstream(base/"mode") << "partial";
    start(retry,false);
    status = waitFor(retry,settled);
    check(!status.complete && status.failed && status.saved==2 && status.missing()==1 &&
          !status.unavailable && status.issues.size()==1 && !status.issues.front().unavailable,
          "a sign-in failure is a missing download, distinct from an unavailable source");
}

void testRecap(const fs::path& base) {
    const auto dir = fixture/"Recap root";
    const auto folder = dir/"Edge Island"/"Recap";
    fs::create_directories(folder/"media");
    music::Playlist list{L"Recap",L"PLrecap",L"music"};
    std::ofstream(base/"recap-attempts").close();
    auto mode = [&](const char* name) { std::ofstream(base/"mode") << name; };
    auto settled = [](const Status& item) { return !item.busy && !item.paused; };
    // Recreate the pre-fix schema, including the same ambiguous error on four rows.
    std::ofstream doc(folder/"playlist.json");
    doc << R"({"version":1,"id":"PLrecap","origin":"music","video":true,"title":"Recap","entries":[)";
    std::vector<std::wstring> expected;
    for (int n=1;n<=100;n++) {
        if (n>1) doc << ',';
        doc << R"({"id":"t)" << n << R"(","title":"Song )" << n << '"';
        if (hiddenRow(n)) doc << R"(,"status":"failed","error":")" << winrt::to_string(legacyFailure) << '"';
        else {
            expected.push_back(L"t"+std::to_wstring(n));
            auto path = folder/"media"/("t"+std::to_string(n)+".mp4");
            std::ofstream(path,std::ios::binary) << "\x00\x00\x00\x18" "ftypisom"s << n;
            doc << R"(,"status":"saved","file":")" << path.filename().string() << R"(","bytes":)" << fs::file_size(path);
        }
        doc << '}';
    }
    doc << "]}";
    doc.close();
    mode("recap");
    initialize(nullptr);
    check(setRoot(dir.wstring()),"select the legacy Recap fixture");
    auto s = waitFor(list,[](const Status& item){return item.complete && item.unavailable==4;});
    check(s.saved==96 && s.total==100 && !s.failed && !s.missing() && s.issues.size()==4 &&
          s.issues[0].title==L"Song 25" && s.issues[3].title==L"Song 68","legacy records become 96 downloaded and 4 unavailable");
    bool complete{};
    auto queue = resolve(list.id,complete);
    auto rightOrder = [&] { return std::equal(queue.begin(),queue.end(),expected.begin(),expected.end(),
        [](const Item& item,const std::wstring& id) {return item.id==id;}); };
    auto m3u = read(folder/"playlist.m3u8");
    check(complete && rightOrder() && std::count(m3u.begin(),m3u.end(),'\n')==97 &&
          read(base/"recap-attempts").empty(),"all 96 IDs stay in order with no media requests during migration");
    shutdown();
    mode("unavailable");
    initialize(nullptr);
    s = waitFor(list,settled);
    queue = resolve(list.id,complete);
    check(complete && rightOrder() && s.unavailable==4 && s.saved==96,"offline restart retains the eligible subset");
    mode("truncated");
    start(list,true);
    s = waitFor(list,settled);
    check(s.failed && s.complete && s.saved==96 && s.unavailable==4 && read(folder/"playlist.m3u8")==m3u,
          "a truncated visible list cannot label an extra track unavailable");
    mode("later");
    start(list,true);
    s = waitFor(list,settled);
    queue = resolve(list.id,complete);
    check(complete && s.complete && s.unavailable==4 && rightOrder() && readManifest(folder/"playlist.json").entries[25].unavailable,
          "a newly unavailable source with a saved file stays in its original position");
    start(list,false);
    s = waitFor(list,settled);
    check(s.failed && s.complete && !fs::exists(folder/"pending.json") && read(base/"recap-attempts").empty(),
          "an impossible format switch does not replace the original or start media transfers");
    const auto media = folder/"media"/"t26.mp4";
    fs::rename(media,folder/"away.mp4");
    mode("moved");
    checkUpdates(list.id);
    s = waitFor(list,[](const Status& item){return item.update;});
    check(s.complete && s.saved==95 && s.unavailable==5 && !s.missing(),"a hidden addition does not invalidate playable tracks");
    fs::rename(folder/"away.mp4",media);
    queue = resolve(list.id,complete);
    check(complete && rightOrder() && read(base/"recap-attempts").empty(),"a temporarily missing file returns after a metadata check without a transfer");
    std::ofstream(folder/"media"/"t23.mp4") << "broken";
    queue = resolve(list.id,complete);
    s = waitFor(list,[](const Status& item){return item.saved==95 && item.unavailable==4;});
    check(!complete && !s.complete && s.missing()==1 && queue.size()==95,"a damaged eligible file remains a separate missing download");
    mode("later");
    start(list,true);
    s = waitFor(list,settled);
    queue = resolve(list.id,complete);
    check(complete && rightOrder() && s.unavailable==4 && s.saved==96 && read(base/"recap-attempts")=="t23",
          "repair requests only the damaged eligible ID, never the unavailable originals");
    music::Playlist hidden{L"Hidden",L"PLhidden",L"music"};
    start(hidden,false);
    s = waitFor(hidden,settled);
    queue = resolve(hidden.id,complete);
    check(!complete && !s.complete && !s.failed && !s.missing() && s.unavailable==1 && queue.empty() &&
          read(base/"recap-attempts")=="t23","an entirely unavailable playlist has no playable queue and starts no media requests");
    shutdown();
}

void test(const fs::path& base) {
    fixture = base / (L"test-" + std::to_wstring(GetTickCount64()));
    const auto first = fixture / L"Music 日本語";
    const auto other = fixture / L"Other";
    fs::create_directories(first);
    fs::create_directory(other);
    auto mode = [&](const std::string& text) { std::ofstream(base/"mode") << text; };
    std::ofstream(base/"transfers").close();
    auto settled = [](auto& s) { return !s.busy && !s.paused; };
    music::Playlist list{L"Same name",L"PLabc",L"video"};
    initialize(nullptr);
    check(!setRoot(L"relative"),"reject relative roots");
    check(setRoot(first.wstring()),"choose a writable Unicode folder");
    mode("partial");
    start(list,false);
    auto s = waitFor(list,settled);
    check(s.saved==2 && s.total==3 && s.failed && !s.complete,"partial playlist counts duplicate occurrences");
    check(s.issues.size()==1 && !s.issues[0].reason.empty(),"failed entries carry a reason for the download sheet");
    fs::path folder(s.folder);
    bool complete{};
    auto tracks = resolve(list.id,complete);
    check(!complete && tracks.size()==2 && tracks[0].path==tracks[1].path,"offline queue repeats the same saved file");
    check(read(base/"transfers")=="A","one download per unique ID");
    mode("ok");
    start(list,false);
    s = waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(s.complete && complete && tracks.size()==3 && tracks[1].artist==L"Artist","retry saves only missing item and handles null metadata");
    check(read(base/"transfers")=="AB","repair reuses earlier media");
    auto m3u = read(folder/L"playlist.m3u8");
    check(std::count(m3u.begin(),m3u.end(),'\n')==4,"export preserves all occurrences");
    shutdown();
    fs::remove(folder/L"playlist.m3u8");
    std::ofstream(folder/L"playlist.json") << "corrupted manifest";
    initialize(nullptr);
    s = waitFor(list,settled);
    check(root()==first.wstring() && s.complete && read(folder/L"playlist.m3u8")==m3u,"restart recovers backup and rebuilds M3U8");
    mode("unavailable");
    start(list,false);
    s = waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(s.failed && complete && tracks.size()==3,"failed refresh keeps a playable previous snapshot");
    check(s.detail==L"Couldn’t read this playlist from YouTube.","playlist lookup failures do not blame an individual track");
    mode("inaccessible");
    start(list,false);
    s = waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(s.failed && s.detail==L"Playlist private or missing. Downloader is signed out." &&
          complete && tracks.size()==3 && read(base/"transfers")=="AB",
          "signed-out playlist rejection preserves every saved track without retrying media");
    signedListAvailable=true;
    start(list,false);
    s=waitFor(list,settled);
    tracks=resolve(list.id,complete);
    check(!s.failed && complete && tracks.size()==3 && tracks[1].id==L"B" && read(base/"transfers")=="AB",
          "signed-in playlist rows preserve order, duplicates and existing downloads");
    signedListAvailable=false;
    mode("reorder");
    start(list,false);
    waitFor(list,settled);
    mode("ok");
    checkUpdates();
    waitFor(list,[](auto& item){return item.update;});
    tracks = resolve(list.id,complete);
    check(complete && tracks[1].id==L"A","reorder check does not silently apply changes");
    start(list,false);
    waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(complete && tracks[1].id==L"B" && read(base/"transfers")=="AB","manual reorder does not redownload tracks");
    mode("add");
    checkUpdates();
    s=waitFor(list,[](auto& item){return item.update;});
    check(s.detail.find(L"1 added, 0 removed")!=s.detail.npos,"update reports changes by occurrence");
    tracks = resolve(list.id,complete);
    check(!complete && tracks.size()==3,"new online song makes saved queue partial without downloading it");
    start(list,false);
    waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(complete && tracks.size()==4 && read(base/"transfers")=="ABC","manual update downloads only new songs");
    mode("failed-upgrade");
    start(list,true);
    s = waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(s.failed && complete && tracks.size()==4 && !tracks[0].video && read(base/"transfers")=="ABCA",
        "failed format change preserves earlier audio queue and checkpoints its first new video");
    mode("ok");
    start(list,true);
    s=waitFor(list,settled);
    tracks = resolve(list.id,complete);
    check(complete && tracks.size()==3 && tracks[0].video && read(base/"transfers")=="ABCAB","retry upgrades using pending media");
    check(s.detail.find(L"360p")!=s.detail.npos,"video status reports the downloaded resolution");
    auto file = fs::path(tracks[1].path);
    auto data = read(file);
    std::ofstream(file,std::ios::binary) << std::string(data.size(),'x');
    tracks = resolve(list.id,complete);
    check(!complete && tracks.size()==2,"same-size corrupt container header is rejected");
    std::ofstream(file) << "bad";
    tracks = resolve(list.id,complete);
    check(!complete && tracks.size()==2,"click verifies missing or damaged files");
    check(setRoot(other.wstring()) && resolve(list.id,complete).empty(),"changing roots leaves previous files intact");
    check(setRoot(first.wstring()),"locate previous root");
    s = waitFor(list,settled);
    check(s.saved==2,"reindex detects damaged file");
    auto second = list;
    second.id = L"PLsecond";
    mode("slow");
    start(second,false);
    auto hasFragment = [](auto& x){return !x.folder.empty() && fs::exists(fs::path(x.folder)/".transfers/ei-audio-B.140.m4a.part");};
    waitFor(second,hasFragment);
    pause(second.id,true);
    shutdown();
    initialize(nullptr);
    s = waitFor(second,[](auto& item){return item.paused;});
    check(s.paused && s.saved==2 && !setRoot(other.wstring()),"paused jobs persist and prevent accidental folder switch");
    mode("ok");
    pause(second.id,false);
    s = waitFor(second,settled);
    check(s.complete && s.folder!=folder.wstring(),"same titles with distinct IDs keep separate queues");
    auto third = list;
    third.id = L"PLthird";
    mode("slow");
    start(third,false);
    waitFor(third,hasFragment);
    cancel(third.id);
    s = waitFor(third,settled);
    check(s.saved==2 && !hasFragment(s),"cancel keeps completed files and removes only transfer fragments");
    testSourceErrors(base);
    music::Playlist liked{L"Liked Music",L"LM",L"music"};
    mode("ok");
    const auto before=read(base/"transfers");
    start(liked,false);
    s=waitFor(liked,settled);
    tracks=resolve(liked.id,complete);
    check(!complete && s.saved==3 && s.total==4 && !s.unavailable && s.missing()==1 &&
          s.detail.find(L"not listed")!=s.detail.npos && tracks.size()==3 && read(base/"transfers")==before+"AB",
          "personal playlist saves visible rows without labeling unlisted tracks unavailable");
    fullLikedMusic=true;
    start(liked,false);
    s=waitFor(liked,settled);
    tracks=resolve(liked.id,complete);
    check(complete && s.saved==4 && tracks.size()==4 && tracks[1].id==L"C" && read(base/"transfers")==before+"ABC",
          "newly listed row returns in source order and only that song is fetched");
    fullLikedMusic=false;
    start(liked,false);
    s=waitFor(liked,settled);
    tracks=resolve(liked.id,complete);
    check(s.failed && complete && tracks.size()==4 && tracks[1].id==L"C" && read(base/"transfers")==before+"ABC",
          "a shorter browser response cannot replace a fuller saved copy");
    shutdown();
    testRecap(base);
    mode("ok");
    Entry unsafe;
    unsafe.item.path=L"..\\music.m4a";
    unsafe.bytes=1;
    check(!usable(folder,unsafe) && !validId(L"bad\"id"),"reject path traversal and malformed source IDs");
}

int wmain(int argc, wchar_t** argv) {
    if (argc>1 && std::wstring(argv[1])==L"--ignore-config") return fakeTool(argc,argv);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    try {
        test(fs::absolute(argv[0]).parent_path());
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        shutdown();
        return 1;
    }
}
