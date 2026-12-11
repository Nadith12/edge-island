# Edge Island

Edge Island is a Windows shell replacement that turns the taskbar into a rounded island at the top of the screen and a compact dock at the bottom. It brings media playback, notifications, a music player, clipboard history, a file shelf, widgets, display and audio controls, and screen capture together in one place. Right-clicking a dock icon opens a Windows-style app menu in Edge Island's own style, and the dock's bell opens Windows' real notification centre.

![Edge Island settings](docs/edge-island-settings.png)

## Supported Windows

- **Windows 10 version 2004 (build 19041) or later**, and **Windows 11**.
  Windows 10 paths are runtime-gated; this build was verified on Windows 11
  build 26300 with the Windows 10 branches simulated. See
  `docs/audit.md` §12 for the exact matrix and the remaining real-10 smoke test.
- **x64 only.** There is no 32-bit or ARM64 build.
- **Brave must already be installed** for the Music page. Edge Island never bundles, downloads or silently installs a browser; if Brave is missing, the page shows a **Get Brave** link.
- Windows **N** editions need the [Media Feature Pack](https://support.microsoft.com/windows/media-feature-pack-for-windows-10-n-editions) before starting Edge Island. **Edge Island cannot start without it.** The executable imports the Windows Media Foundation libraries (`MFPlat.dll`, `MFReadWrite.dll` and `MF.dll`), which the N editions omit; Windows reports the missing DLL before the app starts.

## Install

1. Download **`EdgeIsland-1.5.2-win64.zip`** from the release.
2. Extract **`EdgeIslandSetup.exe`** anywhere and run it.
3. Edge Island opens on the taskbar. That is the whole install.

The zip contains only the setup executable. Setup carries the app and all artwork inside itself. It installs for the current Windows account under **`%LOCALAPPDATA%\Programs\Edge Island`**, creates an **Edge Island** shortcut on the desktop, and starts the app.

There is **no administrator prompt**, no notification identity package, no Visual C++ redistributable to download, no PATH change and no manual DLL copy. The executable is linked against the static C++ runtime (`/MT`); its imports are Windows system DLLs only.

Windows may show **“Windows protected your PC”** because this community build is not signed by a commercial certificate authority. Choose **More info → Run anyway**, or use the **Unblock** checkbox in the file's Properties before running it.

### Upgrade

Download the newer release, run its **`EdgeIslandSetup.exe`**, and let it replace the installed copy. Setup stages the new installation, asks the running copy to exit, swaps the folders, and starts the new version. If the app or taskbar helper stays open, setup stops before swapping. After startup succeeds it removes the legacy notification identity from 1.3.3 or earlier. It also stops and removes the retired standalone **Edge Island Music** app and its Start-menu shortcut; the Brave profile, cached libraries and `music.ini` in **`%LOCALAPPDATA%\EdgeIsland\music`** are kept. Settings live in **`%LOCALAPPDATA%\EdgeIsland\settings.ini`** and survive upgrades.

### Uninstall

Run **`EdgeIslandSetup.exe --uninstall`** (the same setup executable). It stops Edge Island, stops and removes the retired standalone music app, removes any legacy Edge Island notification identity, removes the desktop shortcut, removes the per-user startup entry and deletes the installed folder. It does not need administrator rights. It leaves saved settings and the music profile in **`%LOCALAPPDATA%\EdgeIsland`**; delete that folder if you also want to erase settings and the Brave profile.

If the setup executable is already gone, re-download it and run `--uninstall`; deleting the install folder by hand does not remove an old 1.3.3 identity. Otherwise turn off **Start at sign-in**, delete the **Edge Island** desktop shortcut, and delete **`%LOCALAPPDATA%\Programs\Edge Island`**. Delete **`%LOCALAPPDATA%\EdgeIsland`** too if you also want to erase saved settings, the Brave music profile and the cached playlist list. Clipboard and shelf contents are session-only and are gone when Edge Island exits.

## First run: a short tour

1. Run **`EdgeIslandSetup.exe`**. The dock appears at the bottom and the quiet
   island strip appears at the top centre. No administrator prompt is needed.
2. Move the pointer to the top centre (or click the quiet strip) to open the
   island. The icon row switches between Music, system media, notices, files,
   clipboard, widgets, quick controls, capture, camera/audio checks and settings.
3. The dock's **bell** opens Windows' notification centre (Win+A on Windows 10,
   Win+N on Windows 11). **Shift-click** it for Edge Island's own Notices.
   Right-click the bell, clock or tray icon for the small menu containing
   **Island settings**, **Quick controls**, **Music**, notices and **Exit**.
4. Open the **Music** page from the island's globe tab, the dock cover tile or
   the bell/clock **Music** row. On first use, choose **Sign in to YouTube Music**;
   the Brave panel opens so you can type your own credentials. YouTube and
   YouTube Music are separate origins: sign in to each one you want to use,
   then close the panel and choose **Sync** to read the libraries.
5. The Brave panel is not drawn during ordinary listening. Open it on demand
   with the player page's pane button for sign-in, playlist editing or browser
   work. The window has its own small Edge Island caption strip; use **–** to
   hide it or the player page's power button to close the process group.
6. **Island settings** is on the gear tab, the bell/clock right-click menu and
   the tray icon. Use it to turn the stock taskbar replacement, hover opening,
   start at sign-in, 24-hour time, magnification and toast cleanup on or off.

Plan for roughly **600–750 MB** of private memory while a video/player session
is running. With the pane hidden and audio only, the measured probe was lower
(415–582 MB); video quality, long sessions and browser activity can use more.
Settings live in **`%LOCALAPPDATA%\EdgeIsland\settings.ini`**. The Brave
profile, cached libraries and `music.ini` live in
**`%LOCALAPPDATA%\EdgeIsland\music`**. Neither is deleted by uninstall unless
you remove that folder.

## Optional features

Open **Island settings** from the island's gear button, the bell or clock right-click menu, or the tray icon.

| Feature | Where to turn it on | What it does |
| --- | --- | --- |
| Island opens on hover | **Island settings → Top-center hover** (on by default) | Opens the top island when the pointer reaches the top centre. Turn it off if you only want the click/touch gesture; the quiet strip still appears when the pointer reaches the top, and clicking it opens the island. |
| Island on all displays | **Island settings → Top island on all displays** | Gives every display its own independently opening island. Off by default. |
| Per-display brightness | **Controls** tab → brightness slider | Changes the display that owns the open island, the settings panel or the quick-controls panel. |
| Replace the Windows taskbar | **Island settings → Replace Windows taskbar** (on by default) | Hides the Windows taskbar and draws Edge Island's dock on every display. The helper restores the Windows taskbar if Edge Island closes or crashes. |
| Start at sign-in | **Island settings → Start at sign-in** | Adds or removes the current user's startup entry. |
| 24-hour clock | **Island settings → 24-hour clock** | Switches the dock clock and date. |
| Dock magnification | **Island settings → Magnify dock icons** | Magnifies dock icons around the pointer. |
| Windows toast cleanup (best effort) | **Island settings → Don't show Windows toasts** (off by default) | Edge Island reads the toast, attempts to hide the active banner with `ToastNotifier.Hide`, and removes it from Windows' history with `History.Remove`. The notification still appears in Edge Island's Notices card; use **Allowed apps → Choose** to let a chosen app keep its own banner. This is a post-hoc dismissal, not a pre-display filter, and cross-app hiding is not guaranteed. |
| App menu on right-click | Right-click any app icon in the dock | A rounded Edge Island menu with the app's Windows-recorded recent destinations, its live windows, and graceful **Close window** / **Close all windows**. See [Right-clicking an app icon](#right-clicking-an-app-icon). |
| Windows notification centre | Left-click the dock's bell or clock | Opens Windows' own notification centre: **Win+A** on Windows 10 (Action Center) or **Win+N** on Windows 11 (Notification Center), falling back to `ms-actioncenter:`. **Shift-click** the bell for Edge Island's own Notices. **Right-click** the bell or clock for the one small menu that holds Island settings, Quick controls, Music, notices and Exit. |
| Music player | Island **Music** page (the existing `0xe774` tab), the island cover **Music** tile, or the bell/clock **Music** row | Opens the one player page: YouTube transport, shuffle/repeat, YouTube volume, now playing, Sync, both libraries and first-run / per-origin sign-in. The Brave pane stays hidden for playback and survives hide and island restart. |
| Island/taskbar right-click | Right-click the island, its bars or an empty part of the dock | Nothing. The island context menu is gone. The four commands it held are in the bell/clock menu; Exit is also on the tray icon. |

## Music player

The island's **Music** page is the player. Its second-tab slot, `0xe774` icon and tab order are unchanged; the old **Network** heading is gone, and the UI calls the page **Music**. The page has shuffle / previous / play-pause / next / repeat drawn as clean bar-and-triangle skips, a circled play, a two-arrow shuffle with two crossed curves and a single-arrow repeat, a blurred-artwork now-playing card with the real album art, a progress bar that can be clicked or dragged to seek the playing track (the card's time follows the drag and the seek is sent on release), a YouTube-volume slider, **Sync**, a five-slot playlist roller, one sign-in row per origin that needs it, and a pane button.

