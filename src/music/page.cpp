#include "page.h"
#include "local-player.h"

#include <objbase.h>
#include <netlistmgr.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <thread>

namespace music::ui {
// Independent of the remote library cache. Keep absent IDs in the saved
// order so an offline launch or a partial sync cannot forget their places.
struct PlaylistOrder {
    using Id = std::wstring;
    std::vector<Id> normal, pins;
    std::unordered_set<Id> archived;

    static std::filesystem::path path() {
        return std::filesystem::path(appDataDir()) / L"playlist-order.tsv";
    }
    static bool valid(const Id& id) {
        return !id.empty() && id.size()<=128 &&
            id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==id.npos;
    }
    void load() {
        std::ifstream input(path());
        std::unordered_set<Id> seen, pinned;
        for (std::string line; std::getline(input,line);) {
            if (line.size()<3 || line[1]!='\t') continue;
            Id id(line.begin()+2,line.end());
            if (!valid(id)) continue;
            if (line[0]=='P' && pinned.insert(id).second) pins.push_back(id);
            if (line[0]=='A') archived.insert(id);
            if ((line[0]=='A'||line[0]=='N') && seen.insert(id).second) normal.push_back(id);
        }
    }
    bool save() const {
        const auto file=path();
        const auto temp=file.wstring()+L".tmp."+std::to_wstring(GetCurrentProcessId());
        std::ofstream output{std::filesystem::path(temp)};
        if (!output) return false;
        auto write=[&](char kind,const Id& id) {
            if (!valid(id)) return;
            output<<kind<<'\t';
            for (auto ch:id) output.put(static_cast<char>(ch));
            output<<'\n';
        };
        for (const auto& id:pins) write('P',id);
        for (const auto& id:normal) write(archived.contains(id)?'A':'N',id);
        output.close();
        if (output && MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
        DeleteFileW(temp.c_str());
        return false;
    }
    void remember(const std::vector<Playlist>& rows) {
        std::unordered_set<Id> seen(normal.begin(),normal.end());
        for (const auto& row:rows) if (seen.insert(row.id).second) normal.push_back(row.id);
    }
    bool change(const Id& id, PlaylistEdit edit, const Id& destination) {
        if (!valid(id)) return false;
        const bool pinned=std::find(pins.begin(),pins.end(),id)!=pins.end();
        switch (edit) {
        case PlaylistEdit::Pin:
            if (pinned || archived.contains(id)) return false;
            pins.insert(pins.begin(),id); return true;
        case PlaylistEdit::Unpin: return std::erase(pins,id)>0;
        case PlaylistEdit::Archive:
            std::erase(pins,id); return archived.insert(id).second;
        case PlaylistEdit::Restore: return archived.erase(id)>0;
        case PlaylistEdit::Move: {
            if (archived.contains(id) || archived.contains(destination) || id==destination ||
                pinned!=(std::find(pins.begin(),pins.end(),destination)!=pins.end())) return false;
            auto& ids=pinned?pins:normal;
            auto from=std::find(ids.begin(),ids.end(),id), to=std::find(ids.begin(),ids.end(),destination);
            if (from==ids.end() || to==ids.end()) return false;
            if (from<to) std::rotate(from,from+1,to+1);
            else std::rotate(to,from,from+1);
            return true;
        }
        }
        return false;
    }
};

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
std::atomic<bool> closingBrowser{};
std::atomic<unsigned long long> selection{};
std::atomic<bool> resolving{};
std::mutex selectionGate;
std::atomic<unsigned long long> seekRevision{};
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

