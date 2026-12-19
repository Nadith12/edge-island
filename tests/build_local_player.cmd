@echo off
setlocal
cd /d "%~dp0.."
call package\vcvars.cmd || exit /b 1
if not exist work\local-play-test mkdir work\local-play-test
if not exist bin\vlc\libvlc.dll powershell.exe -NoProfile -ExecutionPolicy Bypass -File package\media-runtime.ps1 || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /DEDGE_ISLAND_LOCAL_PLAYER_TEST /Isrc /Fo:work\local-play-test\ src\music\local-player.cpp tests\local_player_fixture.cpp /Fe:work\local-play-test\player.exe /link /SUBSYSTEM:CONSOLE user32.lib gdi32.lib || exit /b 1
rem Keep the fixture out of the shipping folder and test the same runtime layout.
robocopy bin\vlc work\local-play-test\vlc /E /NFL /NDL /NJH /NJS /NP >nul
if errorlevel 8 exit /b 1
exit /b 0
