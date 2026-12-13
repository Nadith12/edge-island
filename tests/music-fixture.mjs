// Run from the staged checkout after tests/build_harness.cmd.
import assert from 'node:assert/strict';
import {spawn, spawnSync} from 'node:child_process';
import {randomUUID} from 'node:crypto';
import {mkdtempSync, readFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {setTimeout as wait} from 'node:timers/promises';

const scratch = mkdtempSync(join(tmpdir(), 'EdgeIsland-music-fixture-'));
const profile = join(scratch, 'browser');
const marker = randomUUID();
const browser = spawn(process.env.BRAVE_EXE || 'C:/Program Files/BraveSoftware/Brave-Browser/Application/brave.exe',
    ['--headless=new', '--mute-audio', '--disable-background-networking', '--disable-sync', '--no-first-run',
     '--remote-debugging-port=0', '--user-data-dir=' + profile, 'about:blank'],
    {windowsHide:true, stdio:'ignore'});
let socket;
try {
    let port;
    for (let i = 0; i < 80 && !port; ++i) {
        await wait(200);
        try { port = Number(readFileSync(join(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0]); } catch {}
    }
    assert.ok(port, 'isolated headless Brave started');
    const targets = await (await fetch('http://127.0.0.1:' + port + '/json/list')).json();
    socket = new WebSocket(targets.find(t => t.url === 'about:blank').webSocketDebuggerUrl);
    await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
    let serial = 0;
    const replies = new Map();
    socket.onmessage = e => { const m = JSON.parse(e.data); replies.get(m.id)?.(m); };
    const call = (method, params = {}) => new Promise((resolve, reject) => {
        const id = ++serial;
        const timeout = setTimeout(() => reject(Error(method + ' timed out')), 30000);
        replies.set(id, m => { clearTimeout(timeout); replies.delete(id); m.error ? reject(Error(m.error.message)) : resolve(m.result); });
        socket.send(JSON.stringify({id, method, params}));
    });
    async function evaluate(expression) {
        const reply = await call('Runtime.evaluate', {expression, userGesture:true, returnByValue:true, awaitPromise:true});
        assert.ok(!reply.exceptionDetails, reply.exceptionDetails?.exception?.description);
        return reply.result.value;
    }
    // Two silent PCM members are decoded by Brave's actual media element.
    function wave(seconds) {
        const samples = 8000 * seconds;
        const bytes = Buffer.alloc(44 + samples, 128);
        bytes.write('RIFF'); bytes.writeUInt32LE(samples + 36,4); bytes.write('WAVEfmt ',8);
        bytes.writeUInt32LE(16,16); bytes.writeUInt16LE(1,20); bytes.writeUInt16LE(1,22);
        bytes.writeUInt32LE(8000,24); bytes.writeUInt32LE(8000,28); bytes.writeUInt16LE(1,32);
        bytes.writeUInt16LE(8,34); bytes.write('data',36); bytes.writeUInt32LE(samples,40);
        return 'data:audio/wav;base64,' + bytes.toString('base64');
    }
    await evaluate(`
        window.fixtureMarker = ${JSON.stringify(marker)};
        document.body.innerHTML = '<ytmusic-player-bar><yt-icon-button class=shuffle></yt-icon-button><yt-icon-button class=repeat><button></button></yt-icon-button></ytmusic-player-bar><div id=movie_player></div><video></video>';
        const bar=document.querySelector('ytmusic-player-bar'), media=document.querySelector('video');
        const tracks=${JSON.stringify([wave(45),wave(50)])};
        let member=0, ignoreRepeat=false, shuffleClicks=0, repeatClicks=0;
        bar.shuffleOn=false; bar.repeatMode='NONE';
        bar.querySelector('.shuffle').onclick=()=>{++shuffleClicks;setTimeout(()=>bar.shuffleOn=!bar.shuffleOn,120)};
        bar.querySelector('.repeat button').onclick=()=>{++repeatClicks;if(!ignoreRepeat)setTimeout(()=>{
            bar.repeatMode=({NONE:'ALL',ALL:'ONE',ONE:'NONE'})[bar.repeatMode];
        },120)};
        const changeMember=()=>{member=1-member;media.src=tracks[member]};
        Object.assign(document.querySelector('#movie_player'), {
            getPlayerState:()=>media.paused?2:1, pauseVideo:()=>media.pause(),playVideo:()=>media.play(),
            nextVideo:changeMember,previousVideo:changeMember,seekTo:t=>media.currentTime=t,
            getVolume:()=>Math.round(media.volume*100), setVolume:v=>media.volume=v/100,
            isMuted:()=>media.muted,unMute:()=>media.muted=false
        });
        const header=document.createElement('ytmusic-responsive-header-renderer');
        header.innerHTML='<ytmusic-play-button-renderer><button>Play</button></ytmusic-play-button-renderer>';
        document.body.append(header);
        for(const list of ['fixture-extra','fixture']){
            const row=document.createElement('a');row.href='https://music.youtube.com/watch?v=first&list='+list;row.textContent=list;document.body.append(row);
        }
        let started=false;
        header.querySelector('button').onclick=()=>{started=true;media.src=tracks[0];media.play()};
        document.querySelector('#movie_player').getVideoData=()=>started?{video_id:member?'second':'first',list:'fixture'}:{};
        'ready'
    `);
    const source = readFileSync('src/music/runtime.cpp','utf8');
    const start = source.split('std::string script = R"JS(')[1].split(')JS";')[0].replace('__WANT__','"fixture"');
    assert.equal(await evaluate(start),'header');
    await wait(350);
    assert.equal(await evaluate(start),'done');
    console.log('PASS playlist selection starts a playing member through the production switch driver');
    const native = spawnSync(resolve('work/island_harness8.exe'), ['--music-fixture', String(port), marker],
        {stdio:'inherit', windowsHide:true, timeout:60000, env:{...process.env, EDGEISLAND_MUSIC_APPDATA:join(scratch,'state')}});
    assert.equal(native.status,0,'native Brave bridge');
    const modes = readFileSync('src/music/player-modes.h','utf8');
    const block = name => modes.split(name + '[] = LR"JS(')[1].split(')JS";')[0];
    const restore = '(' + '()=>{' + block('ModeHelpers') + block('RestoreModes') + '})()';
    await evaluate("bar.shuffleOn=false;bar.repeatMode='NONE';shuffleClicks=repeatClicks=0;window.__eimManualModes={};window.__eimPrefs={shuffle:0,loop:2};media.play()");
    await evaluate(restore);
    await wait(2400);
    assert.deepEqual(await evaluate('[shuffleClicks,repeatClicks,bar.repeatMode]'),[0,2,'ONE']);
    console.log('PASS document restore preserves matching shuffle and confirms both repeat steps');

    const common = source.split('playbackSample[] = LR"JS(')[1].split(')JS"')[0];
    const sample = '(() => {' + common +
        source.split('trackScript = std::wstring(L"(() => {") + playbackSample + LR"JS(')[1].split(')JS"')[0];
    await evaluate("window.ends=0;media.onended=()=>{++window.ends;changeMember();media.play()};media.play()");
    for (let i = 1; i <= 4; ++i) {
        await evaluate('media.currentTime=media.duration-0.25');
        for (let attempt=0; attempt<50; ++attempt) {
            await wait(100);
            if (await evaluate('window.ends===' + i + ' && media.currentTime>0 && !media.paused')) break;
        }
        assert.equal(await evaluate('window.ends'),i);
        assert.equal((await evaluate(sample)).split('\x1f')[0],'1');
    }
    console.log('PASS four automatic playlist transitions with real Brave media playback');
    // Freeze only the bridge's clock reading. The restart still goes through
    // the real media element, and both the position and recovery are observable.
    await evaluate("Object.defineProperty(media,'currentTime',{configurable:true,value:12});'ready'");
    await evaluate(sample);
    await evaluate("window.__eimPlaybackSample.since=performance.now()-13000");
    assert.equal((await evaluate(sample)).split('\x1f')[5], 'stall');
    await evaluate("delete media.currentTime");
    await wait(300);
    assert.equal((await evaluate(sample)).split('\x1f')[0],'1');
    assert.equal(await evaluate("!media.paused && media.currentTime>0"),true);
    console.log('PASS stalled clock triggers transport recovery and the media clock resumes');

    const library = readFileSync('src/music/library.cpp','utf8');
    const script = name => library.split(name + ' = LR"JS(')[1].split(')JS";')[0];
    const auth = script('diagScript');
    async function markerOn(host) {
        return (await evaluate(`(location=>${auth})({origin:${JSON.stringify(host)},pathname:'/'})`)).split('\x1f')[2];
    }
    await evaluate('window.ytcfg={get:()=>true}');
    assert.equal(await markerOn('https://music.youtube.com'),'in');
    assert.equal(await markerOn('https://accounts.google.com'),'unknown');
    await evaluate('window.ytcfg.get=()=>false');
    assert.equal(await markerOn('https://music.youtube.com'),'out');
    await evaluate('delete window.ytcfg');
    assert.equal(await markerOn('https://music.youtube.com'),'unknown');
    console.log('PASS signed in, signed out, unknown and official login origin');
    await evaluate(`
        document.body.innerHTML='<ytmusic-browse-response style="display:block;overflow:auto;height:80px"></ytmusic-browse-response>';
        const root=document.querySelector('ytmusic-browse-response');
        const link=(id,title)=>{const a=document.createElement('a');a.href='https://music.youtube.com/playlist?list='+id;a.textContent=title;a.style.display='block';root.append(a)};
        for(let i=0;i<18;++i)link('P'+i,'Fixture '+i);
        link('P0','9 videos');link('RDignore','Radio');
        root.onscroll=()=>{if(!root.dataset.loaded && root.scrollTop+root.clientHeight>=root.scrollHeight-1){
            root.dataset.loaded='1';setTimeout(()=>link('Plazy','Late fixture'),200);
        }};
    `);
    const extract = () => evaluate(`(location=>${script('extractScript')})(new URL('https://music.youtube.com/library/playlists'))`);
    const extracted = await extract();
    assert.ok(extracted.startsWith('ok|'));
    const rows = extracted.slice(3).split('\x1e');
    assert.equal(rows.length,19);
    assert.ok(rows.includes('Late fixture\x1fPlazy') && rows.includes('Fixture 0\x1fP0'));
    await evaluate("root.innerHTML='<yt-music-library-empty-state-renderer></yt-music-library-empty-state-renderer>'");
    assert.equal(await extract(),'ok|');
    await evaluate('root.remove()');
    assert.equal(await extract(),'');
    console.log('PASS lazy continuation, duplicate anchors, title preference, radio exclusion, confirmed empty and missing library');
    await call('Browser.close');
} finally {
    socket?.close();
    browser.kill();
}
