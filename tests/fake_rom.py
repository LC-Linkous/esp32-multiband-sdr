#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Simulated bootloader in the ROM of the ESP32-C6, for sdr flash.

After the checksum has been read, it is a simulated board with the new firmware.
Checked against esptool v5.7.0, which writes to it with:

    esptool --chip esp32c6 --no-stub --before no-reset --after no-reset \
        --port PORT write-flash --flash-size 4MB 0x0 FILE
"""
import functools
import hashlib
import operator
import os
import select
import struct
import time

from fake_board import Board

WDT_KEY = 0x50d83aa1
# For esptool, which asks the flash chip: command done, and its ID, 4 MB.
FLASH_CHIP = {0x60003000: 0, 0x60003058: 0x1640ef}


class Rom(Board):
    """@fault: "chip": a different one, "locked", "bits": one is written wrong,
    "lost": does not answer to one block in the middle
    @strict: refuse to write until the watchdogs are stopped
    """

    def __init__(self, fault=None, strict=True, **how):
        self.rom = True
        self.problem = fault
        self.strict = strict
        self.flash = bytearray(b"\xff" * (4 << 20))
        self.write = None  # [size, block size, address, blocks]
        self.attached = False
        self.registers_32 = {0x600b1c00: 1 << 31, 0x600b1c1c: 0}
        self.open = {}  # protection registers
        self.errors = []
        self.log = []
        super().__init__(**how)

    def _read(self):
        data = b""
        while self.rom and not self.stopped:
            try:
                if not select.select([self.master], [], [], 0.1)[0]:
                    continue
                data += os.read(self.master, 4096)
            except BlockingIOError:
                continue
            except (OSError, ValueError):
                return
            while data.count(b"\xc0") >= 2:
                start = data.index(b"\xc0")
                end = data.index(b"\xc0", start + 1)
                frame = data[start + 1:end]
                # Two in a row: the end of one frame and the start of the next.
                data = data[end + (1 if frame else 0):]
                if frame:
                    self._frame_in(frame.replace(b"\xdb\xdc", b"\xc0")
                                   .replace(b"\xdb\xdd", b"\xdb"))
        super()._read()

    def _answer(self, op, value=0, data=b"", error=0):
        if error:
            self.errors.append((op, error))
        out = struct.pack("<BBHI", 1, op, len(data) + 4, value) + data + \
            bytes([error > 0, error, 0, 0])
        out = out.replace(b"\xdb", b"\xdb\xdd").replace(b"\xc0", b"\xdb\xdc")
        self._write(b"\xc0" + out + b"\xc0")

    def _frame_in(self, frame):
        way, op, size, check = struct.unpack("<BBHI", frame[:8])
        data = frame[8:]
        self.log.append((op, data[:20]))
        if way or size != len(data):
            self._answer(op, error=5)
            return
        words = struct.unpack(f"<{size // 4}I", data[:size // 4 * 4])
        if op == 0x08:
            good = data == b"\x07\x07\x12\x20" + 32 * b"\x55"
            for _ in range(8):
                self._answer(op, 0x20120707, error=0 if good else 5)
        elif op == 0x0a:
            self._answer(op, self.registers_32.get(words[0], 0)
                         if words[0] not in FLASH_CHIP
                         else FLASH_CHIP[words[0]])
        elif op == 0x09:
            address, value = words[:2]
            guard = {0x600b1c00: 0x600b1c18, 0x600b1c1c: 0x600b1c20}
            if address in guard.values():
                self.open[address] = value == WDT_KEY
            if address not in guard or self.open.get(guard[address]):
                self.registers_32[address] = value
            self._answer(op)
        elif op == 0x0b:
            self._answer(op, error=0 if words[1] <= len(self.flash) else 5)
        elif op == 0x0d:
            self.attached = True
            self._answer(op)
        elif op == 0x14:
            chip = 5 if self.problem == "chip" else 13
            flags = 1 if self.problem == "locked" else 0
            self._answer(op, data=struct.pack("<IB7BII", flags, 0, *[0] * 7,
                                              chip, 0))
        elif op == 0x02:
            self._begin(words)
        elif op == 0x03:
            self._data(words, data[16:], check)
        elif op == 0x13:
            address, length = words[:2]
            text = hashlib.md5(self.flash[address:address + length])
            self._answer(op, data=text.hexdigest().encode())
            self.rom = not self.strict
        else:
            self._answer(op, error=5)

    def _safe(self):
        return self.registers_32[0x600b1c00] >> 31 == 0 and \
            self.registers_32[0x600b1c1c] >> 18 & 1

    def _begin(self, words):
        erase, blocks, block, address = words[:4]
        bad = len(words) != 5 or words[4] or not self.attached or \
            block > 0x400 or address % 4096 or blocks * block < erase
        if bad or self.strict and not self._safe():
            self._answer(0x02, error=6)
            return
        time.sleep(0.2)
        end = address + -(-erase // 4096) * 4096
        self.flash[address:end] = b"\xff" * (end - address)
        self.write = [block, address, blocks]
        self._answer(0x02)

    def _data(self, words, data, check):
        length, number = words[:2]
        sum_ = functools.reduce(operator.xor, data, 0xef)
        if not self.write or length != len(data) or sum_ != check or \
                number >= self.write[2]:
            self._answer(0x03, error=7)
            return
        if self.problem == "lost" and number == 300:
            self.problem = None
            return
        at = self.write[1] + number * self.write[0]
        old = self.flash[at:at + length]
        # Flash can only clear bits.
        new = bytes(a & b for a, b in zip(old, data)) \
            if any(b != 0xff for b in old) else data
        if self.problem == "bits" and number == 500:
            new = bytes([new[0] ^ 1]) + new[1:]
        self.flash[at:at + length] = new
        self._answer(0x03)


if __name__ == "__main__":
    import sys
    rom = Rom(strict="--any" not in sys.argv)
    print(rom.port, flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