On a launch with no signed-in YouTube Music session, the playlist area is a **Sign in to YouTube Music** card, never an empty fake roller. Its one button opens the existing panel on YouTube Music at a readable 1000×760 within its anchored slot, focuses it for the person to type their own credentials, and leaves all form handling to them. The page polls the site's own `LOGGED_IN`/avatar marker, not cookies or the screen. When the marker proves signed in, the pane hides, the page says the library is being read, and both libraries sync automatically; closing the pane instead leaves the sign-in card so it can be retried. Between those states the page says **Checking YouTube Music…**, **Sign-in in progress**, **Signed in** with its library not read yet, or shows the list after a read. It never calls a session signed in without that marker. The first-run and no-playlist cards also state that creating, editing or adding to playlists happens in the pane while the player itself needs no browser.

The same page is opened by the island's Music-page cover, the dock cover **Music** tile and the bell/clock **Music** row; there is no other Brave player surface. (The separate **Music** tab remains the island's pre-existing system-media page; it is not a second copy of this player.) The Brave pane is one top-level tool window (no taskbar button, no Alt+Tab) on the same `%LOCALAPPDATA%\EdgeIsland\music\brave-profile` and `music.ini`. When shown it is a panel hanging off the island's **right** side: its left edge is 8 px (96 DPI) from the island's right edge, its top aligns with the island's top, and it fills the monitor work area down to an 8 px default bottom gap. A manual bottom-edge resize may use the **full** work-area height, including that last 8 px. It remembers the size and manual offset across restarts, and a piece-3 first run ignores the old below-island height and opens tall. If there is no room for the 640×480 minimum on the right, the panel falls back to the left; if neither side fits, it goes below, raised to keep the minimum height. The anchor is recomputed every 120 ms while the strip is visible, so moving or resizing the island, changing DPI, or changing the work area re-anchors it without a wrong-position flash. It stays hidden during playback and keeps playing when hidden. Closing the island detaches it; the next launch attaches to the same browser and playback continues.

