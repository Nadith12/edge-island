@echo off
setlocal
cd /d "%~dp0.."
call package\vcvars.cmd || exit /b 1
if not exist work\download-verify\tools mkdir work\download-verify\tools
cl /nologo /std:c++20 /permissive- /utf-8 /Od /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I.\src tests\downloads_harness.cpp /Fo:work\download-verify\downloads_harness.obj /Fe:work\download-verify\downloads_harness.exe /link /SUBSYSTEM:CONSOLE windowsapp.lib ole32.lib winhttp.lib user32.lib || exit /b 1
copy /y work\download-verify\downloads_harness.exe work\download-verify\tools\yt-dlp.exe >nul || exit /b 1
work\download-verify\downloads_harness.exe
exit /b %ERRORLEVEL%
