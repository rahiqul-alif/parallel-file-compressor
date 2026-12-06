@echo off
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if not errorlevel 1 goto build

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSDIR=%%i"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul

:build
if not exist build mkdir build
cl /nologo /EHsc /W4 /O2 /std:c++17 /DUNICODE /D_UNICODE /Iinclude src\main.cpp src\image.cpp src\extract.cpp src\compressor.cpp src\pipeline.cpp src\io.cpp src\archive.cpp Cabinet.lib /Fobuild\ /Febuild\alifz.exe
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)
echo BUILD OK

rc /nologo /fo build\app.res app.rc
if errorlevel 1 (
    echo ICON BUILD FAILED
    exit /b 1
)
cl /nologo /EHsc /W4 /O2 /std:c++17 /DUNICODE /D_UNICODE /Iinclude src\gui.cpp src\views.cpp src\preview.cpp src\image.cpp src\extract.cpp src\compressor.cpp src\pipeline.cpp src\io.cpp src\archive.cpp build\app.res Cabinet.lib advapi32.lib user32.lib gdi32.lib ole32.lib shell32.lib dwmapi.lib uuid.lib /Fobuild\ /Febuild\ParallelFileCompressor.exe /link /SUBSYSTEM:WINDOWS
if errorlevel 1 (
    echo GUI BUILD FAILED
    exit /b 1
)
echo GUI BUILD OK