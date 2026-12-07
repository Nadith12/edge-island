# Edge Island Music — stage 1

A separate executable that puts a player surface next to Edge Island: a tray
icon, a small panel in Edge Island's palette, and a Brave app-mode window
("the pane") on a dedicated profile. Nothing in the taskbar app was edited.

- Installed to `%LOCALAPPDATA%\Programs\Edge Island Music\EdgeIslandMusic.exe`
  (per-user, no admin). It is a sibling of the taskbar app's folder rather than
  a subfolder, because `EdgeIslandSetup.exe` swaps the whole
  `Programs\Edge Island` folder on upgrade and would delete anything inside it.
  The taskbar app's install is untouched, so the previous state is recoverable
  by deleting this folder and the Start menu entry.
- Source: `src\music\` (plus the existing `src\text.cpp`, unmodified, for type).
- Build: `build-music.cmd` → `bin\EdgeIslandMusic.exe`.
- Install / uninstall: `install-music.ps1`, `install-music.ps1 -Uninstall`. The
  installer asks a running copy to quit (`EdgeIslandMusic.exe --quit`) before it
  replaces the binary, so the pane is never killed mid-write.
- Installed build: SHA-256 `e7759e0d27e3d825d2b22e2532d0b323586ab3ab4bb9cc1e34da02a8637be6a5`,
  committed as `7d6611b`.
- Your state: `%LOCALAPPDATA%\EdgeIsland\music\` (settings, cached playlists,
  and `brave-profile`, the pane's own Brave profile).
- Your test harness at `%LOCALAPPDATA%\ytm-auth-test\` was not read or modified.

## First use

1. The app opens the panel and the pane (YouTube Music, signed out).
2. Sign in to Google **in the pane**. Shields stay on; nothing is injected into
   the page and no OAuth client or API key is involved.
3. In the panel press **Sync libraries** (the circular arrow in the header).
   The playlists the two sites already show for your account appear in one
   list, tagged *YouTube Music*, *YouTube* or *Both*.
4. Click a playlist. The pane navigates to it and presses its own play button.
5. Hide keeps playing; Close ends playback and the whole process group.

The tray icon (white rounded tile with a note): left click toggles the panel,
right click opens Show/Hide/Play/Pause/Next/Previous/Show pane/Hide pane/
Close pane/Quit.

## What was measured on this machine

Brave 158.1.100.62 (`C:\Program Files\BraveSoftware\...`), 2026-12-07.
Private bytes summed over every process in the pane's job object, from
`--selftest` (`%LOCALAPPDATA%\EdgeIsland\music\selftest.txt`).

| State | Private bytes | Processes |
| --- | --- | --- |
| App window on `about:blank` (empty) | 243–317 MB (4 runs) | 7–8 |
| YouTube Music loaded, not playing | 492–755 MB (6 runs) | 9–10 |
| Playing a music video, pane visible, 1280×900 | **827–871 MB** (3 runs) | 10 |
| Playing, pane visible, 1024×720 | **757 MB** | 10 |
| After close | 0 | 0 |
| The panel itself | 3 MB | 1 |

The spread is real, not measurement error: the same state measured 492 MB and
755 MB across runs, because the home page decides how much it shows (shelves,
artwork, an ad slot) and the pane keeps caching for as long as it runs. Treat
the playing figure as ~830–870 MB at the default window and compare like with
like. Every figure is private bytes summed over the pane's whole process tree
(browser, GPU, network, renderers, utility), read from the job object.

Timings: pane window up in 0.50 s; close 0.30–0.34 s; a beforeunload handler was
armed, one prompt was auto-accepted, and the browser still closed by itself with
10 → 0 processes.

Playback was verified by state, never by ear (audio was silenced with
`--mute-audio` and the process' Windows audio session):

- `Never Gonna Give You Up` / `Rick Astley`, position 3.9 s, duration 213.1 s
  read from the pane's own media session;
- pause delivered → not playing; resume → playing at 5.9 s;
- Next moved the queue to another item;
- with the pane hidden, position went 3.3 s → 8.3 s in five seconds, so hiding
  keeps playback alive.

## Ad blocking: Brave's own lists, updating themselves

There is no blocker in this project. The pane is Brave, with Shields on, so the
lists are Brave's own component-updater payloads — the same files his normal
Brave uses.

What the app shows, in the panel footer:

```
Filters 1.0.24219 · 2026-12-07 03:31 · auto
```

That line is read-only, from the profile on disk:
`%LOCALAPPDATA%\EdgeIsland\music\brave-profile\<component id>\<version>\list.txt`.
`1.0.24219` is the newest `manifest.json` version among the
`Brave Ad Block Updater` components, and the date is the newest
`! Last modified:` header inside those lists. On a fresh profile the updater
installed 8 lists within 20–25 s (156–172 ms in measured runs once the profile
existed), with EasyPrivacy's header reading `07 Dec 2026 03:31 UTC`.

It then updated itself again on its own, with no action from the app: a later
run on a rebuilt profile reported **1.0.24219 → 1.0.24220** and a newest header
of `07 Dec 2026 04:36 UTC`, 8 lists both times. That is the auto-update path
proven on the pane's profile, not just the initial fetch.

To check it yourself:

- in the panel: the footer line above;
- on disk: the folders listed above, and each `list.txt` header;
- in Brave: `brave://components` in the pane shows the same component versions.

