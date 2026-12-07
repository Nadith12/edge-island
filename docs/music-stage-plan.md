# Edge Island Music — plan after stage 1

Stage 1 is installed and working: tray presence, panel, Brave app-mode pane on
its own profile, play/pause/next/previous, a now-playing line read from the
pane's own player, a merged playlist list read from both sites' library pages,
hide-keeps-playing, close-ends-the-group, and a measured memory report. See
`docs/music-stage-1.md` for the numbers and the verification gaps.

This file is the handover: what is deliberately missing, the order to build it
in, and the decisions that must not be re-litigated.

## Fixed architecture (do not redesign)

- Brave must already be installed. The app detects it, never ships or downloads
  it, never renames or patches it.
- The pane is a Brave app-mode window on `%LOCALAPPDATA%\EdgeIsland\music\brave-profile`.
  Sign-in is Brave's own Google flow. No OAuth client, no API key, no cookie or
  token extraction, no filter engine of our own, Shields stay on.
- Both origins share the one profile and the one window. Never a second browser.
- Session health is identity cookies (SID/HSID/SSID/APISID/SAPISID,
  `__Secure-1PSID`/`3PSID`, LOGIN_INFO) or the page's own `ytcfg` — never
  `__Secure-*PSIDTS`/`SIDCC`, which rotate while signed in.
- Hide keeps playback. Close ends the process group. A `beforeunload` prompt
  must never be able to hang the app.
- Memory is a tracked budget: measure at the end of every stage, report the
  number, and never trade stability for it.

## Known design debts from stage 1 (fix before adding features)

1. **DevTools dependency.** Playlists, playback start, transport and now-playing
   all go over the pane's own loopback DevTools socket (`--remote-debugging-port`,
   random port, no auth). This is what keeps the design free of extensions and
   page injection, but it is the most brittle part:
   - selectors (`.next-button`, `#play-pause-button`, `ytmusic-play-button-renderer`)
     can change; keep every script in one place (`runtime.cpp`, `library.cpp`),
     never inline in the UI;
   - the port is open on loopback while the pane runs. Consider
     `--remote-debugging-pipe` (no listening socket) as a stage-2 hardening, or
     bind the socket to a per-session random port and document it.
2. **Playlist sync cost.** Each sync opens a background page and loads two
   library pages (~1 renderer, a few seconds). Stage 2 should cache per-origin
   results with a timestamp and only re-read the origin that failed, and should
   read the playlist count as well as the title.
3. **Now-playing has no artwork.** The pane's `mediaSession.metadata.artwork`
   has URLs; stage 2 can fetch the smallest one through the pane and draw it in
   the panel's 72 px tile, cached per track.
4. **Track title on the YouTube origin.** On `www.youtube.com` the media session
   title is the video title, which is right, but the artist field is often
   empty; use the channel name from the player's `getVideoData()` as a fallback.

## Stage 2 — the memory gap (done, see `music-stage-2.md`)

The GPU process was 231–473 MB of the 827–871 MB. `--disable-gpu` (default, with
`GpuAccel=1` as the escape hatch), `--renderer-process-limit=2` and a small
set of overhead-feature switches bring it to 458 MB at 1080p and 382 MB with the
video pane closed, with 0 dropped frames in 259–274.

Rejected with numbers, do not re-try without new evidence:
`--enable-low-end-device-mode` (GPU process grew), video-quality caps (no saving;
GPU growth tracked session time, not stream size), and
`--disable-accelerated-video-decode` (above the band, same CPU cost).

The open item from this stage is CPU: software decode costs 22% of a core while
hidden against 7.8% with hardware rendering. If that ever needs fixing, the
right move is to decode the audio-only stream (see stage 3, item 1) rather than
to give the memory back.

Stage 3 (see `music-stage-3.md`) did the dock wiring, recorded that the pane
remembers its geometry, and settled DRM: this Brave has no Widevine CDM, so
protected video cannot play in the pane at all (ClearKey EME works).

Everything below was the original stage 2 list and is still worth doing:

## Stage 2b — make it feel finished with a real account

1. Verify against Nadith's own account: both libraries listed, a playlist that
   exists on both sites merged once and tagged *Both*, private playlists visible
   after a full quit and restart (this is the acceptance item carried over from
   the research stage).
2. Playlist covers and counts; a search field over the merged list.
3. Queue: show the pane's current queue (`navigator.mediaSession` has no queue,
   but YT Music's player exposes one) — read-only in stage 2, editable in stage 3.
4. ~~Dock integration~~ **done in stage 3**: `openMusicPanel()` in
   `src\main.cpp` (bell/clock Music row at line 1046, island cover tile at 1104).
   The island's own Music page stays reachable from its Music tab.
5. ~~Remember pane geometry~~ **done in stage 3** (`PaneLeft/Top/Right/Bottom`);
   `StartHidden=1` hides the panel at launch.
6. Measure and decide the window default from the stage-1 table (757 MB at
   1024×720 vs 827 MB at 1280×900) with Nadith's actual listening habits.

## Stage 3 — video pane on demand, and the long tail

1. Video pane optional and **off by default**, loaded only when asked for, and
   its process group released when the window is closed (stage 1 already ends
   the job on close; this stage adds the "not loaded at all" state).
   Related and now the top candidate: play the **audio-only stream** so the
   software decoder has no video to decode. That would take the 22%-of-a-core
   cost away without giving back the 310 MB. It needs the pane to prefer the
   audio adaptation set, which is a player-level change, not a browser switch.
2. Real media keys / SMTC. Chromium registers every browser under the AUMID
   `Chrome`, so the OS session cannot be attributed to this pane. Only adopt it
   if the pane can be verified as the owner (for example by comparing the
   session's title with the pane's own media session for one poll).
3. Ad-block staleness surface: a small "lists last updated N days ago" line and
   a documented recovery. No retry logic of our own — Brave owns the updater.
4. Second profile / account switching, if he wants more than one.
5. Startup at sign-in, and a dock badge that follows the pane's state.

## Stage 4 — packaging

1. Fold the player into `EdgeIslandSetup.exe` (`package\DesktopSetup.cs` embeds
   `EdgeIsland.exe`; it would need to embed a second binary and the Start menu
   entry). Until then `install-music.ps1` is the supported path.
2. `release.ps1` archives: add `src\music\*` (already covered by its
   `git archive HEAD`) and note the new build script in the release notes.
3. Version bump and README section — README is owned elsewhere; do not edit it
   from a music session, send the paragraph instead.

## Verification harness

`EdgeIslandMusic.exe --selftest` (muted) writes
`%LOCALAPPDATA%\EdgeIsland\music\selftest.txt`: empty/idle/playing memory, pane
start time, playback state and position, transport results, hide-keeps-playing,
beforeunload dismissal, close time and leftover processes, and the filter list
version and date. Run it after every stage and paste the numbers into
`docs\music-stage-1.md`'s table (or a per-stage file).

`--probe <url> [--pre <url>] [--wait ms] [--eval <script>]` opens one page in the
pane, evaluates one expression and writes `probe.txt`. Use it before changing a
selector, not after.

Both run the pane with `--mute-audio` and mute the process' Windows audio
session, so no test is ever audible.
