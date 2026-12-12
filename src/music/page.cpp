#include "page.h"

#include <objbase.h>
#include <shellapi.h>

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
std::atomic<bool> syncAgain{};
std::atomic<bool> signingIn{};
std::atomic<bool> signInPaneSeen{};
std::atomic<bool> videoSignIn{};
std::atomic<unsigned> signInAttempt{};
std::atomic<bool> quitting{};
std::atomic<ULONGLONG> syncStartedAt{};
std::atomic<bool> syncFailed{};
std::atomic<ULONGLONG> signInStartedAt{};
constexpr ULONGLONG CheckTimeoutMs = 8000;
ULONGLONG noticeUntil{};
std::mutex workerGate;
std::wstring workerNotice;
std::mutex stateGate;
// Protected by stateGate. A browser read that started before a request or
// confirmation must not replace the confirmed value after the drag ends.
unsigned long long volumeRevision{};
int pendingVolume{-1};
std::atomic<unsigned long long> modeRevision{};
std::thread pollThread;
std::atomic<bool> pollQuit{};
std::atomic<ULONGLONG> pollActiveUntil{};
// One serialized worker for the page's Brave/CDP commands. The UI thread only
// queues a command; the worker owns the multi-second evaluate and settle work.
std::thread actionThread, libraryThread;
std::mutex libraryWakeGate;
std::condition_variable libraryWake;
bool libraryRequested{};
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
int coldPlays{};
int lastTransport = -1;
int seeksGenerated{};
double lastSeekFraction = -1;
int shufflesGenerated{};
int loopsGenerated{};
int syncsGenerated{};
int panesGenerated{};
int signInsGenerated{};
int signInsCancelled{};
int quitBrowsersGenerated{};
#endif