The panel's visible title band is Edge Island's own 36 px (96 DPI) strip, drawn over Chromium's caption band. It contains exactly one control, a **–** that hides the panel back into the player page, and dragging any other part of the strip moves the panel. The strip is owned by the island UI thread (not the browser), so it survives both a normal Quit and an Alt+F4/crash close and is reused by the next pane; the island's foreground hook raises it whenever Chromium is activated, and the 120 ms tick reasserts it. Chromium is still an app window with its native caption and min/max/close buttons underneath: route (a), `--disable-windows10-custom-titlebar` and `--disable-features=Windows10CustomTitlebar`, produced identical geometry and styles; route (b), removing `WS_CAPTION`, grew the client by only 2×1 px and Brave still drew its controls, so neither was used. The strip is the route (c) cover. The native buttons are therefore not visible or mouse-reachable in the normal panel, but Alt+F4/Alt+Space remain ordinary window commands. There is no address bar, menu bar or bookmark bar. The player page shows a power button left of **Sync** whenever a pane exists, hidden or visible; it calls the same clean process-group shutdown as before, frees the browser memory, keeps sign-in state, and disappears when no pane exists. A later row click starts a fresh pane. **Sync** reads YouTube and YouTube Music separately, so each origin can be signed in on its own.

The page is 400 px wide and **376 px tall**, down from 430 px. It fits a 140 px blurred-artwork now-playing card, a YouTube-volume row, and a five-slot playlist roller (the centred row is largest; rows above and below shrink with distance). The old 430 px page had a 24 px heading, a Playlists heading and counter, and two footer micro-lines; those are gone, the volume row and a fifth roller slot replace part of the saved space, and the saved 54 px is what the page gives back to the island. Sign-in prompts take the top of the roller's space and reduce it to three slots, so no row is clipped. Tapping any playlist row centres it and starts it; a second click is not required. The mouse wheel moves the selection one row; after a click on the page, the up/down keys do the same and Enter starts the centred playlist. There is no Stop button in the player controls: the panel's own **–** hides it, the power button ends its process group, and closing the island only hides/detaches it.

