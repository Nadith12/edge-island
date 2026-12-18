import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';

const source = readFileSync(new URL('../src/music/runtime.cpp', import.meta.url), 'utf8');
const block = marker => source.split(marker)[1].split(')JS"')[0];
const common = block('playbackSample[] = LR"JS(');
const script = name => '(() => {' + common +
    block(name + ' = std::wstring(L"(() => {") + playbackSample + LR"JS(');
const video = {paused:false, currentTime:180, duration:240};
let time = 0, plays = 0, pauses = 0, confirmations = 0, id = 'a', state = 1, dialogs = [];
const player = {querySelector:() => video, getPlayerState:() => state,
    getVideoData:() => ({video_id:id}), playVideo:() => ++plays, pauseVideo:() => ++pauses};
const ctx = {URL, window:{}, performance:{now:() => time}, navigator:{},
    document:{title:'fixture', querySelector:() => player, querySelectorAll:() => dialogs},
    getComputedStyle:() => ({visibility:'visible'})};
const sample = () => runInNewContext(script('trackScript'), ctx).split('\x1f');
const toggle = () => runInNewContext(script('toggleScript'), ctx);
assert.equal(sample()[0], '1');
// Keep the same video throughout. Only its actual playback queue can
// identify the row, even when a different playlist is open for browsing.
ctx.document.location = new URL('https://music.youtube.com/playlist?list=browsing');
player.getPlaylistId = () => 'playlist-A';
assert.equal(sample()[7], 'playlist-A');
player.getPlaylistId = () => 'playlist-B';
assert.equal(sample()[7], 'playlist-B');
video.paused = true;
assert.equal(sample()[7], '');
video.paused = false;
delete player.getPlaylistId;
assert.equal(sample()[7], '');
player.getVideoUrl = () => 'https://music.youtube.com/watch?v=other&list=wrong';
assert.equal(sample()[7], '');
player.getVideoUrl = () => 'https://music.youtube.com/watch?v=a&list=playlist-C';
assert.equal(sample()[7], 'playlist-C');
delete player.getVideoUrl;
console.log('PASS exact active playlist, shared song, browse-only list, standalone and paused playback');
time = 6000;
video.currentTime++;
sample();
time = 17000;
assert.equal(sample()[0], '1');
time = 18000;
assert.equal(sample()[5], 'stall');
assert.equal(sample()[0], '0');
assert.equal(plays, 1);
assert.equal(toggle(), 'pane');
assert.equal(pauses, 1);
id = 'b';
assert.equal(sample()[0], '1');
assert.equal(toggle(), 'pause');
video.paused = true;
time += 18000;
assert.equal(sample()[0], '0');
assert.equal(plays, 1);
assert.equal(toggle(), 'play');
const button = {innerText:'Yes', getClientRects:() => [1], getAttribute:() => null, click:() => ++confirmations};
const dialog = {innerText:'Video paused. Continue watching?', getClientRects:() => [1], querySelectorAll:() => [button]};
dialogs = [dialog];
assert.equal(sample()[5], 'confirm');
assert.equal(confirmations, 0);
assert.equal(toggle(), 'play');
assert.equal(confirmations, 1);
dialog.innerText = 'Change your account?';
assert.equal(toggle(), 'pane');
assert.equal(confirmations, 1);
dialogs = [];
video.error = {};
assert.equal(sample()[5], 'pane');
assert.equal(toggle(), 'pane');
video.error = null;
video.paused = false;
state = 3;
assert.equal(sample()[0], '0');
video.seeking = true;
time += 14000;
assert.equal(sample()[5], '');
assert.equal(plays, 2);
console.log('PASS playback clock, bounded retry, new track, pause, buffering, seek, media error and confirmation handling');
