#pragma once
#include <functional>
#include <windows.h>
#include <atomic>
#include <mutex>
#include <memory>
#include <string>
#include <vector>

// Edge Island's music engine, compiled into EdgeIsland.exe.
//
// The island's Network page is the player's only UI; the Brave app-mode pane is
// a hidden tool window on its own profile. There is no separate player
// executable, tray icon or panel window anymore.

namespace music {

struct Playlist {
    std::wstring title;
    std::wstring id;
    std::wstring origin;   // L"music" (music.youtube.com) or L"video" (www.youtube.com)
    bool both{false};
    // Measurement runs only: an explicit page to open for this entry.
    std::wstring url;
};

// What one library page actually returned. Kept so the panel can say "YouTube
// is signed out in this pane" instead of showing a list that looks complete:
// YouTube and YouTube Music each have their own library, so an empty read has
// to be distinguishable from an account that genuinely has nothing there.
struct OriginRead {
    std::wstring origin;   // L"music" or L"video"
    std::wstring host;     // music.youtube.com or www.youtube.com
    std::wstring url;      // where the page actually ended up (a redirect is evidence)
    std::wstring title;
    std::wstring marker;   // L"in", L"out" or L"unknown" (the page's own LOGGED_IN)
    std::wstring note;     // one short phrase for the UI
    int links{};           // a[href*=list=] found on the page
    int lists{};           // distinct playlists parsed from this origin
    bool ok{};
};

struct Track {
    bool has{};
    bool playing{};
    std::wstring title, artist, album, app;
    double position{};
    double duration{};
    ULONGLONG stamp{};
    std::wstring playbackIssue;
    std::wstring videoId;
    std::wstring playlistId;
};

struct BraveInstall {
    std::wstring exe;
    std::wstring version;
    std::wstring source;   // where it was found, for the report
    bool found() const { return !exe.empty(); }
};

BraveInstall detectBrave();
std::wstring braveDownloadUrl();

// Where this feature keeps its own state. Never the main app's settings.ini.
std::wstring appDataDir();
std::wstring defaultProfileDir();

struct Settings {
    std::wstring profileDir;
    std::wstring lastPlaylist;
    int debugPort{};
    // The pane's root process, so a restarted island can attach to the browser
    // that is still playing instead of starting a second copy on the profile.
    DWORD panePid{};
    // Off by default: the measured cost of the GPU process in this pane was
    // 231-473 MB, against 21-23 MB without it, with no dropped video frames at
    // 1080p. Set GpuAccel=1 in music.ini to put hardware rendering back.
    bool gpuAccel{false};
    // Where the pane was when it was last closed, so a restart puts it back on
    // the same screen at the same size. Ignored if it no longer fits a display.
    RECT paneRect{};
    bool hasPaneRect{};
    // Piece 3 changed the panel from a below-island window to a tall right-hand
    // panel. Version 0/1 rects still provide their width, but not their old
    // height: the first piece-3 layout fills the work area.
    int paneLayout{};
    // The panel is anchored to the island. A manual drag stores its offset from
    // that anchor, so it survives a restart and follows the island if it moves.
    int paneOffsetX{};
    int paneOffsetY{};
    // The player's own shuffle and repeat state, as the panel last left them.
    // loop: 0 off, 1 repeat all, 2 repeat one. Applied to every page the pane
    // loads, so a restart comes back the way it was left.
    bool shuffle{false};
    int loop{};
    // The page's own media-element volume, 0-100. -1 means this profile has no
    // saved value yet, so launch leaves YouTube's own default alone. This is
    // YouTube's volume, never the Windows endpoint or the per-app mixer.
    int volume{-1};
};
Settings loadSettings();
bool saveSettings(const Settings& value);
bool saveLastPlaylist(const std::wstring& id);

struct FilterStatus {
    bool ok{};
    std::wstring component;     // "Brave Ad Block Updater"
    std::wstring version;       // newest component version found in the profile
    std::wstring newestDate;    // newest "! Last modified" header among the lists
    int lists{};
    std::wstring detail;        // one sentence for the UI / the report
};

// Reads the filter lists Brave's component updater has already installed in the
// profile. Read-only: the app never writes to Brave's profile or lists.
FilterStatus filterStatus(const std::wstring& profileDir);

struct PaneOptions {
    std::wstring exe;
    std::wstring exeVersion;
    std::wstring profileDir;
    std::wstring url;
    std::wstring windowSize{L"1280,900"};
    std::wstring extraArgs;   // measurement runs only: extra Brave switches
    RECT restoreRect{};
    bool hasRestore{};
    int layoutVersion{};
    bool gpuAccel{false};
    int debugPort{};
    bool mute{};
    // A background check starts the browser without putting its window on
    // screen. Chromium creates the app window visible, so the pane hides it as
    // soon as the window exists, before any page is read.
    bool startHidden{};
};

enum class PaneSide { Right, Below };
constexpr UINT PaneModeMessage = WM_APP + 157;
enum class StripAction { None, Minimize, Video, Drag, Resize };
const wchar_t* paneSideName(PaneSide side);

struct PanePlacement {
    RECT body{};     // the browser window, including the covered Chromium chrome band
    RECT strip{};    // the Edge Island control strip over that band
    PaneSide side{PaneSide::Right};
    bool clamped{};
};

// Pure placement used by the pane, the harness and the measurement probe. All
// values are physical pixels. The pane fills its horizontal slot.
PanePlacement placePane(const RECT& island, const RECT& work, int height,
                        int gap, int stripHeight, int minRightWidth);

// One process of the pane's group, labelled by Chromium's own --type switch so
// a memory report can say which part grew.
struct ProcessMemory {
    std::wstring name;        // "browser", "renderer", "gpu-process", "utility:audio"...
    DWORD pid{};
    unsigned long long privateBytes{};
};

LRESULT CALLBACK paneStripProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

// The Brave app-mode window plus its process group. Hiding keeps playback;
// shutdown never hangs, even behind a beforeunload prompt.
class Pane {
public:
    Pane() = default;
    ~Pane();
    Pane(const Pane&) = delete;
    Pane& operator=(const Pane&) = delete;

