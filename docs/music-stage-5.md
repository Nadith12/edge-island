# Edge Island Music — stage 5: switching mid-track, memory ceiling, shuffle and loop

> **Superseded by 1.4.0:** the standalone panel was retired; the same engine now draws the island's Network page and the panel's shuffle/loop state is part of that page. This file records the earlier stage.

Second session with the panel. Three things, all inside `src\music` and the panel.
The dock restructure planned in another chat does not touch these files.

## 1. Switching playlists while a track plays

The "Leave site? Changes you may not be saved" box was Chromium's `beforeunload`
prompt. YouTube Music registers the handler, and a programmatic `location.replace`
counts as leaving, so every click in the list asked the person to confirm.

Three things now make the switch silent, in this order:

1. **The dialog is answered if it ever appears.** `Page.enable` is on for the
   pane's connection, so a `Page.javascriptDialogOpening` is accepted (Leave)
   the moment it is raised.
2. **The page cannot register the handler at all.** Every document gets a script
   before the site's own (`Page.addScriptToEvaluateOnNewDocument`,
   `runImmediately`): `addEventListener` drops `beforeunload` registrations and
   `window.onbeforeunload` is a stub property. There is nothing left to prompt.
3. **The switch itself is quiet.** The navigate runs with `evaluateQuiet` (no
   user gesture) and clears `window.onbeforeunload` first.

A real quit is unaffected: it still navigates to `about:blank` and answers any
prompt that appears, and `close.how` keeps reporting
"the browser closed by itself (no prompt)".

### Measured: a switch is one document in one browser

`--bench-switch 12`, muted, measurement profile, a track playing throughout
(`playing=1` from round 1 on), one playlist switch per round:

| round | private MB | processes | windows | pages | history | dialogs | pid hash |
|---:|---:|---:|---:|---:|---:|---:|---|
| 00 | 379 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 01 | 536 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 02 | 672 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 03 | 738 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 04 | 797 | 10 | 6 | 1 | 1 | 0 | 04156814d426efe7 |
| 05 | 875 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 06 | 930 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 07 | 956 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 08 | 1015 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 09 | 1075 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 10 | 1078 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 11 | 1115 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |
| 12 | 1147 | 9 | 6 | 1 | 1 | 0 | b2f1b44898c64b29 |

- One window (6 HWNDs of the same window: frame, chrome, render host...), one
  page target, history length 1 — `location.replace`, so no new entry to go back
  to. `pane.second_start_same_pid=1`: a second Show is the same process.
- The pid set is hashed per round. It is identical in every round but one, and
  that round is a transient extra *utility* process (10 → 9) that leaves the
  hash exactly as it was. No browser and no renderer is replaced.
- `dialogs=0` on every round: the prompt never even appeared.
- `open_ms` 15–32 ms: the switch is a document change, not a browser start.

## 2. Memory

Not treated as a leak: the same browser's own accounting, and the numbers are
stable in shape.

| what | floor (fresh page) | after 12 played switches | after 5 |
|---|---:|---:|---:|
| private bytes, whole pane | 379 MB | 1147 MB | 883 MB |
| renderer | 238 MB | 959 MB | 697 MB |
| browser process | 66 MB | 109 MB | 106 MB |
| utility | 45 MB | 48 MB | 49 MB |
| GPU | 30 MB | 31 MB | 31 MB |
| JS heap | 57 MB | 450 MB | 258 MB |

One browser, one process group, one renderer: the growth is inside the renderer
and its heap, which is what a page that has played 12 tracks plus a media buffer
does. The browser, utility and GPU processes are flat within noise. Ceiling seen
in a realistic session: ~1.1 GB with a track playing throughout; the pane's own
tool window and hidden state do not add to it (`hidden`/`shown` rounds differ by
1 MB).

## 3. Shuffle and loop

Both buttons sit on the transport baseline, outward from play so nothing moved:

```
[shuffle 115] [prev 155] [play 195] [next 235] [repeat 275]     y = 160, 34x34
```

- Dim ink `0xff8b8b90` when off, accent when on, and repeat-one adds a small
  **1** in the corner so the three states are distinguishable.
- Nothing in the transport row changed size or position: play is still at 195,
  prev at 155, next at 235.

### They drive the page, they do not fake it

YouTube Music keeps the truth in the player bar: `ytmusic-player-bar.shuffleOn`
and `ytmusic-player-bar.repeatMode` (`OFF`/`ALL`/`ONE`). The panel's buttons:

1. click the site's own control (`yt-icon-button.shuffle`, and the repeat
   button's inner `<button>` — clicking the shuffle *icon button* is what the
   site listens to; its inner button ignores a click),
2. wait for the state to actually move (`settle`, up to 3 s),
3. save what the page reported to `music.ini` (`Shuffle=`, `Loop=`),
4. push the same values into the live document and re-arm the document script so
   the next playlist opens in that state.

Verified with `--bench-flags`, which calls the same functions the buttons call:

```
flags.before      shuffle=0 loop=0
shuffle call      -> Shuffle on      after: shuffle=1 loop=0
loop call 1       -> Repeat all      after: shuffle=1 loop=1
loop call 2       -> Repeat one      after: shuffle=1 loop=2
loop call 3       -> Repeat off      after: shuffle=1 loop=0
flags.ini         shuffle=1 loop=0
```

Loop cycles off → repeat all → repeat one → off, one press per state, and the
file follows. Restart persistence, with `Shuffle=1 Loop=2` written into the ini
before the pane started, read back out of the page 15 s later:

```
prefs={"shuffle":1,"loop":2} shuffleOn=true repeat=ONE
```

and through the real switch path (`--bench-switch`, which uses the same worker as
a click in the list) every document after a switch reports `flags=12`.

The document script applies the saved state once, by counted presses, after the
page starts playing — not as a correcting loop. A loop would press a second time
and undo itself, because the page reports these values a moment after the press;
that mistake cost two rebuilds here and is why the click counts are explicit.

## What was installed

`install-music.ps1`: `EdgeIslandMusic.exe` in
`%LOCALAPPDATA%\Programs\Edge Island Music`, the previous build kept as
`EdgeIslandMusic.previous.exe`, Start Menu shortcut refreshed, panel started.