        while (!pollQuit) {
            for (int i = 0; i < 15 && !pollQuit; ++i) {
                // Apply a pane click within 100 ms instead of waiting out the
                // whole 1.5 s tick. The request itself is still serviced here.
                if (runtime::visibilityPending() && runtime::paneAlivePublished()) break;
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
            if (!alive && !active) continue;
            // Sample the media clock even when the island is closed.
            ++polls;
            if (polls % 4 == 0) runtime::maintainSession();
            if (polls % 8 == 0) runtime::maintainPane();
            if (!active && !signingIn.load() && volumeRestored && polls % 4 != 0) continue;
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

            // Leave queue advancement to YouTube, including the gap between songs.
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
        const bool localAtStart = local::state().active;
        const auto version = selection.load();
        const bool ok = runtime::openLibrarySession(scrape, localAtStart || mutedByEnvironment(), detail) &&
                        library::syncFromPane(scrape, detail);
        if (ok && library::snapshot().auth == library::AuthState::SignedIn) {
            library::save();
            downloads::checkUpdates();
        }
        if (localAtStart && !quitting) enqueueAction([version] {
            if (version == selection && local::state().active && !signingIn)
                runtime::closePlaybackPane();
        });
        if (!detail.empty()) setNotice(detail);
        syncing = false;
        syncStartedAt = 0;
        syncFailed = !ok;
        if (!quitting && syncAgain.exchange(false)) beginSync();
        postChanged();
    }
}

void doTransport(Transport command) {
    if (closingBrowser) return;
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
    if (closingBrowser) return;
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

void State::refreshLibrary(library::Store next) {
    if (copies && !copies->empty()) {
        auto merged = next.lists();
        std::unordered_set<std::wstring> ids;
        for (const auto& row : merged) ids.insert(row.id);
        for (const auto& item : *copies)
            if (ids.insert(item.playlist.id).second) merged.push_back(item.playlist);
        if (merged.size() != next.lists().size()) next.setLists(std::move(merged));
    }
    sourceRows=next.playlists;
    library = std::move(next);
    applyOrder();
}

void State::applyOrder() {
    if (!sourceRows) sourceRows=library.playlists;
    pinnedCount=archivedCount=0;
    if (order && !order->normal.empty()) {
        std::unordered_map<std::wstring,const Playlist*> byId;
        for (const auto& row:*sourceRows) {
            byId.emplace(row.id,&row);
            if (order->archived.contains(row.id)) ++archivedCount;
        }
        if (showingArchive && !archivedCount) {
            showingArchive=false;
            selectedId=mainSelection;
        }
        std::vector<Playlist> visible;
        visible.reserve(sourceRows->size());
        auto append=[&](const std::wstring& id) {
            auto found=byId.find(id);
            if (found==byId.end() || order->archived.contains(id)!=showingArchive) return;
            visible.push_back(*found->second);
            byId.erase(found);
        };
        if (!showingArchive) for (const auto& id:order->pins) append(id);
        pinnedCount=int(visible.size());
        for (const auto& id:order->normal) append(id);
        for (const auto& row:*sourceRows) append(row.id);
        library.setLists(std::move(visible));
    } else library.playlists=sourceRows;
    const auto& rows = library.lists();
    if (rows.empty()) { selected = 0; return; }
    selected = std::clamp(selected, 0, int(rows.size()) - 1);
    if (rows[selected].id == selectedId) return;
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const Playlist& row) { return row.id == selectedId; });
    if (found != rows.end()) selected = int(found - rows.begin());
    selectedId = rows[selected].id;
}

bool editPlaylist(const std::wstring& id, PlaylistEdit edit, const std::wstring& destination) {
    std::unique_lock lock(stateGate);
    State* page=&current;
    bool persist=true;
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) { page=&testState; persist=false; }
#endif
    const auto& rows=page->library.lists();
    auto visible=[&](const auto& key) {
        return std::any_of(rows.begin(),rows.end(),[&](const Playlist& p){return p.id==key;});
    };
    if (!visible(id) || (edit==PlaylistEdit::Move && !visible(destination))) return false;
    auto order=page->order ? std::make_shared<PlaylistOrder>(*page->order) : std::make_shared<PlaylistOrder>();
    order->remember(page->sourceRows ? *page->sourceRows : rows);
    if (!order->change(id,edit,destination)) return false;
    if (persist && !order->save()) {
        lock.unlock();
        message(L"Couldn’t save playlist order.");
        return false;
    }
    page->order=std::move(order);
    if (edit==PlaylistEdit::Restore) page->mainSelection=id;
    else if (edit!=PlaylistEdit::Archive) page->selectedId=id;
    page->applyOrder();
    return true;
}

