# Changelog

Changes of this fork relative to the [original project](docs/original-project.md), newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). What is not released yet is under *Unreleased*.

Entries marked **Reflash** require writing the firmware to the board again.

## Unreleased

## v0.12.0 - 1 January 2027

The first release. What was tested is in the [release notes](docs/releases/v0.12.0.md).

### Added

- **Reflash:** the board reports its version. The host program compares it when it connects and says in the terminal and on the page if the
  firmware has to be written again. Firmware from before this change still works, but is reported as older.
- Documentation: architecture with block diagrams, oscillator theory, firmware installation, decoders and their sources, test coverage.
- Issue and pull request templates, contribution guide, list of contributors, this changelog.
- The host program runs on Windows without WSL, with sound. Tested with a simulated board only.
- `.gitattributes`: LF line endings on all systems.
- Sound on Linux, through `aplay` from `alsa-utils`. A pipe is no longer required.
- `tests/`: a test script, and a simulated board to test the program and try the page without hardware.
- `scripts/`: flash the firmware and start the program with one command on Windows, macOS and Linux.
- APRS: objects, items and positions with omitted digits appear on the map.
- A ready-made firmware file, to flash in the terminal or the browser without ESP-IDF, and the script that builds it.
- A ready-made Windows package, to flash the board and run the program without installing anything, and the script that builds it.
- `windows/`: scripts to set up, flash and start inside a copy of the repository on Windows, without installing tools.
- GitHub runs the tests on Linux, macOS and Windows with every change, builds the firmware and the Windows package, and prepares releases
  as drafts.
- **Reflash:** support for the Seeed XIAO ESP32-C6, now the main board of this fork. The firmware recognizes it and switches its antenna on.
  The page has buttons for the onboard antenna, the U.FL connector and none. Option `-a` does the same.
- `src/firmware/bin`: backups of the last ready-made firmware files, in case there is no recent release.
- `windows/local`: the Windows program and the flash tool, so that a copy of the repository works without a release. `setup.bat` uses them
  if there is no release, or with `--local`, and shows the full paths.
- The program says why it finds no board, in the terminal and on the page: none connected, no answer, other firmware, or no samples.
- **Reflash:** if the receiver does not start, the board still connects and names the step that failed. The program shows it in the terminal
  and on the page, and the cause of the last restart in the terminal.
- README: known issues.
- The page has a bar at the top: connect and disconnect, the state, and the name, ID, port and version of the board. *About* has the
  versions, the credits and links to the instructions.
- Boards can be changed while the program runs: unplug one and plug in another, or choose from the list of connected boards. *Disconnect*
  frees the port, for example to flash the board.
