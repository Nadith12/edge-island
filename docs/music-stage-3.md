# Edge Island Music — stage 3

> **Superseded by 1.4.0:** the standalone panel was retired; the same engine now draws the island's Network page. This file records the earlier stage.

Three pieces: the island's Music entry now opens this panel, the DRM question is
answered with evidence, and the pane remembers where it was. Everything was
built on top of the tree that landed items 10–12 (version 1.3.6); nothing in it
was reverted, reformatted, and no island-level right-click menu was re-added.

## 1. The Music entry

`src\main.cpp` only, 29 lines added and 4 removed:

| Where | Line | What |
| --- | --- | --- |
| after `openUri` | 151–176 | new `openMusicPanel()` |
| bell/clock menu | 1046 | `case NotificationCommand::Music:openMusicPanel();break;` (was: `invoke(*target,Music,0,0)` on the island) |
| island cover tile | 1104 | `case Music:openMusicPanel();break;` (was: toggling the island's own Music page) |

`openMusicPanel()` is small on purpose:

- if a window of class `EdgeIslandMusicPanel` exists, it un-hides it (only when
  hidden), posts `WM_APP + 9` (the panel's own show message, which does not
  toggle) and brings it forward;
- otherwise it starts `%LOCALAPPDATA%\Programs\Edge Island Music\EdgeIslandMusic.exe`,
  falling back to `EdgeIslandMusic.exe` next to the taskbar app (a build tree).

No second copy is possible: the player has its own single-instance mutex, and a
second launch exits after posting the show message to the first. A click on an
already visible panel is a no-op besides focus, so it cannot fight itself.

The island's own media page is untouched and still reachable from its **Music
tab** (that path goes through the `TabFirst` branch above the switch), so nothing
was removed — only the cover tile and the bell menu's Music row were re-pointed.

Verified with the same calls the function makes, against the installed build:

| State before the click | Result |
| --- | --- |
| not running | started, panel visible, 1 process |
| running and visible | still 1 process, still visible (no second copy) |
| running but hidden | visible again, still 1 process |

Measured with `FindWindowW(L"EdgeIslandMusicPanel", nullptr)` and
`PostMessage(WM_APP+9)`, i.e. the exact calls in the function; the menu itself
was not clicked (that would need synthetic input on his desktop).

Their harness still passes: `island_harness8.exe` → **292 checks, 0 failed**,
including "the bell menu still opens Music" and "the music row dispatches Music".

## 2. DRM: it cannot work in this Brave, and here is the proof

The question was whether software rendering breaks protected playback. It is
not a rendering question at all:

| Check | Result |
| --- | --- |
| `typeof navigator.requestMediaKeySystemAccess` on https | `function` — EME itself is there |
| `requestMediaKeySystemAccess('org.w3.clearkey', …)` | **ok** — Chromium's built-in CDM initialises |
| `requestMediaKeySystemAccess('com.widevine.alpha', …)` | **NotSupportedError: Unsupported keySystem or supportedConfigurations** |
| `chrome://components` | 20 components, **no Widevine entry** |
| `WidevineCdm` folder | absent from the pane's profile, from a second profile, and from his normal Brave profile |
| Brave install folder | no Widevine files |

So the CDM is not installed anywhere on this machine and Brave does not offer it
as a component to fetch; nothing about hardware or software rendering changes
that. Verdict: **Widevine-protected video cannot play in this pane.** It would
need a Brave build/component that ships Widevine — no switch, flag or profile
change in this app can add it, and copying a CDM from another browser would not
be Brave's either. What does work is everything else the pane plays: ClearKey
EME initialises, and ordinary audio/video streams play (stage 1 and 2 evidence).

Because nothing here can be verified with a protected stream, no code path was
changed for DRM. Hardware rendering is *not* switched on for any case; if a
protected stream ever matters, that is a browser-installation problem, not a
pane problem.

## 3. The pane remembers where it was

- `Pane::shutdown` reads the window's rect before closing (any close path: tray
  Quit, the panel's Close, a script) and writes `PaneLeft/Top/Right/Bottom` to
  `music.ini`. A rect smaller than 640×480 or outside every display is ignored on
  load, so a monitor change cannot park the pane off-screen.
- On start the pane opens with `--window-position` and `--window-size` from that
  rect instead of the default 1280×900.
- `StartHidden=1` in `music.ini` keeps the panel in the tray at launch; a Music
  click still shows it.

Verified end to end: run A opened at 10,10 1290×910, was moved to
200,150 1000×750 and closed; run B then opened at **exactly 200,150,1200,900**
(the window frame is 200 px wider than the client rect the bench set). The four
keys were removed from his `music.ini` afterwards, so his first launch uses the
default position and the app learns his own from then on.

## Numbers with this build

Bench, benchmark profile, 1280×900, muted:

| State | Private bytes |
| --- | --- |
| Empty window | 136 MB |
| Playlist playing (360p video) | 383 MB |
| Playlist playing, 1080p | 458 MB (stage 2 run) |
| Video pane closed, still playing | 333 MB |
| After close | 0 processes |

## Still open (next session)

- Playlist covers and counts, and a search field over the merged list.
- Read-only queue view from the pane's player.
- Audio-only stream preference, which would remove the 22%-of-a-core software
  decode cost without giving back the memory (see `music-stage-2.md`).
- Video pane loaded only on demand (today it is a window that can be hidden).
- The signed-in library merge is still unverified: the profile has no account.
- `src\main.cpp` now differs from the other chat's tree by the three blocks
  above; it needs their review, and a version bump if Music counts as a release
  feature.
