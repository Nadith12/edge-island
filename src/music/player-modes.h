#pragma once

namespace music::runtime {

// Executed in the pane. Keep reads, manual clicks and new-document restore on
// the same controls. Unknown site values must never become a saved "off".
inline constexpr wchar_t ModeHelpers[] = LR"JS(
const playerBar = () => document.querySelector('ytmusic-player-bar');
function videoShufflePlayer() {
    if (location.origin !== 'https://www.youtube.com' || playerBar()) return null;
    const player = document.querySelector('#movie_player');
    return typeof player?.getShuffle === 'function' && typeof player.setShuffle === 'function' ? player : null;
}
function control(mode) {
    const button = playerBar()?.querySelector('yt-icon-button.' + mode + ', button.' + mode);
    if (!button || button.disabled || button.hasAttribute('disabled') ||
        button.getAttribute('aria-disabled') === 'true') return null;
    return button;
}
function readMode(mode) {
    const bar = playerBar();
    const button = control(mode);
    if (!button) {
        const value = mode === 'shuffle' ? videoShufflePlayer()?.getShuffle() : undefined;
        return typeof value === 'boolean' ? Number(value) : -1;
    }
    if (mode === 'shuffle') {
        if (typeof bar.shuffleOn === 'boolean') return Number(bar.shuffleOn);
        const pressed = (button.querySelector('[aria-pressed]') || button).getAttribute('aria-pressed');
        return pressed === 'true' ? 1 : pressed === 'false' ? 0 : -1;
    }
    switch (String(bar.repeatMode).toUpperCase()) {
        case 'NONE': case 'OFF': case 'REPEAT_MODE_OFF': case 'REPEAT_MODE_NONE': return 0;
        case 'ALL': case 'REPEAT_MODE_ALL': return 1;
        case 'ONE': case 'REPEAT_MODE_ONE': return 2;
        default: return -1;
    }
}
function pressMode(mode) {
    const host = control(mode);
    if (!host) {
        const player = mode === 'shuffle' && videoShufflePlayer();
        if (!player) return false;
        player.setShuffle(!player.getShuffle());
        return true;
    }
    (mode === 'repeat' ? host.querySelector('button') || host : host).click();
    return true;
}
)JS";

inline constexpr wchar_t ChangeMode[] = LR"JS(
const bar = playerBar();
const before = readMode(mode);
if (before < 0) return 'unavailable';
// Manual input takes ownership from the startup preference restorer.
(window.__eimManualModes ||= {})[mode] = true;
if (!pressMode(mode)) return 'unavailable';
const deadline = Date.now() + 2600;
do {
    if (bar !== document.querySelector('ytmusic-player-bar')) break;
    const after = readMode(mode);
    if (after >= 0 && after !== before) return String(after);
    await new Promise(resolve => setTimeout(resolve, 100));
} while (Date.now() < deadline);
return 'unconfirmed';
)JS";

inline constexpr wchar_t RestoreModes[] = LR"JS(
const last = {};
let attempts = 0;
const timer = setInterval(() => {
    if (++attempts >= 40) clearInterval(timer);
    const video = document.querySelector('video');
    if (!video || video.paused || video.currentTime < 0.5) return;
    for (const mode of ['shuffle', 'repeat']) {
        if (last[mode] === 'done' || window.__eimManualModes?.[mode]) continue;
        const current = readMode(mode);
        if (current < 0) continue;
        const target = Number(mode === 'shuffle' ? window.__eimPrefs.shuffle : window.__eimPrefs.loop);
        if (current === target) last[mode] = 'done';
        else if (current !== last[mode] && pressMode(mode)) last[mode] = current;
    }
    if (['shuffle','repeat'].every(m => last[m] === 'done' || window.__eimManualModes?.[m])) clearInterval(timer);
}, 600);
)JS";

} // namespace music::runtime