    bool start(const PaneOptions& options);
    bool alive();
    bool ensureWindow();
    HWND window();
    bool visible();
    // True while the browser window is answering Windows messages. A window
    // that is not responding must never be touched from the island's UI thread.
    bool responding();
    bool show(bool foreground = true);
    // Chromium does not initialize a hidden app window's media pipeline until
    // that window has been shown once. Show it as a 1/255-alpha layered window
    // for the switch, then hide it and restore normal opacity.
    bool beginMediaWarmUp();
    void endMediaWarmUp();
    // Shows the pane for a person to type credentials. Keeps the usual tool
    // window (no taskbar/Alt+Tab entry) but guarantees a readable form size.
    bool showForSignIn();
    bool hide();
    // The Edge Island strip covering Chromium's own chrome band. It is a
    // separate tool window (no taskbar/Alt+Tab) with video and minimize controls. Its
    // WndProc owns the drag and collapse gestures.
    // Called once from the island's UI thread before any pane starts, so the
    // strip's timer and mouse messages are pumped by the app's message loop.
    void prepareStrip(HWND primary = nullptr);
    bool floating() const { return floating_.load(); }
    void floatVideo(int chrome);
    void dockVideo();
    // Raise the strip when the pane becomes foreground; the island owns it so
    // it also survives a pane close/crash and can be reused by the next start.
    void raiseStrip();
    HWND stripWindow();
    bool stripVisible();
    PaneSide placementSide() const { return side_; }
    RECT bodyRect();
    RECT stripRect();
    bool setMuted(bool mute);
    // True when the running pane was launched with Chromium's process-wide
    // --mute-audio. That switch cannot be undone for a live process, so a
    // normal (audible) start must never adopt such a pane.
    bool mutedLaunch();
    // Dismiss button prompts, ask the window to close, then make sure the whole
    // process group is gone. Reports which path was taken in *how.
    void shutdown(std::wstring* how = nullptr);
    // A pane left by a previous island process: verify the PID is still the
    // Brave window for this profile and take over its DevTools port. The
    // browser keeps playing across an island restart.
    bool attachExisting(DWORD pid, int port, const std::wstring& profile);
    // Close our handles without ending the browser. Used on island exit.
    void detach();
    DWORD pid() const { return pid_; }
    int debugPort() const { return port_; }
    const std::wstring& profileDir() const { return profile_; }
    const std::wstring& exeVersion() const { return version_; }
    std::wstring error() const { return error_; }
    // The pane is a surface of the island, not a launched app: no taskbar
    // button, no Alt+Tab entry, placed under the island and keeping the
    // island's topmost relationship. adopt() applies the styles once,
    // maintain() re-applies them if the browser resets them.
    void adopt();
    void maintain();
    bool toolWindow();
    HWND owner() const;
    unsigned long long privateBytes();
    // Kernel + user time of the whole group, in 100 ns units.
    unsigned long long cpuTime();
    std::vector<ProcessMemory> memoryDetail();
    int processCount();
    std::vector<DWORD> processes();

private:
    HANDLE job_{};
    HANDLE process_{};
    DWORD pid_{};
    HWND hwnd_{};
    std::wstring exe_, version_, profile_, url_, error_;
    int port_{};
    bool mute_{};
    // A background start hides Chromium's window as soon as it exists. adopt()
    // must not re-show it for the taskbar-style refresh while that is true.
    bool hiddenStart_{};
    bool warmupLayered_{};
    bool mediaPrimed_{};
    HWND strip_{};
    HWND fallbackIsland_{};
    int stripHeight_{};
    int desiredHeight_{};
    PaneSide side_{PaneSide::Right};
    RECT stripApplied_{};
    std::atomic<bool> floating_{};
    RECT floatingRect_{};
    POINT dragOffset_{};
    POINT lastPointer_{};
    ULONGLONG controlsUntil_{};
    int chrome_{};
    StripAction pressed_{};
    bool geometryTimer_{};
    StripAction stripHover_{};
    HWND videoSurface_{};
    HANDLE videoThumb_{};
    void layoutVideo();
    void ensureStrip();
    void hideStrip();
    bool layoutPanel();
    void geometryTick();
    friend LRESULT CALLBACK paneStripProc(HWND, UINT, WPARAM, LPARAM);
    friend void paintPaneStrip(HWND, HDC);
    friend struct PaneFixture;
};

// The island's own window (class EdgeIsland.Native), largest visible one, or
// nullptr when the island is not running. Read-only: nothing here edits it.
HWND islandWindow();
void setPaneIsland(HWND island);
bool isPaneIsland(HWND island);

std::mutex& cdpGate();

// Silences the pane at the Windows audio-session level. This is how the
// verification runs stay silent without launching Brave with --mute-audio:
// Chrome treats a muted tab as background media and may suspend its decode
// pipeline, which is a different code path from the one a listener uses.
bool muteProcessAudio(const std::vector<DWORD>& pids, bool mute);

namespace cdp {
struct SessionImpl;

class Session {
public:
    Session() = default;
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool open(int port, std::wstring& error);
    void close();
    bool isOpen() const;