void toggleArchive() {
    std::lock_guard lock(stateGate);
    State* page=&current;
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) page=&testState;
#endif
    if (!page->archivedCount) return;
    if (!page->showingArchive) {
        page->mainSelection=page->selectedId;
        page->selectedId.clear();
        page->selected=0;
    } else page->selectedId=page->mainSelection;
    page->showingArchive=!page->showingArchive;
    page->applyOrder();
}

void refreshDownloads() {
    auto copies = std::make_shared<const std::vector<downloads::Status>>(downloads::snapshot());
    const bool chosen = !downloads::root().empty();
    std::lock_guard<std::mutex> lock(stateGate);
    current.copies = std::move(copies);
    current.folderChosen = chosen;
    current.refreshLibrary(library::snapshot());
}

void message(std::wstring text) {
    setNotice(std::move(text));
    postChanged();
}

void initialize(HWND island) {
    if (initialized) return;
    islandWindow = island;
    runtime::settings() = loadSettings();
    if (runtime::settings().profileDir.empty()) runtime::settings().profileDir = defaultProfileDir();
    runtime::install() = detectBrave();
    // The strip must belong to the island's UI thread: its own timer and mouse
    // messages cannot run on the pane's worker threads.
    runtime::pane().prepareStrip(island);
    library::load();
    auto order=std::make_shared<PlaylistOrder>();
    order->load();
    current.order=std::move(order);
    local::initialize(island);
    downloads::initialize(island);
    refreshDownloads();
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
    ++selection;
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
    runtime::stopPlaylistWorker();
    // Browser show/hide and shutdown may synchronously message the strip
    // owned by this thread. Drain sent messages while waiting for workers.
    auto joinWorker = [](std::thread& worker) {
        if (!worker.joinable()) return;
        HANDLE thread = worker.native_handle();
        while (MsgWaitForMultipleObjects(1,&thread,FALSE,INFINITE,QS_SENDMESSAGE)==WAIT_OBJECT_0+1) {
            MSG msg{};
            PeekMessageW(&msg,nullptr,WM_NULL,WM_NULL,PM_NOREMOVE);
        }
        worker.join();
    };
    joinWorker(pollThread);
    joinWorker(actionThread);
    joinWorker(libraryThread);
    local::shutdown();
    downloads::shutdown();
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
        if (downloads::root().empty() && runtime::install().found() &&
            library::snapshot().auth == library::AuthState::Unknown)
            beginSync();
    }
    tick();
}

bool checkTimedOut(bool active, ULONGLONG started, ULONGLONG now) {
    return active && (started == 0 || now - started >= CheckTimeoutMs);
}

