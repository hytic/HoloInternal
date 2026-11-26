@echo off
setlocal
rem Builds holointernal.dll (x64 Release) with MSVC. Needs VS 2019+/Build Tools with "Desktop development with C++".

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [!] Visual Studio / Build Tools not found. Install "Build Tools for Visual Studio" with the C++ workload.
    exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo [!] MSVC C++ tools not installed.
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul || exit /b 1

if not exist "%~dp0build" mkdir "%~dp0build"
pushd "%~dp0build"
set "MH=%~dp0third_party\minhook"
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /LD /I"%MH%\include" "%~dp0src\dllmain.cpp" ^
   "%MH%\src\hook.c" "%MH%\src\buffer.c" "%MH%\src\trampoline.c" "%MH%\src\hde\hde64.c" /Fe:holointernal.dll user32.lib
set ERR=%ERRORLEVEL%
popd
if %ERR%==0 echo [+] Built build\holointernal.dll
exit /b %ERR%
