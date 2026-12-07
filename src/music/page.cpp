#include "page.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace music::ui {
namespace {

State current;
HWND islandWindow{};
bool initialized{};
bool opened{};
std::atomic<bool> starting{};
std::atomic<bool> syncing{};
std::atomic<bool> quitting{};
std::thread startThread;
ULONGLONG noticeUntil{};
std::mutex workerGate;
std::wstring workerNotice;
std::mutex stateGate;
std::thread pollThread;
std::atomic<bool> pollQuit{};
std::atomic<ULONGLONG> pollActiveUntil{};
// One serialized worker for the page's Brave/CDP commands. The UI thread only
// queues a command; the worker owns the multi-second evaluate and settle work.
std::thread actionThread;
std::mutex actionGate;
std::condition_variable actionWake;
std::deque<std::function<void()>> actionQueue;
std::atomic<bool> actionQuit{};

#ifdef EDGE_ISLAND_TEST_HOOKS
bool testMode{};
State testState;
int opensGenerated{};
int lastPlayIndex = -1;
int lastTransport = -1;
int shufflesGenerated{};
int loopsGenerated{};
int syncsGenerated{};
int panesGenerated{};
int signInsGenerated{};
#endif

bool mutedByEnvironment() {
    wchar_t value[8]{};
    if (!GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_MUTE", value, ARRAYSIZE(value))) return false;
    return value[0] == L'1';
}

void postChanged() {
    if (islandWindow) PostMessageW(islandWindow, ChangedMessage, 0, 0);
}

void setNotice(std::wstring text) {
    std::lock_guard<std::mutex> lock(workerGate);
    workerNotice = std::move(text);
}

// The pane's CDP reads can take seconds. Keep them off the island's UI thread:
// this poller copies the track and flags into the page state, and the island
// only ever paints a snapshot. The engine's CDP gate keeps this safe alongside
// the one-shot start and sync workers.
void startPoll() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) return;
#endif
    if (pollThread.joinable()) return;
    pollQuit = false;
    pollThread = std::thread([] {
        int polls = 0;
        while (!pollQuit) {
            for (int i = 0; i < 15 && !pollQuit; ++i) Sleep(100);
            if (pollQuit) break;
            // Session audio follows the launch mode even when the island page is
            // hidden (a shown pane can start playback on its own). A normal pane
            // clears a remembered mute exactly once, then leaves the Windows
            // volume mixer alone so a mute chosen there stays the person's own.
            const bool alive = runtime::paneAlive();
            if (alive) runtime::maintainMute(mutedByEnvironment());
            // Only read the pane while a Network page is actually on screen; the
            // page's timer refreshes this lease. Hidden pages do not repaint or
            // keep a CDP session busy.
            if (GetTickCount64() >= pollActiveUntil.load()) continue;
            const Track track = runtime::paneTrack();
            const auto flags = runtime::playerFlags();
            const bool visible = alive && runtime::paneVisible();
            {
                std::lock_guard<std::mutex> lock(stateGate);
                current.track = track;
                current.flags = flags;
                current.paneAlive = alive;
                current.paneVisible = visible;
                current.starting = starting.load();
                current.syncing = syncing.load();
            }
            ++polls;
            if (polls % 4 == 0) runtime::maintainSession();
            if (polls % 8 == 0) runtime::maintainPane();
            postChanged();
        }
    });
}

void startActions() {
    if (actionThread.joinable()) return;
    actionQuit = false;
    actionThread = std::thread([] {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(actionGate);
                actionWake.wait(lock, [] { return actionQuit.load() || !actionQueue.empty(); });
                if (actionQuit && actionQueue.empty()) return;
                job = std::move(actionQueue.front());
                actionQueue.pop_front();
            }
            job();
            postChanged();
        }
    });
}

void enqueueAction(std::function<void()> job) {
    if (actionQuit) return;
    {
        std::lock_guard<std::mutex> lock(actionGate);
        actionQueue.push_back(std::move(job));
    }
    actionWake.notify_one();
}

