@echo off
rem Builds build\holointernal.dll with the portable w64devkit GCC in %LOCALAPPDATA%\w64devkit
rem (Press END in the game console first so the old DLL is unloaded, or the file will be locked.)
setlocal
set "PATH=%LOCALAPPDATA%\w64devkit\bin;%PATH%"
set "ROOT=%~dp0"
set "MH=%ROOT%third_party\minhook"
set "IG=%ROOT%third_party\imgui"
set "OBJ=%ROOT%build\obj"
rem Quoted so cmd doesn't treat < > as redirection when %IMCFG% expands.
set IMCFG="-DIMGUI_USER_CONFIG=<holo_imconfig.h>" "-I%ROOT%src"
if not exist "%OBJ%" mkdir "%OBJ%"

rem Third-party objects are only built once (delete build\obj to force a rebuild).
for %%f in (hook buffer trampoline) do if not exist "%OBJ%\%%f.o" gcc -O2 -c "%MH%\src\%%f.c" -I"%MH%\include" -o "%OBJ%\%%f.o" || goto fail
if not exist "%OBJ%\hde64.o" gcc -O2 -c "%MH%\src\hde\hde64.c" -o "%OBJ%\hde64.o" || goto fail
for %%f in (imgui imgui_draw imgui_tables imgui_widgets) do if not exist "%OBJ%\%%f.o" g++ -std=c++17 -O2 %IMCFG% -c "%IG%\%%f.cpp" -I"%IG%" -o "%OBJ%\%%f.o" || goto fail
for %%f in (imgui_impl_dx11 imgui_impl_win32) do if not exist "%OBJ%\%%f.o" g++ -std=c++17 -O2 %IMCFG% -c "%IG%\backends\%%f.cpp" -I"%IG%" -I"%IG%\backends" -o "%OBJ%\%%f.o" || goto fail

g++ -std=c++17 -O2 -shared -static -s -Wall %IMCFG% -I"%MH%\include" -I"%IG%" -I"%IG%\backends" -o "%ROOT%build\holointernal.dll" ^
    "%ROOT%src\dllmain.cpp" ^
    "%OBJ%\hook.o" "%OBJ%\buffer.o" "%OBJ%\trampoline.o" "%OBJ%\hde64.o" ^
    "%OBJ%\imgui.o" "%OBJ%\imgui_draw.o" "%OBJ%\imgui_tables.o" "%OBJ%\imgui_widgets.o" ^
    "%OBJ%\imgui_impl_dx11.o" "%OBJ%\imgui_impl_win32.o" ^
    -ld3d11 -ldxgi -ld3dcompiler -ldwmapi -lgdi32 -limm32 -lwindowscodecs -lole32 -luuid -luser32 || goto fail

echo [+] Built build\holointernal.dll
pause
exit /b 0
:fail
echo [!] Build failed
pause
exit /b 1
