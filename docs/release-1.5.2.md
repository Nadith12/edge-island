# Edge Island 1.5.2

Edge Island is a Windows shell replacement: a rounded island at the top of the
screen and a compact dock at the bottom. It brings media playback, notifications,
a Music page, clipboard history, a file shelf, widgets, display and audio
controls, screen capture and a Windows-style app menu together in one place.

This is a patch release for the **Music** page. It removes the last way that a
slow or unresponsive browser could freeze the island when the page was opened,
and a background check no longer puts a browser window on screen.

## Requirements

- Windows 10 version 2004 (build 19041) or later, x64, or Windows 11.
- **Brave must already be installed** for the Music page. Edge Island never
  bundles or downloads a browser; without Brave the page shows **Get Brave**.
- Windows **N** editions need the **Media Feature Pack** before Edge Island can
  start. Media Foundation (`MFPlat.dll`, `MFReadWrite.dll`, `MF.dll`) is a hard
  import; Windows reports the missing DLL before the app starts.
- There is no 32-bit or ARM64 build.

Windows 10 support is runtime-gated; this release was verified on Windows 11
with the Windows 10 branches exercised by the test-only fake-OS harness.

## Install

1. Download `EdgeIsland-1.5.2-win64.zip`.
2. Extract `EdgeIslandSetup.exe` and run it. The zip contains only the installer.
3. Setup installs for the current Windows account under
   `%LOCALAPPDATA%\Programs\Edge Island`, creates a desktop shortcut and starts
   the app. No administrator prompt is needed.

The build is not commercially signed, so Windows may show **Windows protected
your PC**. Choose **More info → Run anyway**, or unblock the file in Properties.

## Upgrade from 1.5.1

Run the 1.5.2 `EdgeIslandSetup.exe`. Setup stops the running copy, stages and
swaps the new installation, and starts it again. Settings, the Brave profile,
cached libraries and `music.ini` are kept. There is no need to sign in again.

## What changed since 1.5.1

### The Music page cannot be frozen by the browser

The page's one-second timer used to read live pane state, and that read could
show or hide the Brave window. Windows delivers window changes to the thread
that owns the window, so a browser that had stopped answering messages could
hold Edge Island's message loop: on a slower machine the island then showed
**Not responding** and stayed that way until it was killed.

The page now paints only published atomic state. A Show/Hide click is recorded
as a request and applied by the page poller on its own thread. Pane positioning
uses asynchronous window requests, and style changes are skipped while the
browser window is hung. An existing pane that has stopped responding is replaced
on the next explicit start instead of being reused over a dead DevTools socket.
Opening the **Get Brave** page also moved off the island's UI thread.

Verified with a real `Chrome_WidgetWin_1` window that deliberately stopped
pumping messages: attach, show and hide each returned within 16 ms in repeated
runs, with Windows reporting the window as hung.

### A background check opens no browser window

Chromium creates its app window visible. The first Music-page check used to show
that window for the whole DevTools wait, which on a slow first run could be a
blank, unresponsive browser. A background start now parks the window off every
monitor and hides it as soon as the window exists, before the page is read.
Playback still primes the media pipeline when a playlist is actually started.

Verified with a temporary real Brave profile and a 5 ms window watcher: zero
on-screen visible samples during the start, on both a fresh profile and a
reused one with saved window bounds, and the pane was hidden when the check
returned.

### Tests

The harness reports **469 checks passed, 0 failed** in a two-display session
and **438** with one display, normally and under the fake-Windows-10 build.

## Known limitations

- The **Brave video pane is off by default** and is not drawn during ordinary
  listening; open it on demand. Ad-free playback is best effort: removal relies
  on Brave's own ad-block lists, Edge Island does not add a second blocker, and
  not every ad/sponsor segment is guaranteed to be removed.
- A browser that is genuinely broken on a machine (for example blocked before it
  can create a window) still cannot play music. The page now stays responsive,
  reports the failure after its bounded check, and offers **Quit browser**.
- Windows 10 was simulated, not run on hardware in this release.
- A Windows 10 taskbar moved to the top or side is hidden, but the dock stays
  at the bottom; the island is always top-centre.
- Windows N editions need the Media Feature Pack; Edge Island cannot start
  without it.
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
