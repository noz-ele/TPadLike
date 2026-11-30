@echo off
rem TPadLike tests: build the three test programs and run them in order.
rem Exits non-zero if any build or test fails. Build output goes to tests\out\.
rem Each test creates its own folder under the TEMP directory and removes it on exit.
rem Build and run happen in the same cmd session so the ASan runtime DLL is found on PATH.
setlocal
pushd "%~dp0"
set "SRC=%~dp0.."
set "OUT=%~dp0out"

if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" goto compile
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" goto missing
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vsroot=%%i"
if not defined vsroot goto missing
call "%vsroot%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 goto buildfail

:compile
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\document" mkdir "%OUT%\document"
if not exist "%OUT%\editing" mkdir "%OUT%\editing"
if not exist "%OUT%\oom" mkdir "%OUT%\oom"
set "COMMON=/nologo /std:c++20 /EHsc /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /MT /I"%SRC%""
set "LIBS=user32.lib gdi32.lib comdlg32.lib comctl32.lib shell32.lib imm32.lib usp10.lib dwmapi.lib uxtheme.lib"

echo === build test_document (ASan) ===
cl %COMMON% /Od /Zi /W4 /fsanitize=address /Fo:"%OUT%\document\\" /Fd:"%OUT%\document\vc.pdb" test_document.cpp "%SRC%\document.cpp" "%SRC%\ini.cpp" /link /DEBUG /OUT:"%OUT%\test_document.exe" /PDB:"%OUT%\test_document.pdb" /SUBSYSTEM:CONSOLE
if errorlevel 1 goto buildfail

echo === build test_editing (ASan) ===
cl %COMMON% /Od /Zi /W3 /fsanitize=address /DwWinMain=tpadMain /Fo:"%OUT%\editing\\" /Fd:"%OUT%\editing\vc.pdb" test_editing.cpp "%SRC%\main.cpp" "%SRC%\editor.cpp" "%SRC%\document.cpp" "%SRC%\ini.cpp" %LIBS% /link /DEBUG /OUT:"%OUT%\test_editing.exe" /PDB:"%OUT%\test_editing.pdb" /SUBSYSTEM:CONSOLE
if errorlevel 1 goto buildfail

echo === build test_oom (/O2, no ASan) ===
cl %COMMON% /O2 /W4 /Fo:"%OUT%\oom\\" test_oom.cpp "%SRC%\document.cpp" /link /OUT:"%OUT%\test_oom.exe" /SUBSYSTEM:CONSOLE
if errorlevel 1 goto buildfail

set failed=0
echo.
echo === run test_document ===
"%OUT%\test_document.exe"
if not "%errorlevel%"=="0" set failed=1
echo.
echo === run test_editing ===
"%OUT%\test_editing.exe"
if not "%errorlevel%"=="0" set failed=1
echo.
echo === run test_oom ===
"%OUT%\test_oom.exe"
if not "%errorlevel%"=="0" set failed=1

echo.
if "%failed%"=="0" (echo ALL TESTS PASSED) else (echo SOME TESTS FAILED)
popd
exit /b %failed%

:missing
echo Microsoft Visual C++ x64 build tools were not found.
:buildfail
echo BUILD FAILED
popd
exit /b 1
