@echo off
rem Searches the oscillator of the board for further ranges. It takes hours,
rem Ctrl+C ends it with a report. See docs\register-search.md. The port can be
rem given: register-search.bat -d COM5
title esp32-multiband-sdr: register search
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
sdr.exe registers %*
set "status=%errorlevel%"
echo.
echo This folder is:
echo   %cd%
if "%~1"=="" pause
exit /b %status%
