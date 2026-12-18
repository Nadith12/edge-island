// Compile the production switch worker with a controlled browser operation.
// No browser is launched and no account or playlist data is accessed.
#include "../src/music/runtime.cpp"
#include <future>
#include <cstdio>

// The caller has already verified the marker in the isolated Brave session.
bool checkControlsDuringPlaylistLoad() {
    using namespace music;
    using namespace music::runtime;
    Playlist missing;
    missing.id = L"fixture-deliberately-unavailable";
    int version;
    { std::lock_guard<std::mutex> lock(queueGate); version = queueVersion; }
    auto loading = std::async(std::launch::async, [&] { return startPlaylist(missing, version); });
    const bool waiting = loading.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout;
    const auto start = std::chrono::steady_clock::now();
    const auto flags = playerFlags();
    cancelPlaylistSwitches();
    const bool cancelled = loading.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("Control read and switch cancellation took %lld ms\n", static_cast<long long>(elapsed));
    return waiting && flags.valid && cancelled && !loading.get() && elapsed < 2000;
}

int runPlaylistBurstFixture() {
    using namespace music;
    using namespace music::runtime;
    static std::promise<void> firstStarted, allowFinish, lastStarted;
    static std::atomic<int> opens{};
    static std::atomic<bool> staleIgnored{};
    auto record = +[](const Request& request, int version) {
        ++opens;
        if (request.playlist.id == L"first") {
            firstStarted.set_value();
            allowFinish.get_future().wait();
            if (superseded(version)) {
                performOpen(request, version); // must exit before touching Brave
                switchError(version, L"obsolete");
                staleIgnored = playbackPending() && takePlaybackError().empty();
            }
        } else if (request.playlist.id == L"last") {
            lastStarted.set_value();
        }
    };
    playlistWorker = std::thread(queueWorker, record);
    Playlist row;
    for (int i = 0; i < 500; ++i) {
        row.id = std::to_wstring(i);
        playPlaylistAsync(row, true);
    }
    row.id = L"first";
    playPlaylistAsync(row, true);
    const auto ready = std::future_status::ready;
    bool ok = firstStarted.get_future().wait_for(std::chrono::seconds(5)) == ready;
    for (int i = 0; i < 500; ++i) {
        row.id = std::to_wstring(i % 11);
        playPlaylistAsync(row, true);
    }
    row.id = L"last";
    playPlaylistAsync(row, true);
    allowFinish.set_value();
    ok &= lastStarted.get_future().wait_for(std::chrono::seconds(5)) == ready;
    row.id = L"cancel-on-exit";
    playPlaylistAsync(row, true);
    stopPlaylistWorker();
    ok &= opens == 2 && staleIgnored && !playbackPending();
    std::printf("%s 1000 rapid playlist changes, stale completion, last selection and shutdown\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