void startPane(bool showAfter) {
    if (starting.exchange(true)) return;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.notice = L"Starting Brave…";
        noticeUntil = GetTickCount64() + 6000;
    }
    if (startThread.joinable()) startThread.join();
    startThread = std::thread([showAfter]() {
        std::wstring error;
        const bool ok = runtime::ensurePane(mutedByEnvironment(), error, showAfter);
        // ensurePane may show the browser while it is being adopted. Playback
        // belongs behind the island page, so the hidden path hides it again.
        if (ok && !showAfter) runtime::hidePane();
        if (!ok) setNotice(error.empty() ? L"Brave did not start." : error);
        starting = false;
        postChanged();
    });
}

void beginSync() {
    if (syncing.exchange(true)) return;
    if (!runtime::install().found()) {
        syncing = false;
        setNotice(L"Brave is not installed.");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.notice = L"Reading both libraries…";
        noticeUntil = GetTickCount64() + 6000;
    }
    enqueueAction([] {
        // Starting Brave can wait up to 30 s. Do it on the page worker, never on
        // the island's UI thread, then read both libraries in the same job.
        std::wstring error;
        if (!runtime::ensurePane(mutedByEnvironment(), error, false)) {
            syncing = false;
            setNotice(error.empty() ? L"Brave did not start." : error);
            return;
        }
        runtime::hidePane();
        std::wstring detail;
        bool ok = false;
        {
            std::lock_guard<std::mutex> gate(cdpGate());
            if (runtime::session().isOpen()) ok = library::syncFromPane(runtime::session(), detail);
            else detail = L"DevTools is not connected.";
        }
        if (ok) library::save();
        if (!detail.empty()) setNotice(detail);
        syncing = false;
    });
}

void doTransport(Transport command) {
    enqueueAction([command]() {
        std::wstring note;
        if (!runtime::transport(command, note)) {
            setNotice(note.empty() ? L"No player control available yet." : note);
            return;
        }
        const Track track = runtime::paneTrack();
        std::lock_guard<std::mutex> lock(stateGate);
        current.track = track;
    });
}

void doShuffle() {
    enqueueAction([]() {
        std::wstring note;
        if (!runtime::toggleShuffle(note)) {
            setNotice(note.empty() ? L"Shuffle is not available." : note);
            return;
        }
        const auto flags = runtime::playerFlags();
        std::lock_guard<std::mutex> lock(stateGate);
        current.flags = flags;
    });
}

void doLoop() {
    enqueueAction([]() {
        std::wstring note;
        if (!runtime::cycleLoop(note)) {
            setNotice(note.empty() ? L"Repeat is not available." : note);
            return;
        }
        const auto flags = runtime::playerFlags();
        std::lock_guard<std::mutex> lock(stateGate);
        current.flags = flags;
    });
}

void doSignIn(const std::wstring& origin) {
    const std::wstring url = origin == L"video" ? L"https://www.youtube.com/"
                                               : L"https://music.youtube.com/";
    enqueueAction([url]() {
        runtime::openUrl(url, mutedByEnvironment(), true);
    });
}

} // namespace

void initialize(HWND island) {
    if (initialized) return;
    islandWindow = island;
    runtime::settings() = loadSettings();
    if (runtime::settings().profileDir.empty()) runtime::settings().profileDir = defaultProfileDir();
    runtime::install() = detectBrave();
    library::load();
    runtime::refreshFilters();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.library = library::snapshot();
        initialized = true;
    }
    startActions();
    startPoll();
}

void shutdown() {
    quitting = true;
    pollQuit = true;
    actionQuit = true;
    {
        std::lock_guard<std::mutex> lock(actionGate);
        actionQueue.clear();
    }
    actionWake.notify_all();
    if (pollThread.joinable()) pollThread.join();
    if (actionThread.joinable()) actionThread.join();
    if (startThread.joinable()) startThread.join();
    // Closing the island must not navigate the pane: its page keeps playing,
    // and the next island attaches to the same browser. Drop only the DevTools
    // socket; the pane lifecycle patch detaches the process group without
    // terminating it.
    runtime::detachPane();
}

