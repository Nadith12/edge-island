# Edge Island

Edge Island is a Windows shell replacement that turns the taskbar into a rounded island at the top of the screen and a compact dock at the bottom. It brings media playback, notifications, network status, clipboard history, a file shelf, widgets, display and audio controls, and screen capture together in one place.

![Edge Island settings](docs/edge-island-settings.png)

## Supported Windows

- **Windows 10 version 2004 (build 19041) or later**, and **Windows 11**.
- **x64 only.** There is no 32-bit or ARM64 build.
- Windows **N** editions need the [Media Feature Pack](https://support.microsoft.com/windows/media-feature-pack-for-windows-10-n-editions) before starting Edge Island. The executable imports the Windows Media Foundation libraries (`MFPlat.dll`, `MFReadWrite.dll` and `MF.dll`), which the N editions omit.

## Install

1. Download **`EdgeIsland-1.3.4-win64.zip`** from the release.
2. Extract **`EdgeIslandSetup.exe`** anywhere and run it.
3. Edge Island opens on the taskbar. That is the whole install.

The zip contains only the setup executable. Setup carries the app and all artwork inside itself. It installs for the current Windows account under **`%LOCALAPPDATA%\Programs\Edge Island`**, creates an **Edge Island** shortcut on the desktop, and starts the app.

There is **no administrator prompt**, no notification identity package, no Visual C++ redistributable to download, no PATH change and no manual DLL copy. The executable is linked against the static C++ runtime (`/MT`); its imports are Windows system DLLs only.

Windows may show **“Windows protected your PC”** because this community build is not signed by a commercial certificate authority. Choose **More info → Run anyway**, or use the **Unblock** checkbox in the file's Properties before running it.

### Upgrade

Download the newer release, run its **`EdgeIslandSetup.exe`**, and let it replace the installed copy. Setup stops the running copy, stages the complete new installation next to it, swaps it into place, removes any legacy notification identity from 1.3.3 or earlier, and starts the new version. Settings live in **`%LOCALAPPDATA%\EdgeIsland\settings.ini`** and survive upgrades.

### Uninstall

Run **`EdgeIslandSetup.exe --uninstall`** (the same setup executable). It stops Edge Island, removes any legacy Edge Island notification identity, removes the desktop shortcut, removes the per-user startup entry and deletes the installed folder. It does not need administrator rights. It leaves saved settings in **`%LOCALAPPDATA%\EdgeIsland`**; delete that folder if you also want to erase settings.

If the setup executable is already gone, re-download it and run `--uninstall`; deleting the install folder by hand does not remove an old 1.3.3 identity. Otherwise turn off **Start at sign-in**, delete the **Edge Island** desktop shortcut, and delete **`%LOCALAPPDATA%\Programs\Edge Island`**. Delete **`%LOCALAPPDATA%\EdgeIsland`** too if you also want to erase saved settings and clipboard/shelf history.

## Optional features

Open **Island settings** from the island's gear button, the dock's right-click menu, or the tray icon.

| Feature | Where to turn it on | What it does |
| --- | --- | --- |
| Island opens on hover | **Island settings → Top-center hover** (on by default) | Opens the top island when the pointer reaches the top centre. Turn it off if you only want the click/touch gesture. |
| Island on all displays | **Island settings → Top island on all displays** | Gives every display its own independently opening island. Off by default. |
| Per-display brightness | **Controls** tab → brightness slider | Changes the display that owns the open island, the settings panel or the quick-controls panel. |
| Replace the Windows taskbar | **Island settings → Replace Windows taskbar** (on by default) | Hides the Windows taskbar and draws Edge Island's dock on every display. The helper restores the Windows taskbar if Edge Island closes or crashes. |
| Start at sign-in | **Island settings → Start at sign-in** | Adds or removes the current user's startup entry. |
| 24-hour clock | **Island settings → 24-hour clock** | Switches the dock clock and date. |
| Dock magnification | **Island settings → Magnify dock icons** | Magnifies dock icons around the pointer. |
| Windows toast cleanup (best effort) | **Island settings → Don't show Windows toasts** (off by default) | Edge Island reads the toast, attempts to hide the active banner with `ToastNotifier.Hide`, and removes it from Windows' history with `History.Remove`. The notification still appears in Edge Island's Notices card; use **Allowed apps → Choose** to let a chosen app keep its own banner. This is a post-hoc dismissal, not a pre-display filter, and cross-app hiding is not guaranteed. |

### Notifications, plainly

**Edge Island no longer asks for a package identity, and notification reading needs no administrator rights.** On a normal per-user install, Windows exposes no documented notification-read API to an unpackaged application, and the old `UserNotificationListener` route still returns `0x800B0109` without a trusted package identity. This release reads the current user's toast store (`%LOCALAPPDATA%\Microsoft\Windows\Notifications\wpndatabase.db`) through Windows' own `winsqlite3.dll`, converts each new toast's payload into the Notices card, and never requests notification access.

That database is an internal Windows schema, not a public compatibility contract. It is working and verified on this Windows build (Windows 11, `winsqlite3.dll` 3.53.4), but a future Windows update could change the schema. If the database or library is unavailable, the Notices card says **Notification database unavailable** instead of silently pretending to work. A future trusted signed build could use the public listener again.

Windows never exposes a notification's inline buttons or reply arguments through the toast store either. Edge Island resolves a safe launch target from the text (URL, existing file/folder, or the owning app's AUMID) and does not invent buttons.

