@echo off
rem Writes the firmware in this folder to the board. The port can be given:
rem flash-board.bat COM5
setlocal
title esp32-multiband-sdr: flash the board
cd /d "%~dp0"
set "status=1"
set "port=%~1"
set "file="
for %%f in (esp32-multiband-sdr-esp32c6-*.bin) do set "file=%%f"
if not exist esptool.exe goto not_unzipped
if not defined file goto not_unzipped

echo This writes the firmware to the board and replaces what is on it.
echo It is needed once, and again for a new version.
echo.
if defined port goto check
echo Plug a USB cable into the port of the board that is marked UART.
pause
echo.
echo Ports:
powershell -NoProfile -Command "Get-CimInstance Win32_PnPEntity | Where-Object Name -match '\(COM\d+\)' | ForEach-Object { if ($_.DeviceID -match 'VID_303A&PID_1001') { '  ' + $_.Name + '   port marked USB, not for flashing' } else { '  ' + $_.Name } }"
echo.
echo Nothing in the list? Try another cable, it must carry data. Then start
echo this file again.
echo.
set /p "port=Type the port, for example COM5, and press Enter: "

:check
if not defined port goto bad_port
if /i not "%port:~0,3%"=="COM" goto bad_port
if "%port:~3%"=="" goto bad_port
for /f "delims=0123456789" %%i in ("%port:~3%") do goto bad_port

echo.
echo Do not unplug the board. This takes about a minute.
echo.
esptool.exe --chip esp32c6 --port %port% --baud 460800 write-flash 0x0 "%file%"
set "status=%errorlevel%"
echo.
if not "%status%"=="0" goto failed
echo Done. Now plug a cable into the port marked USB and start run-sdr.bat.
goto end

:bad_port
echo "%port%" is not a port. It looks like COM5.
goto end

:not_unzipped
echo Unzip the whole folder first, then start this file again.
goto end

:failed
echo Flashing failed. Try this:
echo  - Is it the right port? Close other programs that use it.
echo  - Hold BOOT, press RESET, release BOOT, then start this file again.

:end
if "%~1"=="" pause
exit /b %status%
