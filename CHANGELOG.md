# Changelog

Changes of this fork relative to the [original project](docs/original-project.md), newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). There are no releases yet, so everything is under *Unreleased*.

Entries marked **Reflash** require writing the firmware to the board again.

## Unreleased

### Added

- **Reflash:** the board reports its version. The host program compares it when it connects and says in the terminal and on the page if the
  firmware has to be written again. Firmware from before this change still works, but is reported as older.
- Documentation: architecture with block diagrams, oscillator theory, firmware installation, decoders and their sources, test coverage.
- Issue and pull request templates, contribution guide, list of contributors, this changelog.
- The host program runs on Windows without WSL, with sound. Tested with a simulated board only.
- `.gitattributes`: LF line endings on all systems.

### Changed

- The formats of the data sent over USB are defined once, in `src/firmware/main/protocol.h`, instead of separately in firmware and host
  program. The formats are the same as before.
- The installation guide has complete steps for Windows, macOS and Linux.
- The README describes this fork. The original one is in `docs/original-project.md`.
- The images of the original project moved from `docs/` to `media/original/`.

### Fixed

- `./flash` ended without any message where `/bin/sh` is dash, as on Debian and Ubuntu. It now runs in bash, and says so if ESP-IDF is
  missing or cannot be set up.
- `./run web` ended on Linux because there is no direct audio output. It now continues without audio.

## Start of the fork, 2026-12-31

Based on commit `e201b8a` of [kbeckmann/esp32-multiband-sdr](https://github.com/kbeckmann/esp32-multiband-sdr), 2026-12-29.
