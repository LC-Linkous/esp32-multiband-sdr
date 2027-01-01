@echo off
rem SPDX-License-Identifier: GPL-3.0-only
rem
rem Put the ready-made Windows program, the firmware and the flash tool into
rem this folder. Needed once after git clone, and again for a new release:
rem
rem	windows\setup.bat
rem	windows\setup.bat C:\Users\me\Downloads\esp32-multiband-sdr-windows-v0.1.0.zip
rem
rem Without a file, it downloads the version below from GitHub.

setlocal
set "version=v0.1.0"
set "name=esp32-multiband-sdr-windows-%version%.zip"
set "url=https://github.com/LC-Linkous/esp32-multiband-sdr/releases/download/%version%/%name%"
set "status=1"
rem Part of Windows 10 and 11. The full path, as Git has a tar that cannot unzip.
set "tools=%SystemRoot%\System32"
set "zip=%~f1"

if not "%~1"=="" goto unpack
set "zip=%TEMP%\%name%"
echo Downloading %name%, 15 MB
"%tools%\curl.exe" -fL --progress-bar -o "%zip%" "%url%"
if errorlevel 1 goto no_download

:unpack
if not exist "%zip%" goto no_file
rem Files of an older version must not remain.
del "%~dp0esp32-multiband-sdr-*.bin" 2>nul
"%tools%\tar.exe" -xf "%zip%" --strip-components=1 -C "%~dp0."
if errorlevel 1 goto no_unpack
echo.
echo Done. Next:
echo   windows\flash-board.bat    once, writes the firmware to the board
echo   windows\run-sdr.bat        starts the program
set "status=0"
goto end

:no_download
echo The download failed. If the release %version% is not published yet, get the
echo zip file from somebody who has it, and give its name:
echo   windows\setup.bat C:\Users\me\Downloads\%name%
goto end

:no_file
echo "%zip%" does not exist.
goto end

:no_unpack
echo Cannot unpack "%zip%". If the program is running, close it first.

:end
if "%~1"=="" pause
exit /b %status%