bool mutedByEnvironment() {
    wchar_t value[8]{};
    if (!GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_MUTE", value, ARRAYSIZE(value))) return false;
    return value[0] == L'1';
}

void postChanged() {
    if (islandWindow) PostMessageW(islandWindow, ChangedMessage, 0, 0);
}

void beginSync();

void setNotice(std::wstring text) {
    std::lock_guard<std::mutex> lock(workerGate);
    workerNotice = std::move(text);
}

unsigned long long beginVolumeRead() {
    std::lock_guard<std::mutex> lock(stateGate);
    return volumeRevision;
}

void publishPlayerFlags(State& state, runtime::PlayerFlags flags, unsigned long long readRevision,
                        unsigned long long modeRead) {
    // The caller holds stateGate.
    if (pendingVolume >= 0 || readRevision != volumeRevision || (!flags.sampled && !flags.valid && state.paneAlive))
        flags.volume = state.flags.volume;
    if (state.paneAlive && !flags.sampled && !flags.valid) return;
    if (modeRead != modeRevision || state.shufflePending) {
        flags.shuffleKnown = state.flags.shuffleKnown;
        flags.shuffle = state.flags.shuffle;
    }
    if (modeRead != modeRevision || state.repeatPending) flags.loop = state.flags.loop;
    state.flags = flags;
}

unsigned long long requestVolume(int percent) {
    std::lock_guard<std::mutex> lock(stateGate);
    pendingVolume = percent;
    return ++volumeRevision;
}

void finishVolume(State& state, unsigned long long request, int actual) {
    std::lock_guard<std::mutex> lock(stateGate);
    if (actual >= 0 && request == volumeRevision) {
        state.flags.valid = true;
        state.flags.volume = actual;
    }
    if (request == volumeRevision) {
        pendingVolume = -1;
        ++volumeRevision;
    }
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
        int volumeTries{};
        bool volumePlayerSeen{};
        Track lastSeen;
        ULONGLONG hiddenSince{}, pausedSince{}, lastReload{};
        while (!pollQuit) {
            for (int i = 0; i < 15 && !pollQuit; ++i) {
                // Apply a pane click within 100 ms instead of waiting out the
                // whole 1.5 s tick. The request itself is still serviced here.
                if (runtime::visibilityPending()) break;
                Sleep(100);
            }
            if (pollQuit) break;
            // Apply a Show/Hide request from the UI thread here. The page never
            // performs a browser window call itself, so a pane that has stopped
            // answering cannot block the island's message loop.
            runtime::servicePaneVisibility();
            // Session audio follows the launch mode even when the island page is
            // hidden (a shown pane can start playback on its own). A normal pane
            // clears a remembered mute exactly once, then leaves the Windows
            // volume mixer alone so a mute chosen there stays the person's own.
            const bool alive = runtime::paneAlive();
            if (alive) runtime::maintainMute(mutedByEnvironment());

            // A closed sign-in window is a cancelled attempt, not a sign-in.
            // Keep the sign-in card so the person can try again. Wait until the
            // pane has existed once: the browser takes seconds to appear, and
            // that gap is not a cancellation.
            if (signInSignal(signingIn.load(), signInPaneSeen.load(), alive, L"") ==
                SignInSignal::Cancelled) {
                signingIn = false;
                signInStartedAt = 0;

                {
                    std::lock_guard<std::mutex> lock(stateGate);
                    current.signingIn = false;
                    current.notice = L"Sign-in cancelled. Try again when ready.";
                    noticeUntil = GetTickCount64() + 8000;
                }
                postChanged();
            }
            const bool active = GetTickCount64() < pollActiveUntil.load();
            // Check a shown pane even when the user has switched island tabs.
            // Publish its close before any DevTools work can delay the poll.
            const bool visible = alive && (active || runtime::paneVisiblePublished()) &&
                                 runtime::paneVisible();
            // A page that is not on screen still needs the pane's own state for
            // the hidden reload boundary; it just does not repaint the island.
            if (!alive && !active) continue;
            // Below the reload threshold there is no boundary work to do. Skip
            // the CDP reads so an idle hidden pane costs a process query, not a
            // DevTools round trip every 1.5 seconds.
            const bool volumeSettled = volumeRestored;
            const bool hiddenBelowReloadThreshold = alive && !active && !signingIn.load() &&
                volumeSettled && runtime::pane().privateBytes() < 430ull * 1024ull * 1024ull;
            if (hiddenBelowReloadThreshold) {
                ++polls;
                if (polls % 4 == 0) runtime::maintainSession();
                if (polls % 8 == 0) runtime::maintainPane();
                continue;
            }
            const Track track = runtime::paneTrack();
            const auto modeRead = modeRevision.load();
            const auto flagsRevision = beginVolumeRead();
            const auto flags = runtime::playerFlags();
            const DWORD pid = alive ? runtime::pane().pid() : 0;
            if (pid != panePid) {
                panePid = pid;
                volumeRestored = false;
                volumeTries = 0;
                volumePlayerSeen = false;
                hiddenSince = pausedSince = lastReload = 0;
                lastSeen = Track{};
            }
            // Settle the page's own volume once per pane: apply the saved
            // choice, or adopt an audible default when this profile has never
            // had one and YouTube's remembered volume is effectively silent.
            // A page that never answers must not keep the hidden poller busy,
            // but a player that appears later (a slow load, or a sign-in that
            // completed in place) gets a fresh budget instead of inheriting
            // the earlier no-player ticks.
            if (flags.valid && !volumePlayerSeen) {
                volumePlayerSeen = true;
                volumeRestored = false;
                volumeTries = 0;
            }
            if (alive && !volumeRestored) {
                const bool settled = flags.valid && runtime::settlePlayerVolume();
                if (settled || ++volumeTries > 12) {
                    volumeRestored = true;
                    volumeTries = 0;
                    // Read before taking the page lock: this is a DevTools call
                    // and a slow page must not block the island while it paints.
                    const auto settledModeRead = modeRevision.load();
                    const auto settledRevision = beginVolumeRead();
                    const auto settledFlags = runtime::playerFlags();
                    std::lock_guard<std::mutex> lock(stateGate);
                    publishPlayerFlags(current, settledFlags, settledRevision, settledModeRead);
                }
            }
            // While the sign-in pane is up, the page's own LOGGED_IN answer is
            // the only completion signal. A closed pane was handled above.
            if (signingIn.load() && signInPaneSeen.load() && alive) {
                const auto attempt = signInAttempt.load();
                const bool video = videoSignIn.load();
                const std::wstring marker = runtime::authMarker(video);
                if (attempt != signInAttempt.load() || !signingIn.load()) continue;
                if (signInSignal(true, signInPaneSeen.load(), alive, marker) == SignInSignal::Complete) {
                    signingIn = false;
                    signInPaneSeen = false;
                    signInStartedAt = 0;
                    library::setAuth(video ? library::snapshot().auth : library::AuthState::SignedIn);
                    runtime::hidePane();
                    {
                        std::lock_guard<std::mutex> lock(stateGate);
                        current.signingIn = false;
                        current.notice = L"Signed in — reading your playlists…";
                        noticeUntil = GetTickCount64() + 30000;
                    }
                    postChanged();
                    beginSync();
                }
            }
            if (active) {
                std::lock_guard<std::mutex> lock(stateGate);
                current.track = track;
                current.paneAlive = alive;
                publishPlayerFlags(current, flags, flagsRevision, modeRead);
                current.paneVisible = visible;
                current.starting = starting.load();
                current.syncing = syncing.load();
                current.signingIn = signingIn.load();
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
                    volumeTries = 0;
                    volumePlayerSeen = false;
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
    if (starting.exchange(true)) {
        // The page already has a launch. Give the click a visible answer instead
        // of silently dropping it while the action queue is busy.
        setNotice(L"Brave is already starting…");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.notice = L"Starting Brave…";
        noticeUntil = GetTickCount64() + 6000;
    }
    // The launch has its own detached worker. It still takes operationGate, so
    // there is one browser transition at a time, but it is not queued behind a
    // library sync or a transport click and never joins on the UI thread.
    std::thread([showAfter]() {
        std::wstring error;
        const bool ok = !quitting.load() &&
                        runtime::ensurePane(mutedByEnvironment(), error, showAfter);
        // ensurePane applies the requested visibility itself. A second hide here
        // could overwrite a Show click that landed during the launch.
        if (!ok && !quitting.load()) setNotice(error.empty() ? L"Brave did not start." : error);
        starting = false;
        postChanged();
    }).detach();
}

void beginSync() {
    const bool alreadyRunning = syncing.exchange(true);
    if (alreadyRunning) {
        // A sign-in can complete while an older read is still navigating a
        // signed-out page. Do not drop the automatic read: queue one more pass
        // after that worker finishes. Do not reset the visible deadline either:
        // a Check again click must not turn a stuck worker into a fresh spinner.
        syncAgain = true;
        return;
    }
    // Every check gets a fresh visible budget.
    syncStartedAt = GetTickCount64();
    syncFailed = false;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        // A new check always starts on the checking card. Leaving the cached
        // list up would make the click look like it did nothing until the
        // worker returned.
        current.showCached = false;
        current.syncTimedOut = false;
    }
    postChanged();
    if (!runtime::install().found()) {
        syncing = false;
        syncStartedAt = 0;
        syncFailed = true;
        setNotice(L"Brave is not installed.");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.notice = L"Reading both libraries…";
        noticeUntil = GetTickCount64() + 6000;
    }
    {
        std::lock_guard<std::mutex> lock(libraryWakeGate);
        libraryRequested = true;
    }
    libraryWake.notify_one();
}

void libraryWorker() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(libraryWakeGate);
            libraryWake.wait(lock, [] { return quitting || libraryRequested; });
            if (quitting) return;
            libraryRequested = false;
        }
        std::wstring detail;
        cdp::Session scrape;
        const bool ok = runtime::openLibrarySession(scrape, mutedByEnvironment(), detail) &&
                        library::syncFromPane(scrape, detail);
        if (ok && library::snapshot().auth == library::AuthState::SignedIn) library::save();
        if (!detail.empty()) setNotice(detail);
        syncing = false;
        syncStartedAt = 0;
        syncFailed = !ok;
        if (!quitting && syncAgain.exchange(false)) beginSync();
        postChanged();
    }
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

