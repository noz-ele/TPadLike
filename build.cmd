@echo off
setlocal
pushd "%~dp0"
if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" goto compile
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" goto missing
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vsroot=%%i"
if not defined vsroot goto missing
call "%vsroot%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 goto fail

:compile
if not exist build mkdir build
rc /nologo /fo build\TPadLike.res TPadLike.rc
if errorlevel 1 goto fail
rem document.cpp holds the text loops (load, search, column math) and is built for speed. The other files are
rem interface code where measured speed is the same either way, so they are built for size.
set "common=/nologo /c /std:c++20 /GL /Gy /MT /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Fo:build\"
cl %common% /O2 document.cpp
if errorlevel 1 goto fail
cl %common% /O1 main.cpp editor.cpp ini.cpp
if errorlevel 1 goto fail
link /nologo build\main.obj build\editor.obj build\document.obj build\ini.obj build\TPadLike.res user32.lib gdi32.lib comdlg32.lib comctl32.lib shell32.lib imm32.lib usp10.lib dwmapi.lib uxtheme.lib /OUT:TPadLike.exe /SUBSYSTEM:WINDOWS /MACHINE:X64 /LTCG /OPT:REF,ICF /MANIFEST:NO
if errorlevel 1 goto fail
popd
exit /b 0

:missing
echo Microsoft Visual C++ x64 build tools were not found.
:fail
popd
exit /b 1
