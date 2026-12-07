@echo off
setlocal
cd /d "%~dp0"
set "VSROOT="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Install Visual Studio C++ Desktop tools and a Windows 10 or 11 SDK.
  exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (
  echo Install Visual Studio C++ Desktop tools and a Windows 10 or 11 SDK.
  exit /b 1
)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build mkdir build
if not exist bin mkdir bin
pushd build
rc /nologo /fo version.res ..\src\version.rc || (popd & exit /b 1)
rem The music engine now lives in EdgeIsland.exe. Only the engine files are
rem compiled here; the retired standalone panel (src\music\main.cpp and
rem panel.cpp) must never add a second executable or a second wWinMain.
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 /I..\src ..\src\*.cpp ..\src\music\brave.cpp ..\src\music\cdp.cpp ..\src\music\library.cpp ..\src\music\runtime.cpp ..\src\music\page.cpp version.res /Fe:..\bin\EdgeIsland.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF windowsapp.lib gdiplus.lib user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib shlwapi.lib uuid.lib dwmapi.lib powrprof.lib dxva2.lib comctl32.lib advapi32.lib wtsapi32.lib uiautomationcore.lib ws2_32.lib iphlpapi.lib bcrypt.lib pdh.lib winhttp.lib winmm.lib mfplat.lib mf.lib mfreadwrite.lib mfuuid.lib propsys.lib wbemuuid.lib dwrite.lib d2d1.lib windowscodecs.lib psapi.lib version.lib
if errorlevel 1 (popd & exit /b 1)
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DWINAPI_FAMILY=WINAPI_FAMILY_APP ..\package\NotificationAccess.cpp /Fe:..\bin\NotificationAccess.exe /link /APPCONTAINER /SUBSYSTEM:WINDOWS windowsapp.lib
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