void finishMode(State& page, bool shuffle, int confirmed) {
    std::lock_guard<std::mutex> lock(stateGate);
    if (shuffle) {
        page.shufflePending = false;
        if (confirmed >= 0) {
            page.flags.shuffleKnown = true;
            page.flags.shuffle = confirmed != 0;
        }
    } else {
        page.repeatPending = false;
        if (confirmed >= 0) page.flags.loop = confirmed;
    }
    ++modeRevision;
}

void queueMode(bool shuffle) {
    {
        std::lock_guard<std::mutex> lock(stateGate);
        State* page = &current;
#ifdef EDGE_ISLAND_TEST_HOOKS
        if (testMode) page = &testState;
#endif
        bool& pending = shuffle ? page->shufflePending : page->repeatPending;
        if (pending) return;
        pending = true;
        ++modeRevision;
    }
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        if (shuffle) ++shufflesGenerated;
        else ++loopsGenerated;
        return;
    }
#endif
    postChanged();
    enqueueAction([shuffle] {
        std::wstring note;
        const int confirmed = runtime::changeMode(shuffle, note);
        finishMode(current, shuffle, confirmed);
        if (!note.empty()) setNotice(note);
    });
}

void doSignIn(const std::wstring& origin) {
    const std::wstring url = origin == L"video" ? L"https://www.youtube.com/"
                                               : L"https://music.youtube.com/";
    if (signingIn.exchange(true)) return;
    const auto attempt = ++signInAttempt;
    videoSignIn = origin == L"video";
    signInPaneSeen = false;
    signInStartedAt = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.signingIn = true;
        current.notice = L"Opening the player's browser for sign-in…";
        noticeUntil = GetTickCount64() + 30000;
    }
    postChanged();
    // Do not put this behind the action queue: a slow library check must not
    // swallow a sign-in click. The operation still serializes on operationGate.
    std::thread([url, attempt]() {
        if (attempt != signInAttempt.load()) return;
        if (!signingIn.load() || quitting.load()) {
            signInStartedAt = 0;
            return;
        }
        std::wstring error;
        const bool openedPane = runtime::openUrl(url, mutedByEnvironment(), true, &error);
        if (attempt != signInAttempt.load()) return;
        if (!openedPane) {
            signingIn = false;
            signInPaneSeen = false;
            signInStartedAt = 0;
            {
                std::lock_guard<std::mutex> lock(stateGate);
                current.signingIn = false;
                current.notice = error.empty() ? L"The sign-in window did not open." : error;
                noticeUntil = GetTickCount64() + 10000;
            }
            postChanged();
            return;
        }
        if (!signingIn.load()) {
            // The open-phase deadline expired or the person cancelled while
            // OpenUrl was waiting for the pane gate. Do not leave a browser the
            // page has already stopped tracking on screen.
            runtime::hidePane();
            return;
        }
        // OpenUrl has put the pane in front. From here a close is a cancelled
        // attempt even if it happens before the next poll sees the pane.
        signInPaneSeen = true;
    }).detach();
}

} // namespace