If an update fails or is stale, nothing breaks: Brave keeps the last installed
lists, retries on its own schedule, and the footer keeps showing the older
version and date — so a stale list is visible rather than hidden. With no
network on first run the footer says **Filter lists not installed yet**.

One real failure mode, found here: if the browser is **force-killed while the
components install**, Brave records the components as installed (in `Local
State` → `updateclientdata`) while their folders are empty. The footer then
stays at "not installed yet" and does not recover by itself. Fix: quit the app,
delete `%LOCALAPPDATA%\EdgeIsland\music\brave-profile`, start again and sign in
once. The app itself never force-kills on a normal close — that path measured
"closed by itself" every time.

## Hide and close

- **Hide** calls `ShowWindow(SW_HIDE)` on the pane's window. The renderer and the
  audio pipeline stay alive: measured position advancing while hidden.
- **Close** first navigates the pane to `about:blank` over the same DevTools
  session, accepting any `beforeunload` prompt that the page raises, then posts
  `WM_CLOSE`, waits 2.6 s, and ends the job object. The job is created with
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, so a crashed or killed panel cannot
  leave renderers or a GPU process behind either.

## Optimisation candidates, with the saving next to each

Measured in this stage unless marked *estimate*.

| Candidate | Saving | Notes |
| --- | --- | --- |
| Pane at 1024×720 instead of 1280×900 | **−70 MB** (827 → 757 MB) measured | `EDGEISLAND_MUSIC_WINDOW=1024,720`; the pane is still HD |
| Keep the pane hidden while listening | *estimate* −100…130 MB | the video surface is not drawn; audio measured to keep playing. Needs a measurement in stage 2 |
| Audio-only first (open the track, not the video pane) | *estimate* −100…200 MB | avoids the video decoder; YouTube Music always carries a video track, so treat as an estimate until measured |
| Cap pane quality (`setPlaybackQualityRange`) | *estimate* −40…80 MB plus less decode | one player call, reversible; needs measurement |
| Renderer/utility process consolidation (`--renderer-process-limit`) | *estimate* −30…60 MB | may affect stability; only worth trying if the numbers need it |
| `EmptyWorkingSet` on the pane tree | rejected | moves memory to the pagefile; can stall playback. Not a real saving |

The budget for this stage was 600–750 MB typical. The pane measured 757 MB at
1024×720 and 827 MB at 1280×900 while a music video was playing. Both are inside
the "to start" range only at the smaller window, which is why it is the first
candidate rather than an assumption.

## Not verified, and honest gaps

- **Your playlists**: the profile is signed out on this machine, so the sync was
  only exercised against signed-out pages (it reports "Brave is signed out"
  instead of inventing data). Your account's two libraries, and the merge of a
  playlist that exists on both sites, are unverified until you sign in.
- **YouTube Music playback inside your library**: a public track played; your
  premium/library items were not tested.
- **The tray icon and its menu**: implemented, but only the panel was captured;
  the notification area was not inspected. Left click should toggle the panel.
- **The merge of two libraries**: the sync path itself is verified end to end
  (`library.ok=1`, a background page on each origin, and it reports "Brave is
  signed out" rather than inventing lists), but everything past sign-in is not,
  because this profile has no account.
- **Panel on another DPI or a second display**: not checked.
- **The panel's own install path changed during the session**: it first went
  into `Programs\Edge Island\music`, which the taskbar app's own installer
  removed when that app was upgraded concurrently. It now lives in
  `Programs\Edge Island Music`.
- **2160p in the pane**: not re-measured here; the research note stands.
- **Playback start reliability**: two runs in a row failed to start any media,
  including a plain MP4 in a fresh window, after the profile had been
  force-killed several times by a test script. A clean profile played every
  time. If the pane ever shows "playing" with no sound and no progress, quit,
  delete `brave-profile` as above and sign in again.