### Suppressing Windows' own toast banners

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
| `EdgeIsland-1.3.4-win64.zip` | **`EdgeIslandSetup.exe`** only. This is the complete per-user installer. |
| `EdgeIsland-1.3.4-source.zip` | Source, tests, package assets, build scripts and this README. |
| `SHA256SUMS.txt` | SHA-256 of both release archives. |

The app reports its version in **Island settings** (next to the title) and in the tray icon tooltip: **Edge Island 1.3.4**. Setup reports **1.3.4** in its file properties.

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

The harness includes the production `main.cpp`, so its settings and layout checks run against the real code. It has **221 checks**. The 1.3.3 tree contained **189** checks. The previously mentioned **220** was not produced by any harness in this repository: the extra 31 assertions were never present in the source tree, and none were removed. This change adds **32** new notification/suppression assertions, giving **189 + 32 = 221**:

```bat
tests\build_harness.cmd
work\island_harness8.exe
```

It reports **221 checks passed, 0 failed** on this machine. The harness covers:

- notification delivery while suppression is active (payload retention),
- per-app allow-list decisions and exact AUMID matching,
- the master toggle's default, persistence, and reload behavior,
- the OS-refuses case (Windows hiding banners or locking the screen),
- payload parsing, app labels, settings label fit, and status honesty.

The source archive ships `tests/island_harness.cpp` and `tests/build_harness.cmd`; the binary is not shipped.

## Troubleshooting

**Setup shows “Windows protected your PC”.** Use **More info → Run anyway**, or unblock the downloaded file in its Properties. The build is not commercially signed.

**Setup fails.** The error dialog names the failed step. Setup also writes a timestamped log to **`%TEMP%\EdgeIslandSetup.log`**. Check that `%LOCALAPPDATA%\Programs` is writable and that no other copy of Edge Island is running from the same install folder. Setup never leaves a half-installed folder: it stages the complete install first and restores the previous copy if the swap fails.

**The app starts but there is no dock or island.** Right-click the tray icon and choose **Island settings**; make sure **Replace Windows taskbar** is on. If the Windows taskbar is still visible, another shell replacement may be running. Exit it and start Edge Island again.

**The Windows taskbar is missing after Edge Island exits.** Start Edge Island again; its helper restores the Windows taskbar when the app exits normally. If the helper was also killed, sign out and back in, or restart **explorer.exe** from Task Manager.

**No notifications appear in Notices.** The panel reports **Notification database unavailable** if `winsqlite3.dll` or `wpndatabase.db` cannot be opened. This would also happen on a future Windows build that changes the internal toast schema; the rest of Edge Island is unaffected. The app does not need notification-listener permission.

**A Windows toast pops even when “Don't show Windows toasts” is on.** That app is in the allow list, or Windows is hiding banners anyway (Do Not Disturb, lock screen, full-screen app), or the toast has no tag/group for `History.Remove`. The panel status names the case. This is a post-hoc dismissal; a brief flash is possible.

**Edge Island does not start on Windows N.** Install the Media Feature Pack. The executable imports the system Media Foundation components (`MFPlat.dll`, `MFReadWrite.dll` and `MF.dll`) and does not bundle a media runtime; Windows loads imports before the app starts.

**The brightness slider says “No control”.** The selected display exposes neither the internal-panel brightness API nor DDC/CI. Check the monitor's own menu for a DDC/CI switch; Edge Island will not redirect the change to another display.

**A recording has no sound.** Recording captures the current default output device. Switch the default output to the device that is actually playing, then record again.

## Source layout

- `src/` — the app (`main.cpp`, dock, island, cards, content, clipboard, capture, text and system integration). `src/toasts.cpp` is the toast database reader and suppression filter.
- `tests/` — the 221-check harness and its build script.
- `package/` — legacy `NotificationAccess.cpp`, sparse identity manifest and artwork (not used by the distributed setup).
- `build.cmd` — app and legacy notification-helper build.
- `desktop-setup.ps1` — one-step per-user setup build.
- `package.cmd` — full MSIX build for local testing only.
- `release.ps1` — app-only and source release archives plus checksums.
- `docs/` — README screenshots.

Edge Island is a local Windows utility; it has no installer service, background updater or telemetry.
