@echo off
rem SPDX-License-Identifier: GPL-3.0-only
rem
rem Put the Windows program, the firmware and the flash tool into this folder:
rem
rem	windows\setup.bat            from the release on GitHub. If there is none, or no
rem	                             connection, from the files in this repository
rem	windows\setup.bat --local    from the files in this repository, no download
rem	windows\setup.bat FILE.zip   from a zip file of a release
rem	windows\setup.bat FILE.bin   like --local, but with this firmware
rem
rem flash-board.bat and run-sdr.bat do the same as --local if the files are missing,
rem or older than this repository.

setlocal
set "version=v0.11.0"
set "name=esp32-multiband-sdr-windows-%version%.zip"
set "url=https://github.com/LC-Linkous/esp32-multiband-sdr/releases/download/%version%/%name%"
set "status=1"
rem Part of Windows 10 and 11. The full path, as Git has a tar that cannot unzip.
set "tools=%SystemRoot%\System32"
for %%i in ("%~dp0.") do set "here=%%~fi"
for %%i in ("%~dp0..") do set "repo=%%~fi"
set "firmware=%repo%\src\firmware\bin\%version%\esp32-multiband-sdr-esp32c6-%version%.bin"

if "%~1"=="" goto download
if /i "%~1"=="--local" goto local
if /i "%~x1"==".zip" goto given_zip
if /i "%~x1"==".bin" goto given_bin
echo "%~1" is not --local, a .zip or a .bin file.
goto end

:download
set "zip=%TEMP%\%name%"
echo Looking for the release:
echo   %url%
"%tools%\curl.exe" -fsIL -o nul "%url%"
if errorlevel 1 goto no_release
echo Downloading it, 16 MB, to:
echo   %zip%
"%tools%\curl.exe" -fL --progress-bar -o "%zip%" "%url%"
if errorlevel 1 goto no_release
goto unpack

:no_release
echo There is no release %version% yet, or no connection. Using the files in this
echo repository instead.
echo.
goto local

:given_zip
set "zip=%~f1"
if exist "%zip%" goto unpack
echo The file does not exist:
echo   %zip%
goto end

:unpack
echo Unpacking:
echo   %zip%
rem Files of an older version must not remain.
del "%here%\esp32-multiband-sdr-*.bin" 2>nul
"%tools%\tar.exe" -xf "%zip%" --strip-components=1 -C "%here%"
if errorlevel 1 goto no_write
copy /y "%here%\local\VERSION.txt" "%here%" >nul
goto done

:given_bin
set "firmware=%~f1"

:local
if not exist "%firmware%" goto no_firmware
if not exist "%here%\local\sdr.exe" goto no_local
echo Program and flash tool:
echo   %here%\local
echo Firmware:
echo   %firmware%
rem A copy first: the firmware can be one of the files that are deleted.
set "copy=%TEMP%\esp32-multiband-sdr-setup.bin"
copy /y "%firmware%" "%copy%" >nul
if errorlevel 1 goto no_write
del "%here%\esp32-multiband-sdr-*.bin" 2>nul
copy /y "%here%\local\*.*" "%here%" >nul
if errorlevel 1 goto no_write
set "to=%here%\esp32-multiband-sdr-esp32c6-%version%.bin"
if /i "%~x1"==".bin" set "to=%here%\esp32-multiband-sdr-esp32c6-custom.bin"
copy /y "%copy%" "%to%" >nul
if errorlevel 1 goto no_write
del "%copy%"

:done
echo Copied to:
echo   %here%
echo.
set "status=0"
rem Called by another script, which goes on by itself.
if defined SDR_AUTO goto end
echo Done. Next:
echo   windows\flash-board.bat    once, writes the firmware to the board
echo   windows\run-sdr.bat        starts the program
goto end

:no_firmware
echo The firmware does not exist:
echo   %firmware%
goto end

:no_local
echo The files of the repository are missing:
echo   %here%\local
echo Get them again with: git checkout -- windows
goto end

:no_write
echo Cannot write the files to:
echo   %here%
echo If the program is running, close it first.

:end
if "%~1"=="" pause
exit /b %status%
