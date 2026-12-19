@echo off
setlocal
cd /d "%~dp0"
call build.cmd || exit /b 1
set "PACKER="
for /f "delims=" %%i in ('dir /b /ad /o-n "%ProgramFiles(x86)%\Windows Kits\10\bin\10.*"') do if not defined PACKER if exist "%ProgramFiles(x86)%\Windows Kits\10\bin\%%i\x64\makeappx.exe" set "PACKER=%ProgramFiles(x86)%\Windows Kits\10\bin\%%i\x64\makeappx.exe"
if not defined PACKER exit /b 1
if not exist build mkdir build
if not exist build\media-files.txt exit /b 1
(
echo [Files]
echo "bin\EdgeIsland.exe" "EdgeIsland.exe"
echo "bin\NotificationAccess.exe" "NotificationAccess.exe"
echo "package\AppxManifest.xml" "AppxManifest.xml"
for %%i in (package\Assets\*.png) do echo "%%i" "Assets\%%~nxi"
type build\media-files.txt
) > build\package-files.txt
"%PACKER%" pack /f build\package-files.txt /p bin\EdgeIsland.msix /o
exit /b %errorlevel%
