@echo off
setlocal
cd /d "%~dp0.."
call package\vcvars.cmd || exit /b 1
if not exist work\playlist-playback mkdir work\playlist-playback
cl /nologo /MP4 /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /Isrc /Fo:work\playlist-playback\ tests\playlist_playback.cpp src\music\page.cpp src\music\runtime.cpp src\music\downloads.cpp src\music\local-player.cpp src\music\brave.cpp src\music\cdp.cpp src\music\library.cpp /Fe:work\playlist-playback\route.exe /link /SUBSYSTEM:CONSOLE windowsapp.lib user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib shlwapi.lib uuid.lib dwmapi.lib comctl32.lib advapi32.lib ws2_32.lib winhttp.lib psapi.lib version.lib || exit /b 1
robocopy bin\vlc work\playlist-playback\vlc /E /NFL /NDL /NJH /NJS /NP >nul
if errorlevel 8 exit /b 1
exit /b 0