void tick(bool keepPolling) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) return;
#endif
    if (!initialized || quitting) return;
    if (keepPolling) pollActiveUntil = GetTickCount64() + 3000;
    std::lock_guard<std::mutex> lock(stateGate);
    // Published snapshots only: the timer that calls this runs on the island's
    // UI thread and must never wait for, or call into, the browser.
    current.paneAlive = runtime::paneAlivePublished();
    current.paneVisible = runtime::paneVisiblePublished();
    current.starting = starting.load() || resolving || runtime::playbackPending();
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
    current.starting = starting.load() || resolving || runtime::playbackPending();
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
    if (!resolving && !runtime::playbackPending() && playbackError.empty() &&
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

namespace {
bool internetAvailable() {
    // If NLM is unavailable, still let the normal browser attempt play.
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    INetworkListManager* manager{};
    VARIANT_BOOL connected = VARIANT_TRUE;
    if (SUCCEEDED(CoCreateInstance(__uuidof(NetworkListManager), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&manager)))) {
        if (FAILED(manager->get_IsConnectedToInternet(&connected))) connected = VARIANT_TRUE;
        manager->Release();
    }
    if (SUCCEEDED(apartment)) CoUninitialize();
    return connected != VARIANT_FALSE;
}

void routePlaylist(Playlist chosen, bool onlineOnly) {
    unsigned long long version;
    {
        std::lock_guard<std::mutex> lock(selectionGate);
        version = ++selection;
        resolving = true;
        runtime::cancelPlaylistSwitches();
    }
    enqueueAction([chosen = std::move(chosen), version, onlineOnly] {
        auto stale = [version] { return quitting || version != selection || closingBrowser; };
        auto finish = [version](std::wstring note) {
            std::lock_guard<std::mutex> lock(selectionGate);
            if (version != selection) return;
            resolving = false;
            if (!note.empty()) setNotice(std::move(note));
        };
        if (stale()) return;
        runtime::trace(L"selection.resolve");
        bool complete = false;
        const auto items = onlineOnly ? std::vector<downloads::Item>{} : downloads::resolve(chosen.id, complete);
        if (stale()) return;
        auto startSaved = [&]() {
            runtime::trace(L"selection.prepare");
            const auto settings = loadSettings();
            std::wstring error;
            const int volume = mutedByEnvironment() ? 0 : settings.volume < 0 ? 80 : settings.volume;
            if (!local::prepare(chosen, items, volume, settings.shuffle, settings.loop, error)) {
                finish(error.empty() ? L"Couldn’t open this copy. Try Repair." : error);
                return;
            }
            if (stale()) { local::cancelPrepare(); return; }
            runtime::trace(L"selection.prepared");
            const bool show = runtime::paneVisiblePublished() || local::state().visible;
            if (!runtime::closePlaybackPane()) {
                local::cancelPrepare();
                finish(L"Brave is still playing. Try again.");
                return;
            }
            if (stale()) { local::cancelPrepare(); return; }
            runtime::trace(L"selection.commit");
            if (!local::play()) {
                finish(L"Playback failed. Check the saved files.");
                return;
            }
            if (stale()) return;
            auto active = local::state();
            if (show && active.video && !active.visible) local::showVideo(islandWindow);
            saveLastPlaylist(chosen.id);
            finish(complete ? L"" : items.size() == 1 ? L"Playing 1 saved track"
                                                       : L"Playing " + std::to_wstring(items.size()) + L" saved tracks");
        };
        if (complete && !items.empty()) { startSaved(); return; }
        runtime::trace(L"selection.check-online");
        if (!internetAvailable() || !runtime::install().found()) {
            if (stale()) return;
            if (!items.empty()) { startSaved(); return; }
            const auto root = downloads::root();
            std::error_code ec;
            if (!root.empty() && !std::filesystem::is_directory(root, ec)) finish(L"Connect your download folder.");
            else if (!runtime::install().found()) finish(L"Install Brave to play online.");
            else finish(onlineOnly ? L"You’re offline." : L"This playlist hasn’t been saved yet.");
            return;
        }
        if (stale()) return;
        const auto previous = local::state();
        {
            std::lock_guard<std::mutex> lock(selectionGate);
            if (!stale()) runtime::playPlaylistAsync(chosen, mutedByEnvironment(), previous.active);
        }
        // Leave ordinary Brave switches to the existing coalescing worker.
        if (!previous.active && items.empty()) { finish({}); return; }
        while (!stale() && runtime::playbackPending()) Sleep(35);
        bool started = !stale() && runtime::playbackStarted();
        if (started && previous.active) {
            local::pause();
            started = !stale() && runtime::releasePlaybackAudio();
            runtime::trace(started ? L"selection.released" : L"selection.rollback");
        }
        if (started && !stale()) {
            if (previous.active) local::stop();
            if (previous.visible) runtime::showPane();
            finish({});
            return;
        }
        if (closingBrowser) return;
        if (previous.active) {
            if (!runtime::closePlaybackPane()) {
                finish(L"Brave is still open. Close it and retry.");
                return;
            }
            if (!quitting) local::resumeAfterHandoff();
        }
        if (stale()) return;
        if (!items.empty()) { startSaved(); return; }
        finish(L"Brave couldn’t start this playlist.");
    });
}
} // namespace

void playOnlineOnce(const Playlist& playlist) {
    if (!closingBrowser) routePlaylist(playlist, true);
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
    if (closingBrowser) { setNotice(L"Brave is closing. Select a playlist when it closes."); return; }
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
    routePlaylist(std::move(chosen), false);
}

void transport(Transport command) {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastTransport = int(command);
        return;
    }
#endif
    if (local::state().active) { if (!resolving) local::transport(command); return; }
    doTransport(command);
}

