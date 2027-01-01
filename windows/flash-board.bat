@echo off
rem Writes the firmware in this folder to the board. The port and the number of
rem the board in the list below can be given:
rem flash-board.bat COM5 2
setlocal
title esp32-multiband-sdr: flash the board
cd /d "%~dp0"
set "status=1"
set "port=%~1"
set "board=%~2"
if not exist esptool.exe goto not_unzipped

echo This writes the firmware to the board and replaces what is on it.
echo It is needed once, and again for a new version.
echo.
if defined board goto check_board
echo Which board is it?
echo   1  two USB ports, marked UART and USB, such as ESP32-C6-DevKitC-1
echo   2  Seeed XIAO ESP32-C6, antenna on the board
echo   3  Seeed XIAO ESP32-C6, own antenna on the small round connector
echo.
set /p "board=Type the number and press Enter: "
echo.

:check_board
set "pattern="
if "%board%"=="1" set "pattern=esp32-multiband-sdr-esp32c6-v*.bin"
if "%board%"=="2" set "pattern=esp32-multiband-sdr-xiao-esp32c6-v*.bin"
if "%board%"=="3" set "pattern=esp32-multiband-sdr-xiao-esp32c6-external-antenna-v*.bin"
if not defined pattern goto bad_board
set "file="
for %%f in (%pattern%) do set "file=%%f"
if not defined file goto not_unzipped
if defined port goto check_port

if "%board%"=="1" echo Plug a USB cable into the port of the board that is marked UART.
if not "%board%"=="1" echo Plug in the board.
pause
echo.
echo Ports:
powershell -NoProfile -Command "Get-CimInstance Win32_PnPEntity | Where-Object Name -match '\(COM\d+\)' | ForEach-Object { if ($_.DeviceID -match 'VID_303A&PID_1001') { '  ' + $_.Name + '   built-in USB of the chip' } else { '  ' + $_.Name } }"
echo.
if "%board%"=="1" echo It is the one that is NOT the built-in USB of the chip.
if not "%board%"=="1" echo It is the one with the built-in USB of the chip.
echo Nothing in the list? Try another cable, it must carry data. Then start
echo this file again.
echo.
set /p "port=Type the port, for example COM5, and press Enter: "

:check_port
if not defined port goto bad_port
if /i not "%port:~0,3%"=="COM" goto bad_port
if "%port:~3%"=="" goto bad_port
for /f "delims=0123456789" %%i in ("%port:~3%") do goto bad_port

echo.
echo Writing %file%
echo Do not unplug the board. This takes about a minute.
echo.
esptool.exe --chip esp32c6 --port %port% --baud 460800 write-flash 0x0 "%file%"
set "status=%errorlevel%"
echo.
if not "%status%"=="0" goto failed
if "%board%"=="1" echo Done. Now plug a cable into the port marked USB and start run-sdr.bat.
if not "%board%"=="1" echo Done. Now unplug the board, plug it in again and start run-sdr.bat.
goto end

:bad_board
echo "%board%" is not a board. Type 1, 2 or 3.
goto end

:bad_port
echo "%port%" is not a port. It looks like COM5.
goto end

:not_unzipped
echo Files are missing. With the zip file: unzip the whole folder first. In a
echo copy of the repository: run windows\setup.bat first.
goto end

:failed
echo Flashing failed. Try this:
echo  - Is it the right port? Close other programs that use it.
echo  - Hold BOOT, press RESET, release BOOT, then start this file again. On the
echo    XIAO, the buttons are marked B and R, and the port can get a new number.
echo    The XIAO always needs this if this firmware is already on it.

:end
if "%~1"=="" pause
exit /b %status%
