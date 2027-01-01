@echo off
rem Writes the firmware in this folder to the board. The port can be given:
rem flash-board.bat COM5
setlocal
title esp32-multiband-sdr: flash the board
cd /d "%~dp0"
set "status=1"
set "port=%~1"
rem In a copy of the repository, take the files from there, and again after an
rem update: setup.bat notes the version of the repository at that time.
set "SDR_AUTO=1"
set "have="
set "want="
if exist VERSION.txt set /p have=<VERSION.txt
if exist local\VERSION.txt set /p want=<local\VERSION.txt
if not exist esptool.exe set "have="
if exist setup.bat if not "%have%"=="%want%" call setup.bat --local
set "file="
for %%f in (esp32-multiband-sdr-esp32c6-*.bin) do set "file=%%f"
if not exist esptool.exe goto not_unzipped
if not defined file goto not_unzipped

echo This writes the firmware to the board and replaces what is on it.
echo It is needed once, and again for a new version.
echo.
if defined port goto check_port

echo Plug in the board. If it has two USB ports, use the one marked UART.
pause
echo.
echo Ports:
powershell -NoProfile -Command "Get-CimInstance Win32_PnPEntity | Where-Object Name -match '\(COM\d+\)' | ForEach-Object { if ($_.DeviceID -match 'VID_303A&PID_1001') { '  ' + $_.Name + '   built-in USB of the chip' } else { '  ' + $_.Name } }"
echo.
echo XIAO: type the one with the built-in USB of the chip.
echo Board with two USB ports: type the other one.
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
echo Writing %~dp0%file%
echo Do not unplug the board. This takes about a minute.
echo.
esptool.exe --chip esp32c6 --port %port% --baud 460800 write-flash 0x0 "%file%"
set "status=%errorlevel%"
echo.
if not "%status%"=="0" goto failed
echo Done. XIAO: unplug it and plug it in again. Board with two USB ports: plug a
echo cable into the one marked USB. Then start run-sdr.bat.
goto end

:bad_port
echo "%port%" is not a port. It looks like COM5.
goto end

:not_unzipped
echo Files are missing in:
echo   %~dp0
echo With the zip file: unzip the whole folder first.
goto end

:failed
echo Flashing failed. Try this:
echo  - Is it the right port? Close other programs that use it.
echo  - Hold BOOT, press RESET, release BOOT, then start this file again. On the
echo    XIAO, the buttons are marked B and R, and the port can get a new number.
echo    The XIAO needs this if the version v0.2.0 is on it.

:end
if "%~1"=="" pause
exit /b %status%
