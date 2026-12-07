@echo off
rem Builds Edge Island Music only (src\music). The taskbar app's build.cmd is
rem left alone so the two features can be built independently.
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Install Visual Studio C++ Desktop tools and a Windows 10 or 11 SDK.
  exit /b 1
)
set "VSROOT="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (
  echo Install Visual Studio C++ Desktop tools and a Windows 10 or 11 SDK.
  exit /b 1
)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build\music mkdir build\music
if not exist bin mkdir bin
pushd build\music
cl /nologo /std:c++20 /permissive- /utf-8 /O2 /MT /EHsc /W4 /DUNICODE /D_UNICODE /DNOMINMAX /D_WIN32_WINNT=0x0A00 ^
   /I..\..\src ..\..\src\music\*.cpp ..\..\src\text.cpp ^
   /Fe:..\..\bin\EdgeIslandMusic.exe ^
   /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF ^
   windowsapp.lib gdiplus.lib user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib shlwapi.lib ^
   uuid.lib dwmapi.lib advapi32.lib winhttp.lib psapi.lib version.lib ws2_32.lib
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