A cold row click starts the pane itself, restores the saved `music.ini` volume before pressing the list's own Play header, waits for a track that belongs to the requested `list=`, and hides the pane without a browser step or second click. Chromium does not start a never-shown app window's media pipeline, so the switch first shows that one pane as a 1/255-alpha layered tool window for about a second, then restores normal opacity and hides it; the person sees no browser flash, and the page says **Starting player…** while a slow start is in progress. A failure reports the concrete page error instead of leaving a dead row. The silent probe measured the first `currentTime > 0.5 s` after the row call in final runs at **4.7–4.8 s cold**, **2.9–4.4 s warm** and **4.3–4.8 s after closing the browser** (the latest was 4.8 / 2.9 / 4.8; network timing varies), with the saved volume read back as **37**, one Brave app process, one hidden Brave tool window (the control strip is hidden too) and no change to the Windows endpoint. The layout probe on the 1920×1080 primary measured the island at 752–1168: the panel was **1176,0–1920,1072** beside it; moving the island to x=40 moved the panel to **464,0–1744,1072**; a right-edge island with no room chose **left at 132,0–1412,1072**; and a full-width island chose **below at 320,408–1600,1072**; a manual bottom-edge resize then reached **320,408–1600,1080**, the full work-area bottom. The 31 secondary-display checks run when a second display is attached; the harness also covers a second monitor's coordinates and 150% DPI synthetically.

The volume slider sets YouTube's own player volume (never the Windows endpoint or the per-app mixer), reads the value back from the page after each change, and stores it as `Volume` in `music.ini`; a launch restores that saved value before playback. If YouTube refuses a scripted player-volume change, the page drives YouTube Music's own volume slider instead. After a playlist switch the player sends Chromium a memory-pressure hint; a hidden pane also reloads its document at a track end or after a minute paused, never mid-track and never while the Brave pane is visible. The reload keeps the same URL, signed-in profile and list queue, and the measured probe went from **586 MB** to **347 MB** across a reload with a simulated long-session heap. The cold-play probe reported **415–582 MB** private bytes for the pane group after its first track advanced (latest final run 473 MB); plan for **600–750 MB** while a video/player session is running, because video quality, browser work and long sessions add memory. The layout probe's Quit path ended at **0 browser processes** before a fresh cold start.

The standalone `EdgeIslandMusic.exe` is retired. Setup stops and removes it (and its Start-menu shortcut) on upgrade; `%LOCALAPPDATA%\EdgeIsland\music` (the Brave profile, cached libraries and `music.ini`) is kept.

## Right-clicking an app icon

Right-clicking an app in the dock opens Edge Island's own menu, drawn with the island's type, colours, hover, spacing and rounded corners rather than a native Win32 popup. It contains only entries it can actually perform:

- **Recent** — up to six destinations from Windows' documented `IApplicationDocumentLists` store for that app's exact AUMID. Windows records these itself; Edge Island does not read browser history.
- **Windows** — up to eight live-window rows (fewer when the menu has to fit a short display). The title switches to that window; the **×** on the row closes that one window with `WM_CLOSE`.
- **Close window** / **Close all windows** — `WM_CLOSE` to each live window, never `TerminateProcess`, so an app keeps the right to show its unsaved-work prompt. If a listed window closes while the menu is open, the menu removes itself rather than offering a dead Close.
- **Keyboard** — Up/Down, Home/End, Enter, Delete (close the selected window) and Escape. Clicking outside or pressing Escape dismisses it. The menu is created with `WS_EX_NOACTIVATE` and never takes the foreground, so the window you right-clicked keeps focus. It is clamped inside the display's work area, so it never runs off an edge; a tall menu sheds window rows first, then recent rows, so the note and **Close all windows** still fit a short or zoomed display.

### What it deliberately does not show

Windows exposes no documented way for a third-party taskbar to read another application's jump list. The custom categories a browser writes — Chrome's **Most visited**, **Recently closed** and its own **Tasks** — live in a private compound-file format under `%APPDATA%\Microsoft\Windows\Recent\CustomDestinations`. Edge Island does not parse that format and does not hook Explorer's taskband, so it cannot reproduce those categories.