void open() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++opensGenerated;
        return;
    }
#endif
    if (!initialized) return;
    if (!opened) {
        opened = true;
        {
            std::lock_guard<std::mutex> lock(stateGate);
            current.library = library::snapshot();
        }
        if (runtime::install().found() && !runtime::paneAlive()) startPane(false);
    }
    tick();
}

void tick() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) return;
#endif
    if (!initialized || quitting) return;
    pollActiveUntil = GetTickCount64() + 3000;
    std::lock_guard<std::mutex> lock(stateGate);
    current.paneAlive = runtime::paneAlive();
    current.paneVisible = runtime::paneVisible();
    current.starting = starting.load();
    current.syncing = syncing.load();
    current.library = library::snapshot();
    std::wstring notice;
    {
        std::lock_guard<std::mutex> gate(workerGate);
        notice = std::move(workerNotice);
        workerNotice.clear();
    }
    if (!notice.empty()) {
        current.notice = std::move(notice);
        noticeUntil = GetTickCount64() + 6000;
    }
    if (!current.notice.empty() && GetTickCount64() >= noticeUntil) current.notice.clear();
}

void scroll(int delta) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        const int total = int(testState.library.lists.size());
        const int maxScroll = (std::max)(0, total - VisibleRows);
        testState.scroll = std::clamp(testState.scroll - (delta > 0 ? 1 : -1), 0, maxScroll);
        return;
    }
#endif
    std::lock_guard<std::mutex> lock(stateGate);
    const int total = int(current.library.lists.size());
    const int maxScroll = (std::max)(0, total - VisibleRows);
    current.scroll = std::clamp(current.scroll - (delta > 0 ? 1 : -1), 0, maxScroll);
}

void syncNow() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++syncsGenerated;
        return;
    }
#endif
    beginSync();
}

void playIndex(int index) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastPlayIndex = index;
        return;
    }
#endif
    const auto lists = library::snapshot().lists;
    if (index < 0 || index >= int(lists.size())) return;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.notice = L"Opening " + lists[index].title;
        noticeUntil = GetTickCount64() + 6000;
    }
    runtime::playPlaylistAsync(lists[index], mutedByEnvironment());
}

void transport(Transport command) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastTransport = int(command);
        return;
    }
#endif
    doTransport(command);
}

void toggleShuffle() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++shufflesGenerated;
        return;
    }
#endif
    doShuffle();
}

void cycleLoop() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++loopsGenerated;
        return;
    }
#endif
    doLoop();
}

void togglePane() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++panesGenerated;
        return;
    }
#endif
    if (!runtime::paneAlive()) {
        startPane(true);
        return;
    }
    if (runtime::paneVisible()) runtime::hidePane();
    else runtime::showPane();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.paneAlive = runtime::paneAlive();
        current.paneVisible = runtime::paneVisible();
    }
}

void signIn(const std::wstring& origin) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++signInsGenerated;
        return;
    }
#endif
    doSignIn(origin);
}

void openBrave() {
    ShellExecuteW(nullptr, L"open", braveDownloadUrl().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

State state() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) return testState;
#endif
    std::lock_guard<std::mutex> lock(stateGate);
    return current;
}

#ifdef EDGE_ISLAND_TEST_HOOKS
void testReset() {
    testMode = true;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        testState = State{};
    }
    opensGenerated = 0;
    lastPlayIndex = -1;
    lastTransport = -1;
    shufflesGenerated = loopsGenerated = syncsGenerated = panesGenerated = signInsGenerated = 0;
}

void testSetState(const State& value) {
    testMode = true;
    std::lock_guard<std::mutex> lock(stateGate);
    testState = value;
}

int testOpenCount() { return opensGenerated; }
int testPlayIndex() { return lastPlayIndex; }
int testTransportAction() { return lastTransport; }
int testShuffleCount() { return shufflesGenerated; }
int testLoopCount() { return loopsGenerated; }
int testSyncCount() { return syncsGenerated; }
int testPaneCount() { return panesGenerated; }
int testSignInCount() { return signInsGenerated; }
#endif

} // namespace music::ui