SignInSignal signInSignal(bool attempting, bool paneSeen, bool paneAlive, const std::wstring& marker) {
    if (!attempting) return SignInSignal::None;
    // A window that was shown and is now gone is a cancelled attempt. The
    // startup gap before the browser appears is not a cancellation.
    if (paneSeen && !paneAlive) return SignInSignal::Cancelled;
    if (paneAlive && marker == L"in") return SignInSignal::Complete;
    return SignInSignal::None;
}

bool trackEndBoundary(const Track& nowTrack, const Track& wasTrack) {
    return wasTrack.has && wasTrack.playing && wasTrack.duration > 2.0 &&
           wasTrack.position >= wasTrack.duration - 2.5 && nowTrack.has && !nowTrack.playing;
}

void State::refreshLibrary(library::Store next) {
    library = std::move(next);
    const auto& rows = library.lists();
    if (rows.empty()) { selected = 0; return; }
    selected = std::clamp(selected, 0, int(rows.size()) - 1);
    if (rows[selected].id == selectedId) return;
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const Playlist& row) { return row.id == selectedId; });
    if (found != rows.end()) selected = int(found - rows.begin());
    selectedId = rows[selected].id;
}

void initialize(HWND island) {
    if (initialized) return;
    islandWindow = island;
    runtime::settings() = loadSettings();
    if (runtime::settings().profileDir.empty()) runtime::settings().profileDir = defaultProfileDir();
    runtime::install() = detectBrave();
    // The strip must belong to the island's UI thread: its own timer and mouse
    // messages cannot run on the pane's worker threads.
    runtime::pane().prepareStrip();
    library::load();
    runtime::refreshFilters();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.selectedId = runtime::settings().lastPlaylist;
        current.refreshLibrary(library::snapshot());
        initialized = true;
    }
    libraryThread = std::thread(libraryWorker);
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
    { std::lock_guard<std::mutex> lock(libraryWakeGate); libraryRequested = false; }
    libraryWake.notify_all();
    actionWake.notify_all();
    signingIn = false;
    signInStartedAt = 0;
    if (pollThread.joinable()) pollThread.join();
    if (actionThread.joinable()) actionThread.join();
    if (libraryThread.joinable()) libraryThread.join();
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
            current.refreshLibrary(library::snapshot());
        }
        // First visit: start the pane hidden and prove the session by reading
        // the page's own state before showing cached lists. The sync also fills
        // the playlists when the account is signed in.
        if (runtime::install().found() && library::snapshot().auth == library::AuthState::Unknown)
            beginSync();
    }
    tick();
}

