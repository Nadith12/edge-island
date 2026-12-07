# Stage 4: both libraries, no accumulation, a pane that is part of the island

His first session with the panel produced three questions. Each one is answered
here with what the player itself reports, not with an opinion.

## 1. YouTube and YouTube Music keep separate libraries

They are not the same list, and the panel was showing only one of them without
saying so.

Measured on his own account, from the player (`EdgeIslandMusic.exe --diag`,
which attaches to the running pane and reads both library pages in the pane's
own profile):

| origin | page it ended on | page says signed in | playlist links | playlists read |
| --- | --- | --- | --- | --- |
| `music.youtube.com` | `/library/playlists` | yes (`LOGGED_IN=true`) | 38 | 19 |
| `www.youtube.com` | `/feed/playlists` | yes (`LOGGED_IN=true`) | 30 | 26 |

The first run of that check is the evidence for what he saw:

| origin | result before the fix | why |
| --- | --- | --- |
| `music.youtube.com` | 19 playlists | rendered normally |
| `www.youtube.com` | **0 playlists, empty title** | the page was in a *minimised* window; YouTube's main site defers its first render while it believes it is hidden, so the read returned an empty document |

That empty read was then reported as "signed in, no playlists" and merged away,
which is why every row said "YouTube Music" and the list looked complete.

Fixes:

* the scrape page is no longer minimised. It is parked past the right edge of
  every monitor and told it has focus (`Emulation.setFocusEmulationEnabled`), so
  both sites render while nobody sees a window.
* a page that never rendered is no longer reported as "signed in, none". Each
  origin now records its final URL, title, signed-in marker, link count and
  playlist count, and the panel shows a row above the list when the YouTube side
  needs attention: **"YouTube is not signed in here"** with a **Sign in** action
  that opens `www.youtube.com` in the pane, or **"YouTube library could not be
  read"** with **Retry**.
* the merged list tags each row: a playlist in both libraries is **Both**, a
  music-only one is **YouTube Music**, a video-only one is **YouTube**.
* playlist titles on the YouTube side come from the title anchor, not the
  thumbnail's aria-label, which said things like "1,886 videos".

His account, after the fix: 27 playlists, 18 in both libraries, 1 music-only
("Liked Music"), 8 video-only (C++ and FreeCAD tutorial series, "Year 11 Math
Methods - Unit 1", "musics in case i forogt"). So the YouTube side was never
empty; the read was.

## 2. The climb across playlists was real, and it was history, not processes

`--bench-switch N` drives the product's own switch path in one pane and samples
after every switch. Same harness, same 12 switches, only the navigation differs
(`EDGEISLAND_MUSIC_NAV=page` reproduces the old one).

Before, `Page.navigate` on every click:

| switch | private | renderer | history | js heap | processes | windows | page targets |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | 298 MB | 192 MB | 1 | 59 MB | 7 | 6 | 1 |
| 3 | 731 MB | 543 MB | 4 | 226 MB | 9 | 6 | 1 |
| 6 | 917 MB | 729 MB | 7 | 330 MB | 9 | 6 | 1 |
| 9 | 1192 MB | 1005 MB | 10 | 514 MB | 9 | 6 | 1 |
| 12 | **1402 MB** | 1209 MB | **13** | 623 MB | 9 | 6 | 1 |

After, an in-place switch (`location.replace`, one worker, newest click wins):

| switch | private | renderer | history | js heap | processes | windows | page targets |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | 328 MB | 218 MB | 1 | 70 MB | 7 | 6 | 1 |
| 3 | 507 MB | 335 MB | 1 | 118 MB | 9 | 6 | 1 |
| 6 | 650 MB | 472 MB | 1 | 160 MB | 9 | 6 | 1 |
| 9 | 517 MB | 342 MB | 1 | 113 MB | 9 | 6 | 1 |
| 12 | **537 MB** | 363 MB | **1** | 161 MB | 9 | 6 | 1 |

The reading: processes, windows and page targets never moved in either run, so
nothing was duplicated. What grew was one renderer holding every document it had
ever loaded: each `Page.navigate` added a history entry and Chromium keeps those
documents alive for a fast back navigation. History went 1 → 13 and the renderer
grew 192 → 1209 MB, which is exactly the curve he described (400 at the start,
900 after some playlists, 400 again after a restart).

With `location.replace` there is no history entry to keep, so there is nothing
to hold: history stays at 1, memory after the first load stays in a 505–650 MB
band with no trend, and the JS heap is collected normally (51–206 MB).

Other fixes in the same area:

* one queue with one pending request: a second click replaces the pending one
  instead of starting a parallel page load, and one pane start at a time (a
  second Show or a second click cannot launch a second browser; the bench
  asserts the pid is unchanged after a second `ensure`, `second_start_same_pid=1`).
* "press play" no longer costs a DevTools round trip after the navigation. A
  document script is installed once (`Page.addScriptToEvaluateOnNewDocument`)
  and presses play when the player appears, then stops for good as soon as
  playback has started, so pausing is never undone. Switch cost went from
  multi-second stalls to 0–1.0 s (median under 300 ms in the table above).
* `maintainSession()` bounds a switch: a page that stops answering DevTools for
  20 s drops the socket, and the next switch reconnects instead of the click
  waiting forever.

## 3. The pane is a surface of the island, not a launched app

Verified from the bench run, by state:

| check | value |
| --- | --- |
| `WS_EX_TOOLWINDOW` set | 1 |
| `WS_EX_APPWINDOW` set | 0 |
| topmost, matching the island | 1 |
| taskbar button | none (a tool window has none, and the style is re-asserted every 4 s by the panel's timer and before every show) |
| Alt+Tab entry | none (same reason) |
| placement | directly under the island, aligned to its left edge and at least as wide; above it when it sits at the bottom of the screen |

Deliberately *not* an owned window: Windows destroys a window together with its
owner, so an island restart would cut the music mid-track. Tool window + the
island's topmost band gives the same taskbar, Alt+Tab and z-order behaviour
without that risk.

## Known limits

* The YouTube read opens one background page per sync (parked off-screen, closed
  at the end). While a sync runs, a Brave taskbar button for that page can appear
  for a few seconds.
* In the signed-out benchmark profile, switching between public videos
  occasionally stalls the DevTools navigation for minutes (worst observed 274 s).
  It has not been reproduced signed in, and `maintainSession()` now bounds it.
* The pane's own window is full-screen on the second monitor because its saved
  rect is; placement under the island only shows when the island is visible and
  the pane is smaller than the screen.

## What to click

* **Sync** (the round arrow, top right): reads both libraries. Afterwards the
  list shows 27 rows, "Both" / "YouTube" / "YouTube Music" per row.
* If the YouTube side is ever unreachable, a row above the list says
  "YouTube is not signed in here" and its **Sign in** opens `www.youtube.com` in
  the pane; sign in there and press Sync.
* Clicking the same playlist twice no longer reloads it; it resumes.