    // Evaluates in the pane's own page and returns the string result.
    bool evaluate(const std::wstring& expression, std::wstring* text, std::wstring& error,
                  int timeoutMs = 8000);
    // Same, without granting a user gesture. A navigation started with a user
    // gesture is a user-initiated navigation to Chromium, which is what raises
    // the page's "Leave site?" prompt.
    bool evaluateQuiet(const std::wstring& expression, std::wstring* text, std::wstring& error,
                       int timeoutMs = 8000);
    bool navigate(const std::wstring& url, std::wstring& error, int timeoutMs = 12000);
    // Runs method/params and returns the raw "result" object JSON.
    bool call(const std::wstring& method, const std::wstring& params, std::string* resultJson,
              std::wstring& error, int timeoutMs = 8000);

    // A second, background page in the same profile for reading a library page
    // without disturbing whatever is playing in the pane.
    bool newTarget(const std::wstring& url, std::wstring& targetId, std::wstring& error, bool hidden = false);
    bool attach(const std::wstring& targetId, std::wstring& sessionId, std::wstring& error);
    bool evaluateIn(const std::wstring& sessionId, const std::wstring& expression, std::wstring* text,
                    std::wstring& error, int timeoutMs = 15000);
    // A method sent on one page's session (Page.navigate needs this).
    bool callIn(const std::wstring& sessionId, const std::wstring& method, const std::wstring& params,
                std::wstring& error, int timeoutMs = 8000);
    bool closeTarget(const std::wstring& targetId);
    bool bringToFront();
    void dismissInspector();
    // Names of the open page targets, so a leak shows up as a growing list.
    std::vector<std::wstring> pageTargets();

