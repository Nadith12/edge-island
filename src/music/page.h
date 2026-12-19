#pragma once

#include "music.h"
#include "downloads.h"

// The island's Music page (still the Network tab slot internally) owns the
// player's page state, starts the pane lazily (hidden), and exposes the actions
// the page draws. It is deliberately UI-agnostic: the island paints the page in
// cards.inl, while the pane and library stay in the engine.
namespace music::ui {
struct PlaylistOrder;
enum class PlaylistEdit { Move, Pin, Unpin, Archive, Restore };

// The page keeps the island's 400 px card width. The height is measured content:
// the blurred now-playing card, the YouTube volume row, and five roller rows.
// The old Network page was 430 px; removing its heading, "Playlists" line and
// the two footer micro-lines, then adding the volume row, leaves 376 px.
constexpr float PageWidth = 400.f;
constexpr float PageHeight = 376.f;

// Now-playing card.
constexpr float CardX = 16.f;
// The island's tab strip and its underline reach y=18. The card starts below
// that, or it covers the tabs it belongs to.
constexpr float CardY = 24.f;
constexpr float CardW = 368.f;
constexpr float CardH = 140.f;
constexpr float ArtX = 30.f;
constexpr float ArtY = 36.f;
constexpr float ArtSize = 64.f;
constexpr float TextX = 108.f;
constexpr float PowerX = 290.f;
// The text column stops 2 px before the power icon.
constexpr float TextW = PowerX - TextX - 2.f;
constexpr float SyncX = 320.f;
constexpr float PaneX = 350.f;
constexpr float HeaderY = 30.f;
constexpr float HeaderSize = 26.f;
constexpr float ProgressX = 76.f;
constexpr float ProgressY = 148.f;
constexpr float ProgressW = 248.f;
constexpr float TransportY = 126.f;

// YouTube volume row (page-local x).
constexpr float VolumeX = 52.f;
constexpr float VolumeW = 278.f;
constexpr float VolumeY = 180.f;
constexpr float VolumeHitX = 20.f;
constexpr float VolumeHitY = 166.f;
constexpr float VolumeHitW = 364.f;
constexpr float VolumeHitH = 28.f;

// Five-slot roller. The centred row is largest; each step away shrinks.
constexpr float RollerTop = 204.f;
constexpr float SignInRowHeight = 24.f;
constexpr int RollerRows = 5;
constexpr UINT ChangedMessage = WM_APP + 50;

struct State {
    Track track;
    runtime::PlayerFlags flags;
    library::Store library;
    bool paneAlive{};
    bool paneVisible{};
    bool localPlayback{}, localVideo{}, folderChosen{};
    std::wstring localArt;
    std::shared_ptr<const std::vector<downloads::Status>> copies;
    const downloads::Status* copy(const std::wstring& id) const {
        if (copies) for (const auto& item : *copies) if (item.playlist.id == id) return &item;
        return nullptr;
    }
    bool starting{};
    bool syncing{};
    bool shufflePending{}, repeatPending{};
    // A check that exceeded its visible budget is a settled failure state, not
    // an endless spinner. Cached playlists can be opened from that state.
    bool syncTimedOut{};
    bool showCached{};
    // True from the sign-in button until the page proves LOGGED_IN or the
    // browser is closed. The page never calls this signed in on its own.
    bool signingIn{};
    std::wstring notice;
    // The playlist the roller is centred on. Clicking a side row changes this;
    // clicking the centred row starts that playlist.
    int selected{};
    std::wstring selectedId;
    std::shared_ptr<const PlaylistOrder> order;
    std::shared_ptr<const std::vector<Playlist>> sourceRows;
    int pinnedCount{}, archivedCount{};
    bool showingArchive{};
    std::wstring mainSelection;
    void applyOrder();
    void refreshLibrary(library::Store next);
};

// The page has one definition of an in-flight check. Painting and the timer
// must agree, otherwise a busy library can show progress with no timeout card.
inline bool checking(const State& state) {
    return !state.syncTimedOut && (state.syncing || state.library.busy);
}

// Called once after the island window exists. Loads music.ini and the cached
// library, and finds Brave. It does not start the pane.
void initialize(HWND island);
// Called on app exit. Clears the DevTools session and lets the pane outlive
// this process; playback is not stopped by closing the island.
void shutdown();

// Called when the Music page is selected. Starts the pane hidden if this is the
// first visit, and refreshes the page state.
void open();
// Called from the island's one-second card timer while any island shows the
// player page. Reads the player only; painting uses the cached state.
void tick(bool keepPolling = true);

bool scroll(int delta);
bool editPlaylist(const std::wstring& id, PlaylistEdit edit, const std::wstring& destination = {});
void toggleArchive();
void syncNow();
// True once a page operation has consumed its visible budget. Kept pure so the
// deadline is testable without starting Brave or waiting eight real seconds.
bool checkTimedOut(bool active, ULONGLONG started, ULONGLONG now);
// Opens the cached playlist rows from the auth failure card. A stuck check must
// never hide a library the page already has on disk.
void showCached();
void playIndex(int index);
void playOnlineOnce(const Playlist& playlist);
void refreshDownloads();
void message(std::wstring text);
void transport(Transport command);
// Seeks the pane's own player to a fraction of the current track. The page
// paints the target time during the drag; this sends the one seek on release.
void seek(double fraction);
void toggleShuffle();
void cycleLoop();
void togglePane();
void requestVideo(HWND owner);
void restoreVideo();
void hidePaneForIsland(HWND owner);
// Failure-card action: show an existing pane instead of toggling it closed. A
// person who clicks Open browser must never get the opposite result.
void openPane();
// Published window state and explicit opens in progress, safe to read on the UI thread.
bool paneKeepsIslandOpen();
// Abandons a sign-in window without waiting for the browser. The page returns
// to its sign-in card with a retry path.
void cancelSignIn();
// Called by the island's foreground hook: the pane's caption strip must stay
// above the Chromium window whenever that window is activated.
void foregroundChanged(HWND window);
// Ends the pane's process group (not the island). A later row click starts a
// clean pane again. The sign-in state is left exactly as it was proven.
void quitBrowser();
void signIn(const std::wstring& origin);   // L"music" or L"video"
void openBrave();
// Sets YouTube's player volume and persists the page's readback.
void setVolume(int percent);

// A snapshot, copied under the page's state lock. The island paints from this
// copy; the pane poller never touches the Canvas or the UI thread.
State state();

// The sign-in lifecycle as a pure decision, shared by the poller and tests.
// An in-progress attempt is only completed by the page's own "in" marker and
// only cancelled once the pane has actually been shown and then disappeared.
enum class SignInSignal { None, Complete, Cancelled };
SignInSignal signInSignal(bool signingIn, bool paneSeen, bool paneAlive, const std::wstring& marker);

#ifdef EDGE_ISLAND_TEST_HOOKS
// The harness paints and clicks the page without a Brave process or DevTools.
// These replace the runtime calls with counters; state() returns the fake state.
void testReset();
void testSetState(const State& value);
int testOpenCount();
int testPlayIndex();
int testSelectedIndex();
int testTransportAction();
int testSeekCount();
double testSeekFraction();
int testShuffleCount();
int testLoopCount();
unsigned long long testModeRevision();
void testFinishMode(bool shuffle, int value);
void testPublishModes(unsigned long long read);
int testSyncCount();
int testPaneCount();
int testQuitBrowserCount();
int testSignInCount();
int testCancelSignInCount();
int testVolumeCount();
int testVolumeValue();
unsigned long long testVolumeRevision();
void testPublishVolume(unsigned long long readRevision, int percent);
void testFinishVolume(unsigned long long request, int actual);
int testColdPlayCount();
#endif

} // namespace music::ui
