# Edge Island 1.5.0

Edge Island is a Windows shell replacement: a rounded island at the top of the
screen and a compact dock at the bottom. It brings media playback, notifications,
a Music page, clipboard history, a file shelf, widgets, display and audio
controls, screen capture and a Windows-style app menu together in one place.

This is the first public release of the merged 1.5.0 code. It includes the
work from pieces 1–5: the music player is the island's Music page, the Brave
panel is anchored to the island, and the Windows 10/11 shell behavior is gated
on the real kernel build.

## Requirements

- Windows 10 version 2004 (build 19041) or later, x64, or Windows 11.
- **Brave must already be installed** for the Music page. Edge Island never
  bundles or downloads a browser; without Brave the page shows **Get Brave**.
- Windows **N** editions need the **Media Feature Pack** before Edge Island can
  start. **Edge Island cannot start without it.** Media Foundation
  (`MFPlat.dll`, `MFReadWrite.dll`, `MF.dll`) is a hard import; Windows reports
  the missing DLL before the app starts.
- There is no 32-bit or ARM64 build.

Windows 10 support is runtime-gated, but this release was verified on Windows 11
build 26300 with the Windows 10 branches exercised by the test-only fake-OS
harness. A real Windows 10 hardware/VM smoke test is still recommended.

## Install

1. Download `EdgeIsland-1.5.0-win64.zip`.
2. Extract `EdgeIslandSetup.exe` and run it. The zip contains only the installer.
3. Setup installs for the current Windows account under
   `%LOCALAPPDATA%\Programs\Edge Island`, creates a desktop shortcut and starts
   the app. No administrator prompt is needed.

The build is not commercially signed, so Windows may show **Windows protected
your PC**. Choose **More info → Run anyway**, or unblock the file in Properties.

## First run and sign-in

Move the pointer to the top centre, or click the quiet strip, to open the
island. The dock's bell opens Windows' notification centre; **Shift-click** it
for Edge Island's own Notices. Right-click the bell, clock or tray icon for
**Island settings**, **Quick controls**, **Music**, notices and **Exit**.

Open the **Music** page from the globe tab, the dock cover tile or the
bell/clock **Music** row. On first use choose **Sign in to YouTube Music**; the
Brave panel opens for you to enter your own credentials. YouTube and YouTube
Music are separate origins, so sign in to each one you want. Close the panel
and choose **Sync** to read the libraries. The panel is not shown during
ordinary listening; open it on demand for sign-in, playlist editing or browser
work.

Plan for roughly **600–750 MB** of private memory while a video/player session
is running. Hidden audio-only sessions measured lower (415–582 MB); long
sessions, video quality and browser work can use more.

Settings live in `%LOCALAPPDATA%\EdgeIsland\settings.ini`. The Brave profile,
cached libraries and `music.ini` live in `%LOCALAPPDATA%\EdgeIsland\music`.

## Uninstall

Run `EdgeIslandSetup.exe --uninstall`. It stops the app, removes the desktop
shortcut, startup entry and installed folder, and leaves saved settings and the
Brave profile in `%LOCALAPPDATA%\EdgeIsland` for a future reinstall. Delete that
folder too if you want to erase them.

## What changed since 1.3.3

- The island/dock now has the full items 1–12 work: the top island, dock,
  notifications, clipboard, shelf, widgets, capture, settings/panel, app menu,
  display controls and the related failure messages.
- The YouTube Music player is merged into the app as the island's **Music**
  page in the existing `0xe774` tab slot. The standalone `EdgeIslandMusic.exe`
  is retired. The page has transport, shuffle/repeat, YouTube volume, now
  playing, Sync, both libraries and per-origin sign-in.
- The Brave panel is a single island-owned, hidden-during-playback tool window
  with its own small caption strip. It remembers its geometry and keeps
  playback alive across island/app restarts; **Quit browser** frees it.
- Windows 10 and Windows 11 are gated on the real build: Win+A vs Win+N,
  Action Center vs Notification Center classes, classic vs XAML tray overflow,
  Windows 11-only power modes and DWM corners with a Windows 10 region
  fallback, plus the matching tests.
- The audit fixes from pieces 4–5 close silent dead ends: feedback for failed
  actions, notice targets, shelf copy, transport, sign-in/taskbar/startup
  failures, app launches, settings writes, tray errors and the notification
  centre route.

## Known limitations

- The **Brave video pane is off by default** and is not drawn during ordinary
  listening; open it on demand. Ad-free playback is best effort: removal relies
  on Brave's own ad-block lists, Edge Island does not add a second blocker, and
  not every ad/sponsor segment is guaranteed to be removed.
- Windows 10 was simulated, not run on hardware in this release.
- A Windows 10 taskbar moved to the top or side is hidden, but the dock stays
  at the bottom; the island is always top-centre.
- Windows N editions need the Media Feature Pack; Edge Island cannot start
  without it. This is a hard import, not an in-app download.
- Windows 11 does not expose third-party taskbar pinning, so Pin/Unpin is not
  offered.
- Notifications read Windows' internal toast database; a future Windows update
  can change the schema. Toast suppression is post-hoc, not a pre-display
  filter.
- The build is not commercially code-signed.

## Report a problem

Open an issue at <https://github.com/Nadith12/edge-island/issues> with the
version shown in Island settings/tray, your Windows edition and build, whether
Brave is installed, the exact steps and a screenshot if visual. Do not post
passwords, cookies or tokens.

## License

MIT. See `LICENSE`.