- *Lock* keeps the mouse from changing the frequency, and *Back* returns to the previous one.
- Presets of your own, with names.
- Diagnostics for real boards: `windows\diagnose.bat` and `scripts/diagnose.sh` check the connection, the receiver, all ranges and the antennas,
  and write a report to send, with a form for it. Taken over from
  [yet-another-esp32-sdr](https://github.com/LC-Linkous/yet-another-esp32-sdr), without the need for Python.
- README: which boards need an external antenna.
- Light theme, with a button at the top.
- Recordings on the page: sound as WAV, the raw signal as SigMF. They are in the folder `recordings`, and can be downloaded. The spectrum can be
  saved as a picture or as CSV, the packets as CSV. `-R` decodes the SigMF recordings.
- Bands at the bottom of the page: a click tunes, dragging opens that part in the wide view. Before, a click opened the band plan.
- Frequencies can be typed with a unit, and the unit is shown.
- README: list of the differences of the page, badges for the status and for board reports.
- Recordings: another folder can be chosen on the page. The choice is kept.
- The page says which frequency you are listening to, or why there is no sound. This is in one group with the mute button and the volume.
- The wide view labels the parts that the chip cannot tune to. Before, they were empty without a reason.
- Register search: an experiment that looks for a way below 363 MHz in the undocumented registers of the oscillator, and writes a report. It works
  with the present firmware. Tested with a simulated board only.
- Register search: result of the first real board, no new ratio, and a table of what the registers do.
- The program writes the firmware to the board itself: `src/run flash`, and `windows\flash-board.bat`. `esptool` and Python are no longer needed.
  Compared with esptool v5.7.0 on a simulated bootloader: the same commands. Tested with a XIAO on Linux.
- README: table of all frequencies that the chip can tune to, with the gaps.
- README: first reception of a handheld radio with the ratio 1/6, at 445, 446 and 449 MHz.
- The sound can be played in the browser instead of by the program: click the line next to *Mute*.
- README: how to tell signals from lines of the board itself, and what was received.
- *Auto squelch*: silent until there is a signal, without a threshold to set.
- *Calibrate*: corrects the error of the crystal with a transmitter of which you know the frequency. Kept for each board.
- A button at the top switches the antenna of the XIAO off and on again, to see what comes from the board itself.

### Changed

- The formats of the data sent over USB are defined once, in `src/firmware/main/protocol.h`, instead of separately in firmware and host
  program. The formats are the same as before.
- The README has a quick start and the installation guide complete steps for Windows, macOS and Linux.
- The README describes this fork. The original one is in `docs/original-project.md`.
- The images of the original project moved from `docs/` to `media/original/`.
- README: what can be received, a list of parts and boards, a comparison with the original, and shorter steps for Windows. Architecture: separate sections for the
  original and the current code, with a new block diagram.
- **Reflash: the base of the firmware now comes from [yet-another-esp32-sdr](https://github.com/LC-Linkous/yet-another-esp32-sdr):** its start,
  its USB connection and its health report. The ranges, modes and decoders are the same as before.
- **Reflash:** the host can restart the board over USB, so that the XIAO can be flashed again without its buttons.
- The page starts with the sections Receiver and Tuning open. This also closes the others once in browsers that have used it before.
- The status line says in words how the reception is. The numbers are in its tooltip.
- README: new badges, tag line and screenshot.
- The button *Tuner* is now *Hide controls* and *Show controls*, at the left. Its name did not say that it hides the controls.
- Bands at the bottom of the page: what the board can receive has more room, the part below 300 MHz less.
- Saved and built-in presets are separate groups with a label.

### Fixed

- The test of the `rtl_tcp` sample rate failed if the computer paused for a few seconds, for example on macOS in the CI.
- `./flash` ended without any message where `/bin/sh` is dash, as on Debian and Ubuntu. It now runs in bash, and says so if ESP-IDF is
  missing or cannot be set up.
- `./run web` ended on Linux because there is no direct audio output. It now continues without audio.
- A failed start, for example because the port of the page was in use, erased the file given with `-r` or `-w`. The files are now created
  last.
- A DMR message with a position that is not a number stopped the packet list of the page until the program was restarted.
- The `rtl_tcp` port took requests of web pages for commands, so that a page could retune the radio. Such connections are now closed.
- Wi-Fi and Bluetooth LE scans could not be switched off separately, and adding the 5 GHz scan switched both off.
- Digits typed into a text field changed the frequency if the mouse pointer was on the frequency display.
- Every error in the script of the page was shown as "No connection to the host program". Errors now appear with their text, and in the
  browser console.
- DMR text messages lost their first character if it was, for example, a curly quote, a dash or a letter such as č.
- Raw data of APRS weather stations was taken for a compressed position and shown at a wrong place.
- POCSAG: a damaged codeword could split a message in two, both marked as valid, the second with an invented address.
- `-R FILE -w -` created a file named `-` instead of writing to the standard output.
- Volume and mute had no effect with `-w -`. WAV files are still written at full level.
- Errors when writing audio, such as a full disk or a closed pipe, were ignored or ended the program without restoring the terminal.
- Invalid option values, such as `-g foo` or `-P 80x`, were accepted as 0 or in part. The program now names the option and the valid range.
- A port without permission, or in use, was reported as "no board found" or not at all. The program now says what is wrong.
- On Linux, the search for the board sent commands to every `/dev/ttyACM*` device, such as a 3D printer. It now checks the USB ID.
- **Reflash:** if the capture unit of the chip stopped, the board hung until RESET was pressed. It now recovers. Never observed so far.
- After a change of the frequency, the start of the next reply could be taken for samples: clicks, and no Wi-Fi frames at 5 GHz. Fixed in
  the host program, also for boards with older firmware.
- **Reflash:** the firmware completes the frame in progress when a command ends the sample stream, instead of cutting it off.
- Channel occupancy at 5 GHz: the lowest 17 MHz of the band were never measured and appeared as free.
- The web server accepted any number of connections, and waited for each request without a limit. Now up to 32, and 5 s.
- A second `rtl_tcp` client was accepted, but waited without any message until the first one had disconnected. It is now rejected.
- DMR messages in the format of a manufacturer were read as standard ones, with invented IDs and positions.
- Remote ID: flight UUIDs and session IDs, which are binary, were shown as garbled text. They now appear in hexadecimal.
- **Reflash:** the board did not connect to the XIAO ESP32-C6 test board at all. The firmware no longer switches its USB connection off and on
  at the start. Not confirmed on a board yet.
- The program waits for a board that restarts when its port is opened, instead of giving up after 0.5 s.
- Windows: after an update of the repository, `flash-board.bat` and `run-sdr.bat` kept using the old files. They now take the new ones.
- Tests: the check of the `rtl_tcp` rate failed if the computer paused during the measurement, as on GitHub.
- macOS: when the program closed the port, the command that stops the board could get lost, and the board kept sending.
- Windows: closing the window of the program now ends it properly: recordings are completed and the board stops sending.
- The page said *Now listening* also if there was no audio output. It now says why there is none.
- Linux: the sound goes through PipeWire or PulseAudio if possible, so that it uses the output and the volume of the desktop. It also starts later, if
  there was no output at the start.
- The program says what to do if it is already running. Before, it only said that the address is in use.
- Linux and macOS: samples were lost if the program was held up for a moment. They are now read separately and stored. The status line says whether
  the board could not send them, or whether they were lost later.
- The status line in a narrow terminal began a new line with every update.
- The display and the sound were late after the program had been held up. It now continues with the present, and the tooltip of the status line has the
  delay and the load of the computer. Nothing is skipped while you record.
- Wide view: single stripes that fill exactly 20 MHz, a disturbance in the chip, are left out.

## Start of the fork, 2026-12-31

Based on commit `e201b8a` of [kbeckmann/esp32-multiband-sdr](https://github.com/kbeckmann/esp32-multiband-sdr), 2026-12-29.