bool checkTimedOut(bool active, ULONGLONG started, ULONGLONG now) {
    return active && (started == 0 || now - started >= CheckTimeoutMs);
}

void tick() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) return;
#endif
    if (!initialized || quitting) return;
    pollActiveUntil = GetTickCount64() + 3000;
    std::lock_guard<std::mutex> lock(stateGate);
    // Published snapshots only: the timer that calls this runs on the island's
    // UI thread and must never wait for, or call into, the browser.
    current.paneAlive = runtime::paneAlivePublished();
    current.paneVisible = runtime::paneVisiblePublished();
    current.starting = starting.load() || runtime::playbackPending();
    current.syncing = syncing.load();
    current.refreshLibrary(library::snapshot());
    const ULONGLONG now = GetTickCount64();
    const bool activeSync = syncing.load();
    // library.busy can outlive its page worker (for example an exception while
    // reading a locked profile). It is still a check from the page's point of
    // view, so it needs the same finite deadline instead of an endless spinner.
    const bool activeCheck = activeSync || current.library.busy;
    const bool timedOut = now >= current.library.readingUntil && checkTimedOut(activeCheck, syncStartedAt.load(), now);
    current.syncing = activeSync && !timedOut;
    current.syncTimedOut = timedOut || syncFailed.load();
    // Bound only the phase that opens the sign-in window. Once the window is
    // visible the person may need a minute to finish, and the poller owns
    // completion/cancellation; a total deadline here would turn a normal slow
    // sign-in into a page that no longer recognises the finished browser.
    const bool activeSignIn = signingIn.load();
    const bool signInOpening = activeSignIn && !signInPaneSeen.load();
    if (activeSignIn && signInPaneSeen.load()) signInStartedAt = 0;
    if (signInOpening && checkTimedOut(true, signInStartedAt.load(), now)) {
        signingIn = false;
        signInPaneSeen = false;
        signInStartedAt = 0;
        current.notice = L"The sign-in window did not open. Try again.";
        noticeUntil = now + 8000;
    }
    current.signingIn = signingIn.load();
    current.starting = starting.load() || runtime::playbackPending();
    // A proven signed-in session has live rows; keep a signed-out cached view
    // open instead of dropping the person back to an empty sign-in card.
    if (current.library.auth == library::AuthState::SignedIn && !current.syncTimedOut && current.library.everSynced) current.showCached = false;
    std::wstring notice;
    {
        std::lock_guard<std::mutex> gate(workerGate);
        notice = std::move(workerNotice);
        workerNotice.clear();
    }
    const std::wstring playbackError = runtime::takePlaybackError();
    if (!playbackError.empty()) {
        current.notice = playbackError;
        noticeUntil = GetTickCount64() + 12000;
    } else if (!notice.empty()) {
        current.notice = std::move(notice);
        noticeUntil = GetTickCount64() + 6000;
    }
    // The switch is done: do not leave "Starting player..." on a page that has
    // already started. A real error was installed above and is left alone.
    if (!runtime::playbackPending() && playbackError.empty() &&
        (current.notice == L"Starting player…" || current.notice.rfind(L"Opening ", 0) == 0))
        current.notice.clear();
    if (!current.notice.empty() && GetTickCount64() >= noticeUntil) current.notice.clear();

}

bool scroll(int delta) {
    std::lock_guard<std::mutex> lock(stateGate);
    State* page = &current;
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) page = &testState;
#endif
    const int last = (std::max)(0, int(page->library.lists().size()) - 1);
    const int index = int(std::clamp(static_cast<long long>(page->selected) + delta, 0LL, static_cast<long long>(last)));
    if (page->selected == index) return false;
    page->selected = index;
    page->selectedId = page->library.lists()[index].id;
    return true;
}

void syncNow() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++syncsGenerated;
        return;
    }
#endif
    if (syncing.load()) {
        // The old worker is still alive. A second click only queues one follow-up
        // pass; it must not reset the deadline and pretend the stuck check is new.
        syncAgain = true;
        setNotice(L"A check is already running. It will retry when it finishes.");
        return;
    }
    beginSync();
}

void showCached() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        std::lock_guard<std::mutex> lock(stateGate);
        if (!testState.library.lists().empty()) testState.showCached = true;
        return;
    }
