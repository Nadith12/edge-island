#pragma once
bool checkControlsDuringPlaylistLoad();

// Called only by music-fixture.mjs, against its fresh about:blank target.
// A random marker and an isolated settings directory are required before
// issuing any playback command.
int runMusicBridgeFixture(int port, const char* marker) {
    using namespace music;
    auto& browser = runtime::session();
    std::wstring error, result;
    if (!GetEnvironmentVariableW(L"EDGEISLAND_MUSIC_APPDATA", nullptr, 0) ||
        !browser.open(port, error)) return 2;
    auto read = [&](const wchar_t* js) {
        std::wstring value;
        browser.evaluate(js, &value, error);
        return value;
    };
    const std::string markerText(marker);
    if (read(L"location.href==='about:blank' ? window.fixtureMarker : ''") !=
        std::wstring(markerText.begin(), markerText.end())) return 2;
    int failures = 0;
    auto verify = [&](bool ok, const char* label) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) ++failures;
    };
    auto flags = runtime::playerFlags();
    std::wstring inspector;
    auto inspectorOpen = [&] {
        for (const auto& url : browser.pageTargets())
            if (url.starts_with(L"devtools://devtools/")) return true;
        return false;
    };
    bool created = browser.newTarget(L"devtools://devtools/bundled/devtools_app.html", inspector, error);
    for (int i=0; created && i<20 && !inspectorOpen(); ++i) Sleep(50);
    verify(created && inspectorOpen(), "inspector frontend present in isolated player");
    browser.dismissInspector();
    for (int i=0; i<20 && inspectorOpen(); ++i) Sleep(50);
    verify(!inspectorOpen() && read(L"window.fixtureMarker")==std::wstring(markerText.begin(),markerText.end()),
           "dismiss inspector without closing playback");
    std::wstring hidden, attached;
    bool hiddenReady = browser.newTarget(L"about:blank", hidden, error, true) &&
        browser.attach(hidden, attached, error) &&
        browser.evaluateIn(attached, L"document.body.innerHTML='<p>library</p>'; document.body.innerText", &result, error) &&
        result == L"library";
    verify(hiddenReady && read(L"document.visibilityState") == L"visible",
           "library target renders independently while playback stays visible");
    if (!hidden.empty()) verify(browser.closeTarget(hidden), "close hidden library target");
    std::wstring other;
    if (browser.newTarget(L"about:blank", other, error)) {
        verify(browser.call(L"Target.activateTarget", L"{\"targetId\":\"" + other + L"\"}", nullptr, error, 2000),
               "switch fixture to another tab");
        verify(browser.bringToFront() && read(L"document.visibilityState") == L"visible",
               "opening the pane selects the tab controlled by the island");
        browser.closeTarget(other);
    } else verify(false, "create a second fixture tab");
    verify(checkControlsDuringPlaylistLoad(), "controls and cancellation during a stalled playlist load");
    verify(flags.sampled && flags.shuffleKnown && !flags.shuffle && flags.loop == 0, "initial off/off");
    verify(read(L"String(!media.paused && media.currentTime>0)") == L"true", "playlist member is playing");
    verify(runtime::changeMode(true, error) == 1 && runtime::playerFlags().shuffle, "shuffle on");
    verify(runtime::changeMode(true, error) == 0 && !runtime::playerFlags().shuffle, "shuffle off");
    for (int mode : {1, 2, 0}) {
        verify(runtime::changeMode(false, error) == mode && runtime::playerFlags().loop == mode &&
               loadSettings().loop == mode, "repeat transition and saved readback");
    }
    verify(runtime::transport(Transport::Toggle, error) && read(L"String(media.paused)") == L"true", "pause");
    verify(runtime::seek(.5, error) && read(L"String(Math.abs(media.currentTime/media.duration-.5)<.02)") == L"true", "seek to half");
    verify(runtime::transport(Transport::Next, error) && read(L"String(member)") == L"1", "next member");
    verify(runtime::transport(Transport::Previous, error) && read(L"String(member)") == L"0", "previous member");
    verify(runtime::transport(Transport::Toggle, error) && read(L"String(!media.paused)") == L"true", "resume");
    int actual = -1;
    // Emulate a player which restores its remembered 5% on unmute.
    read(L"media.muted=true;document.querySelector('#movie_player').unMute=()=>{media.muted=false;media.volume=.05};'ready'");
    verify(runtime::setPlayerVolume(3, actual, error) && actual == 3 &&
           read(L"String(!media.muted && Math.round(media.volume*100)===3)") == L"true",
           "unmute restores the requested 3 percent even when the page resets it to 5");
    verify(runtime::setPlayerVolume(31, actual, error) && actual == 31 && runtime::playerFlags().volume == 31, "page volume");
    read(L"ignoreRepeat=true;bar.shuffleOn=false;setTimeout(()=>{bar.shuffleOn=true},250);'ready'");
    verify(runtime::changeMode(false, error) < 0 && loadSettings().loop == 0, "unrelated shuffle change cannot confirm repeat");
    read(L"ignoreRepeat=false;bar.repeatMode='NEW_UNKNOWN_MODE';'ready'");
    verify(runtime::playerFlags().loop < 0 && runtime::changeMode(false, error) < 0, "unknown repeat is unavailable");
    const auto beforeReconnect = read(L"JSON.stringify([shuffleClicks, repeatClicks])");
    browser.close();
    const bool connected = browser.open(port, error);
    const auto reconnected = runtime::playerFlags();
    verify(connected && reconnected.sampled && reconnected.shuffleKnown && reconnected.shuffle && reconnected.loop < 0 &&
           !beforeReconnect.empty() && read(L"JSON.stringify([shuffleClicks, repeatClicks])")==beforeReconnect,
           "reconnect reads live state without pressing either button");
    return failures ? 1 : 0;
}
