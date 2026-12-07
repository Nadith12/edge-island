# Edge Island 1.5.0 — product audit

Audited 2026-12-07 against the tree on top of piece 5 (`175065d`), with the
piece-6 release packaging/version bump included. This document describes the
program as it actually is after the piece-5 repairs, not the version that
existed before them. It is written for a reader who has never seen
the source.

The audit was done on the only available Windows session (real Windows 11,
x64, build 26300, one 1920×1080 display at 96 DPI). **No Windows 10 VM, second
machine or Hyper-V/virtual-machine manager exists here.** Windows 10 decision
branches were exercised with the test-only `EDGEISLAND_FAKE_OS` switch described
in §12; that is not a Windows 10 run. The interactive desktop was locked for most
of the work, so visual click-through of the installed build was not possible. The
harness, the off-screen layout probe and the silent browser probe did run; see
[Verification](#12-verification-and-what-is-not-proven) for the exact limits.

## 1. What Edge Island is

Edge Island is a per-user Windows shell companion. It draws two always-on-top
surfaces:

- **the dock**, a replacement for the Windows taskbar at the bottom of every
  display; and
- **the island**, a small top-centre panel that opens on hover or click and
  holds the app's tools.

It does not replace Explorer, `explorer.exe` still provides the desktop, Start
menu, shell namespace and notifications. Edge Island hides the stock taskbar
windows with a small helper process and draws its own bar. The Windows taskbar
comes back when Edge Island exits normally; the helper also restores it after a
crash.

The program is local. It has no service, updater, telemetry, account, installer
daemon or network backend. The only network calls are weather, album artwork and
the optional YouTube Music player, which uses the user's own installed Brave.
The app is a single `/MT` executable with Windows system-DLL imports only.
Installation is per-user under `%LOCALAPPDATA%\Programs\Edge Island`.

The main surfaces, in plain words:

| Surface | How a person reaches it | What it is for |
| --- | --- | --- |
| **Dock / taskbar** | Always visible at the bottom when **Replace Windows taskbar** is on | Running apps and Start, pinned/recent app icons, a now-playing cover and transport, quick controls, clock, notification bell, hidden-tray drawer, desktop-peek strip |
| **Island** | Pointer at top centre (800 ms) or click the quiet top strip; stays open while used | Ten icon tabs: system now-playing, the YouTube Music player, Edge Island notices, the shelf, clipboard clips, system widgets, quick controls, capture, camera/audio test, and a settings page |
| **Notice banner** | Any content notice, or a new Windows notification while the app runs | One queued 4.5 s banner per island; body opens the notice, dots open the Notices page, dismissal is not deletion |
| **Island settings page** | Gear tab | Older in-island card: seven switches, screenshot/video folder pickers, notification access |
| **Island settings / Quick controls panel** | Bell or clock right-click, tray icon, dock quick controls | Floating panel: seven persisted switches, brightness for that display, screenshot/video folders, allowed notification apps, Windows taskbar settings, status line |
| **App right-click menu** | Right-click an app icon in the dock | The app's recent Windows destinations, open windows, graceful **Close window** / **Close all windows** |
| **Bell / clock menu** | Right-click the dock bell or clock, or left/right-click the tray icon | Island settings, Quick controls, Music, Edge Island notices, Windows notification settings, Exit |
| **Windows notification centre route** | Left-click the dock bell or clock | Sends Win+A on Windows 10 or Win+N on Windows 11, falls back to `ms-actioncenter:`; a failure posts a notice instead of doing nothing |
| **Music page** | Second island tab (globe, `0xe774`), dock cover, or the bell/clock **Music** row | The YouTube Music player: transport, shuffle/repeat, YouTube volume, now-playing, Sync, both libraries, sign-in, pane control |
| **Browser panel** | Pane button on the Music page; also opened for sign-in | A frameless-looking Brave tool window beside the island with a 36 px Edge Island caption strip; playback continues hidden or after the island closes |
| **Tray icon** | Notification area | Same small menu as the bell/clock right-click; the app's own icon, not a generic one |
| **Start / app launcher** | Island Start tab or dock Start | Full-screen-style app grid with search and power/account commands |
| **Clipboard shelf and clips** | Island shelf and clips tabs | Files dragged or copied for the session; copy back to a folder; session only |
| **Capture** | Island capture tab or its dock entry | Full-screen screenshot, Snipping Tool region capture, screen recording with system audio |
| **Screenshot editor** | Automatically after a full-screen capture | Full-screen image with crop handles, pen/arrow/box tools, undo/clear/full, four colours, **Copy**, **Save** and **Cancel**; status line for copy/save failure |
| **Trim recording dialog** | Last-clip/trim action on the Clips page | A centred 620×300 window with start/end range and a **Trim** action; failure stays in the window status line |
| **Widgets / Calls** | Island tabs | CPU/GPU/battery/network/weather and a camera/microphone/speaker test |

The important negative: **the Windows taskbar is still the real shell**. Edge
Island hides its windows; it does not own the notification area, the Start
button's shell namespace or the notification database.

## 2. User-visible surfaces in detail

### Dock

The dock is drawn from `DockApp` records enumerated by `apps.cpp`. It has a
Start button, app icons, a running-app indicator, a media cover and
play/pause, a hidden-tray chevron, quick controls, a clock/date and a bell.
Icons magnify around the pointer when **Magnify dock icons** is on. With
**Replace Windows taskbar** off, the stock taskbar stays and the primary
Edge Island dock still exists as a companion bar; extra docks are removed.

The dock is a layered, non-activating tool window. It is topmost and has no
taskbar button. The primary dock is at the bottom work area of the primary
display; extra docks are created per display when replacement is on. Hovering
an icon raises its label/tooltip; clicking a running app restores it, clicking
the active app minimises it, and clicking a launcher target starts it.

The tray chevron opens Edge Island's own drawer, not Explorer's. It uses the
Windows UI Automation tree; on Windows 11 it also reads the read-only
`HKCU\Control Panel\NotifyIconSettings` snapshots (skipped on Windows 10) to
show the hidden icons, then invokes the real button. If either route fails, the
drawer says **Could not open the Windows tray** or **Could not read the Windows
tray** instead of showing an empty box.

### Island

The island is a layered top-centre window. It opens on an 800 ms hover in a
4 px band at the top of the display's work area, or on a click on its 6 px
quiet strip. With **Top-center hover** off, the strip is still there and is the
click/touch route. It animates from 330 px closed to 416 px open. While a
full-screen app covers the display it stays out of the way.

The ten tabs, in existing slot order, are:

1. system now-playing (music-note icon; the legacy **Music** page);
2. the YouTube Music player (globe icon, `0xe774`);
3. Edge Island notices (bell);
4. shelf (folder);
5. clipboard clips (clipboard);
6. system widgets (grid);
7. quick controls (sliders);
8. capture (down/chevron glyph);
9. camera and audio test (phone glyph);
10. settings (gear; visually separated by a rule).

The gear tab opens the in-island **Island settings** page. The bell/tray
**Island settings** row opens the larger floating panel. Both are real; the
gear page is the older, smaller duplicate (seven switches, folders and
notification access). This duplication is listed for Nadith in
[Decisions](#11-for-nadith-to-decide).

Opening the island does not steal focus except on the player page, where arrow
keys and Enter are used. Escape closes it. The island pages are custom-drawn;
the tab row has no text labels, so a new user learns it by clicking. The first
launch posts a one-time welcome notice explaining the top-centre hover.

### Notices and banners

`content::notice` appends a notice to the Notices page and, while an island is
visible, queues a banner. Banners are one at a time, 4.5 s each. A banner has
an icon, title, body, a click target for the notice's own action and three
dots for the full list. Clicking a banner with no target now says **This notice
has nothing to open** and keeps the notice; an action that cannot launch says
**Could not open this notice**. Dismissing the banner never deletes the notice.
If a no-target or failed banner was clicked on a closed island, the owner
island opens so the one-line explanation is visible; a queued banner waits
until that line expires.

The Notices page shows the latest notices with unread state, a **Clear** action
and a WNS/database status line. A notice action may be a URL, a file path, a
packaged-app activation, or Edge Island's own page command. Actions are
resolved by `notice-actions.cpp`; unsupported or elevated targets fail with a
message rather than a silent click.

### Island settings and Quick controls panel

The **gear tab** opens `Page::Settings`, the older in-island card: seven
switches, screenshot/video folder pickers, and a notification-access button.
It is not the floating panel. The bell/clock **Island settings** row, the tray
menu and the dock quick-controls button open the larger floating panel
described below. This is a real duplicate surface, listed for Nadith in §11.

The floating panel is a separate layered window. It is owned by the display's
island for placement, but is a top-level tool window. It has:

- seven switches, each persisted immediately: **Top-center hover**, **Magnify
  dock icons**, **24-hour clock**, **Replace Windows taskbar**, **Start at
  sign-in**, **Top island on all displays**, **Don't show Windows toasts**;
- **Brightness** for the panel's display, with a value or an honest **No
  control** label;
- **Screenshots** and **Videos** folder pickers;
- **Allowed apps → Choose**, the per-AUMID allow list for Windows toast
  suppression;
- **Windows taskbar settings**, which opens `ms-settings:taskbar`;
- a status line: the suppression status normally, a transient error/feedback
  message after an action.

Quick controls is the same panel in its other mode: brightness, volume, mute,
Wi-Fi, Bluetooth, night light, focus mode, battery, power mode and close. Its
display-name line is also where a short feedback line appears when a control
cannot act. If Windows blocks a switch (for example the sign-in entry), the
panel says so instead of silently flipping back.

### App right-click menu

Right-clicking an app icon opens Edge Island's own menu (`appmenu.cpp`), not the
Windows jump list. It shows up to six Windows-recorded recent destinations
(`IApplicationDocumentLists`), live windows for that app, and **Close window** /
**Close all windows**. The menu is placed inside the work area, flips at screen
edges, drops rows to fit the height budget, and uses a low-level keyboard hook
and mouse capture so Escape/arrow keys and outside clicks dismiss it. If the
menu cannot capture the mouse or install its hook, it closes itself and returns
false rather than pretending to be navigable.

It deliberately does not offer Pin/Unpin, custom categories, jump-list tasks or
shell verbs that Windows 11 no longer permits a third-party app to use. The
menu says what it can actually do.

### Bell / clock menu and Windows notification centre

Left-click the dock bell or clock sends **Win+A on Windows 10** (Action Center)
or **Win+N on Windows 11** (Notification Center) through `SendInput`; if
Windows refuses, it tries `ms-actioncenter:`. If both fail, it posts
**Notification centre didn't open**. Shift-click the bell opens Edge Island's own Notices
page. Right-click the bell or clock opens a native popup with six rows:
**Island settings**, **Quick controls**, **Music**, **Edge Island
notifications**, **Windows notification settings**, **Exit Edge Island**. The
tray icon opens the same menu.

The Windows notification settings row opens `ms-settings:notifications`. The
bell menu row mapping is covered by the harness.

### Screenshot editor

A full-screen capture opens `editor::openShot` on a full-screen tool window,
not a file dialog. The captured display is shown with a draggable crop and eight
handles; the toolbar has **Crop**, **Pen**, **Arrow**, **Box**, **Undo**,
**Clear**, **Full**, four colour swatches, and **Copy**, **Save**, **Cancel**.
Escape cancels. Copy reports success or **Could not copy to the clipboard**;
Save writes a PNG to the chosen screenshot folder and reports success or
**Could not save the screenshot**. The editor is one-way: it does not reopen a
saved image.

### Trim recording dialog

The Clips page can open `trim::open` on the current recording. The 620×300
tool window is centred on the primary display, shows the clip range and start/
end trimming, and runs the Media Foundation trim on one worker. Success posts a
notice with the new filename; failure stays visible as **Could not trim this
recording.** and leaves the source file alone.

### Music page

The second tab is the player (`src/music/page.cpp`, `runtime.cpp`,
`brave.cpp`, `cdp.cpp`). It is 400×376 within the 416 px open island and
contains:

- a blurred-artwork now-playing card with source/artist/title;
- shuffle, previous, play/pause, next and repeat controls drawn as YouTube
  Music's own shapes;
- a YouTube-volume row that changes the page's player volume, never the Windows
  endpoint;
- **Sync** (reads YouTube and YouTube Music libraries separately);
- a five-slot playlist roller, with sign-in prompts taking the roller space
  when an origin is not signed in;
- **Quit browser** whenever a Brave pane exists;
- a first-run/sign-in row per origin, with **Sign in**.

A row click starts the playlist. The pane is started hidden and shown at
1/255 alpha briefly on a cold start so Chromium starts the media pipeline
without flashing a browser. The page says **Starting player…** during a slow
start and reports the concrete error on failure. A second click on the same
playlist resumes rather than reloading. Arrow keys work after a click, mouse
wheel moves the selection, Enter plays it. There is no Stop button; **Quit
browser** ends the process group, the pane's **–** hides it, and closing the
island only detaches it.

The pane is a Brave top-level tool window with no taskbar button and no Alt+Tab
entry. It sits to the right of the island by default, falls left if there is no
room, then below. Its 36 px caption strip is Edge Island's own window and holds
exactly one visible control, **–**. Dragging the strip moves the pane. Native
Chromium min/max/close buttons are underneath and not mouse-reachable; Alt+F4
and Alt+Space still work.

The player uses Brave only. It has two independent origins, YouTube and YouTube
Music, stored in the same Brave profile. Widevine-protected video is not
available in this Brave build and is documented as a browser limitation, not
promised. The pane survives the island closing and app Quit; the next launch
attaches to the same browser. **Quit browser** frees it.

### Browser panel failures and first-use states

The player never leaves an empty fake roller. Signed-out origins show **Sign in
to YouTube Music** / **Sign in to YouTube**. **Checking YouTube Music…**,
**Sign-in in progress**, **Signed in**, **Library not read yet** and concrete
player errors are distinct states. A failed playlist switch sets a playback
error on the page. A missing Brave shows the install/download route; a failed
download-page launch now reports it. No WebView2, Edge or Chrome fallback is
attempted, deliberately.

## 3. File map

This is every file under `src/` at the time of this audit. Counts are real
`wc -l` counts, not estimates. Total: **45 files, 15,642 lines**.

| File | Lines | Owns / draws / talks to |
| --- | ---: | --- |
| `appmenu.cpp` | 564 | Custom rounded app right-click menu; recent/window rows, placement, height budget, keyboard hook, capture, launch fallback |
| `appmenu.h` | 23 | Menu open/close/activate surface used by `main.cpp` |
| `apps.cpp` | 290 | Enumerates Start/apps and running windows, resolves icons, sorts dock apps, opens/activates them, emits Win+A/Win+N notification chords and shell keys; right-edge visible-region notification check |
| `apps.h` | 25 | `DockApp`, app enumeration/open and notification-route declarations |
| `card-actions.inl` | 245 | Island page hit actions: notices, shelf, clips, widgets, controls, capture, calls, settings, feedback timer; the page-level action switch |
| `cards.inl` | 723 | Island page drawing and layout, settings rows, page selection, page height, feedback, clipboard/call/player card bodies |
| `content.cpp` | 435 | Clipboard history and files, shelf model/copy, drag-and-drop target, notices, screenshot/video path policy, file picking |
| `content.h` | 50 | `Path`, `Notice`, clipboard/shelf/content APIs |
| `docklayout.h` | 106 | Dock geometry constants and pure layout/hit math used by drawing and tests |
| `editor.cpp` | 443 | Full-screen screenshot annotation editor: crop handles, pen/arrow/box, undo/clear/full, colours, copy/save/cancel |
| `editor.h` | 8 | `editor::openShot` / `editor::close` contract |
| `instruments.cpp` | 226 | WMI temperature, battery/network/weather sampling, audio device enumeration/test tone, camera snapshot, toast app index |
| `instruments.h` | 26 | `Stats`, `Calls`, notice/toast and sensor APIs |
| `launcher.cpp` | 326 | Start/app launcher window, search, icon grid, power/account menu, app activation; DWM or rounded-region shape |
| `launcher.h` | 11 | Launcher show/hide/dispose and testable `applyWindowShape` contract |
| `main.cpp` | 2,216 | Process lifecycle, three window classes, dock/island/panel drawing and layout, hooks, timers, invoke/actions, persisted prefs, taskbar replacement, tray icon, first run, cleanup; Controls power-mode gate and DPI fallback |
| `monitor.cpp` | 680 | Monitor enumeration, work areas, DPI, display labels, DDC/CI and gamma brightness backends, WMI monitor identity |
| `monitor.h` | 44 | Monitor/display/brightness declarations |
| `music/brave.cpp` | 1,679 | Brave discovery and launch, pane window/process job, caption strip, geometry, focus/crash handling, clean quit, pane lifetime |
| `music/cdp.cpp` | 746 | Chrome DevTools Protocol socket, target discovery, evaluate/navigate/JSON helpers, timeouts |
| `music/library.cpp` | 427 | Playlist/library models, `playlists.tsv` cache, origin/bookkeeping, artwork identity |
| `music/music.h` | 454 | Music API contract: settings, state, commands, page/runtime/brave interfaces |
| `music/page.cpp` | 727 | Music page drawing/actions, 1.5 s poll thread, action queue, start thread, sign-in/pane UI, Quit browser |
| `music/page.h` | 135 | Page geometry, commands, UI entry points |
| `music/runtime.cpp` | 1,205 | Warm/cold pane start, settings persistence, playback/session maintenance, CDP operations, playlist switch queue, volume restore, memory pressure |
| `notice-actions.cpp` | 544 | Resolves notice payload actions: URLs, files, AUMIDs, executable activation and shell fallbacks |
| `notice-actions.h` | 26 | Captured notice action API |
| `os.cpp` | 104 | Real kernel version via `RtlGetVersion`, test-only fake build override, Windows 10/11 gates, shortcut and shell-class lists |
| `os.h` | 30 | `Version`, build predicates and test reset API |
| `paint.h` | 37 | `Canvas` drawing primitives: rounded boxes, text, glyphs, strokes, hit registration, GDI+ wrappers |
| `recorder.cpp` | 668 | Screen capture at 15 fps, system-audio loopback, Media Foundation H.264/AAC writer, MP4 trim; capture worker/audio thread |
| `recorder.h` | 16 | Recording start/stop/check/duration/trim contract |
| `screen.h` | 71 | Monitor rect/hit/display helpers used by drawing and tests |
| `system.cpp` | 304 | System worker: WinRT media session/controls, battery/network/audio controls, brightness commands, volume/mute, refresh events; Windows 11-only power mode gate |
| `system.h` | 38 | `Snapshot`, `Media`, `Controls`, commands and worker API |
| `taskbar.cpp` | 565 | Hides/restores Explorer taskbars, crash guard process, hidden-tray drawer (OS-specific class order, Windows 10 chevron identity, UIAutomation, Windows 11 registry snapshots/live capture with restore-on-missing-image), taskbar icon invocation |
| `taskbar.h` | 10 | Taskbar replacement/guard/overflow contract |
| `text.cpp` | 660 | DirectWrite/GDI+ text layout, measuring, truncation, glyph fallback, cache and shutdown |
| `text.h` | 32 | Text run/measure/truncate APIs |
| `toasts.cpp` | 456 | Read-only toast database via `winsqlite3`, XML payload parsing, app labels, WinRT hide/history removal, suppression state |
| `toasts.h` | 33 | Toast poller start/stop, apps, state and pending events |
| `trim.cpp` | 194 | Centred trim-recording window, range handles, one-worker Media Foundation trim job and completion/failure status |
| `trim.h` | 7 | `trim::open` / `close` / `shutdown` contract |
| `version.h` | 4 | `EDGE_ISLAND_VERSION` string (`1.5.0`) |
| `version.rc` | 29 | Windows file/product version resource (`1.5.0.0`) |

`src/cards.inl` and `src/card-actions.inl` are included by `main.cpp` and compile
into the same translation unit. The music files are compiled into
`EdgeIsland.exe`; the retired standalone music executable is not built.

## 4. State: every file, key and folder

### 4.1 `%LOCALAPPDATA%\EdgeIsland\settings.ini`

Path is derived by `SHGetKnownFolderPath(FOLDERID_LocalAppData)` in
`readPrefs()`; nothing is written until a preference changes or the first-run
welcome runs. Missing values fall back to defaults. Write failures are not
surfaced to the UI (Win32 profile APIs are best effort).

`[Appearance]`

| Key | Default | Meaning | Read / written |
| --- | --- | --- | --- |
| `TopEdgeHover` | `1` | Open the island on the 800 ms top-edge hover. Off still leaves the click strip. | `loadPreferences` / `applyPreference` |
| `Magnify` | `1` | Magnify dock icons around the pointer. | `loadPreferences` / `applyPreference`, then dock geometry |
| `Clock24` | `0` | 24-hour clock/date instead of locale 12-hour. | `loadPreferences` / `applyPreference`, `timeText`, `armMinute` |
| `ReplaceTaskbar` | `1` | Hide Explorer taskbars and draw Edge Island docks on every display. | `loadPreferences` / startup replacement, `ReplaceOption` |
| `StartWithWindows` | `0` on this unpackaged install (`1` only inside a package) | Stored preference for the per-user Run entry. The registry is the source of truth shown in the UI. | `loadPreferences` / `StartupOption`, `reconcileStartup` |
| `IslandAllDisplays` | `0` | Give each secondary display its own island. | `loadPreferences` / `applyPreference`, `syncIslands` |
| `WelcomeShown` | absent | Write-only first-run marker. Writing it also creates `settings.ini`, so a person who changes nothing still does not see the welcome on every launch. | `wWinMain` only; not read |

`[Notifications]`

| Key | Default | Meaning |
| --- | --- | --- |
| `SilenceWindows` | `0` | Best-effort post-hoc hide/remove of Windows toast banners. |
| `Allow` | empty | Semicolon-separated AUMIDs whose banners are kept even when suppression is on. |

`[Capture]`

| Key | Default | Meaning |
| --- | --- | --- |
| `ScreenshotFolder` | empty → `%USERPROFILE%\Pictures\Screenshots` | Chosen screenshot destination. Legacy `Pictures\Edge Island` fallback only for old clips. |
| `VideoFolder` | empty → `%USERPROFILE%\Videos\Capture` | Chosen recording destination. |
| `Screen` | empty → all/primary capture target | Device name of the chosen capture display; `all` is normalised to empty. |

`[Widgets]`

| Key | Default | Meaning |
| --- | --- | --- |
| `City` | empty | Free-text weather city. Empty shows the weather prompt; geocoding chooses the first network match. |

`[Shortcuts]`

| Key | Default | Meaning |
| --- | --- | --- |
| `0`…`5` | empty | Six user shortcuts on the island Start page. Shift-click a filled slot re-picks it. |

`[Music]`

| Key | Default | Meaning |
| --- | --- | --- |
| `Palette` | `0` | One of four cover/backdrop palettes, cycled by the island palette action. |

`settings.ini` is the only app-owned file directly under
`%LOCALAPPDATA%\EdgeIsland`.

### 4.2 `%LOCALAPPDATA%\EdgeIsland\music`

| Path | Meaning / lifetime |
| --- | --- |
| `music.ini` | Player state. Keys: `ProfileDir` (custom Brave profile; default `...\music\brave-profile`), `DebugPort` (ephemeral CDP port), `PanePid` (root Brave process), `GpuAccel` (`0`; `1` restores GPU and measured 862 MB), `Shuffle`, `Loop`, `Volume` (`-1` means unset; otherwise 0–100 YouTube volume), `PaneLeft`, `PaneTop`, `PaneRight`, `PaneBottom`, `PaneOffsetX`, `PaneOffsetY`, `PaneLayout` (0 right, 1 left, 2 below). |
| `playlists.tsv` | Cached playlist rows (title, id, origin, sync metadata). A cache, not credentials. Rebuilt by Sync. |
| `brave-profile\` | A complete Brave Chromium profile for the pane: cookies, YouTube/YouTube Music sign-in session, local storage, cache, history, downloads defaults. The app never reads passwords; Brave owns them. This folder and `music.ini` are deliberately left by uninstall. |

The pane's sign-in state is therefore local browser state, not an Edge Island
account. Deleting `brave-profile` signs the player out. The app can point at
another profile with `ProfileDir` in `music.ini`; the silent probes use
environment overrides instead (see §4.7).

### 4.3 Registry

| Key | Access | Meaning |
| --- | --- | --- |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\Edge Island` | read/write/delete | Per-user startup. Value is the quoted installed EXE path, or a packaged shell activation for the legacy package. |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run\Edge Island` | read/write/delete | Windows' enabled/disabled switch for that Run entry. Edge Island reads the first DWORD's bit 0; disabling writes approval only after removing Run so a failed disable cannot re-enable. |
| `HKCU\Control Panel\NotifyIconSettings` and its subkeys `ExecutablePath`, `InitialTooltip`, `IconGuid`, `IconSnapshot` | read-only, Windows 11 only | Hidden-tray drawer's icon/tool label and bitmap snapshot, matched by UIA automation id/name. Skipped on Windows 10, which relies on UIA/live capture. |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\App Paths\brave.exe` and the HKLM equivalent | read-only | Brave discovery. |
| `HKLM\Software\Microsoft\Windows\CurrentVersion\App Paths\brave.exe` | read-only | Same. |

No service, driver, file association, protocol handler, shell extension or
machine-wide registry key is created. Setup writes only the app files and, on
uninstall, removes the Run/Approval values and legacy package identity. The
installer does not create a Run entry itself; **Start at sign-in** does.

### 4.4 Files outside the app folder

| Path | Access | Meaning |
| --- | --- | --- |
| `%LOCALAPPDATA%\Programs\Edge Island\EdgeIsland.exe` | install / execute | The app. |
| `%LOCALAPPDATA%\Programs\Edge Island\EdgeIsland.ico` | read | Tray/window icon loaded from the installed file; falls back to the generic `IDI_APPLICATION` system icon, and destroys an owned HICON at exit. |
| `%LOCALAPPDATA%\Programs\Edge Island\Assets\Island44.png`, `Island150.png`, `Store.png` | installed | Legacy package artwork; not read by this executable. |
| `%LOCALAPPDATA%\Programs\Edge Island\package-aumid.txt` | read-only if present | Legacy MSIX experiment's AUMID, read by `activateDesktopInstallation`; the current setup does not create it, so normal installs take the direct-launch path. |
| `%USERPROFILE%\Desktop\Edge Island.lnk` | setup create, uninstall delete | Desktop shortcut. |
| `%TEMP%\EdgeIslandSetup.log` | setup append | Timestamped install/uninstall diagnostics. |
| `%LOCALAPPDATA%\Programs\.EdgeIsland-stage-*`, `.EdgeIsland-previous-*` | setup transient | Staging and backup while swapping; removed on success/failure. |
| `%LOCALAPPDATA%\Microsoft\Windows\Notifications\wpndatabase.db` | read-only | Windows toast database. `winsqlite3.dll` opens it read-only; the app never writes Windows notification state except WinRT `ToastNotifier.Hide` / `History.Remove` when suppression acts. |
| Chosen screenshot and video folders | write | Screenshots (`png`) and recordings (`mp4`); defaults as above. |

The app does not write `%APPDATA%`, `Program Files`, the Windows directory or
any other user's profile. It does not read browser history; the app menu's
recent list comes from Windows' `IApplicationDocumentLists`.

### 4.5 Launcher and shortcuts

Start's app list is enumerated from the per-user and all-user Start menus and
the shell AppsFolder. It is read-only. Six user shortcuts are stored in
`settings.ini`, not in a separate launcher database.

### 4.6 Setup state

Setup is a .NET Framework WinForms executable with the app and artwork embedded
as resources. It builds a PNG-compressed multi-size `EdgeIsland.ico` at build
time and embeds it. At install it stages the complete app, stops a running copy,
moves the old folder aside, moves the stage into place, creates/replaces the
desktop shortcut and starts the app. A failed swap restores the old copy. A
single-instance mutex `Local\EdgeIsland.DesktopSetup` prevents two setups.
`--uninstall` stops the app, removes the retired standalone player, removes a
legacy package identity, removes Run/Approval and the desktop shortcut, and
deletes the install folder; it leaves `%LOCALAPPDATA%\EdgeIsland`.

The app itself is single-instance with the mutex
`Local\EdgeIsland.Desktop.v1`; a second launch exits silently. The exit path
creates a crash event `Local\EdgeIsland.Crashed.<pid>` for the taskbar guard.
Neither name is a file.

### 4.7 Test/probe-only environment variables

These are read by probe modes and are not ordinary user state:
`EDGEISLAND_MUSIC_APPDATA`, `EDGEISLAND_MUSIC_PROFILE`,
`EDGEISLAND_MUSIC_MUTE`, `EDGEISLAND_MUSIC_TRACE`,
`EDGEISLAND_MUSIC_ISLAND`, and the `EDGEISLAND_PROBE_*` variables used by the
layout/cold probes. They deliberately let a probe use an isolated profile and
never touch the real `music.ini` or Windows volume endpoint.

## 5. Threads, timers, hooks and processes

### 5.1 Threads

| Thread | Created by | Work / cadence | Stopped by |
| --- | --- | --- | --- |
| UI/main | `wWinMain` | Owns all windows, GDI+, drawing, actions, preferences. STA via `OleInitialize`; message loop until `WM_QUIT`. | Window close / Quit / Exit; then ordered cleanup |
| Start-key hook | `startStartKeyHook` | Dedicated message-loop thread with `WH_KEYBOARD_LL` for the Windows-key/Start gesture; event-driven, no polling. | `PostThreadMessage(WM_QUIT)`, join; recreated after resume |
| System worker | `system.cpp startSystem` | WinRT media session, battery/network/audio, brightness commands; condition-variable queue, no fixed tick. | `stopSystem`: stopping flag, wake, join; then restores brightness |
| Toast poller | `toasts::start` | 250 ms loop reading `wpndatabase.db`, parsing new payloads, applying suppression; restartable. | `ending` + wake + join in `toasts::stop` |
| Sensor sample | `instruments::sample` | One-shot WMI temperature query, throttled by a 15 s UI interval; joins the previous worker before a new one. | Worker ends; joined in `instruments::stop` |
| Weather | `instruments::fetchWeather` | One-shot HTTPS/geocode with 3.5–5 s WinHTTP timeouts; joins previous. | Worker ends; joined in `instruments::stop` |
| Camera | `instruments::cameraCheck` | One-shot Media Foundation snapshot (up to 8 samples), joins previous. | Worker ends; joined in `instruments::stop` |
| Launcher loader | `launcher::load` | One-shot Start/app enumeration; posts `Loaded`. | Joined on `Loaded` or `disposeLauncher` |
| Recorder video | `recorder::start` | Captures the selected display at 15 fps, copies cursor, encodes H.264; audio thread polls loopback every 4 ms. | `stop`, join both; finalizes/deletes the partial file on failure |
| Trim | `trim::start` | One-shot Media Foundation trim; posts completion. | Joins previous/at shutdown |
| Music page poll | `page.cpp` | 1.5 s loop; `maintainSession` about every 6 s, `maintainPane` about every 12 s; posts changed. | `pollQuit`, join in `music::ui::shutdown` |
| Music action queue | `page.cpp` | Condition-variable job queue; runs page actions serially. | `actionQuit`, clear queue, wake, join |
| Music pane start | `page.cpp` | One cold-start attempt at a time; publishes error/state. | Join at shutdown |
| Music playlist switch | `runtime.cpp playPlaylistAsync` | One detached worker serialises playlist switches (versioned, superseding older requests). | Never joined; waits until process exit. Deliberate process-lifetime shortcut, listed below |
| Taskbar guard | `replaceTaskbars` child process | 1 s `MsgWaitForMultipleObjects` sweep; hides Explorer bars; restores on parent/stop; relaunches after crash. | Parent exit event, stop event, or its own restore path |

Several UI paths join a previous worker before starting a new one: weather can
hold the UI thread for the remainder of a 5 s WinHTTP request, camera waits for
its 8-frame snapshot, and sensor/trim/toast restarts join their old worker.
These are bounded, deliberate simplifications (one worker per job, no unbounded
queue), but they are real short hitches on a slow provider.

### 5.2 Timers

All timers are `SetTimer`/`KillTimer` on a window owned by the UI thread; no
timer thread exists. Durations are in milliseconds unless noted.

| Timer | Period | Lifetime / purpose | Killed by |
| --- | ---: | --- | --- |
| `Animation` | 15 | 185 ms island/dock ease while a view moves | t≥1 or view hide |
| `Collapse` | 200 / 240 | One-shot close after pointer leaves / panel dismiss | Fires, or cancelled by re-entry |
| `Minute` | 60,000 − current second + 40 | Re-armed each minute for clock/date | Process exit |
| `AppsChanged` | 200 | Debounce after shell/apps change; refresh app list | Fires; re-armed by shell event |
| `Elapsed` | 1,000 | Player page elapsed/now-playing updates while system media plays | `syncElapsed` when closed/not playing |
| `HoverOpen` | 130 | One-shot "pointer settled on open island" | Fires/cancel |
| `PointerFrame` | 15 | Coalesces mouse-move handling | Fires |
| `LayoutChanged` | 420 | Recompute dock/island geometry after replacement switch | Fires |
| `TopHover` | 800 | Show the island after the top-edge dwell | Fires/cancel |
| `CardPulse` | 1,000 (150 during a Calls test) | Widgets/player/recording/feedback refresh; clears feedback and repaints panels | `updateCardTimer` when nothing needs it |
| `FocusEnd` | session minutes × 60,000 | One-shot focus/break completion | Fires; deadline reset |
| `ClipCapture` | 250, then 120 retries ×8 | Clipboard-format retry after a copy | Success/exhaustion |
| `MusicDragPoll` | 40 | Pane drag polling while dragging | Drag end |
| `EdgeWatch` | 50 | Top-edge detection, fullscreen revalidation, banner cleanup | Process exit |
| `BannerTimeout` | 4,500 | Queue the next notice banner | Queue empty / process exit |
| `DockAutoHide` | 50 | Auto-hide hit testing while the dock is hidden | Auto-hide off / pointer in |
| `DockSlide` | 15 | Dock slide animation | Animation end |
| `DockWatch` | 100 primary, 50 extra | Fullscreen, auto-hide and guard checks | Dock hide / process exit |
| `appmenu Watch` | 250 | Outside-click/foreground dismissal while the menu is open | Menu close |
| Drawer timer | 120 | Hidden-tray drawer hover/outside-click checks | Drawer hide |
| `PaneStripTimer` | 120 | Re-anchor pane caption strip/panel | Pane hide/quit |

Timer handlers do only the minimum; heavy work runs on the workers above. The
edge watch is 20 Hz but revalidates cheap points; the dock watch is 10/20 Hz
and is the main resting CPU cost.

### 5.3 Hooks, shell registrations and message-only state

| Hook/registration | Scope | Released |
| --- | --- | --- |
| `WH_KEYBOARD_LL` start-key hook | System-wide low-level keyboard hook on a dedicated thread | Thread quit/unhook; recreated on resume |
| `WH_KEYBOARD_LL` app-menu hook | While the custom app menu is open | On menu close, or menu does not show |
| `SetWinEventHook(EVENT_SYSTEM_FOREGROUND)` | Foreground changes; raises pane strip and tracks fullscreen | `UnhookWinEvent` at exit |
| `SetWinEventHook(EVENT_OBJECT_SHOW)` | Taskbar guard child; hides Explorer bars | Child exit |
| `RegisterShellHookWindow` + `SHELLHOOK` | App list/taskbar/fullscreen changes | `DeregisterShellHookWindow` at exit; re-registered on `TaskbarCreated` |
| `WTSRegisterSessionNotification` | Lock/unlock/resume handling | `WTSUnRegisterSessionNotification` |
| `AddClipboardFormatListener` | Clipboard history | Removed at shutdown |
| `RegisterDragDrop` | Island drop target for shelf/files | `RevokeDragDrop` at shutdown |
| `SetCapture` | Pointer drag/slider/menu interactions | `ReleaseCapture` on button up, menu close, dismiss |
| `RegisterApplicationRestart` | Windows crash/restart integration; no unregister API | Process exit |
| Tray `NIM_ADD` + `TaskbarCreated` | Notification icon; re-adds after Explorer restart | `NIM_DELETE` at exit |

### 5.4 Child and sibling processes

- **Taskbar guard**: one per successful replacement, same EXE with
  `--taskbar-guard <pid> <attempt>`. `CREATE_NO_WINDOW`, no visible surface.
  It opens the parent process and a named stop event, verifies the parent is
  the same image, hooks window-show events, hides Explorer bars and sweeps once
  a second. On parent exit it restores the bars it hid. If the parent crashed
  (crash event set) it relaunches the app after 350 ms, with at most three
  rapid attempts and a five-minute stability reset. Normal Exit or Task Manager
  kill does not relaunch.
- **Brave pane**: one Brave process group/job, launched by `music/brave.cpp`.
  Root and children have no taskbar button and are not Alt+Tab-visible. It can
  outlive the island and the app on purpose. **Quit browser** closes gracefully
  and terminates the job if needed; a new playlist starts a fresh pane.
- **Shell launches**: Start/apps, app-menu destinations, notifications, folder
  pickers, Snipping Tool and Settings are started through `ShellExecuteEx` /
  `ShellExecute` and are ordinary external processes, not owned by Edge Island.
- **Setup**: separate one-shot installer process; it embeds the app and starts
  it. It is not left running.

No service, scheduled task, driver, Windows app package (unless a legacy
identity is being removed) or background updater is installed.

## 6. Runtime dependencies and missing-dependency behavior

### 6.1 Windows version and feature matrix

The app's declared minimum is **Windows 10 2004 (build 19041), x64**. The
minimum column below is the first Windows build that provides the API or shell
feature, not a new app requirement. "Sim 10" means the `EDGEISLAND_FAKE_OS`
run described in §12; it executes the decision branch on this real Windows 11
machine, not on Windows 10 hardware.

| Feature / API | Minimum build | Current handling | Tested where |
| --- | --- | --- | --- |
| App process and `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)` | 10.0.15063 (1703); app requires 19041 | Called once before windows; a refusal falls back to `SetProcessDPIAware` and posts **Display scaling is limited**. The fallback is system-aware, not per-monitor, so mixed-DPI displays may still be imperfect. | Real Win11 26300; fallback source check. Not tested on 10. |
| `GetDpiForWindow` / `GetDpiForMonitor` | 10.0.14393 / 6.3.9600 | Per-window scale; `GetDpiForMonitor` falls back to system DPI. | Real Win11; synthetic 150% checks in layout probe. |
| Layered windows, `UpdateLayeredWindow`, topmost band | 6000 (Vista) / 2000-era APIs | All custom surfaces are layered `WS_EX_TOOLWINDOW`/topmost; no 11-only composition API. | Real Win11 harness and layout probe. |
| Taskbar replacement: hide `Shell_TrayWnd` / `Shell_SecondaryTrayWnd` | 19041 (app minimum); shell classes on 10/11 | No AppBar registration. A guard process hides the stock bars and restores them on exit; the dock is always drawn at the **monitor bottom**. A Windows 10 taskbar moved to the top/side is hidden and the dock remains at the bottom by design. | Real Win11; **no real Win10 shell**. |
| Hidden-tray overflow | 19041 (10, `NotifyIconOverflowWindow`); 22000 (11, `TopLevelWindowForOverflowXamlIsland`) | OS-specific class order; UIA buttons, then live screen capture. Windows 11 `NotifyIconSettings` snapshots are skipped on 10. Failure shows **Could not open/read the Windows tray**, never an empty grid. | Real Win11; sim 10 class order; no real Win10 UIA tree. |
| Notification centre | 19041 (10: Win+A + `Windows.UI.Core.CoreWindow` / `ShellExperienceHost.exe`); 22000 (11: Win+N + `XamlExplorerHostIslandWindow` / `ShellHost.exe`) | OS-specific shortcut and class order; a right-edge visible region (or the English title) avoids the widgets board and localised false negatives; `ms-actioncenter:` second route; **Notification centre didn't open** if both fail. | Real Win11; sim 10 shortcut/class order; no real Win10 shell. |
| Toast store (`wpndatabase.db` via `winsqlite3.dll`) | 19041 (inbox on supported 10/11) | Dynamic SQLite; missing library/database/schema reports **Notification database unavailable**. Read-only schema-sensitive path, not a public contract. | Real Win11; no real Win10 schema test. |
| `UserNotificationListener` (legacy packaged path) | 10.0.14393; needs package identity | **Not used by the unpackaged build.** The old route returns `0x800B0109` without a trusted identity; the active reader is the toast store. No permission prompt is requested. | Source/README; not exercised. |
| Toast suppression (`ToastNotifier.Hide`, `History.Remove`) | 10.0.14393 (WinRT notifications); Win11 | Post-hoc only; failure is shown as refusal in the panel. Allowed-app list is exact AUMID from the same store. | Real Win11; no real Win10. |
| Do Not Disturb / quiet state (`SHQueryUserNotificationState`) | 7600 (Windows 7) | Read-only state label; no write or DND automation. | Real Win11. |
| Power modes (`PowerGet/SetUserConfigured*PowerMode`) | 22000 (Windows 11; dynamic `powrprof.dll`) | Gated by build. Windows 10 shows one line **Power mode needs Windows 11**, with no dead buttons; Windows 11 keeps Battery/Balanced/Performance. | Sim 10 + real Win11; sim 11 22621/22631/26100. |
| Brightness — internal panel (`WmiMonitorBrightness`) | 6000 (Vista) | WMI first; if unavailable, gamma; UI says **None** if nothing works. | Real Win11; no real Win10 hardware. |
| Brightness — external DDC/CI (`GetMonitorBrightness`) | 6000 (Vista) | DDC first; gamma fallback labelled **Dim**; no redirect to another display. | Real Win11 external monitor; no real Win10 hardware. |
| Gamma fallback (`SetDeviceGammaRamp`) | 5.0.2195 (Windows 2000) | Last resort, restored at exit; failure reports no control. | Real Win11 harness. |
| DWM rounded corners (`DWMWA_WINDOW_CORNER_PREFERENCE`) | Windows 11 22000 | Gated. Windows 10 uses `SetWindowRgn` with the same radius; Windows 11 uses DWM. No 11-only call on 10. | Sim 10 region path; sim 11 DWM path; real Win11. |
| Acrylic / Mica / `SetWindowCompositionAttribute` | 10240 acrylic / 22000 Mica if used | **Not used.** The island draws its own rounded, layered surfaces. | Real Win11. |
| Start at sign-in | 7600 for HKCU Run; app requires 19041 | No Task Scheduler or StartupTask. Toggle writes/deletes the Run value; failure says **Windows blocked the sign-in setting**. | Real Win11; no real Win10. |
| Single instance + taskbar guard | 19041 (app minimum) | Local mutex and `--taskbar-guard` child process; no service or scheduled task. | Real Win11. |
| Brave discovery + launch | 19041 | Optional; missing shows the player's Brave state and **Get Brave** link. No WebView2/Edge/Chrome fallback. | Real Win11 with Brave; missing-Brave source path. |
| Media Foundation (`MFStartup`, H.264/AAC) | 19041 with Media Feature Pack on N | **Hard imports**. N editions without the pack fail in the loader before `wWinMain` with the missing DLL name; install the Media Feature Pack. If the encoder fails after startup, recording reports the stage/HRESULT; trim reports **Could not trim this recording.** | Real Win11; no N edition. |
| File dialogs (`IFileOpenDialog`) / Explorer verbs / `IApplicationDocumentLists` | 6002 (Vista) / 7600 (Windows 7) | Standard shell dialogs; recent lists are best-effort and fall back to live windows; a missing shell launch reports a one-line failure. | Real Win11; no real Win10. |
| Windows 11 22H2 / 23H2 / 24H2 shell variants | 22621 / 22631 / 26100 | No per-release branches are needed: the XAML notification/tray classes are tried first and the Windows 10 classic classes are the fallback; the shortcut stays Win+N. All three build decisions are asserted. | Sim 22621, 22631 and 26100; real 26300. |
| Windows 11 taskbar button layout / centred icons | 22000 | Irrelevant while replacement is on: the stock taskbar is hidden and Edge Island draws its own dock. With replacement off, Explorer owns its normal layout. No emulation of 11 taskbar buttons. | Real Win11. |

### 6.2 External dependencies

| Dependency | Required? | If missing |
| --- | --- | --- |
| Windows 10 2004+ / Windows 11, x64 | Yes | No install/start. No 32-bit or ARM64 build. |
| `MFPlat.dll`, `MFReadWrite.dll`, `MF.dll` | Hard imports | Windows N editions fail before `wWinMain`: the loader reports a missing entry point/DLL. The app cannot show an in-app message. Install the Media Feature Pack. |
| Visual C++ redistributable | No | `/MT` static runtime. |
| .NET Framework 4.8 | Setup only | The app runs; `EdgeIslandSetup.exe` fails with a .NET framework error. Normal Windows 10 2004+ includes it. |
| Brave | Optional | Everything except the YouTube Music player works. The player shows the missing-Brave state and a **Get Brave** download link. No Edge/Chrome/WebView2 fallback. |
| WebView2 runtime | Not used | No effect; the app never launches it. |
| `winsqlite3.dll` | Optional | Notices stay unavailable; **Notification database unavailable** is shown. Rest of app works. |
| Windows UI Automation / Explorer tray | Optional for hidden tray | Drawer says **Could not read/open the Windows tray**; no icon grid. Main app works. |
| WMI / PDH / DXVA2 | Optional | Sensors show unavailable/gaps; CPU/GPU temperature can report no provider. |
| Media Foundation media session (WinRT) | Optional | Dock now-playing/transport has no active session; transport feedback says unavailable. |
| Default browser / URL association | Needed for external links | Shell may do nothing; player's **Get Brave** reports a failed launch. Taskbar/notification/privacy Settings pages, launcher rows and app starts report a one-line failure; the app menu's last shell fallback leaves the error to Explorer's own dialog. |
| Snipping Tool (`ms-screenclip:`) | Optional | Region capture reports **Windows Snipping Tool could not open**; full-screen capture still uses the app's own path. |
| Camera / microphone / notification permission | Optional | Calls page says unavailable; notices may show access off. No crash. |
| Default audio output | Optional for recording | Recording continues without sound; the result is reported and the partial file is handled. |
| Network | Optional | Weather/artwork show offline states; player needs network for YouTube Music. |
| Explorer shell | Yes for desktop/Start/AppsFolder | The dock is still drawn; Start/app enumeration and shell launches degrade. |
| Administrator rights | Not required | Per-user install and HKCU state only. Setup cannot repair a machine-wide policy. |

## 7. Known limitations, marked deliberate or bug

These are carried forward from the stage notes and the README. "Deliberate"
means the behavior is a chosen trade-off, not an unfinished bug. Open bugs are
listed in §7.

| Limitation | Status |
| --- | --- |
| **There is no real Windows 10 machine or VM on this host.** Windows 10 branches are exercised by `EDGEISLAND_FAKE_OS=10.0.19045` on Windows 11 26300 and by the harness assertions; this is not a Windows 10 hardware/VM run. A real 10 run is still needed for the Explorer tray/UIA tree, Action Center window class, toast database and DWM compositor. | **Verification limit**, not a code choice. |
| Hiding the stock taskbar relies on a helper. If both app and helper are killed, Explorer's bar can remain hidden until Explorer restarts/sign-out. The app restores on normal exit; the helper restores on parent exit and sweeps every second. | **Deliberate**, bounded risk; no UI can restore Explorer after a double kill. |
| On Windows 10, a taskbar moved to the top or side is hidden, but Edge Island's dock still occupies the bottom edge. The island itself is always top-centre. Supporting 10's vertical/top taskbar positions would require a different dock layout. | **Deliberate** design limit, for Nadith. |
| Windows 10's hidden-tray overflow is a classic `NotifyIconOverflowWindow`; if its UIA tree is unavailable, the drawer reports **Could not read the Windows tray** rather than showing an empty grid. The live-screen fallback is best-effort and may miss icons promoted out of the overflow. | **Known platform limitation**. |
| Tray overflow depends on Explorer's UIA tree and undocumented-in-practice registry snapshots. Windows 11 builds can change it. Failure is messaged, not an empty drawer. | **Deliberate** platform dependency. |
| Windows has no public API for the notification centre database. The reader is read-only and schema-sensitive; a future Windows build can break it. No listener permission, inline actions, backfill or guaranteed banner suppression. | **Deliberate**; docs say so. |
| Suppression is post-hoc: a banner can flash before `ToastNotifier.Hide`, and DND/lock-screen/full-screen Windows behavior can prevent it. Allow-list matching is exact AUMID. | **Deliberate**; the panel names the reason. |
| No Pin/Unpin, jump-list tasks, custom categories or arbitrary shell verbs on the app menu. Windows 11 removed the supported third-party pin route. | **Deliberate** platform limit. |
| Music uses only Brave, not WebView2/Edge/Chrome. Widevine-protected video is unavailable in this Brave build; YouTube page changes can break selectors/actions. | **Deliberate**; protected video is documented. |
| The pane can outlive the island/app by design; its profile is persistent and is not deleted by uninstall. The hidden pane still uses memory. | **Deliberate**; **Quit browser** is the release. |
| A pane saved on a second monitor can still be full-screen there; the under-island placement only shows when the pane is smaller than its display. | **Deliberate** saved-geometry behavior from the stage-4 notes. |
| The pane's native Chromium min/max/close controls are covered by the Edge Island caption strip; Alt+F4/Alt+Space remain. There is no address bar or browser menu. | **Deliberate** route (c). |
| GPU acceleration is off by default; turning `GpuAccel=1` in `music.ini` restores speed at a measured memory cost. | **Deliberate** measured trade. |
| Only the default output device is recorded; per-app audio is not captured. A recording with no default device has no sound. | **Deliberate**. |
| Brightness works only where the internal panel or DDC/CI supports it; no redirect to another display. | **Deliberate**. |
| Only x64 Windows 10 2004+; no 32-bit/ARM64, no admin install, no service/updater/telemetry. | **Deliberate**. |
| The YouTube sync opens a background read page; a Brave taskbar button can appear for a few seconds. Signed-out switching has stalled for minutes in the benchmark, bounded by `maintainSession`. | **Deliberate known risk**. |
| The current session has a 1536×960 secondary laptop panel, so the 31 secondary-display checks now run; mixed-DPI and layout transitions are still synthetic rather than a physical hot-plug test. | **Verification limit**, not a code choice. |
| Custom-drawn controls have limited UI Automation exposure; keyboard navigation exists for the launcher, menus and tray but not every island control. No screen-reader audit was done. | **Known accessibility gap**, for Nadith. |
| First run is one welcome banner, not a tour; the island tab row is icon-only. | **Deliberate simplicity**; discoverability listed below. |
| A second launch exits silently because the app is single-instance. | **Deliberate**; no “already running” toast. |
| Gear tab opens a second, smaller settings page while the bell/tray opens the floating settings panel. Both work; the duplication is confusing. | **Bug/design debt**, for Nadith. |
| The app menu's last fallback still relies on the shell's own error dialog for a vanished destination; the direct dock/app and Settings routes now report failure themselves. | **Deliberate shell fallback.** |
| The music playlist-switch worker is detached and never joined; it waits until process exit. | **Deliberate process-lifetime shortcut**; no user-visible leak after the process ends. |
| `music.ini` geometry/shuffle/loop writes are still best-effort except the volume path, which now reports a failed save. A read-only profile can lose pane position or shuffle state silently. | **Open low-severity bug**, for Nadith's polish pass. |
| `Page::Settings` is the gear tab's older settings page, not dead code (the earlier working note calling it unreachable was wrong). | **Documentation correction**; keep until Nadith decides. |
| `islandTabs` still carries historical action values for slots 5–9; only the icon and the index-based click route are used. The extra metadata is harmless but misleading to a future editor. | **Technical debt**, not user-visible. |

## 8. What pieces 4 and 5 found and fixed

The audit was done surface by surface. These are the changes in these passes,
with the reason each was a real defect rather than a new feature.

### Fixed defects

1. **Panel feedback could paint once and then stay stale.** `cardFeedback`
   rendered the floating panel immediately, but the `CardPulse` tick only
   repainted islands. After 2.6 s the text would remain in the panel's pixels
   until some unrelated repaint. `pulseCard` now repaints a visible panel; the
   next tick clears the expired line and `updateCardTimer` stops the timer.
2. **Quick controls and settings had no place to show a failed action.** The
   panel's status/display-name line now shows the same transient feedback as
   the island. The sign-in toggle failure, taskbar failure and similar actions
   no longer look like no-ops.
3. **A notice with no target deleted itself.** Clicking such a banner used to
   dismiss/delete it. It now keeps the notice and says **This notice has
   nothing to open**; an action that fails says **Could not open this notice**.
4. **Shelf copy ignored its result.** `content::copyFiles` returns a bool; the
   shelf now reports **File copied** or **Could not copy file** from that result.
5. **Island transport buttons silently did nothing when no media existed or
   the app did not expose the command.** The island now says **No media is
   playing** or that the app does not offer the command.
6. **The quiet top strip was only a hover target.** With hover off it was
   invisible *and* unclickable. It is now both the hint for hover-on and a
   click target (`OpenIsland`) for hover-off and touch.
7. **First run gave no instruction.** A first launch posts a one-time
   **Welcome to Edge Island / Hover the top centre for controls** notice and
   writes `WelcomeShown` (which creates `settings.ini`, so it is not repeated
   forever).
8. **Taskbar replacement failures were silent or misleading.** Startup
   failure, toggle failure and the guard's restart failure now report through
   notices/feedback; the old path could leave replacement off with no reason.
9. **Tray icon was generic.** The installed `EdgeIsland.ico` is loaded and
   owned by the app; failure falls back to the generic system icon, and the HICON is
   destroyed at exit instead of leaking.
10. **Tray overflow errors looked like an empty tray.** The drawer now
    distinguishes **Could not open the Windows tray** from **Could not read the
    Windows tray**.
11. **The Get Brave download link could fail silently.** `openBrave` now posts
    a failure notice when the shell refuses the URL.
12. **The README described clipboard/shelf as persistent.** They are
    session-only; the README now says so. It also says the hover-off strip is
    clickable.
13. **Gear-page copy implied the pane button was elsewhere.** The player's
    sign-in/pane text now says **window button at top right**, matching the
    visible caption strip.
14. **The banner path still closed a no-target notice silently.** The list path
    was fixed, but `finishBannerClick` closed every non-opened banner without a
    message. It now closes the banner, opens the owner island (so the line is
    visible even from a closed-island banner), shows **This notice has nothing
    to open** / **Could not open this notice**, and keeps the notice in the
    list. A queued banner waits until the line expires, then gets its full
    4.5 s dwell (the old queue timer had already been running underneath).
15. **A dock on a display without an island had a dead play button.** With no
    media and a secondary dock, `Toggle` did nothing. It now opens the primary
    player page through `openPlayerPage`, the same route as the bell menu. A
    dock that has an island keeps its original system-media page route.
16. **Dock/app launcher failures were silent.** `openApp` now returns the shell
    result; the dock, tray app menu and launcher report **App could not start**
    with the app's label instead of accepting a click that did nothing.
17. **Windows Settings routes and app starts could fail with no message.**
    `openUri` now returns its result; taskbar settings, notification settings,
    notification privacy settings and the Windows-settings menu row report a
    one-line failure instead of silently returning.
18. **A failed settings write could still look saved.** `savePref`,
    `savePrefString`, `saveToastPreferences` and `saveCardValue` now report
    **Settings could not be saved** when the ini path or write fails. The music
    volume path reports **Player volume could not be saved**; the remaining
    music geometry/shuffle writes are listed in §7.
19. **A queued notice after a banner explanation was shown too briefly.**
    `closeBanner` had already started its 4.5 s timer under the 2.6 s feedback
    line. The tick now restarts that timer when the explanation expires, so the
    next notice is not cut to roughly 1.9 s.

### Piece 5 OS gates and defects fixed

- **Windows 10's notification centre shortcut was wrong.** `apps.cpp` always
  sent Win+N. Windows 10 uses **Win+A** for Action Center; Win+N is Windows 11's
  Notification Center. The shortcut is now selected from the real kernel build,
  and the existing `ms-actioncenter:` fallback remains the second route. This
  was a real user-visible defect on Windows 10, not just an untested path.
- **The launcher called a Windows 11-only DWM attribute unguarded.**
  `DWMWA_WINDOW_CORNER_PREFERENCE` begins at build 22000. Windows 10 now gets a
  `SetWindowRgn` rounded region with the same radius; Windows 11 keeps DWM
  rounded corners. The path is exposed as `applyWindowShape` so the harness
  executes both branches.
- **Windows 10 drew three dead power-mode buttons.** The power APIs are loaded
  dynamically from `powrprof.dll`, but the Controls row still offered Battery /
  Balanced / Performance on 10. On 10 the row now paints one line,
  **Power mode needs Windows 11**, and creates no `Mode0`–`Mode2` hits.
  `system.cpp` also refuses the call before touching the API.
- **Windows 10 tray overflow and snapshots used Windows 11 assumptions.** The
  class probe tried `TopLevelWindowForOverflowXamlIsland` first and the snapshot
  reader always opened `NotifyIconSettings`. The class order is now
  generation-specific (`NotifyIconOverflowWindow` first on 10) and the
  11-only registry snapshots are skipped on 10, leaving the UIA/live-screen
  fallback. Windows 11 still tries XAML first and uses snapshots. The Windows 10
  chevron UIA identity (`Notification Chevron`, automation id `1502`) was added,
  and Windows 10 no longer parks the flyout off-screen before the live-pixel
  capture, which would have produced blank icons.
- **The notification-centre check relied on an English title.** On Windows 11
  the XAML host also runs the widgets board; the old code accepted it only when
  its title contained `Notification`, so a localised 22H2/23H2 title could be
  reported closed after the shortcut succeeded. The check now also accepts a
  right-edge visible region (not a left-side widgets board; the host's transparent
  margins are ignored), and the classic Windows 10 `CoreWindow` path requires
  the same right-edge region instead of accepting any shell CoreWindow.
- **DPI-awareness refusal was silent.** `SetProcessDpiAwarenessContext`'s result
  is now checked; a refusal falls back to `SetProcessDPIAware` and posts
  **Display scaling is limited** with a restart instruction. This is a
  best-effort message, not a claim that a policy can be overridden.
- **A single real-build gate now backs every one of these doors.** `src/os.h` /
  `src/os.cpp` read `RtlGetVersion` and expose `isWindows11`, rounded corners,
  power modes, tray snapshots, the notification shortcut and the two shell
  class lists. The manifest is not trusted for any of them. `EDGEISLAND_FAKE_OS`
  (test-only) overrides just the build decision.
- **The docs claimed Win+N on Windows 10.** README and audit now say Win+A on
  10 and Win+N on 11, with `ms-actioncenter:` as the fallback.

### Added harness checks

Six checks were added in piece 4, all with a concrete failure they catch:

- a no-link notice is retained and its message is present (two checks);
- a no-link banner is retained, closes and shows the same message (two checks);
- the player hint fits the card's measured width;
- the top strip registers a click hit (`OpenIsland`).

No check was removed, renamed or weakened. Before piece 4 the harness was
**370 passed / 0 failed** on one display and **401** equivalent with a second
display. After the six additions it was **376 passed / 0 failed** on one display
and **407** equivalent (376 + the same 31 skipped secondary checks).

Piece 5 adds **32 checks**, all against real branches or wiring:

- fake-10 version, rounded-corner, power-mode and tray-snapshot gates false;
- fake-10 Win+A shortcut and classic Action Center/tray class order;
- fake-10 Controls paints no dead power buttons;
- fake-10 launcher installs a real rounded window region;
- fake-11 (22621) version, DWM corners, power modes and snapshots true;
- fake-11 Win+N and XAML notification/tray class order;
- fake-11 Controls paints the three power buttons and DWM corner path;
- 23H2 build 22631 keeps the Win+N/XAML route;
- 24H2-style 26100 remains on the Windows 11 tray path;
- right-edge visible regions are accepted; full-width hosts, centred shell
  windows and 1×1 placeholders rejected;
- invalid fake value falls back to the real build;
- after clearing the override the real kernel build is readable;
- source wiring checks for the DWM/region call, notification shortcut, tray-class
  order, Windows 11 snapshot gate, Windows 10 chevron identity, Controls power
  line and DPI fallback.

Final piece-5 harness: **439 passed / 0 failed** in the current two-display
session; **408/0** with one display (the same 31 checks skipped). The normal run
and the `EDGEISLAND_FAKE_OS=10.0.19045` run both report 439/0 here.

### Judged not worth changing, with reasons

- **Icon-only tab row.** Adding labels or tooltips would change the island's
  size, tab geometry and the visual identity preserved by items 1–12. The
  welcome line plus page headings are the low-clutter substitute. For Nadith.
- **No “already running” message on a second launch.** A second launch is a
  deliberate no-op from the Start menu; a toast would add a surface for a rare
  case. For Nadith.
- **Default `Start at sign-in` is off.** The README says setup is a one-step
  install and the user controls startup. Changing the default is a product
  decision, not a defect.
- **Detached playlist worker.** Joining it would block Quit behind a network
  navigation; it does no work after process exit. Deliberate.
- **No control to reset the Brave profile.** Profile deletion destroys the
  user's YouTube session and is not reversible. It belongs in a future
  explicit “Sign out / Reset player” design. For Nadith.
- **No in-app Media Feature Pack detection.** The import failure happens before
  any UI; detecting it would need a separate launcher or delay-load shim. The
  README documents the requirement. For Nadith if N-edition support matters.
- **The gear tab's duplicate settings page.** Both pages work. Merging or
  removing the page changes the tab surface and the harness's Network/Settings
  boundary; it needs a deliberate design decision. For Nadith.
- **Recent/window app-menu failure checking.** A vanished destination already
  falls back to the shell and Windows shows its own error. Adding an Edge Island
  error for every shell refusal would duplicate Explorer's dialog. Low value.
- **Clipboard capture retries.** The existing 8×120 ms retry is enough and
  already silent only when the format never appears; the Notices page still
  shows the capture result. No new message needed.
- **No tray-icon double-click action.** Both left and right click open the one
  menu; a double-click would need a separate settings shortcut with no clear
  gain.

## 9. New-user walk-through

As a stranger after install:

1. **Windows desktop.** The stock taskbar disappears and a bottom dock appears.
   The desktop shortcut and Start menu still work. The app's welcome banner
   says to hover the top centre. The dock shows Start, apps, a clock and a
   bell; the tray icon is in the notification area. This is discoverable enough
   for a first launch.
2. **Top edge.** Moving to the top centre shows a quiet 56×2 px handle; after
   800 ms the island opens. Clicking the handle works even with hover off.
   There is no text hint until the welcome notice; that is one line, not
   clutter.
3. **Dock icons.** Hovering magnifies and labels an app. Clicking starts or
   restores it. The cover tile opens the player; the first tab is system media
   and the globe tab is YouTube Music. The globe is not self-explanatory; the
   Music row in the bell menu and the cover tile are the discoverable routes.
   For Nadith: a one-time tab tooltip or a first-run arrow could help without
   permanent labels.
4. **Bell/clock.** Left click opens Windows' notification centre; right click
   opens the six-row Edge Island menu. Shift-click opens Edge Island notices.
   This is stated in the README and implemented; a stranger can find Settings
   and Exit even if the island is closed.
5. **Settings.** The gear tab opens the smaller island settings; the menu/tray
   **Island settings** opens the larger panel with brightness and folders.
   Both work, but the duplication is the clearest remaining discoverability
   debt. For Nadith.
6. **First notices.** Empty Notices says the database is unavailable or that
   there are no notices; it does not pretend to have data. A notice action that
   cannot run reports it. The banner has a body click and dots.
7. **Music first use.** The player says **Sign in to YouTube Music**, not an
   empty list. The sign-in opens the pane focused for typing; all credentials
   stay in Brave. If Brave is absent, **Get Brave** opens the download page and
   reports failure. After sign-in the page reads both libraries and shows the
   roller. The pane's **–** hides it; **Quit browser** frees it. A cold row
   click says **Starting player…**; a failure gives the concrete reason.
8. **Capture.** The Capture tab names the display target when there is more
   than one; Snipping Tool failure says so; recording completion/failure lands
   in Notices. The settings page has folder pickers.
9. **Failure states.** Settings that Windows blocks (startup, taskbar
   replacement, tray, sign-in, notification database), failed app starts,
   unavailable Windows Settings pages and a failed `settings.ini` write all
   have a message now. The remaining exception is the app menu's last shell
   fallback, where Explorer's own dialog is the error surface.

### New-user copy changes made in this pass

- first-run notice: **Welcome to Edge Island** / **Hover the top centre for
  controls.**
- no-target notice: **This notice has nothing to open**.
- failed notice action: **Could not open this notice**.
- no media: **No media is playing**; unsupported transport: **This app does not
  offer play/pause**.
- failed shelf copy: **File copied** / **Could not copy file**.
- failed app start: **App could not start**.
- failed Settings page: **Windows Settings could not open** / **Windows
  Settings didn't open**.
- failed settings write: **Settings could not be saved**; failed player
  volume: **Player volume could not be saved**.
- tray: **Could not open the Windows tray**, **Could not read the Windows
  tray**.
- taskbar: **Windows taskbar kept visible**, **Edge Island could not hide the
  stock taskbar**, and the toggle result.
- Brave download failure: **The Brave download page could not open**.
- player hint: **window button at top right** instead of **pane button**.

## 10. Design and behaviour intentionally left alone

No new pages, routes, accounts, databases, settings, animations, sounds or
services were added. The island's dimensions, tab slot order, `0xe774` icon,
labels, palette and rounded aesthetic are unchanged. The Windows volume
endpoint is not touched by the music path or the probes; the only code that
changes volume is the user's explicit Quick controls action, as before. The
muted cold probe verifies this.

The taskbar helper, Brave process group, notification reader and per-user
installer are not redesigned. No dependency was added.

## 11. For Nadith to decide

These are product/design choices, not repairs; they are not implemented here.

1. **Two settings surfaces.** The gear tab shows the old seven-switch page;
   the bell/tray **Island settings** shows the larger panel with brightness,
   folders and allowed apps. Choose one: make the gear tab open the panel
   (leaving the page unreachable), or keep the page and remove the duplicate
   panel entry. Either changes what “Island settings” means.
2. **Tab discoverability.** Add a one-time arrow/tooltip for the globe player
   tab, or permanent tiny labels. Any permanent label changes the tab row's
   geometry.
3. **`Start at sign-in` default.** Keep off (current) or default on for the
   installed copy. On is friendlier for a shell replacement; off respects the
   user's startup list.
4. **A Reset player / Sign out action.** Today the only way to clear the Brave
   profile is to delete `%LOCALAPPDATA%\EdgeIsland\music\brave-profile` by
   hand. A deliberate reset control would destroy the user's session and must
   be designed as such.
5. **N-edition support.** A separate pre-launch check could explain the Media
   Feature Pack instead of a loader error. It cannot be done from inside the
   current hard-import executable.
6. **The app menu's final shell fallback.** Decide whether a vanished recent
   destination needs an Edge Island message on top of the shell's own dialog.
7. **Accessibility.** Add labels/UIA for the custom island controls and test a
   screen reader. This is a larger pass than one night's audit.
8. **Run the real Windows 10 build once.** The 10 branch is simulated here; a
   real Windows 10 19041/22H2 machine is still needed to confirm the Action Center
   window class, classic tray overflow/UIA, toast database and DWM compositor.
9. **Windows 10 taskbar position.** Decide whether a top/side Windows 10
   taskbar should make Edge Island move its dock or refuse replacement with a
   message, instead of leaving the dock on the bottom edge.

## 12. Verification and what is not proven

### Harness

- Before piece 4: **370 passed / 0 failed** on one display; **401** equivalent
  with the second display's 31 checks.
- After piece 4: **376 passed / 0 failed** on one display; **407** equivalent
  (376 + 31 skipped checks).
- After piece 5: **439 passed / 0 failed** in the current two-display session;
  **408/0** on one display (408 + the same 31 skipped checks).
- 32 checks added; no checks removed, renamed or weakened. The 31 secondary
  checks cover the second island's window/top-edge and both brightness paths;
  they run on the current two-display session and are skipped in a one-display
  session.

### Simulated Windows 10

There is no Windows 10 VM or second machine on this host. The test-only
`EDGEISLAND_FAKE_OS` environment variable changes the build number used by every
new OS gate; the process still runs on real Windows 11 26300. The harness was run
both with no override and with `EDGEISLAND_FAKE_OS=10.0.19045`:

- normal (real 11): **439 passed / 0 failed**;
- fake 10: **439 passed / 0 failed**.
- one-display equivalent: **408 / 0** in both cases.

The fake block inside the harness also selects **11.0.22621**, **11.0.22631** and
**11.0.26100** to cover 22H2, 23H2 and 24H2-style builds. This executes the branch decisions,
the Controls paint and the DWM/region branch; it does not reproduce a Windows 10
Explorer, UIA tree, toast database or DWM compositor. Those remain on the
real-Windows-10 list below.

### Layout probe (real windows, primary display)

Measured after the music-copy change; the probe is deterministic and does not
need the lock screen. It was run once normally and once with
`EDGEISLAND_FAKE_OS=10.0.19045` set in the parent process; both runs produced
the same geometry. The probe has no OS-version branch of its own, so this is a
regression check, not a Windows 10 shell test.

- island open: pane right **1176,0–1920,1072**;
- island moved to x=40: pane **464,0–1744,1072**;
- no room on the right: pane left **132,0–1412,1072**;
- full-width island: pane below **320,408–1600,1072**;
- manual full bottom: **1080**;
- dock collapsed and island-hidden states pass;
- **Quit browser** leaves 0 browser processes;
- restart below anchored; caption strip owner is the island.

### Muted cold-play probe

The probe set a non-default Windows volume (37), muted music, and restored it;
it did not use or change the real endpoint through the music path:

- normal run: cold **4.94 s**, warm **3.66 s**, after **Quit browser** **4.55 s**;
- `EDGEISLAND_FAKE_OS=10.0.19045` run (the probe itself has no OS gate): cold
  **4.64 s**, warm **3.61 s**, after **4.66 s**;
- one Brave root process, one hidden tool window, no taskbar/Alt+Tab entry;
- pane private bytes normal **427 / 511 / 532 MB**; fake-10 run **421 / 513 /
  523 MB**;
- saved volume read back **37** in both runs; the Windows endpoint before and
  after was the same device with volume 1.0 and mute false;
- caption strip hidden with the pane; Quit leaves 0 processes.

### What the locked session prevented verifying

- Real mouse clicks on the installed build's island, settings panel, notice
  banner, quick controls, tray drawer, app menu and browser caption strip.
- Live taskbar/Alt+Tab behavior and the visual stacking of the caption strip
  over Chromium.
- A real second display, mixed DPI transition, or 150% DPI on hardware; those
  are synthetic checks only.
- Screen-reader/UIA behavior of the custom controls.
- The actual appearance of the first-run banner on the installed copy.
- **A real Windows 10 machine or VM.** None exists here. The fake-OS runs
  execute the build decision and paint/DWM branches on Windows 11 26300; they
  cannot prove the Windows 10 Action Center class, classic tray UIA tree, toast
  database or DWM compositor. This is the largest remaining verification gap.

The build, harness (normal and fake 10), layout probe (normal and fake 10) and
silent cold probe (normal and fake 10) all exited 0. No claim is made here that
a locked screen was clicked through, or that Windows 10 hardware was used.

## 13. Where to look next

- `README.md` — user-facing install, features, troubleshooting and source
  layout.
- `docs/music-stage-*.md` — the measured music history, memory trade, CDP and
  pane decisions.
- `tests/island_harness.cpp` — the executable checks behind the counts above.
- `src/main.cpp` — all three window classes and the large surface switch.
- `src/cards.inl` / `src/card-actions.inl` — island page drawing and actions.
- `src/music/runtime.cpp`, `src/music/brave.cpp` — the player/pane lifetime.
- `src/taskbar.cpp` — stock taskbar hiding, guard and hidden tray.
