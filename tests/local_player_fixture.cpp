// Run tests\build_local_player.cmd, then work\local-play-test\player.exe.
// Optional arguments are known-good MP4, M4A and WebM. All test media run through
// the private player, with a dummy audio sink, under a separate desktop.
#include "music/local-player.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace local = music::local;
namespace {
fs::path base;
int passed{};
void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
    std::cout << "pass  " << what << std::endl;
    ++passed;
}
template<class Predicate>
bool waitFor(Predicate test, int timeout = 5000) {
    const auto until = GetTickCount64() + timeout;
    do {
        if (test(local::state())) return true;
        Sleep(20);
    } while (GetTickCount64() < until);
    return false;
}
void silentWave(const fs::path& path, unsigned seconds) {
    std::ofstream file(path, std::ios::binary);
    const unsigned bytes = seconds * 16000;
    auto number = [&](unsigned n, unsigned size = 4) { file.write(reinterpret_cast<const char*>(&n), size); };
    file.write("RIFF", 4); number(36 + bytes);
    file.write("WAVEfmt ", 8); number(16); number(1, 2); number(1, 2); number(8000); number(16000);
    number(2, 2); number(16, 2); file.write("data", 4); number(bytes);
    file << std::string(bytes, 0);
}
void run(const std::vector<std::wstring>& videos) {
    base = fs::absolute(L"work\\local-play-test") / std::to_wstring(GetCurrentProcessId());
    fs::create_directories(base);
    const auto shortWav = base / L"声 ♪.wav", longWav = base / L"long.wav";
    silentWave(shortWav, 1);
    silentWave(longWav, 12);
    local::initialize(nullptr);
    music::Playlist mix{L"Mix", L"saved", L"music"};
    using Item = music::downloads::Item;
    std::vector<Item> rows{{shortWav.wstring(), L"a", L"First", L"Artist"},
                           {shortWav.wstring(), L"b", L"Second", L"Artist"},
                           {shortWav.wstring(), L"a", L"Repeat", L"Artist"},
                           {longWav.wstring(), L"c", L"Last", L"Artist"}};
    std::wstring error;
    auto stage = [&](const std::vector<Item>& items) {
        const bool result = local::prepare(mix, items, 0, false, 0, error);
        if (!result) std::wcerr << error << std::endl;
        return result;
    };
    check(stage(rows) && !local::state().active, "silent preflight and Unicode paths");
    check(local::play() && local::state().track.title == L"First", "commit starts the first queue item");
    for (auto title : {L"Second", L"Repeat", L"Last"})
        check(waitFor([&](const auto& s) { return s.track.title == title; }), "natural advance once, preserving duplicates");
    local::toggleVideo(nullptr);
    local::setVolume(58);
    local::seek(.33);
    local::toggleShuffle();
    local::cycleLoop();
    check(waitFor([](auto s) { return !s.visible && s.flags.volume == 58 && s.flags.shuffle &&
                                      s.flags.loop == 1 && s.track.position > 3; }), "seek, volume, shuffle and repeat");
    local::transport(music::Transport::Previous);
    check(waitFor([](auto s) { return s.track.title == L"Repeat"; }), "previous follows real history after shuffle");
    check(stage({rows.back()}) && local::play(), "switch to a different local queue");
    check(waitFor([](auto s) { return s.track.position > 0; }), "actual decoder clock advances");
    check(local::pause(), "pause for handoff");
    local::transport(music::Transport::Toggle);
    local::setVolume(96);
    Sleep(180);
    check(!local::state().track.playing && local::state().flags.volume == 0, "handoff locks controls");
    local::resumeAfterHandoff();
    check(waitFor([](auto s) { return s.track.playing; }), "failed handoff resumes");
    local::transport(music::Transport::Toggle);
    check(waitFor([](auto s) { return !s.track.playing; }) && !local::pause(), "handoff remembers a manual pause");
    local::resumeAfterHandoff();
    Sleep(180);
    check(!local::state().track.playing, "manual pause survives handoff");
    local::transport(music::Transport::Toggle);
    local::seek(.45);
    check(waitFor([](auto s) { return s.track.playing && s.track.position > 5; }), "manual play after handoff");
    check(!local::prepare(mix, {{(base / L"missing.wav").wstring()}}, 0, false, 0, error) &&
          local::state().track.playing, "invalid selection preserves the current player");
    local::shutdown();
    const auto ini = base / L"music.ini";
    check(GetPrivateProfileIntW(L"Music", L"Volume", -1, ini.c_str()) == 58 &&
          GetPrivateProfileIntW(L"Music", L"Shuffle", -1, ini.c_str()) == 1 &&
          GetPrivateProfileIntW(L"Music", L"Loop", -1, ini.c_str()) == 1, "player settings persist");
    local::initialize(nullptr);
    check(stage({rows.back()}) && local::play() && local::state().track.position > 5, "restart resumes saved position");
    check(stage({rows.front(), {(base / L"gone.wav").wstring()}}) && local::play() &&
          waitFor([](auto s) { return !s.active && !s.error.empty(); }), "missing tail cannot restart an unlooped playlist");
    check(stage({rows.front(), rows.back()}) && local::play(), "start repeat fixture");
    local::cycleLoop();
    local::cycleLoop();
    Sleep(1350);
    check(local::state().flags.loop == 2 && local::state().track.title == L"First" &&
          local::state().track.playing, "repeat one stays on the same track");
    local::transport(music::Transport::Next);
    check(waitFor([](auto s) { return s.track.title == L"Last" && s.track.duration > 0; }),
          "manual next skips a repeating track and publishes its duration before seeking");
    local::cycleLoop();
    local::cycleLoop();
    local::seek(.93);
    check(waitFor([](auto s) { return s.flags.loop == 1 && s.track.title == L"First"; }),
          "repeat all wraps to the first track");
    for (const auto& path : videos) {
        std::wcout << L"Testing " << path << std::endl;
        if (fs::path(path).extension() == L".m4a") {
            check(stage({Item{path, L"song", L"Audio"}}) && local::play(), "open downloaded audio");
            local::toggleVideo(nullptr);
            check(waitFor([](auto s) { return !s.visible && !s.video && s.track.position > 0; }),
                  "M4A clock advances without a video pane");
            continue;
        }
        check(stage({Item{path, L"clip", L"Video", L"", L"", 0, true}}) && local::play(), "open downloaded video");
        local::toggleVideo(nullptr);
        check(waitFor([](auto s) { return s.visible && s.video && s.track.position > 0; }), "visible video pane and running decoder");
        auto frame = FindWindowW(L"EdgeIsland.LocalVideo", L"Edge Island video");
        auto bar = FindWindowW(L"EdgeIsland.LocalVideo", L"Video controls");
        check(frame && bar && IsWindowVisible(frame) && (GetWindowLongPtrW(frame, GWL_EXSTYLE) & WS_EX_TOPMOST),
              "topmost private video surface and controls");
        auto surface = FindWindowExW(frame, nullptr, L"STATIC", nullptr);
        check(surface && waitFor([&](auto) { return GetWindow(surface, GW_CHILD) != nullptr; }),
              "libVLC is rendering into the embedded child window");
        local::showVideo(nullptr);
        Sleep(120);
        check(local::state().visible, "restoring an already open pane keeps it visible");
        PostMessageW(frame, WM_CLOSE, 0, 0);
        check(waitFor([](auto s) { return !s.visible && s.track.playing; }), "closing video keeps playback alive");
        local::toggleVideo(nullptr);
        check(waitFor([](auto s) { return s.visible; }), "reopen the same video");
        local::toggleVideo(nullptr);
        check(waitFor([](auto s) { return !s.visible; }), "hide from the island");
    }
    local::stop();
    Sleep(300);
    check(!local::state().active && !local::state().visible, "stop does not restart or advance");
    local::shutdown();
    std::cout << passed << " assertions passed" << std::endl;
}
} // namespace