Pin and unpin are absent for the same reason. Windows 11 no longer honours the shell `taskbarpin` and `taskbarunpin` verbs for third-party callers: on the verification machine `ShellExecuteEx("taskbarpin")` returned success but merely ran the app, and no pin appeared. `Windows.UI.Shell.TaskbarManager` only lets an app request a pin for **itself**. The routes that remain are unsupported — writing Explorer's private `Taskband` binary blob, or automating Explorer's own taskbar menu — and this project does neither. The menu states **“Windows doesn't expose pinning or app tasks to other apps.”** instead of showing an entry that does nothing. The favourite star on individual jump-list entries is out of scope for the same reason. Pin and unpin still work normally from Windows' own menu and survive an Explorer restart because they are Explorer's real pins; Edge Island simply cannot perform them.

## The notification button

- **Left-click** the dock's bell, or the clock: Windows' own notification centre. Edge Island sends **Win+A** on Windows 10 (Action Center) or **Win+N** on Windows 11 (Notification Center), waits for the shell's flyout to own the foreground, and falls back to `ms-actioncenter:` if the key was refused. If the centre is already open, the same click closes it. If both routes are refused, Edge Island posts a notice saying so rather than pretending it opened.
- **Right-click** the bell or the clock: one small menu holding **Island settings**, **Quick controls**, **Music**, **Edge Island notifications**, **Windows notification settings** and **Exit Edge Island**. **Music** opens the island's player page; there is no separate player window.
- **Right-click the tray icon** opens the same menu, which is Exit's second home.
- **Hit-testing** uses the point Windows reports with the right-click — `WM_CONTEXTMENU`'s screen coordinates, converted to the dock's client space — so a real click resolves to the button the pointer is over. Version 1.3.6 compared those screen coordinates against client-space rectangles, which made every real right-click resolve to nothing; 1.3.7 converts the point first, 1.4.0 keeps that conversion untouched, and the harness checks it.
- **Shift-click** the bell: Edge Island's own Notices page.
- **The island and the dock surface have no context menu.** Right-clicking the island, its bars, or an empty part of the dock now raises nothing at all. Right-click an app icon for that app's menu, or the bell/clock for the menu above. Nothing from the old island menu was dropped; the four commands moved there.
- The **bell tab inside the island** still opens Edge Island's Notices page, and clicking a notification banner still opens that notification. The click-to-open behaviour that the Notices card relies on is unchanged.

## Notifications, plainly

**Edge Island no longer asks for a package identity, and notification reading needs no administrator rights.** On a normal per-user install, Windows exposes no documented notification-read API to an unpackaged application, and the old `UserNotificationListener` route still returns `0x800B0109` without a trusted package identity. This release reads the current user's toast store (`%LOCALAPPDATA%\Microsoft\Windows\Notifications\wpndatabase.db`) through Windows' own `winsqlite3.dll`, converts each new toast's payload into the Notices card, and never requests notification access.

That database is an internal Windows schema, not a public compatibility contract. It is working and verified on this Windows build (Windows 11, `winsqlite3.dll` 3.53.4), but a future Windows update could change the schema. If the database or library is unavailable, the Notices card says **Notification database unavailable** instead of silently pretending to work. A future trusted signed build could use the public listener again.

Windows never exposes a notification's inline buttons or reply arguments through the toast store either. Edge Island resolves a safe launch target from the text (URL, existing file/folder, or the owning app's AUMID) and does not invent buttons.

## Suppressing Windows' own toast banners

The setting **Don't show Windows toasts** is off by default. When it is on, Edge Island still reads every new toast first, so nothing is lost from the Notices card. For each new toast whose app is not in the allow list, it uses the documented WinRT APIs:

```text
ToastNotificationManager.CreateToastNotifier(appId).Hide(toast)
ToastNotificationManager.History.Remove(tag, group, appId)
```

The first call attempts to hide the active banner; the second removes the notification from Windows' history. `Hide` only succeeds for a toast Windows has actually shown and Microsoft says it should be called while the app is in the foreground, so Edge Island may not be allowed to hide another app's banner. When the screen is locked or Windows is hiding banners it fails cleanly and the panel says **history removed, banner not active**. This is a **post-hoc dismissal**, not a pre-display filter. Windows 10/11 does not expose a documented per-app "do not draw this toast but still deliver it" API to unpackaged apps. A toast can therefore be visible before Edge Island's database poll notices it; polling is every 250 ms. The age and API time are measured and shown in the panel status as **On · banner hidden and history removed N ms after arrival (M ms in the API)** when both calls succeed, or as one of the explicit refused states when they do not. In testing, `History.Remove` deleted the matching `Notification` row from the toast database. An app with no tag or group cannot be targeted by either call; Edge Island reports **On · dismissal was refused** rather than claiming success.

