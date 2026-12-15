@echo off
setlocal
call "F:\SkyrimTrace\BuildTools2022\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1

set ROOT=F:\gemini work\skyrim\StockingOilStandalone
set EXT=%ROOT%\external
set OUT=%ROOT%\build
set FXC=C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"

echo === Compiling Standalone Pixel Shader (DXBC) ===
"%FXC%" /nologo /T ps_5_0 /E main /O3 /Fh "%ROOT%\src\oil_ps_dxbc.h" /Vn g_StockingOilOverlayPS_DXBC "%ROOT%\shaders\StockingOilOverlay.hlsl"
if errorlevel 1 exit /b 1

set INC=/I"%ROOT%\src" /I"%EXT%\imgui" /I"%EXT%\imgui\backends" /I"%EXT%\minhook\include" /I"%EXT%\json"
set CFLAGS=/nologo /O2 /MD /EHsc /utf-8 /std:c++17 /W3 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /Fo"%OUT%\obj\\"

echo === Compiling MinHook ===
cl /nologo /O2 /MD /W2 /I"%EXT%\minhook\include" /I"%EXT%\minhook\src" /Fo"%OUT%\obj\\" /c ^
    "%EXT%\minhook\src\buffer.c" ^
    "%EXT%\minhook\src\hook.c" ^
    "%EXT%\minhook\src\trampoline.c" ^
    "%EXT%\minhook\src\hde\hde64.c"
if errorlevel 1 exit /b 1

echo === Compiling ImGui ===
cl %CFLAGS% %INC% /c ^
    "%EXT%\imgui\imgui.cpp" ^
    "%EXT%\imgui\imgui_draw.cpp" ^
    "%EXT%\imgui\imgui_tables.cpp" ^
    "%EXT%\imgui\imgui_widgets.cpp" ^
    "%EXT%\imgui\backends\imgui_impl_win32.cpp" ^
    "%EXT%\imgui\backends\imgui_impl_dx11.cpp"
if errorlevel 1 exit /b 1

echo === Compiling StockingOilStandalone ===
cl %CFLAGS% %INC% /c ^
    "%ROOT%\src\config_store.cpp" ^
    "%ROOT%\src\ui_menu.cpp" ^
    "%ROOT%\src\smf_bridge.cpp" ^
    "%ROOT%\src\hooks.cpp" ^
    "%ROOT%\src\main.cpp"
if errorlevel 1 exit /b 1

echo === Linking StockingOil.dll ===
link /nologo /DLL /OUT:"%OUT%\StockingOil.dll" "%OUT%\obj\*.obj" d3d11.lib dxgi.lib dinput8.lib dxguid.lib user32.lib gdi32.lib ole32.lib windowscodecs.lib
if errorlevel 1 exit /b 1

echo === Checking DLL exports ===
dumpbin /exports "%OUT%\StockingOil.dll" | findstr /I "SKSEPlugin"
echo === STANDALONE BUILD SUCCEEDED ===
