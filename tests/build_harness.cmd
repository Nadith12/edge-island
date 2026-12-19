@echo off
setlocal
cd /d "%~dp0.."
call package\vcvars.cmd || exit /b 1
if not exist work mkdir work
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I.\src tests\guard_harness.cpp build\text.obj build\os.obj /Fo:work\guard_harness.obj /Fe:work\guard_harness.exe /link /SUBSYSTEM:CONSOLE gdiplus.lib user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib shlwapi.lib uuid.lib comctl32.lib advapi32.lib uiautomationcore.lib dwrite.lib d2d1.lib windowscodecs.lib || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I..\src /I.\src /DsetSourceVolume=EdgeIslandSystemSetSourceVolume /DsendCommand=EdgeIslandSystemSend /DsetBrightnessTarget=EdgeIslandSystemSetBrightnessTarget /c src\system.cpp /Fo:work\system_item5.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /DEDGE_ISLAND_TEST_HOOKS /I..\src /I.\src /c src\monitor.cpp /Fo:work\monitor_item5.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I..\src /I.\src /c src\os.cpp /Fo:work\os_piece5.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I.\src /c tests\island_harness.cpp /Fo:work\island_harness8.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I..\src /I.\src /c src\text.cpp /Fo:work\text_item6.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I../src /I./src /c src/appmenu.cpp /Fo:work/appmenu_item10.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I../src /I./src /c src/apps.cpp /Fo:work/apps_item10app.obj || exit /b 1
rem The live taskbar preview is its own translation unit; the harness links the
rem same geometry and close-target functions the app uses.
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /DEDGE_ISLAND_TEST_HOOKS /I..\src /I.\src /c src\preview.cpp /Fo:work\preview_item11.obj || exit /b 1
rem The page's test hooks must be compiled into this object, not the app's
rem build\page.obj, so the harness can paint and click the page without Brave.
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /DEDGE_ISLAND_TEST_HOOKS /I..\src /I.\src /c src\music\page.cpp /Fo:work\music_page_item6.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I.\src /c tests\playlist_burst_fixture.cpp /Fo:work\playlist_burst_fixture.obj || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /Fe:work/island_harness8.exe work/island_harness8.obj work/system_item5.obj build/source-volume.obj work/monitor_item5.obj work/os_piece5.obj work/text_item6.obj work/appmenu_item10.obj work/apps_item10app.obj work/preview_item11.obj work/music_page_item6.obj build/content.obj build/editor.obj build/instruments.obj build/toasts.obj build/launcher.obj build/notice-actions.obj build/recorder.obj build/taskbar.obj build/trim.obj build/brave.obj build/cdp.obj build/library.obj build/downloads.obj build/local-player.obj work/playlist_burst_fixture.obj /link /SUBSYSTEM:CONSOLE windowscodecs.lib windowsapp.lib gdiplus.lib user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib shlwapi.lib uuid.lib dwmapi.lib powrprof.lib dxva2.lib comctl32.lib advapi32.lib wtsapi32.lib uiautomationcore.lib ws2_32.lib iphlpapi.lib bcrypt.lib pdh.lib winhttp.lib winmm.lib mfplat.lib mf.lib mfreadwrite.lib mfuuid.lib propsys.lib wbemuuid.lib dwrite.lib d2d1.lib windowscodecs.lib psapi.lib version.lib