#endif
    std::lock_guard<std::mutex> lock(stateGate);
    if (!current.library.lists().empty()) current.showCached = true;
    postChanged();
}

void playIndex(int index) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastSelected = index;
        testState.selected = index;
        lastPlayIndex = index;
        ++coldPlays;
        return;
    }
#endif
    Playlist chosen;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        // A row click is the click: centre it and start it. A second click is
        // not required just because the row was above or below the centre.
        if (index < 0 || index >= int(current.library.lists().size())) return;
        chosen = current.library.lists()[index];
        current.selected = index;
        current.selectedId = chosen.id;
        current.notice = runtime::paneAlivePublished() ? L"Opening " + chosen.title
                                                        : L"Starting player…";
        noticeUntil = GetTickCount64() + 30000;
    }
    runtime::playPlaylistAsync(chosen, mutedByEnvironment());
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

void seek(double fraction) {
    fraction = std::clamp(fraction, 0.0, 1.0);
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastSeekFraction = fraction;
        ++seeksGenerated;
        if (testState.track.has && testState.track.duration > 0)
            testState.track.position = fraction * testState.track.duration;
        return;
    }
#endif
    // The target is claimed here, not after the browser answers. The card's
    // time and bar therefore move on release, and a slow pane cannot make the
    // seek look like it snapped back first. The next pane tick corrects it.
    {
        std::lock_guard<std::mutex> lock(stateGate);
        if (current.track.has && current.track.duration > 0)
            current.track.position = fraction * current.track.duration;
    }
    postChanged();
    enqueueAction([fraction]() {
        std::wstring note;
        if (!runtime::seek(fraction, note)) {
            setNotice(note.empty() ? L"The player could not seek." : note);
            return;
        }
        const Track track = runtime::paneTrack();
        std::lock_guard<std::mutex> lock(stateGate);
        current.track = track;
    });
}

void toggleShuffle() {
    queueMode(true);
}

void cycleLoop() {
    queueMode(false);
}

void togglePane() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++panesGenerated;
        return;
    }
#endif
    if (!runtime::paneAlivePublished()) {
        startPane(true);
        return;
    }
    // These only record the request and its expected state; the page poller
    // performs the window call on its own thread. A cold launch, or a browser
    // that has stopped responding, can therefore never freeze this click.
    if (runtime::paneVisiblePublished()) runtime::hidePane();
    else runtime::showPane();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.paneAlive = runtime::paneAlivePublished();
        current.paneVisible = runtime::paneVisiblePublished();
    }
}

void openPane() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++panesGenerated;
        return;
    }
#endif
    if (!runtime::paneAlivePublished()) {
        startPane(true);
        return;
    }
    // Unlike the title-bar pane glyph, this is a promise to show the browser.
    runtime::showPane();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.paneAlive = runtime::paneAlivePublished();
        current.paneVisible = runtime::paneVisiblePublished();
    }
}

bool paneKeepsIslandOpen() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) return testState.paneVisible || testState.starting || testState.signingIn;
#endif
    return starting.load() || (signingIn.load() && !signInPaneSeen.load()) ||
           runtime::paneVisiblePublished();
}

void cancelSignIn() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++signInsCancelled;
        return;
    }
#endif
    signingIn = false;
    signInPaneSeen = false;
    signInStartedAt = 0;
    // The browser may be visible; request a hide without waiting for a launch
    // gate. The page poller applies it on its own thread.
    runtime::hidePane();
    {
        std::lock_guard<std::mutex> lock(stateGate);
        current.signingIn = false;
        current.notice = L"Sign-in cancelled. Try again when ready.";
        noticeUntil = GetTickCount64() + 8000;
    }
    postChanged();
}

void foregroundChanged(HWND window) {
    if (!window || !runtime::paneAlivePublished()) return;
    if (runtime::pane().window() == window) runtime::pane().raiseStrip();
}

void quitBrowser() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++quitBrowsersGenerated;
        testState.paneAlive = false;
        testState.paneVisible = false;
        return;
    }