    int dialogsDismissed() const;

private:
    SessionImpl* impl_{};
};

std::string jsonString(const std::wstring& value);
} // namespace cdp

enum class Transport { Toggle, Next, Previous };

namespace library {
enum class AuthState { Unknown, SignedOut, SignedIn };
struct Store {
    // Immutable across paints and polling snapshots, replaced once per complete read.
    std::shared_ptr<const std::vector<Playlist>> playlists = std::make_shared<const std::vector<Playlist>>();
    const std::vector<Playlist>& lists() const { return *playlists; }
    void setLists(std::vector<Playlist> rows) {
        playlists = std::make_shared<const std::vector<Playlist>>(std::move(rows));
    }
    std::vector<OriginRead> reads;
    std::wstring syncedAt;
    std::wstring status;
    // The page's own LOGGED_IN answer from the last read. Unknown is not
    // "signed out": it means the page has not proved either state yet.
    AuthState auth{AuthState::Unknown};
    bool busy{};
    bool everSynced{};
    ULONGLONG readingUntil{};   // A confirmed library is still paging through rendered rows

    const OriginRead* read(const std::wstring& origin) const {
        for (const auto& entry : reads)
            if (entry.origin == origin) return &entry;
        return nullptr;
    }
};

Store& store();
Store snapshot();
void load();
void save();
void setAuth(AuthState value);
// Reads the signed-in marker from the currently open pane page. This is the
// same LOGGED_IN/avatar answer syncFromPane uses; it never reads cookies.
std::wstring authMarker(cdp::Session& session, bool video);
// Blocking. Runs a background page in the pane's profile, reads the visible
// playlist links on both sites' library pages, closes the page, and merges.
bool syncFromPane(cdp::Session& session, std::wstring& detail);
bool readPlaylistRows(const Playlist& list, bool allowLaunch, const std::function<bool()>& cancelled,
                      std::string& json, std::wstring& error);
std::wstring urlFor(const Playlist& playlist);
} // namespace library

// One owner for the shared pieces, so the panel and the self-test drive the
// same pane and session instead of each keeping their own.
namespace runtime {
BraveInstall& install();
Settings& settings();
FilterStatus& filters();
void refreshFilters();

Pane& pane();
cdp::Session& session();
// Pane state reads and maintenance for worker threads, serialized with pane
// start/stop so a poll tick cannot touch a handle that is being replaced.
bool paneAlive();
bool paneVisible();
// Non-blocking snapshots for the island's UI thread. They only read the
// published atomics: no pane gate, no browser window call and no wait for a
// cold launch. Everything the page paints comes from these.
bool paneAlivePublished();
bool paneVisiblePublished();
int prepareVideo();
void restoreVideo();
// A show/hide from the page is a request, not a window call. The page poller
// applies it on its own thread (servicePaneVisibility), so a browser that has
// stopped responding can never block the island's message loop.
void showPane();
void hidePane();
// True while a show/hide request is waiting for the page poller. The poller
// checks it during its idle sleep so a click is not delayed by a whole tick.
bool visibilityPending();
void servicePaneVisibility();
void maintainPane();
bool ensurePane(bool mute, std::wstring& error, bool show);
// Keeps the pane's Windows audio session aligned with the launch mode, under
// the same gate as pane start/stop. Probes stay muted for the pane's whole life;
// a normal pane clears a remembered per-app mute once, when its first session
// appears, and never again for that pane.
void maintainMute(bool probe);
void stopPane(std::wstring* how);
bool closePlaybackPane();
// Island exit: drop the DevTools socket and our process handles, leaving the
// browser and its playback running for the next launch.
void detachPane();
int freePort();

// The pane's own player is the only source of now-playing state: Chromium
// registers every browser's media session under the AUMID "Chrome", so the OS
// session cannot tell this pane apart from another browser on the machine.
Track paneTrack();
// Transport drives the pane's own controls, the same ones a click reaches.
bool transport(Transport command, std::wstring& note);
// Moves the pane's own player to a fraction of the current track, clamped to
// [0,1]. Uses the site player's seekTo when it exists, else the video's own
// currentTime. Returns false with a note when the page has no seekable player.
bool seek(double fraction, std::wstring& note);

// The player's own shuffle and repeat state, read out of the page.
struct PlayerFlags {
    bool valid{};    // false when there is no player (or no answer)
    bool sampled{};  // A successful page read, including a page without a player
    bool shuffleKnown{};
    bool shuffle{};
    int loop{-1};    // -1 unavailable, 0 off, 1 repeat all, 2 repeat one
    int volume{-1};  // YouTube's own player volume, -1 until the page answers
    bool muted{};    // the site player's own mute, which silences a normal volume
};
PlayerFlags playerFlags();
// Both drive the site's own controls and then read the result back out of the
// page, so the panel never shows a state the player is not in.
int changeMode(bool shuffle, std::wstring& note);
// Sets YouTube's own player volume and reads it back. If the page's player API
// refuses the change, it drives the site's volume slider and reports that path.
bool setPlayerVolume(int percent, int& actual, std::wstring& note);
// Settles the page's own volume once per document. A saved page volume is
// applied as-is (including a deliberate 0). When this profile has no saved
// choice and YouTube's remembered volume is effectively silent, a comfortable
// default is adopted and saved instead, so a playing track is actually
// audible. Returns false while the page is still loading.
bool settlePlayerVolume();
// Reinstalls the new-document script after the saved volume changes, so a
// reload cannot start the next document at YouTube's default volume.
void rearmDocumentScript();
// One queue, one navigation at a time: a second click replaces the pending one
// instead of starting another page load, so clicking through playlists cannot
// accumulate renderers, windows or history entries.
void playPlaylistAsync(const Playlist& playlist, bool mute, bool fromLocal = false);
bool releasePlaybackAudio();
void stopPlaylistWorker();
void cancelPlaylistSwitches();
void openPlaylist(const Playlist& playlist, bool mute);
// Opens an arbitrary page in the pane (used by the YouTube sign-in row). It
// returns false and fills *error when the pane itself could not be started.
bool openUrl(const std::wstring& url, bool mute, bool show, std::wstring* error = nullptr);
// Reads the signed-in marker from the pane's current page ("in", "out" or
// "unknown"). Used only to move the sign-in flow forward; it never stores
// cookies and never treats an unknown page as signed in.
std::wstring authMarker(bool video);
bool openLibrarySession(cdp::Session& scrape, bool mute, std::wstring& error);
// True while the one playlist queue is still starting a pane or launching the
// selected list. The page can say Starting player... while this is true.
bool playbackPending();
bool waitingForPreroll();
bool playbackStarted();
// A failed cold/warm playlist start. The page takes the text once and shows it
// instead of leaving a dead-looking row.
std::wstring takePlaybackError();
// Step trace for measurement runs only (EDGEISLAND_MUSIC_TRACE=1).
void trace(const wchar_t* step);
// Called from the panel's timer. A page that stops answering DevTools must not
// hold a click forever: past the deadline the session is dropped and reopened on
// the next use. Nothing else about playback changes.
void maintainSession();
} // namespace runtime

} // namespace music
