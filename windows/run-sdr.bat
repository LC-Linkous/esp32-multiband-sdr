@echo off
rem Starts the program and opens its page in the browser. Options are passed on.
title esp32-multiband-sdr
cd /d "%~dp0"
rem In a copy of the repository, take the files from there, and again after an
rem update: setup.bat notes the version of the repository at that time.
set "SDR_AUTO=1"
set "have="
set "want="
if exist VERSION.txt set /p have=<VERSION.txt
if exist local\VERSION.txt set /p want=<local\VERSION.txt
if not exist sdr.exe set "have="
if exist setup.bat if not "%have%"=="%want%" call setup.bat --local
if not exist sdr.exe (
	echo Unzip the whole folder first, then start this file again.
	pause
	exit /b 1
)
echo Close this window or press Ctrl+C to stop.
echo This may take a moment. A window will open in your default browser.
echo.
sdr.exe web %*
if errorlevel 1 pause