#endif
    if (!runtime::paneAlivePublished()) return;
    signingIn = false;
    signInPaneSeen = false;
    signInStartedAt = 0;
    enqueueAction([] {
        std::wstring how;
        runtime::stopPane(&how);
        {
            std::lock_guard<std::mutex> lock(stateGate);
            current.paneAlive = false;
            current.paneVisible = false;
            current.signingIn = false;
            current.notice = L"Browser closed; the next playlist starts it again.";
            noticeUntil = GetTickCount64() + 8000;
        }
    });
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
    // ShellExecute can wait on the shell and the default browser. On a machine
    // with a broken association that is a visible freeze, so keep it off the
    // island's message loop. COM is per-thread; this worker initializes its own
    // apartment for the shell call.
    std::thread([] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const INT_PTR result = reinterpret_cast<INT_PTR>(ShellExecuteW(
            nullptr, L"open", braveDownloadUrl().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        if (SUCCEEDED(com)) CoUninitialize();
        if (result <= 32) {
            setNotice(L"Could not open the Brave download page.");
            postChanged();
        }
    }).detach();
}

void setVolume(int percent) {
    percent = std::clamp(percent, 0, 100);
    const auto request = requestVolume(percent);
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastVolume = percent;
        ++volumeSets;
        return;
    }
#endif
    enqueueAction([percent, request]() {
        const int previous = runtime::settings().volume;
        // The person's choice wins over the one-time adoption: claim it before
        // the page call, so a poll tick cannot adopt a default on top of it.
        runtime::settings().volume = percent;
        int actual = percent;
        std::wstring note;
        if (!runtime::setPlayerVolume(percent, actual, note)) {
            runtime::settings().volume = previous;
            finishVolume(current, request, -1);
            setNotice(note.empty() ? L"YouTube volume could not be changed." : note);
            return;
        }
        runtime::settings().volume = actual;
        finishVolume(current, request, actual);
        Settings saved = loadSettings();
        saved.volume = actual;
        if(!saveSettings(saved)) setNotice(L"Player volume could not be saved");
        runtime::rearmDocumentScript();
    });
}

State state() {
    std::lock_guard<std::mutex> lock(stateGate);
    State snapshot = current;
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) snapshot = testState;
#endif
    if (pendingVolume >= 0) snapshot.flags.volume = pendingVolume;
    return snapshot;
}

#ifdef EDGE_ISLAND_TEST_HOOKS
void testReset() {
    testMode = true;
    {
        std::lock_guard<std::mutex> lock(stateGate);
        testState = State{};
        pendingVolume = -1;
        volumeRevision = 0;
    }
    opensGenerated = 0;
    lastPlayIndex = -1;
    lastTransport = -1;
    seeksGenerated = 0;
    lastSeekFraction = -1;
    shufflesGenerated = loopsGenerated = syncsGenerated =     panesGenerated = signInsGenerated = signInsCancelled = quitBrowsersGenerated = 0;
    lastSelected = -1;
    volumeSets = 0;
    lastVolume = -1;
    coldPlays = 0;
    signingIn = false;
    signInPaneSeen = false;
    signInStartedAt = 0;
    syncAgain = false;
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
int testSeekCount() { return seeksGenerated; }
double testSeekFraction() { return lastSeekFraction; }
int testShuffleCount() { return shufflesGenerated; }
int testLoopCount() { return loopsGenerated; }
unsigned long long testModeRevision() { return modeRevision; }
void testFinishMode(bool shuffle, int value) { finishMode(testState, shuffle, value); }
void testPublishModes(unsigned long long read) {
    std::lock_guard<std::mutex> lock(stateGate);
    auto flags = testState.flags;
    flags.sampled = true;
    flags.shuffle = false;
    flags.loop = 0;
    publishPlayerFlags(testState, flags, volumeRevision, read);
}
int testSyncCount() { return syncsGenerated; }
int testPaneCount() { return panesGenerated; }
int testQuitBrowserCount() { return quitBrowsersGenerated; }
int testSignInCount() { return signInsGenerated; }
int testCancelSignInCount() { return signInsCancelled; }
int testVolumeCount() { return volumeSets; }
int testVolumeValue() { return lastVolume; }
unsigned long long testVolumeRevision() { return beginVolumeRead(); }
void testPublishVolume(unsigned long long readRevision, int percent) {
    std::lock_guard<std::mutex> lock(stateGate);
    auto flags = testState.flags;
    flags.valid = percent >= 0;
    flags.sampled = percent >= 0;
    flags.volume = percent;
    publishPlayerFlags(testState, flags, readRevision, modeRevision.load());
}
void testFinishVolume(unsigned long long request, int actual) {
    finishVolume(testState, request, actual);
}
int testColdPlayCount() { return coldPlays; }
#endif

} // namespace music::ui
