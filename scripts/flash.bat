@echo off
rem SPDX-License-Identifier: GPL-3.0-only
rem
rem Build the firmware and write it to the board, on Windows:
rem
rem	scripts\flash.bat COM5
rem	scripts\flash.bat COM5 xiao
rem	scripts\flash.bat COM5 xiao-external
rem
rem xiao: Seeed XIAO ESP32-C6, antenna on the board. xiao-external: the same board,
rem antenna on the connector.
rem
rem Works in any terminal and by double-click. Requires ESP-IDF 6.1, installed
rem with the ESP-IDF Installation Manager. See docs\firmware-install.md

setlocal
set "version=v6.1"
set "port=%~1"
set "board=%~2"
set "status=1"

cd /d "%~dp0..\src\firmware"

if defined port goto check
echo Serial ports:
echo.
powershell -NoProfile -Command "Get-CimInstance Win32_PnPEntity | Where-Object Name -match '\(COM\d+\)' | ForEach-Object { if ($_.DeviceID -match 'VID_303A&PID_1001') { '  ' + $_.Name + '   built-in USB of the chip: for the XIAO only' } else { '  ' + $_.Name } }"
echo.
set /p "port=Port, for example COM5: "
set /p "board=XIAO ESP32-C6: type xiao or xiao-external. Other boards: press Enter: "

:check
if not defined port goto bad_port
if /i not "%port:~0,3%"=="COM" goto bad_port
if "%port:~3%"=="" goto bad_port
for /f "delims=0123456789" %%i in ("%port:~3%") do goto bad_port

goto good_port

:bad_port
echo "%port%" is not a port. Example: scripts\flash.bat COM5
goto end

:good_port
echo Flashing the board on %port%. This replaces what is on it.
if defined IDF_PATH goto active

where eim >nul 2>nul
if errorlevel 1 (
	echo ESP-IDF was not found. Install it, or run this in the ESP-IDF terminal.
	echo See docs\firmware-install.md, section Windows.
	goto end
)
call eim run "idf.py -DSDR_BOARD=%board% -p %port% -b 460800 flash" %version%
set "status=%errorlevel%"
goto result

:active
set "python=python"
if exist "%IDF_PYTHON_ENV_PATH%\Scripts\python.exe" set "python=%IDF_PYTHON_ENV_PATH%\Scripts\python.exe"
"%python%" "%IDF_PATH%\tools\idf.py" -DSDR_BOARD=%board% -p %port% -b 460800 flash
set "status=%errorlevel%"

:result
echo.
if "%status%"=="0" (
	echo If the last line above is "Done", connect the port marked USB, or unplug the
	echo XIAO and plug it in again. Then run scripts\start.bat
) else (
	echo Flashing failed. If this firmware is already on a XIAO: hold B, press R,
	echo release B, then try again. See docs\firmware-install.md, "If something goes wrong".
)

:end
rem Keep the window open after a double-click.
if "%~1"=="" pause
exit /b %status%
