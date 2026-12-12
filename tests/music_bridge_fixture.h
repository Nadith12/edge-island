#pragma once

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
    verify(runtime::setPlayerVolume(31, actual, error) && actual == 31 && runtime::playerFlags().volume == 31, "page volume");
    read(L"ignoreRepeat=true;bar.shuffleOn=false;setTimeout(()=>{bar.shuffleOn=true},250);'ready'");
    verify(runtime::changeMode(false, error) < 0 && loadSettings().loop == 0, "unrelated shuffle change cannot confirm repeat");
    read(L"ignoreRepeat=false;bar.repeatMode='NEW_UNKNOWN_MODE';'ready'");
    verify(runtime::playerFlags().loop < 0 && runtime::changeMode(false, error) < 0, "unknown repeat is unavailable");
    browser.close();
    verify(browser.open(port, error) && runtime::playerFlags().shuffle && runtime::playerFlags().loop < 0,
           "reconnect reads live state without pressing either button");
    return failures ? 1 : 0;
}
