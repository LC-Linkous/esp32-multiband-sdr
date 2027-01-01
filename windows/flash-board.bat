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
if not exist sdr.exe set "have="
if exist setup.bat if not "%have%"=="%want%" call setup.bat --local
set "file="
for %%f in (esp32-multiband-sdr-esp32c6-*.bin) do set "file=%%f"
if not exist sdr.exe goto not_unzipped
if not defined file goto not_unzipped

echo This is needed once, and again for a new version.
echo.
set "where="
if not defined port goto flash

:check_port
if not defined port goto bad_port
if /i not "%port:~0,3%"=="COM" goto bad_port
if "%port:~3%"=="" goto bad_port
for /f "delims=0123456789" %%i in ("%port:~3%") do goto bad_port

set "where=-d %port%"

:flash
sdr.exe flash %where%
set "status=%errorlevel%"
echo.
if not "%status%"=="0" goto failed
echo Next: start run-sdr.bat. Board with two USB ports: use the one marked USB.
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
echo  - Close other programs that use the board.
echo  - Give the port: flash-board.bat COM5
echo  - Hold BOOT, press RESET, release BOOT, then start this file again. On the
echo    XIAO, the buttons are marked B and R, and the port can get a new number.
echo    The XIAO needs this if the version v0.2.0 is on it.
echo  - Use the tool by Espressif, with your port:
echo    esptool.exe --chip esp32c6 --port COM5 write-flash 0x0 %file%

:end
if "%~1"=="" pause
exit /b %status%