void seek(double fraction) {
    if (closingBrowser) return;
    fraction = std::clamp(fraction, 0.0, 1.0);
    if (local::state().active) { if (!resolving) local::seek(fraction); return; }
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
    const auto revision = ++seekRevision;
    enqueueAction([fraction, revision]() {
        if (closingBrowser || revision != seekRevision) return;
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
    if (local::state().active) { if (!resolving) local::toggleShuffle(); return; }
    queueMode(true);
}

void cycleLoop() {
    if (local::state().active) { if (!resolving) local::cycleLoop(); return; }
    queueMode(false);
}

void hidePaneForIsland(HWND owner) {
    if (isPaneIsland(owner) && !runtime::pane().floating()) runtime::hidePane();
}

void requestVideo(HWND owner) {
    if (closingBrowser || signingIn) return;
    enqueueAction([owner] {
        if (!isPaneIsland(owner) || runtime::pane().floating()) return;
        const int chrome = runtime::prepareVideo();
        if (chrome < 0) {
            setNotice(L"Play a video in Brave first.");
            return;
        }
        if (!PostMessageW(owner, PaneModeMessage, chrome + 1, 0)) runtime::restoreVideo();
    });
}

void restoreVideo() {
    enqueueAction([] { runtime::restoreVideo(); });
}

void togglePane() {
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        ++panesGenerated;
        return;
    }
#endif
    if (closingBrowser) return;
    if (!runtime::paneAlivePublished() && runtime::playbackPending()) {
        runtime::showPane();
        setNotice(L"Opening Brave…");
        return;
    }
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
    if (closingBrowser) return;
    if (!runtime::paneAlivePublished() && runtime::playbackPending()) {
        runtime::showPane();
        setNotice(L"Opening Brave…");
        return;
    }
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
    if (runtime::pane().floating()) return false;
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
    const bool saved = local::state().active;
    if ((!saved && !resolving && !runtime::paneAlivePublished() && !runtime::playbackPending()) ||
        closingBrowser.exchange(true)) return;
    {
        std::lock_guard<std::mutex> lock(selectionGate);
        ++selection;
        resolving = false;
        runtime::cancelPlaylistSwitches();
    }
    {
        std::lock_guard<std::mutex> lock(actionGate);
        actionQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(stateGate);
        ++volumeRevision;
        ++modeRevision;
        pendingVolume = -1;
        current.shufflePending = current.repeatPending = false;
        current.notice = saved ? L"Stopping playback…" : L"Closing Brave…";
        noticeUntil = GetTickCount64() + 30000;
    }
    postChanged();
    signingIn = false;
    signInPaneSeen = false;
    signInStartedAt = 0;
    enqueueAction([saved] {
        local::stop();
        runtime::closePlaybackPane();
        {
            std::lock_guard<std::mutex> lock(stateGate);
            current.paneAlive = false;
            current.paneVisible = false;
            current.signingIn = false;
            current.track = {};
            current.flags = {};
            current.notice = saved ? L"Playback stopped." : L"Browser closed. Select a playlist to start again.";
            noticeUntil = GetTickCount64() + 8000;
        }
        closingBrowser = false;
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
    if (closingBrowser) return;
    percent = std::clamp(percent, 0, 100);
    if (local::state().active) { if (!resolving) local::setVolume(percent); return; }
    const auto request = requestVolume(percent);
#ifdef EDGE_ISLAND_TEST_HOOKS
    if (testMode) {
        lastVolume = percent;
        ++volumeSets;
        return;
    }
#endif
    enqueueAction([percent, request]() {
        if (closingBrowser || request != beginVolumeRead()) return;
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
    const auto saved = local::state();
    if (saved.active) {
        snapshot.track = saved.track;
        snapshot.localPlayback = true;
        snapshot.localVideo = saved.video;
        snapshot.paneVisible = saved.visible;
        snapshot.localArt = saved.art;
        snapshot.flags = saved.flags;
        snapshot.shufflePending = snapshot.repeatPending = false;
        snapshot.starting = resolving || closingBrowser;
    }
    if (runtime::waitingForPreroll() && (snapshot.notice.empty() || snapshot.notice == L"Starting player…" ||
                                        snapshot.notice.starts_with(L"Opening ")))
        snapshot.notice = L"Waiting for YouTube ads to finish…";
    if (!saved.error.empty() && snapshot.notice.empty()) snapshot.notice = saved.error;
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