On the verification machine the desktop session was locked, so banner lifetime and visible flash were not measured; only the arrival age, the API duration and the database-row deletion were. Do not read the toggle as a guarantee that no banner can be painted.

The poller starts with Edge Island. Notifications that arrive while the app is not running stay in Windows' history but are not backfilled into the Notices card on the next launch.

The settings panel reads **`SHQueryUserNotificationState`** every poll and states when Windows itself is hiding banners: **Windows Do Not Disturb is on**, **the screen is locked**, **a full-screen app is hiding banners**, or **presentation mode is hiding banners**. In those states Edge Island does not claim to have suppressed anything and does not fight the OS.

The allow list stores exact AUMIDs under `[Notifications]` in `settings.ini`; it is not a prefix match. The **Allowed apps** menu lists apps that have actually produced a notification on this account.

## Permissions

- **No administrator rights** are needed to install, upgrade, run or uninstall Edge Island.
- **Notifications** are read from the current user's own toast database, not through a package identity or notification-listener permission. No root certificate or trusted package is installed.
- **Camera and microphone** are used only when you choose **Check camera**, **Test speaker** or the microphone meter.
- **Network access** is used for the optional weather widget (Open-Meteo) and for album artwork supplied by the active media session.
- **Screen capture and recording** read the selected display and system audio locally. Files are written only to your chosen Screenshots and Capture folders.

## What is in the release

| File | Contents |
| --- | --- |
| `EdgeIsland-1.5.2-win64.zip` | **`EdgeIslandSetup.exe`** only. This is the complete per-user installer. |
| `EdgeIsland-1.5.2-source.zip` | Source, tests, package assets, build scripts, LICENSE and this README. |
| `SHA256SUMS.txt` | SHA-256 of both release archives. |

The app reports its version in **Island settings** (next to the title) and in the tray icon tooltip: **Edge Island 1.5.2**. Setup and the app executable report **1.5.2** in their Windows file properties.

## Build from source

Requirements:

- Windows 10 2004 or later, x64.
- Visual Studio 2022 (or newer) with the **Desktop development with C++** workload.
- A Windows 10/11 SDK.
- PowerShell 5.1 or later.

From a source checkout:

```bat
build.cmd
```

This produces **`bin\EdgeIsland.exe`**. The app is compiled with **`/MT`**, so it has no Visual C++ redistributable dependency. It also builds **`bin\NotificationAccess.exe`**, which is retained only for the local full-MSIX experiment in `package.cmd`; the distributed setup does not install it.

Then build the one-step installer:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File desktop-setup.ps1
```

This embeds the app and artwork into **`bin\EdgeIslandSetup.exe`**. It does not create, sign or install an identity package.

To build the release archives and `SHA256SUMS.txt` from the finished binaries:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File release.ps1
```

`release.ps1` builds the app and installer first, so the hashes always describe the files that are actually shipped.

The source archive includes `tests/`, including the harness. The full MSIX packaging path in **`package.cmd`** is for local testing only; the distributed installer is the plain per-user setup.

### Tests

