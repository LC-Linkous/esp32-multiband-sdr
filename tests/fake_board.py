#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Simulated board on a pseudo terminal, for macOS and Linux.

    python3 tests/fake_board.py
    src/run -d PORT web         # with the port it prints

It answers as the firmware does: a constant carrier at 2440 MHz in listen mode,
a fixed pattern in sweeps, and raw captures of zeros. Wi-Fi and Bluetooth scans
find nothing. Zoom and ADS-B are accepted, but return nothing. See
src/firmware/main/protocol.h for the formats.
"""
import cmath
import math
import os
import pty
import random
import select
import struct
import threading
import time
import tty

PROTOCOL = 1  # as in protocol.h
FRAME = 120  # samples
RATE = 100000  # samples per second
CARRIER = 2440e6  # Hz
AMPLITUDE = 3000


def lo_ratio(pll, divider):
    """The main ratio only: 5/6 or 6/6 of the PLL."""
    return pll * 1e3 * (5 if divider else 6) / 6


class Board:
    """A board.

    @protocol: version to report, 0: like firmware without the command V
    @cut: bytes of the next frame that are sent when a command ends the stream,
        like the original firmware
    @xiao: the board has an antenna switch
    @fault: "silent", "text": other firmware, "stuck": answers, but no samples,
        "radio": its receiver did not start
    @carrier: its frequency, Hz
    @hidden: a setting of the registers divides the clock by 12, see _ratios()
    @boot: seconds after opening in which it does not answer, as it restarts
    """

    def __init__(self, protocol=PROTOCOL, cut=0, xiao=False,
                 fault=None, boot=0, carrier=CARRIER, hidden=False):
        self.protocol = protocol
        self.cut = cut
        self.waiting = False  # a command has arrived
        self.xiao = xiao
        self.fault = fault
        self.boot = boot
        self.carrier = carrier
        self.hidden = hidden
        self.pll = 2440000  # kHz
        # Block 0x62. Only the bits in KEPT can be changed.
        self.registers = {16: 0x17, 17: 0x20, 18: 0x01, 2: 0x40}
        self.upset = False  # by bit 0 of register 2, until it is tuned again
        self.quiet = False  # the carrier is switched off
        self.hiccups = 0  # disturbed sections that are still to come
        self.broken = False  # the antenna makes no difference in sweeps
        self.opened = None
        self.antenna = 0
        self.samples = 0  # sent in listen mode
        self.lock = threading.Lock()  # replies and frames do not mix
        self.commands = []
        self.master, self.slave = pty.openpty()
        tty.setraw(self.master)
        tty.setraw(self.slave)
        os.set_blocking(self.master, False)
        self.port = os.ttyname(self.slave)
        self.job = None
        self.stopped = False
        for job in (self._read, self._send):
            threading.Thread(target=job, daemon=True).start()

    def stop(self):
        """Like disconnecting the cable."""
        self.stopped = True
        time.sleep(0.1)
        os.close(self.master)
        os.close(self.slave)

    def _write(self, data):
        """Like the board, give up if a command waits and nobody reads.

        The program does not read any more when it stops the board. The buffer
        of a pseudo terminal is then full at once, 1 kB on macOS.
        """
        last = time.time()
        try:
            while data and not self.stopped:
                if select.select([], [self.master], [], 0.05)[1]:
                    try:
                        data = data[os.write(self.master, data):]
                        last = time.time()
                    except BlockingIOError:
                        time.sleep(0.001)
                if self.waiting and time.time() - last > 0.2:
                    return
        except (OSError, ValueError):
            self.stopped = True

    def _read(self):
        rest = b""
        while not self.stopped:
            try:
                if not select.select([self.master], [], [], 0.1)[0]:
                    continue
                data = os.read(self.master, 4096)
            except BlockingIOError:
                continue
            except (OSError, ValueError):
                return
            self.waiting = True
            with self.lock:
                self.waiting = False
                streaming = self.job and self.job[0] == "T"
                self.job = None  # any byte stops the operation in progress
                if streaming and self.cut:
                    self._write(self._frame([0] * 240, 0)[:self.cut])
                *lines, rest = (rest + data).split(b"\n")
                for line in lines:
                    if line:
                        self._command(line.decode(errors="replace"))

    def _command(self, line):
        self.commands.append(line)
        self.opened = self.opened or time.time()
        if self.fault == "silent" or time.time() < self.opened + self.boot:
            return
        if self.fault == "text":
            self._write(b"what?\r\n")
            return
        if self.fault in ("stuck", "radio") and line[0] == "T":
            return
        if line == "V" and self.protocol:
            self._write(struct.pack("<4sHH32s", b"VER1", self.protocol,
                                    int(self.xiao) + 2, b"simulated"))
        elif line == "XW_HEALTH?":
            receiver = "ok"
            if self.fault == "radio":
                receiver = "crash during the start, step: radio"
            self._write(b'XW_HEALTH {"v":1,"reset":"power-on",'
                        b'"receiver":"%s"}\n' % receiver.encode())
        elif line[0] in "TSW":
            self.job = line.split()
        elif line[0] == "B":
            self.antenna = int(line[1:])
        elif line[0] in "NF":
            word = line.split()
            self.upset = False
            if line[0] == "N":
                self.pll = int(word[1])
                self._divider(word[2] == "1")
            else:
                self.pll = int(word[1]) * 1000 + int(word[2])
            self._write(b"=0\n")
        elif line[0] in "iI":
            self._register(line.split())
        elif line == "R80":
            self._write(b"RAW1" + self._capture())

    KEPT = {2: 0x01, 16: 0x1b, 17: 0x07, 18: 0x03}

    def _divider(self, on):
        self.registers[16] = self.registers[16] & ~8 | 8 * on

    def _register(self, word):
        block, number = int(word[1], 16), int(word[3])
        value = self.registers.get(number, 0) if block == 0x62 else 0x30
        if word[0] == "I" and block == 0x62:
            kept = self.KEPT.get(number, 0)
            value = value & ~kept | int(word[4], 16) & kept
            if kept:
                self.registers[number] = value
            self.upset = self.upset or number == 2 and value & 1
        self._write(b"=%02x\n" % value)

    def _ratios(self):
        """LO ratios and their level, as in docs/oscillator-theory.md.

        The hidden divider needs two bits at once, and bit 3 of register 16.
        """
        divider = 4 if self.registers[16] & 8 else 2
        if self.hidden and divider == 4 and self.registers[17] & 5 == 5:
            divider = 12
        for a in (1, -3):
            for b in (1, -3, 5, -7, 9, -11):
                ratio = (4 * a + 4 * b / divider) / 6
                yield ratio, 120 / abs(a * b) / (1 if a * b == 1 else 2)

    def _capture(self):
        """0.2 ms at 80 MS/s, with the harmonics of the 40 MHz crystal."""
        pll = self.pll / 1000 + 7.3 * bool(self.upset)
        lines = [((1 if r > 0 else -1) * (side * 40 - abs(r) * pll) / 80,
                  level) for r, level in self._ratios() for side in (0, 1)]
        if not self.registers[16] & 2:
            lines = []
        samples = [complex(random.gauss(0, 3), random.gauss(0, 3))
                   for _ in range(16384)]
        for turn, level in lines:
            step = cmath.exp(2j * math.pi * turn)
            value = level
            for i in range(16384):
                samples[i] += value
                value *= step
        return struct.pack("<16384I", *(
            max(-512, min(511, round(x.real))) & 1023 |
            (max(-512, min(511, round(x.imag))) & 1023) << 10
            for x in samples))

    @staticmethod
    def _frame(iq, count):
        return struct.pack("<4sIBBBB240h", b"SDR1", count & 0xffffffff, 42, 60,
                           0, 0, *iq)

    def _send(self):
        count = 0
        while not self.stopped:
            job = self.job
            if not job:
                time.sleep(0.005)
            elif job[0] == "T":
                count = self._stream(job, count)
            elif job[0] == "W":
                self._turns(job)
            else:
                self._sweep(job)
                time.sleep(0.05)

    def _stream(self, job, count):
        # The samples are centered 4 MHz above the LO.
        center = lo_ratio(int(job[1]), int(job[2])) + 4e6
        turn = (self.carrier - center) / RATE
        gain = int(job[3]) if len(job) > 3 else -1
        down = 10 ** ((60 - gain) / 20) if gain >= 0 else 1
        level = AMPLITUDE / down if abs(turn) < 0.5 else 0
        noise = int(100 / down)
        if self.antenna == 2:
            level /= 20  # 26 dB less without an antenna
        start = time.time()
        sent = 0
        while self.job is job and not self.stopped:
            iq = []
            now = 0 if self.quiet else level
            for i in range(count, count + FRAME):
                angle = 2 * math.pi * ((turn * i) % 1)
                iq += [int(now * math.cos(angle)) +
                       random.randint(-noise, noise),
                       int(now * math.sin(angle)) +
                       random.randint(-noise, noise)]
            count += FRAME
            sent += FRAME
            with self.lock:
                if self.job is job:
                    self._write(self._frame(iq, count))
                    self.samples += FRAME
            early = start + sent / RATE - time.time()
            if early < -0.5:
                # After a pause of the computer: continue with the present,
                # as a real board. It cannot send faster than it receives.
                start -= early
            time.sleep(max(0, early))
        return count

    def _turns(self, job):
        """Wi-Fi channels or Bluetooth, without receiving a packet."""
        ms = [int(v) for v in job[1:3]]
        for channel in job[3:] or ["0"]:
            time.sleep((ms[0] if job[3:] else ms[1]) / 1000)
            with self.lock:
                if self.job is not job:
                    return
                self._write(struct.pack("<4sHHBbH248x", b"PKT1",
                                        int(channel.split(",")[0]), 0, 0, 0, 0))

    def _sweep(self, job):
        for part in job[3:]:
            first, last = (int(v) for v in part.split("-"))
            for mhz in range(first, last, 20):
                level = [(mhz // 20 + i) % 200 for i in range(256)]
                if self.antenna or self.broken:
                    # 20 dB less, down to the noise of the receiver
                    level = [max(v - 40, 60) for v in level]
                if self.hiccups:
                    # Strong at the lower edge, and 20 MHz from the LO
                    self.hiccups -= 1
                    level = [min(255, v + 30 + max(0, 50 - i // 2) +
                                 50 * (abs(i - 224) < 9))
                             for i, v in enumerate(level)]
                with self.lock:
                    if self.job is not job:
                        return
                    self._write(struct.pack("<4sHBB", b"SWP1", mhz, 45, 0) +
                                bytes(level))


if __name__ == "__main__":
    board = Board()
    print("simulated board on", board.port)
    print("start:  src/run -d", board.port, "web")
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        print()
