@echo off
rem SPDX-License-Identifier: GPL-3.0-only
rem
rem Start the program and open its page in the browser, on Windows. Options are
rem passed on, see src\README.md:
rem
rem	scripts\start.bat
rem	scripts\start.bat 433.45 nfm
rem	scripts\start.bat -d COM6
rem
rem Works in any terminal and by double-click. Requires MSYS2 with its compiler,
rem see docs\firmware-install.md. If it is not in C:\msys64, set MSYS2_ROOT.

setlocal
if not defined MSYS2_ROOT set "MSYS2_ROOT=C:\msys64"
set "status=1"

cd /d "%~dp0..\src"

if not exist "%MSYS2_ROOT%\usr\bin\bash.exe" goto no_msys
if not exist "%MSYS2_ROOT%\ucrt64\bin\gcc.exe" goto no_compiler

echo Close this window or press Ctrl+C to stop.
echo This may take a moment. A window will open in your default browser.
echo.
rem CHERE_INVOKING: stay in this folder.
set "MSYSTEM=UCRT64"
set "CHERE_INVOKING=1"
"%MSYS2_ROOT%\usr\bin\bash.exe" -lc "./run web \"$@\"" run %*
set "status=%errorlevel%"
goto end

:no_msys
rem A program that was built before does not require MSYS2.
if not exist sdr.exe (
	echo MSYS2 was not found in %MSYS2_ROOT%. Install it:
	echo   winget install MSYS2.MSYS2
	echo If it is elsewhere, set MSYS2_ROOT to its folder.
	goto end
)
sdr.exe web %*
set "status=%errorlevel%"
goto end

:no_compiler
echo The compiler is missing. Open "MSYS2 UCRT64" from the Start menu and run:
echo   pacman -S mingw-w64-ucrt-x86_64-gcc

:end
rem Keep the window open after a double-click, to show the error.
if not "%status%"=="0" pause
exit /b %status%