The harness includes the production `main.cpp`, so its settings, layout and menu-placement checks run against the real code. The harness runs on a private desktop and skips secondary-display tests on single-display systems. The earlier README's **341** was the two-display count before this page pass; no check was renamed, lost or silently failing. Measured on the verification machine, the 1.3.4 tree's harness reports **252**; the 1.3.5–1.3.7 work adds **48** checks: menu placement at all four work-area edges and the height budget, eleven keyboard mappings and hook pass-through cases, ten right-click routing cases that prove the island menu is unreachable, the bell menu's six commands across eight rows, seven command-mapping cases for those rows, and eight cases for the screen-to-client conversion of a real context-menu point, including a valid negative coordinate on a left-hand monitor. Version 1.4.0 adds the player checks: the Music page keeps its slot, globe icon and order; the player's transport, shuffle/repeat, volume, Sync, pane and per-origin sign-in controls and five roller rows are hit-testable in the real 400×376 card inside the 416 px island; the cover and bell paths select the same page; selecting it no longer samples network stats; source assertions prove the old network name, connection text and speeds are gone; a secondary dock window's close still exits instead of being ignored; a dock-only cover entry falls back to the primary island's one player page; and the player's fixed and playlist-row action ids stay clear of the toast menu ids. The first-run pass adds the signed-out card, in-progress state, signed-in-not-read state, unproven-session state, cancelled-sign-in persistence, one-start cold path and source checks for the hidden-pane media warm-up. The piece-4 pass adds two checks that a no-link notice stays in the list and explains itself, two checks that its banner does the same, the player hint's width fit, and the clickable top-strip hit target. It also repaints a visible floating panel on the shared card pulse only while feedback is live or expiring, so a failed quick-control action's one-line message expires instead of staying painted. The piece-5 pass adds 32 checks for the real-build OS gates: fake-10 rounded-corner/power/tray/shortcut branches, fake-11 22621/22631/26100 branches, the Controls paint, the launcher's DWM-vs-region path and the shell-route wiring. The piece-3 pass adds the right-first anchor math, left and below fallbacks, drag clamping, full-work-area manual height, a secondary-monitor origin, 150% DPI scaling, the single-control island-owned strip and foreground raise, the UI-thread strip creation, the restart settle/reset, the fail-closed hidden-island show, the already-visible warm-up guard, and the **power control**'s visibility and action. The **221** figure in the 1.3.4 notes did not match the harness that was actually shipped: that tests folder already contained 31 more assertions than the note claimed, and none were removed. The 1.5.1 pass adds 20 checks for the Music page's bounded check states, its visible **Check again** / **Sign in** / **Open browser** actions, and the volume-settle path. The 1.5.2 pass adds ten checks that the page timer consumes only published pane state, that show/hide is serviced by the poller, that pane window calls are asynchronous and skipped while the browser is hung, that a failed show is published as hidden, that an ensurePane exit cannot overwrite a fresh show or hide, that a briefly stalled pane gets a grace period, and that a background start hides Chromium's window before it reads the page. The executable reports the count for the current display configuration.

```bat
build.cmd
tests\build_harness.cmd
work\guard_harness.exe
work\island_harness8.exe
```

The guard harness uses fixture taskbars and the real helper protocol to test takeover, restart and restoration without changing Explorer. It also checks tray artwork, invalid guard startup and the duplicate-instance entry point. The application harness covers the following areas.

- notification delivery while suppression is active (payload retention),
- per-app allow-list decisions and exact AUMID matching,
- the master toggle's default, persistence, and reload behavior,
- the OS-refuses case (Windows hiding banners or locking the screen),
- payload parsing, app labels, settings label fit, and status honesty,
- app-menu placement inside the work area and its keyboard mapping,
- right-click routing: app icons open the app menu, the bell and clock open the small menu, and the island, its bars and empty dock space raise nothing,
- the bell menu's four moved island commands, notices, settings and Exit.

The source archive ships `tests/island_harness.cpp` and `tests/build_harness.cmd`; the binary is not shipped.

## Troubleshooting

**Setup shows “Windows protected your PC”.** Use **More info → Run anyway**, or unblock the downloaded file in its Properties. The build is not commercially signed.

**Setup fails.** The error dialog names the failed step. Setup also writes a timestamped log to **`%TEMP%\EdgeIslandSetup.log`**. Check that `%LOCALAPPDATA%\Programs` is writable and that no other copy of Edge Island is running from the same install folder. Setup never leaves a half-installed folder: it stages the complete install first and restores the previous copy if the swap fails.

**The app starts but there is no dock or island.** Right-click the tray icon and choose **Island settings**; make sure **Replace Windows taskbar** is on. If the Windows taskbar is still visible, another shell replacement may be running. Exit it and start Edge Island again.

**The Windows taskbar is missing after Edge Island exits.** If the app and its helper were killed together, restart **explorer.exe** from Task Manager or sign out and back in. Normal exit restores only taskbars hidden by that instance.

**No notifications appear in Notices.** The panel reports **Notification database unavailable** if `winsqlite3.dll` or `wpndatabase.db` cannot be opened. This would also happen on a future Windows build that changes the internal toast schema; the rest of Edge Island is unaffected. The app does not need notification-listener permission.

