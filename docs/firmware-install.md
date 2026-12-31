# Installing the firmware

From a new board to the first signal. This guide includes workarounds for known problems on
Linux, which are not fixed in the code yet.

**Status:** the original was developed and tested on macOS. On Linux, the host program builds and its self-tests pass. Flashing and
operating a board on Linux have not been confirmed yet: please [report](https://github.com/LC-Linkous/esp32-multiband-sdr/issues) how it went.

## 1. What you need

- **An ESP32-C6 board with two USB ports,** UART and native USB, and at least 4 MB of flash. Other ESP32 chips do not work: the
  firmware uses undocumented registers of the C6.
- **Two USB data cables.** Charging cables without data lines are a common cause of trouble.
- **macOS or Linux** with a C compiler. Windows is not supported; WSL2 is untested.
- **ESP-IDF 6.1.** The firmware calls internal functions of Espressif's PHY library, so other versions may not build or work.

The firmware replaces what is on the board. The hardware is not modified, and any other firmware can be flashed again later.

## 2. Install ESP-IDF 6.1

`src/flash` expects ESP-IDF in `~/esp/esp-idf`, or at the path in `IDF_PATH`. These steps follow Espressif's
[command line installation](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32c6/get-started/linux-macos-setup-legacy.html).
Espressif now calls it the legacy method and recommends its installation manager instead. If you use that, set `IDF_PATH`.

Prerequisites on Debian and Ubuntu:

```sh
sudo apt-get install git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build ccache \
	libffi-dev libssl-dev dfu-util libusb-1.0-0 build-essential
```

On macOS, with [Homebrew](https://brew.sh/):

```sh
xcode-select --install
brew install cmake ninja dfu-util ccache python3
```

Then on both:

```sh
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1 --single-branch --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32c6
```

## 3. Get the source

```sh
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr/src
```

## 4. Connect the board and find the ports

Connect **both** ports. The UART port is for flashing, the native USB port for operation.

```sh
ls /dev/cu.usbmodem* /dev/cu.usbserial*   # macOS
ls /dev/ttyACM* /dev/ttyUSB*              # Linux
```

To tell them apart, disconnect one and list again.

On Linux, your user needs access to serial ports. On Debian and Ubuntu that is the group `dialout`. Log out and in again afterward:

```sh
sudo usermod -aG dialout "$USER"
```

## 5. Flash

```sh
./flash -p PORT        # macOS
bash ./flash -p PORT   # Linux, see below
```

`PORT` is the UART port. The first build takes several minutes. The settings, including the target chip, come from
`firmware/sdkconfig.defaults`.

**Why `bash` on Linux:** where `/bin/sh` is dash, as on Debian and Ubuntu, `./flash` ends without any message. ESP-IDF's `export.sh`
does not run in dash, and the script hides its output.

**Flash again when the program asks for it.** After an update, it reports `The firmware is older than this program` in the terminal and on
the page if both do not match.

## 6. Start the host program

macOS:

```sh
./run web
```

Linux, where the program has no direct audio output and `./run web` therefore exits:

```sh
./run -w /dev/null web   # without audio
./run -w - web | aplay   # with audio
```

Then open <http://localhost:8073>. macOS opens it by itself. The native USB port is detected automatically. With several serial devices
connected, name it with `-d PORT`: detection sends a command to every `/dev/ttyACM*` or `/dev/cu.usbmodem*` device in turn, including
those that are not this board.

## 7. Check that it works

1. Without a board, `./run --test` runs the self-tests of the host program. The last line must be `all passed`. Takes approx. 20 s.
2. With the board, press the preset **Xtal 2240**. A constant tone confirms reception. It is a harmonic of the on-board crystal and
   needs no antenna signal. Without audio, look for the carrier in the spectrum.
3. Measure the crystal error with a signal of known frequency and pass it with `-p`, see
   [Oscillator theory](oscillator-theory.md#7-crystal-error).

## Troubleshooting

| Symptom | Cause and remedy |
|---|---|
| `./flash` prints nothing and returns at once | dash, see step 5: use `bash ./flash` |
| `ESP-IDF Python virtual environment ... not found` | `./install.sh esp32c6` was not run, or `IDF_PATH` points to a different copy |
| flashing cannot connect | wrong port or charging cable. Otherwise hold BOOT, press RESET, release BOOT, and repeat |
| `audio output not available, use -w` | Linux: see step 6 |
| `no board found` | native USB port not connected, no permission for the port (step 4), or firmware not flashed. The message is the same for all three |
| `The firmware is older than this program` | flash again, step 5. The program continues, but may not work correctly |
| `The firmware is newer than this program` | update the source and start `./run` again |
| the board no longer responds | press RESET. The firmware disables the watchdogs, so it does not recover by itself |
| page cannot be opened from another computer | by design. `-A` permits it, **without a password**: only in a trusted network |

`-r FILE` overwrites an existing file at once, even if the program then fails to start. Use a new name for each recording.
