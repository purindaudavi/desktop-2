@echo off
rem Builds Desktop2.exe. "build.bat test" builds src\obj\Desktop2Test.exe instead.
setlocal
cd /d "%~dp0src"
set "VS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
  echo Visual Studio C++ tools were not found. Install "Desktop development with C++" and try again.
  exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
if not exist desktop2.ico powershell -NoProfile -ExecutionPolicy Bypass -File make-icons.ps1
if not exist obj mkdir obj
rc /nologo /fo obj\app.res app.rc || exit /b 1
if "%~1"=="test" goto test
cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /D_CRT_SECURE_NO_WARNINGS /Foobj\ main.cpp obj\app.res /Fe:"..\Desktop2.exe" /link /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
echo Built Desktop2.exe
exit /b 0
:test
cl /nologo /std:c++17 /EHsc /Od /MT /W3 /DD2_TEST /D_CRT_SECURE_NO_WARNINGS /Foobj\t_ main.cpp obj\app.res /Fe:obj\Desktop2Test.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
echo Built src\obj\Desktop2Test.exe