**A Windows toast pops even when “Don't show Windows toasts” is on.** That app is in the allow list, or Windows is hiding banners anyway (Do Not Disturb, lock screen, full-screen app), or the toast has no tag/group for `History.Remove`. The panel status names the case. This is a post-hoc dismissal; a brief flash is possible.

**Pin to taskbar is missing from the app menu.** Windows 11 no longer lets a third-party program pin or unpin another app: the shell pin verbs are gone, `TaskbarManager` only pins the calling app, and the remaining route edits Explorer's private taskband store. Edge Island shows an honest note instead of an entry that does nothing. Pin and unpin normally from Windows' own taskbar menu.

**The notification centre does not open.** Edge Island tries **Win+A** on Windows 10 or **Win+N** on Windows 11, then `ms-actioncenter:`. If both are refused (a keyboard filter, a shell policy or a broken `ShellExperienceHost`), it posts a notice saying so. Check that the shortcut works from the keyboard, then open **Windows notification settings** from the bell's right-click menu.

**Edge Island does not start on Windows N.** Install the Media Feature Pack. The executable imports the system Media Foundation components (`MFPlat.dll`, `MFReadWrite.dll` and `MF.dll`) and does not bundle a media runtime; Windows loads imports before the app starts.

**The brightness slider says “No control”.** The selected display exposes neither the internal-panel brightness API nor DDC/CI. Check the monitor's own menu for a DDC/CI switch; Edge Island will not redirect the change to another display.

**A recording has no sound.** Recording captures the current default output device. Switch the default output to the device that is actually playing, then record again.

## Known limitations

- **Windows 10 is runtime-gated, not hardware-tested in this release.** The
  build was verified on Windows 11 build 26300; Windows 10 branches were
  exercised with the test-only fake-OS harness. A real Windows 10 smoke test
  is still recommended.
- **A Windows 10 taskbar moved to the top or side** is hidden, but the Edge
  Island dock stays at the bottom. The island is always top-centre.
- **Windows N editions** need the Media Feature Pack before Edge Island can
  start; Media Foundation is a hard import, and the app cannot run without it.
- **The Brave video pane is off by default** and is not shown during ordinary
  listening. It opens on demand for sign-in, playlist editing or browser work.
  Expect roughly 600–750 MB while a video/player session is running; hidden
  audio-only sessions can be lower.
- **Ad-free playback is best effort.** It relies on the Brave profile's own
  ad-block lists. Edge Island does not add a second blocker and cannot
  guarantee that every ad or sponsor segment is removed.
- **Notifications** read Windows' internal toast database. A future Windows
  update can change that schema; a missing database is reported instead of
  pretending to work. Toast suppression is post-hoc.
- **Windows 11 does not expose third-party taskbar pinning**, so the app menu
  does not offer Pin/Unpin.
- **The release is not commercially code-signed**, so Windows may show
  **Windows protected your PC** on first run.

## Report a problem

Open an issue at **https://github.com/Nadith12/edge-island/issues**. Include:

- the Edge Island version shown in **Island settings** or the tray tooltip;
- your Windows edition and build (`winver`);
- whether Brave is installed and whether the problem happens with the pane
  hidden or visible;
- the exact steps, and a screenshot if it is a visual problem.

The setup log, if setup itself failed, is at **`%TEMP%\EdgeIslandSetup.log`**.
Do not paste account passwords, cookies or access tokens into an issue.

## License

Edge Island is released under the **MIT License**. See [LICENSE](LICENSE).

## Source layout

- `src/` — the app (`main.cpp`, dock, island, cards, content, clipboard, capture, text and system integration). `src/toasts.cpp` is the toast database reader and suppression filter; `src/appmenu.cpp` is the styled right-click app menu and the notification-centre route. `src/music/` is the music engine and the Music-page player module; it is compiled into `EdgeIsland.exe`.
- `tests/` — the 480-check harness with a second display (449 with one display) and its build script.
- `package/` — legacy `NotificationAccess.cpp`, sparse identity manifest and artwork (not used by the distributed setup).
- `build.cmd` — app and legacy notification-helper build.
- `desktop-setup.ps1` — one-step per-user setup build.
- `package.cmd` — full MSIX build for local testing only.
- `release.ps1` — app-only and source release archives plus checksums.
- `docs/` — README screenshots, the music stage notes and `audit.md` (the full product/file/state/dependency audit with the known limitations and open decisions).

Edge Island is a local Windows utility; it has no installer service, background updater or telemetry.
