# Edge Island 1.5.1

Edge Island is a Windows shell replacement: a rounded island at the top of the
screen and a compact dock at the bottom. It brings media playback, notifications,
a Music page, clipboard history, a file shelf, widgets, display and audio
controls, screen capture and a Windows-style app menu together in one place.

This is a patch release for the **Music** page. It fixes the page hanging on
**Checking YouTube Music…** while a cold Brave pane starts, gives the sign-in
card controls that are actually painted, and fixes the two independent reasons
a signed-in library could play with no sound.

## Requirements

- Windows 10 version 2004 (build 19041) or later, x64, or Windows 11.
- **Brave must already be installed** for the Music page. Edge Island never
  bundles or downloads a browser; without Brave the page shows **Get Brave**.
- Windows **N** editions need the **Media Feature Pack** before Edge Island can
  start. Media Foundation (`MFPlat.dll`, `MFReadWrite.dll`, `MF.dll`) is a hard
  import; Windows reports the missing DLL before the app starts.
- There is no 32-bit or ARM64 build.

Windows 10 support is runtime-gated; this release was verified on Windows 11
with the Windows 10 branches exercised by the test-only fake-OS harness. A real
Windows 10 hardware/VM smoke test is still recommended.

## Install

1. Download `EdgeIsland-1.5.1-win64.zip`.
2. Extract `EdgeIslandSetup.exe` and run it. The zip contains only the installer.
3. Setup installs for the current Windows account under
   `%LOCALAPPDATA%\Programs\Edge Island`, creates a desktop shortcut and starts
   the app. No administrator prompt is needed.

The build is not commercially signed, so Windows may show **Windows protected
your PC**. Choose **More info → Run anyway**, or unblock the file in Properties.

## Upgrade from 1.5.0

Run the 1.5.1 `EdgeIslandSetup.exe`. Setup stops the running copy, stages and
swaps the new installation, and starts it again. Settings in
`%LOCALAPPDATA%\EdgeIsland\settings.ini` and the Brave profile, cached
libraries and `music.ini` in `%LOCALAPPDATA%\EdgeIsland\music` are kept. There
is no need to sign in again.

## What changed since 1.5.0

### The Music page no longer hangs on a cold start

The page timer could block on the pane operation gate while Brave was still
starting, so the card stayed on **Checking YouTube Music…**. Pane reads now
publish non-blocking snapshots, and a check settles after eight seconds with
visible **Check again**, **Sign in** and **Open browser** controls instead of
a card that describes an action it never painted. Sign-in has a bounded opening
phase with **Cancel**, and cached playlists stay reachable after a signed-out
result.

The card pulse is now armed on every island. Without that, the player page on a
secondary display could stay on **Checking YouTube Music…** indefinitely.

### The Music page is audible again

Playback was running into two separate silences:

- **YouTube Music's own page volume.** The live profile had the site's player
  volume at 4%, so a queue played silently. A saved volume is now applied
  exactly as saved, including a deliberate 0. If no value was ever saved, the
  page adopts its own remembered volume, or 70% when that is 5% or less, and
  saves it; a muted page is unmuted at that volume instead of being left
  silent. Applying a positive volume also unmutes the site player, and the
  page's mute is now read alongside its volume.
- **The pane's Windows audio session.** The session was muted at 0 even though
  Brave was launched without `--mute-audio`, because the unmute ran on a worker
  thread that had never initialized COM, so creating the audio endpoint failed.
  The audio-session code now initializes COM on that worker, balances it, and
  lifts a remembered zero session level when it clears the mute.

Verified against a copy of the signed-in Brave profile and against the live
profile: page volume 70, player unmuted, playback advancing, and the pane's
Windows session at `mute=False volume=1.000` with a measured output peak.

### Tests

The harness reports **459 checks passed, 0 failed** in a two-display session
and **428** with one display, normally and under the fake-Windows-10 build.

## Known limitations

- The **Brave video pane is off by default** and is not drawn during ordinary
  listening; open it on demand. Ad-free playback is best effort: removal relies
  on Brave's own ad-block lists, Edge Island does not add a second blocker, and
  not every ad/sponsor segment is guaranteed to be removed.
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
