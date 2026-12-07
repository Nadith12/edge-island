# Edge Island Music — stage 2: the memory gap

Stage 1 played a music video in the pane at 827–871 MB, above the 600–750 MB
band. This stage found out where that memory actually was, tested every
candidate one at a time, and kept only what paid. It ends at **382 MB with the
video pane closed and 458 MB with it open at 1080p**, with no dropped video
frames and the same audio stream.

Method, so the numbers can be repeated: Brave 158.1.100.62, `--bench` on a
benchmark-only profile (`EDGEISLAND_MUSIC_PROFILE`, never the signed-in one),
private bytes summed over the pane's whole job object, per-process split read
from each child's own `--type` switch (`Pane::memoryDetail`). Each run: empty
window → playlist playing in the pane → optional quality lock → hide → show.
`--selftest` covers the product paths (transport, beforeunload, close, filters).

## Where the memory was

| Part of the tree, playing at 1080p | Stage 1 | Now |
| --- | --- | --- |
| GPU process | **231–473 MB** | 18–23 MB (stub only) |
| Renderer (the page) | 180–217 MB | 190–266 MB |
| Browser process | 97–99 MB | 99 MB |
| Network service, video capture, utilities | 36–60 MB | 0–37 MB |

The GPU process was the whole gap, and it never gave the memory back: hidden it
held 383 MB, shown again 425 MB. Nothing about the audio needed it.

## Every candidate, costed

Video was at YouTube's own choice (640×360) unless marked 1080p. "Empty" is the
app window on `about:blank`.

| Candidate | Playing | Hidden | Verdict |
| --- | --- | --- | --- |
| Stage 1 as shipped | 675 (662 on a rerun) | 664 (618) | baseline |
| Pane window 1024×720 instead of 1280×900 | 638 / 633 (1080p) | 604 / 681 | **kept as an option**, −30…40 MB, not needed once the band was met |
| `--enable-low-end-device-mode` | 685 | 670 | **dropped**: the GPU process grew 277→349 MB, total got worse |
| Video quality cap (`tiny`, 256×144) | 676 → 857 after the cap | 701 | **dropped**: no saving (the GPU grows with session time, not with stream size), and it is a visible change |
| `--disable-accelerated-video-decode` | 626 → 745 (1080p) | 606 | **dropped**: still above the band and it pays the same software-decode CPU |
| Fewer renderers (`--renderer-process-limit=2`) | 617 | 573 | **kept**: −14…70 MB, two processes fewer |
| Overhead features off (`MediaRouter` (Cast), `Translate`, `OptimizationHints`, `AutofillServerCommunication`, `InterestFeedContentSuggestions`, `--no-service-autorun`, `--metrics-recording-only`) | 644 | 605 | **kept**: −30…40 MB; none of these touches ad blocking, sign-in or Safe Browsing |
| `--disable-gpu` | 395 → **467 at 1080p** | 400 | **kept as the default**: −340…430 MB |
| Hide while listening (already existed) | — | 382 at 1080p | kept; hiding releases ~76 MB, not the decode buffers |

Rejected on the user's rules, not on numbers: `--disable-component-update` and
`--disable-background-networking` would cut the ad-block list updates;
`--single-process` and `--process-per-site` trade stability for memory;
`EmptyWorkingSet`/`SetProcessWorkingSetSize` push memory to the pagefile and can
stall playback.

## The trade that was made, stated plainly

`--disable-gpu` moves video decoding from the GPU process to the renderer's CPU
path. Measured consequences at 1080p:

- **Frames: 0 dropped of 259–274** in the software path, against 0 of 257 in the
  hardware path. Same picture, same rate.
- **CPU while hidden and playing: 22.0% of one core** in software, against
  **7.8%** with hardware rendering (same 12 s window, same 1080p stream). That
  is the price: +14 points of one core to save ~310 MB, and it is the only
  dimension where the change is worse.
- **Audio: untouched.** Every configuration fetched the same audio resource
  (`mime=audio%2Fwebm`, Opus in a WebM container); the app never sets audio
  quality, never pauses between tracks, and the player queue is unchanged, so
  gapless playback is unaffected.
- **DRM**: YouTube Music audio is not DRM. Widevine-protected video in this
  pane should be retested before relying on it; that is stage 3 work.

If hardware rendering is wanted back, set `GpuAccel=1` in
`%LOCALAPPDATA%\EdgeIsland\music\music.ini`; the pane then measures 862 MB at
1080p (691 MB hidden) — the stage-1 figure — and the CPU drops back to 7.8%.
That is the whole trade, in one line: 310 MB for 14 points of one core.

## Numbers as shipped

Same bench, shipped switches, 1280×900 pane, 1080p video:

| State | Private bytes | Processes |
| --- | --- | --- |
| Empty window (`about:blank`) | **134 MB** | 7 |
| Playlist playing, video at 360p | **387 MB** | 9 |
| Playlist playing, video at 1080p | **458 MB** | 9 |
| Video pane closed, still playing | **382 MB** | 9 |
| Video pane re-opened | **384 MB** | 9 |
| After close | 0 | 0 |

For comparison, the same bench with `GpuAccel=1` (hardware rendering): 294 MB
empty, 862 MB playing at 1080p, 691 MB with the video pane closed.

Against the band: everything is inside 600–750 MB, with 200+ MB of headroom,
including the state that used to be 827–871 MB. There is no technique left that
would need his rules relaxed to get further.

## How it was verified

- `--bench` (new): plays a playlist, locks 1080p, samples memory per process at
  every state, reads dropped frames, the audio resource, and CPU time of the
  whole tree while hidden, then closes and reports leftovers.
- `--selftest` (stage 1) rerun on the new switches: playback, pause/resume,
  next/previous, hide-keeps-playing, beforeunload, close, filter lists.
- All runs muted (`--mute-audio` plus the Windows audio-session mute), so no
  test was audible and no volume was changed.

## Environment variables (measurement only)

| Name | Effect |
| --- | --- |
| `EDGEISLAND_MUSIC_PROFILE` | use a different profile folder (keeps the signed-in profile out of benchmarks) |
| `EDGEISLAND_MUSIC_FLAGS` | append extra Brave switches for one run |
| `EDGEISLAND_MUSIC_WINDOW` | pane size, e.g. `1024,720` |
| `EDGEISLAND_MUSIC_QUALITY` | lock the video stream, e.g. `hd1080` |
| `EDGEISLAND_MUSIC_GPU=1` | hardware rendering for one run (same as `GpuAccel=1`) |
| `EDGEISLAND_MUSIC_MUTE=1` | silent run |

## Still open

- The 22% CPU figure is the one thing to watch. If it bothers him, `GpuAccel=1`
  is the single-line reversal, at the stage-1 memory cost.
- The `VideoCaptureService` utility process (36 MB) appears only with hardware
  rendering, so it is already gone from the shipped path.
- Widevine video in this pane, and the signed-in library merge, remain
  unverified (the profile is signed out).
