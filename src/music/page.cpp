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
int lastSelected = -1;
int volumeSets{};
int lastVolume = -1;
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
        DWORD panePid{};
        bool volumeRestored{};
        Track lastSeen;
        ULONGLONG hiddenSince{}, pausedSince{}, lastReload{};
        while (!pollQuit) {
            for (int i = 0; i < 15 && !pollQuit; ++i) Sleep(100);
            if (pollQuit) break;
            // Session audio follows the launch mode even when the island page is
            // hidden (a shown pane can start playback on its own). A normal pane
            // clears a remembered mute exactly once, then leaves the Windows
            // volume mixer alone so a mute chosen there stays the person's own.
            const bool alive = runtime::paneAlive();
            if (alive) runtime::maintainMute(mutedByEnvironment());
            const bool active = GetTickCount64() < pollActiveUntil.load();
            // A page that is not on screen still needs the pane's own state for
            // the hidden reload boundary; it just does not repaint the island.
            if (!alive && !active) continue;
            // Below the reload threshold there is no boundary work to do. Skip
            // the CDP reads so an idle hidden pane costs a process query, not a
            // DevTools round trip every 1.5 seconds.
            const bool volumeSettled = volumeRestored || runtime::settings().volume < 0;
            const bool hiddenBelowReloadThreshold = alive && !active && volumeSettled &&
                runtime::pane().privateBytes() < 430ull * 1024ull * 1024ull;
            if (hiddenBelowReloadThreshold) {
                ++polls;
                if (polls % 4 == 0) runtime::maintainSession();
                if (polls % 8 == 0) runtime::maintainPane();
                continue;
            }
            const Track track = runtime::paneTrack();
            const auto flags = runtime::playerFlags();
            const bool visible = alive && runtime::paneVisible();
            const DWORD pid = alive ? runtime::pane().pid() : 0;
            if (pid != panePid) {
                panePid = pid;
                volumeRestored = false;
                hiddenSince = pausedSince = lastReload = 0;
                lastSeen = Track{};
            }
            // Restore the saved YouTube volume once per pane, after the page has
            // answered with its own controls. A page that is still loading is
            // retried on the next tick; the UI shows -1 (unknown) until then.
            if (alive && !volumeRestored && flags.valid && runtime::settings().volume >= 0) {
                int actual = -1;
                std::wstring note;
                if (runtime::setPlayerVolume(runtime::settings().volume, actual, note)) {
                    volumeRestored = true;
                    std::lock_guard<std::mutex> lock(stateGate);
                    current.flags = runtime::playerFlags();
                }
            }
            if (active) {
                std::lock_guard<std::mutex> lock(stateGate);
                current.track = track;
                current.flags = flags;
                current.paneAlive = alive;
                current.paneVisible = visible;
                current.starting = starting.load();
                current.syncing = syncing.load();
            }

            // Hidden-only reload boundary. A track ending (or a hidden, paused
            // page) is safe; a reload never happens while the pane is visible or
            // while a track is still progressing.
            const ULONGLONG now = GetTickCount64();
            if (visible) {
                hiddenSince = pausedSince = 0;
            } else if (alive) {
                if (!hiddenSince) hiddenSince = now;
                if (!track.playing && !pausedSince) pausedSince = now;
                if (track.playing) pausedSince = 0;
            }
            // A title change is not an end: YouTube auto-advances to the next
            // track while it is already playing. Only a confirmed stopped track
            // is a safe boundary, so a hidden reload can never land mid-track.
            const bool ended = trackEndBoundary(track, lastSeen);
            const bool hiddenIdle = hiddenSince && now - hiddenSince >= 60000 && pausedSince &&
                                    now - pausedSince >= 60000 && track.has && !track.playing;
            const bool boundary = alive && !visible && hiddenSince && now - hiddenSince >= 3000 &&
                                  (ended || hiddenIdle) && now - lastReload >= 120000;
            bool reloaded = false;
            if (boundary && runtime::pane().privateBytes() >= 430ull * 1024 * 1024) {
                runtime::trimMemory();
                std::wstring error;
                if (runtime::reloadPlayer(error)) {
                    lastReload = now;
                    hiddenSince = pausedSince = 0;
                    volumeRestored = false;
                    reloaded = true;
                }
            }
            lastSeen = reloaded ? Track{} : track;
            ++polls;
            if (polls % 4 == 0) runtime::maintainSession();
            if (polls % 8 == 0) runtime::maintainPane();
            if (active) postChanged();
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

bool trackEndBoundary(const Track& nowTrack, const Track& wasTrack) {
    return wasTrack.has && wasTrack.playing && wasTrack.duration > 2.0 &&
           wasTrack.position >= wasTrack.duration - 2.5 && nowTrack.has && !nowTrack.playing;
}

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
    if (!current.library.lists.empty())
        current.selected = std::clamp(current.selected, 0, int(current.library.lists.size()) - 1);
    else current.selected = 0;
}

void scroll(int delta) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        const int total = int(testState.library.lists.size());
        testState.selected = std::clamp(testState.selected + (delta > 0 ? 1 : -1), 0,
                                        (std::max)(0, total - 1));
        return;
    }
#endif
    std::lock_guard<std::mutex> lock(stateGate);
    const int total = int(current.library.lists.size());
    current.selected = std::clamp(current.selected + (delta > 0 ? 1 : -1), 0,
                                  (std::max)(0, total - 1));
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
        lastSelected = index;
        if (testState.selected != index) {
            testState.selected = index;
            return;
        }
        lastPlayIndex = index;
        return;
    }
#endif
    const auto lists = library::snapshot().lists;
    if (index < 0 || index >= int(lists.size())) return;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        // A side row centres and selects; only the centred row starts playback.
        if (current.selected != index) {
            current.selected = index;
            return;
        }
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

void setVolume(int percent) {
    percent = std::clamp(percent, 0, 100);
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastVolume = percent;
        ++volumeSets;
        testState.flags.volume = percent;
        testState.flags.valid = true;
        return;
    }
#endif
    enqueueAction([percent]() {
        int actual = percent;
        std::wstring note;
        if (!runtime::setPlayerVolume(percent, actual, note)) {
            setNotice(note.empty() ? L"YouTube volume could not be changed." : note);
            return;
        }
        runtime::settings().volume = actual;
        Settings saved = loadSettings();
        saved.volume = actual;
        saveSettings(saved);
        runtime::rearmDocumentScript();
        std::lock_guard<std::mutex> lock(stateGate);
        current.flags.valid = true;
        current.flags.volume = actual;
    });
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
    lastSelected = -1;
    volumeSets = 0;
    lastVolume = -1;
}

void testSetState(const State& value) {
    testMode = true;
    std::lock_guard<std::mutex> lock(stateGate);
    testState = value;
}

int testOpenCount() { return opensGenerated; }
int testPlayIndex() { return lastPlayIndex; }
int testSelectedIndex() { return lastSelected; }
int testTransportAction() { return lastTransport; }
int testShuffleCount() { return shufflesGenerated; }
int testLoopCount() { return loopsGenerated; }
int testSyncCount() { return syncsGenerated; }
int testPaneCount() { return panesGenerated; }
int testSignInCount() { return signInsGenerated; }
int testVolumeCount() { return volumeSets; }
int testVolumeValue() { return lastVolume; }
#endif

} // namespace music::ui