std::wstring music::appDataDir() { return base.wstring(); }

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring(argv[1]) == L"--isolated") {
        try {
            std::vector<std::wstring> videos(argv + 2, argv + argc);
            run(videos);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "FAILED " << error.what() << std::endl;
            std::wcerr << local::state().error << std::endl;
            local::shutdown();
            return 1;
        }
    }
    std::wstring name = L"EdgeIslandLocalPlaybackTest" + std::to_wstring(GetCurrentProcessId());
    HDESK desk = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desk) { std::cerr << "CreateDesktop failed " << GetLastError() << std::endl; return 2; }
    wchar_t exe[32768]{};
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    std::wstring command = L"\"" + std::wstring(exe) + L"\" --isolated";
    for (int i = 1; i < argc; ++i) command += L" \"" + std::wstring(argv[i]) + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    startup.lpDesktop = name.data();
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child)) {
        std::cerr << "CreateProcess failed " << GetLastError() << std::endl;
        CloseDesktop(desk);
        return 2;
    }
    if (WaitForSingleObject(child.hProcess, 90000) != WAIT_OBJECT_0) {
        std::cerr << "Timeout waiting for player test" << std::endl;
        TerminateProcess(child.hProcess, 3);
    }
    DWORD code{};
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    CloseHandle(child.hThread);
    CloseDesktop(desk);
    return int(code);
}
