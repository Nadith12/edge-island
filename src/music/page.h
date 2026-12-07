#pragma once

#include "music.h"

// The island's Network page is the music player. This module owns the player's
// page state, starts the pane lazily (hidden), and exposes the actions the page
// draws. It is deliberately UI-agnostic: the island paints the page in
// cards.inl, while the pane and library stay in the engine.
namespace music::ui {

// The page keeps the island's 400 px card width. The height is the measured
// content height: header, now playing, transport, sign-in rows and four
// playlists. See README for the per-row measurement.
constexpr float PageWidth = 400.f;
constexpr float PageHeight = 430.f;
constexpr float HeaderSyncX = PageWidth - 68.f;
constexpr float HeaderPaneX = PageWidth - 34.f;
constexpr float ListTop = 206.f;
constexpr float RowHeight = 32.f;
constexpr float SignInRowHeight = 28.f;
constexpr float TransportY = 126.f;
constexpr int VisibleRows = 4;
constexpr UINT ChangedMessage = WM_APP + 50;

struct State {
    Track track;
    runtime::PlayerFlags flags;
    library::Store library;
    bool paneAlive{};
    bool paneVisible{};
    bool starting{};
    bool syncing{};
    std::wstring notice;
    int scroll{};
};

// Called once after the island window exists. Loads music.ini and the cached
// library, and finds Brave. It does not start the pane.
void initialize(HWND island);
// Called on app exit. Clears the DevTools session and lets the pane outlive
// this process; playback is not stopped by closing the island.
void shutdown();

// Called when the Network page is selected. Starts the pane hidden if this is
// the first visit, and refreshes the page state.
void open();
// Called from the island's one-second card timer while any island shows the
// Network page. Reads the player only; painting uses the cached state.
void tick();

void scroll(int delta);
void syncNow();
void playIndex(int index);
void transport(Transport command);
void toggleShuffle();
void cycleLoop();
void togglePane();
void signIn(const std::wstring& origin);   // L"music" or L"video"
void openBrave();

// A snapshot, copied under the page's state lock. The island paints from this
// copy; the pane poller never touches the Canvas or the UI thread.
State state();

#ifdef EDGE_ISLAND_TEST_HOOKS
// The harness paints and clicks the page without a Brave process or DevTools.
// These replace the runtime calls with counters; state() returns the fake state.
void testReset();
void testSetState(const State& value);
int testOpenCount();
int testPlayIndex();
int testTransportAction();
int testShuffleCount();
int testLoopCount();
int testSyncCount();
int testPaneCount();
int testSignInCount();
#endif

} // namespace music::ui
