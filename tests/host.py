#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Test the host program with a simulated board. Started by test.sh:

    python3 tests/host.py PROGRAM PORT

PORT is used for the web page and PORT + 1 for rtl_tcp.
"""
import array
import atexit
import fcntl
import json
import os
import pty
import random
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import tarfile
import termios
import wave
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

from fake_board import PROTOCOL, RATE, Board
from fake_rom import Rom

program, port = sys.argv[1], int(sys.argv[2])
failed = 0


def check(what, ok, detail=""):
    global failed
    print("ok  " if ok else "FAIL", what, *([] if ok else [detail]),
          flush=True)
    failed += not ok


def start(board, *args, **how):
    process = subprocess.Popen(
        [program, "-d", board.port, "-P", str(port), "-T", str(port + 1),
         *args], stdin=subprocess.DEVNULL, stderr=subprocess.PIPE, **how)
    atexit.register(process.kill)  # if a check raises an exception
    return process


def end(process):
    process.terminate()
    return process.communicate(timeout=10)[1].decode()


def request(path, post=False):
    r = urllib.request.Request(
        f"http://127.0.0.1:{port}{path}", method="POST" if post else "GET",
        headers={"X-Sdr": "1"} if post else {})
    with urllib.request.urlopen(r, timeout=5) as f:
        return f.read()


def state():
    return json.loads(request("/state"))


def wait_for(condition, seconds=10):
    """Poll, because a busy computer can be slow."""
    limit = time.time() + seconds
    while time.time() < limit:
        try:
            if condition():
                return True
        except (OSError, urllib.error.URLError):
            pass
        time.sleep(0.1)
    return False


def test_web():
    board = Board()
    p = start(board, "-w", "/dev/null", "web", "2440", "cw")
    found = wait_for(lambda: state()["board"] and state()["db"] > 40)
    check("board found, carrier received", found)
    if not found:
        print(end(p))
        return
    check("firmware version matches", state()["match"])

    request("/set?khz=433450&mode=nfm", True)
    check("tune from the page", wait_for(
        lambda: board.commands[-1].startswith("T 2576")), board.commands)
    request("/set?scan=1&from=2400&to=2483", True)
    check("sweep", wait_for(
        lambda: json.loads(request("/sweep"))["n"] > 2
        and max(json.loads(request("/sweep"))["level"]) == 199))

    request("/set?khz=2440000&mode=cw", True)
    test_rtl(board)

    board.stop()
    check("board disconnected", wait_for(lambda: not state()["board"]))
    end(p)


def test_cut():
    """An incomplete frame must not swallow the reply that follows it."""
    for cut in 12, 128, 400:
        board = Board(cut=cut)
        p = start(board, "-w", "/dev/null", "web", "2440", "cw")
        if wait_for(lambda: state()["board"]):
            request("/set?khz=5190000&job=16", True)
        good = wait_for(lambda: state()["pieces"] > 10, 6)
        said = end(p)
        check(f"5 GHz frames after a frame cut at {cut} bytes",
              good and "disconnected" not in said, said)


def test_problem():
    """The program must say why it does not work with a board."""
    for fault, word in (("silent", "does not answer"),
                        ("text", "sends something else"),
                        ("stuck", "sends no samples"),
                        ("radio", "crash during the start, step: radio")):
        p = start(Board(fault=fault), "-w", "/dev/null", "web")
        good = wait_for(lambda: word in state()["problem"])
        seen = state()["problem"] if good else ""
        time.sleep(4)  # the search is repeated, the message is not
        said = end(p)
        check(f"board with a problem: {word}",
              good and said.count(seen) == 1, said)
    p = start(Board(boot=1.2), "-w", "/dev/null", "web")
    found = wait_for(lambda: state()["board"])
    said = end(p)
    check("board that restarts when the port is opened", found
          and "last restart: power-on" in said and "older" not in said, said)
    p = start(Board(), "-w", "/dev/null", "web")
    check("no problem with a good board", wait_for(
        lambda: state()["board"] and not state()["problem"]), end(p))


def test_page_recording(folder):
    """Record on the page, download, read the file, and decode it again."""
    def record(what):
        request("/record?" + what, True)

    def rec(i):
        return state()["rec"][i]

    saved = os.path.join(os.path.dirname(os.path.abspath(program)),
                         "recordings")
    before = set(os.listdir(saved)) if os.path.isdir(saved) else set()
    board = Board()
    p = start(board, "-w", "/dev/null", "web", "2440", "cw")
    wait_for(lambda: state()["board"])
    record("iq=1")
    record("sound=1")
    good = wait_for(lambda: rec(0)["seconds"] > 1 and rec(1)["seconds"] > 1)
    request("/set?khz=2440010", True)
    at = rec(1)["seconds"]
    good = good and wait_for(lambda: rec(1)["seconds"] > at + 0.5)
    record("iq=0")
    record("sound=0")
    good = good and wait_for(lambda: not rec(0)["on"] and not rec(1)["on"])
    check("recording: sound and samples", good, state()["rec"])
    sound, iq = rec(0)["name"], rec(1)["name"]
    names = {f["name"] for f in json.loads(request("/recordings"))["files"]}
    check("recording: list", {sound, iq} <= names and not names & {"."}, names)

    def load(name):
        url = f"http://127.0.0.1:{port}/recording?" + name
        with urllib.request.urlopen(url, timeout=10) as r:
            return r.read()

    path = os.path.join(folder, "page.wav")
    with open(path, "wb") as f:
        f.write(load(sound))
    with wave.open(path) as w:
        check("recording: WAV file", w.getframerate() == 48000 and
              w.getnframes() > 48000 * 0.9 and
              any(w.readframes(w.getnframes())), w.getparams())

    path = os.path.join(folder, "page.sigmf")
    with open(path, "wb") as f:
        f.write(load(iq))
    with tarfile.open(path) as t:
        inside = {n.split(".")[-1]: t.extractfile(n).read()
                  for n in t.getnames()}
    meta = json.loads(inside["sigmf-meta"])
    places = meta["captures"]
    check("recording: SigMF file",
          len(inside["sigmf-data"]) == round(rec(1)["bytes"]) and
          meta["global"]["core:datatype"] == "ci16_le" and
          [round(c["esp32mb:dial"]) for c in places] ==
          [2440000000, 2440010000] and places[0]["core:sample_start"] == 0
          and 0 < places[1]["core:sample_start"], meta)
    r = subprocess.run([program, "-R", path], capture_output=True, text=True,
                       timeout=60)
    check("recording: decoded again", r.returncode == 0 and
          "packets" in r.stderr, r.stderr)

    def refused(name):
        try:
            load(name)
        except urllib.error.HTTPError as e:
            return e.code == 404
        return False

    check("recording: no other files", all(refused(n) for n in (
        "../index.html", "index.html", "iq-/../../sdr.wav", "", "iq-..wav",
        "iq-%2e%2e%2fa.wav")))
    record("iq=1")
    wait_for(lambda: rec(1)["seconds"] > 0.3)
    last = os.path.join(saved, rec(1)["name"])
    end(p)
    check("recording: complete at the end of the program",
          tarfile.is_tarfile(last) and len(tarfile.open(last).getnames()) == 2)
    for name in set(os.listdir(saved)) - before:
        os.remove(os.path.join(saved, name))


def test_folder(folder):
    """Choose the folder of the recordings. It is kept after a restart."""
    def choose(path):
        """Return the reason why it is refused, or an empty text."""
        try:
            request("/folder?path=" + urllib.parse.quote(path), True)
            return ""
        except urllib.error.HTTPError as e:
            return e.read().decode()

    def now():
        return json.loads(request("/recordings"))

    def record(on):
        request(f"/record?sound={on}", True)
        return wait_for(lambda: state()["rec"][0]["on"] == bool(on))

    there = os.path.join(folder, 'my "r\u00e4dio" files')
    note = os.path.join(os.path.dirname(os.path.abspath(program)),
                        "recordings-folder.txt")
    kept = None
    if os.path.exists(note):
        with open(note, encoding="utf-8") as f:
            kept = f.read()
        os.remove(note)
    try:
        p = start(Board(), "-w", "/dev/null", "web")
        wait_for(lambda: state()["board"])
        first = now()
        check("folder: default", first["standard"] and first["local"]
              and first["folder"].endswith("recordings"), first)
        plain = os.path.join(folder, "a file")
        with open(plain, "w", encoding="utf-8"):
            pass
        for path, word in (("recordings", "full path"),
                           (os.path.join(folder, "no", "such"), "found"),
                           (plain, "not a folder"), ("/" + "x" * 2000, "long")):
            check(f"folder refused: {word}", word in choose(path)
                  and now() == first, choose(path))
        why = choose(there)
        check("folder: created and used", not why and now()["folder"] == there
              and not now()["standard"] and os.listdir(there) == [], why)
        record(1)
        check("folder: not during a recording", "Stop" in choose(""))
        record(0)
        name = state()["rec"][0]["name"]
        check("folder: has the recording", os.listdir(there) == [name] and
              [f["name"] for f in now()["files"]] == [name])
        end(p)
        p = start(Board(), "-w", "/dev/null", "web")
        wait_for(lambda: state()["board"])
        check("folder: kept after a restart", now()["folder"] == there)
        check("folder: default again", not choose("") and
              now()["folder"] == first["folder"] and not os.path.exists(note))
        end(p)
    finally:
        if kept is not None:
            with open(note, "w", encoding="utf-8") as f:
                f.write(kept)


def test_swap(folder):
    """Two boards at once: change between them, disconnect, unplug one."""
    class Both:
        port = os.path.join(folder, "board*")

    a, b = Board(xiao=True), Board()
    names = [os.path.join(folder, "board1"), os.path.join(folder, "board2")]
    for board, name in zip((a, b), names):
        os.symlink(board.port, name)

    def used():
        now = state()
        return now["board"] and now["port"]

    def link(what):
        try:
            return request("/link?" + what, True)
        except urllib.error.HTTPError as e:
            return e.code

    p = start(Both, "-w", "/dev/null", "web", "433.45")
    check("swap: first board", wait_for(lambda: used() == names[0]))
    found = json.loads(request("/boards"))["boards"]
    check("swap: list of the boards", [i["port"] for i in found] == names and
          [i["used"] for i in found] == [True, False], found)

    link("port=" + names[1].replace("/", "%2F"))
    check("swap: second board", wait_for(lambda: used() == names[1]))
    check("swap: same frequency, first board stopped",
          wait_for(lambda: "X" in a.commands, 2) and not a.job and
          state()["khz"] == 433450 and b.job and b.job[0] == "T" and
          not state()["antennas"], (a.commands, b.commands))
    check("swap: other files are refused", link("port=/dev/null") == 400 and
          link("port=" + names[0] + "%00") == 400 and link("on=2") == 400 and
          used() == names[1])

    link("on=0")
    good = wait_for(lambda: state()["parked"] and not state()["board"])
    time.sleep(2.5)  # the search is repeated every second
    check("swap: disconnected until asked", good and not state()["board"]
          and not b.job, state()["port"])
    link("on=1")
    check("swap: connected again", wait_for(used))

    link("port=" + names[1])
    wait_for(lambda: used() == names[1])
    os.remove(names[1])
    b.stop()
    check("swap: the other board takes over when one is unplugged",
          wait_for(lambda: used() == names[0]))
    a.stop()
    os.remove(names[0])
    wait_for(lambda: not state()["board"])
    c = Board()
    os.symlink(c.port, names[1])
    check("swap: a board that is plugged in later",
          wait_for(lambda: used() == names[1]))

    c.fault = "silent"  # from the next connection on
    link("on=0")
    wait_for(lambda: state()["parked"])
    link("on=1")
    time.sleep(0.5)
    begin = time.time()
    link("on=0")
    wait_for(lambda: state()["parked"])
    check("swap: a search can be cancelled", time.time() - begin < 1.5,
          time.time() - begin)
    end(p)


def test_antenna():
    board = Board(xiao=True)
    p = start(board, "-w", "/dev/null", "web", "2440", "cw")
    if not wait_for(lambda: state()["board"] and state()["db"] > 50):
        check("antenna: board found", False, end(p))
        return
    now = state()
    check("antenna: onboard at the start", now["antennas"] and
          now["antenna"] == 0 and not now["chosen"], board.commands)
    loud = now["db"]
    request("/set?antenna=2", True)
    check("antenna: off", wait_for(lambda: state()["db"] < loud - 15)
          and board.antenna == 2, state()["db"])
    request("/set?antenna=1", True)
    check("antenna: connector", wait_for(
        lambda: state()["db"] > loud - 3 and board.antenna == 1
        and state()["antenna"] == 1 and state()["chosen"]), state()["db"])
    # The selection ends a sweep, which must continue.
    request("/set?scan=1&from=2400&to=2483", True)
    wait_for(lambda: json.loads(request("/sweep"))["n"] > 1)
    request("/set?antenna=0", True)
    check("antenna: a sweep continues", wait_for(
        lambda: board.antenna == 0
        and json.loads(request("/sweep"))["n"] > 2), board.commands)
    check("antenna is shown in the terminal", "antenna: onboard" in end(p))

    board = Board()
    p = start(board, "-w", "/dev/null", "web", "2440", "cw")
    wait_for(lambda: state()["board"])
    request("/set?antenna=1", True)
    time.sleep(0.5)
    check("antenna: nothing is sent to other boards", not state()["antennas"]
          and not any(c[0] == "B" for c in board.commands), board.commands)
    end(p)
    board = Board()
    p = start(board, "-a", "ufl", "-w", "/dev/null", "web", "2440", "cw")
    check("antenna: option -a for any board",
          wait_for(lambda: state()["board"] and state()["antennas"])
          and board.antenna == 1, board.commands)
    end(p)


def test_occupancy():
    """The lowest cells at 5 GHz are measured like all others."""
    p = start(Board(), "-w", "/dev/null", "web")
    if wait_for(lambda: state()["board"]):
        request("/set?khz=5190000&job=4", True)

    def loud():
        return json.loads(request("/nets"))["loud"]

    wait_for(lambda: max(loud()[140:200]) > 0, 15)
    low = loud()[100:117]
    # The pattern of the simulated board is at the noise floor in one cell.
    check("occupancy at the lower end of 5 GHz", low.count(0) < 3, low)
    end(p)


def test_slow_clients():
    """Connections that never complete a request must not block the page."""
    p = start(Board(), "-w", "/dev/null", "web")
    wait_for(state)
    slow = []
    for _ in range(100):
        slow.append(socket.create_connection(("127.0.0.1", port), timeout=5))
        slow[-1].sendall(b"GET /state HTTP/1.1\r\n")
    begin = time.time()
    while time.time() - begin < 7:
        for s in slow:
            try:
                s.sendall(b"x")
            except OSError:
                pass
        time.sleep(0.5)
    kept = 0
    for s in slow:
        s.settimeout(0.01)
        try:
            kept += s.recv(1) != b""
        except TimeoutError:
            kept += 1
        except OSError:
            pass
        s.close()
    check("slow connections are closed", not kept, kept)
    check("page works after slow connections", wait_for(state, 3))
    end(p)


def rtl_connect():
    s = socket.create_connection(("127.0.0.1", port + 1), timeout=5)
    try:
        return s, s.recv(12, socket.MSG_WAITALL)
    except ConnectionResetError:
        return s, b""
    except TimeoutError:
        return s, b"no answer"


def receive(s, size):
    """Receive at least @size bytes. Return: their number, less after 60 s."""
    n = 0
    end_time = time.time() + 60
    while n < size and time.time() < end_time:
        try:
            n += len(s.recv(65536))
        except TimeoutError:
            pass
    return n


def test_rtl(board):
    """The amount of data is given, not the time: the computer can pause."""
    s, hello = rtl_connect()
    check("rtl_tcp: greeting", hello[:4] == b"RTL0", hello)
    s.sendall(struct.pack(">BIBI", 2, 250000, 1, 433450000))
    check("rtl_tcp: tune", wait_for(lambda: state()["khz"] == 433450))
    second, greeting = rtl_connect()
    check("rtl_tcp: second client is rejected", greeting == b"", greeting)
    second.close()
    # Compared with what the board has sent, because a busy computer can be
    # slower than real time. Up to three times: when the program is held up,
    # it leaves out samples to continue with the present. A wrong rate fails
    # each time.
    for _ in range(3):
        receive(s, 500000)  # 1 s, until the buffers are in a steady state
        before = board.samples
        begin = time.time()
        got = receive(s, 3000000) / 2  # 6 s, 2 bytes per sample
        sent = board.samples - before
        speed = sent / RATE / (time.time() - begin)
        good = 2.35 < got / max(sent, 1) < 2.65
        if good:
            break
    check("rtl_tcp: sample rate", good,
          f"{got:.0f} samples for {sent} of the board")
    print(f"     simulated board at {speed:.0%} of real time")
    s.close()
    time.sleep(0.5)

    # A web page must not be able to send commands, at any alignment.
    s, _ = rtl_connect()
    s.sendall(b"POST / HTTP/1.1\r\n" + b"".join(
        b"x" * i + struct.pack(">BI", 1, 446000000) for i in range(5)))
    time.sleep(0.5)
    s.close()
    check("rtl_tcp: requests of web pages are ignored",
          state()["khz"] == 433450, state()["khz"])


def test_old_firmware():
    for version, word in ((0, "older"), (PROTOCOL + 1, "newer")):
        p = start(Board(version), "-w", "/dev/null", "-t", "6", "2440")
        said = p.communicate(timeout=20)[1].decode()
        check(f"{word} firmware is reported", f"is {word} than" in said, said)


def sound(data):
    return array.array("h", data[44:44 + (len(data) - 44) // 2 * 2])


def test_diagnose(folder):
    """The report must tell a good board from one with a dead antenna."""
    def run(board, answers=""):
        r = subprocess.run([program, "-d", board.port, "diagnose"],
                           cwd=folder, input=answers, capture_output=True,
                           text=True, timeout=150)
        name = r.stdout.split("Report: ")[-1].split("\n")[0]
        with open(os.path.join(folder, name), encoding="utf-8") as f:
            text = f.read()
        os.remove(os.path.join(folder, name))
        return r, text, json.loads(text.split("For programs:\n")[1])

    def failed(text):
        """The simulated board can be slower than a real one."""
        return [line for line in text.split("\n") if line.startswith("FAIL")
                and "samples:" not in line]

    r, text, data = run(Board(xiao=True, carrier=2240e6))
    check("diagnose: good board", not failed(text)
          and r.returncode == (data["failed"] > 0) and "antenna onboard: it receives" in text
          and "The receiver works" in text
          and data["health"]["receiver"] == "ok"
          and len(data["sweep"]["ranges"]) == 12, r.stdout)
    check("diagnose: antenna that is not there",
          data["antenna U.FL"][0]["verdict"] == "none", data["antenna U.FL"])

    board = Board(xiao=True, carrier=2300e6)
    board.broken = True  # the antenna makes no difference
    r, text, data = run(board)
    check("diagnose: deaf board", r.returncode == 1 and len(failed(text)) == 2
          and "FAIL  crystal" in text and "FAIL  antenna onboard" in text,
          r.stdout)
    r, text, data = run(Board(fault="radio"))
    check("diagnose: receiver that does not start", r.returncode == 1
          and "step: radio" in text and "step: radio" in data["problem"]
          and data["health"]["reset"] == "power-on", r.stdout)
    r, text, data = run(Board(carrier=2240e6), "n\n")
    check("diagnose: board without a switch", not failed(text)
          and "antenna check: left out" in text, r.stdout)


def test_flash(folder):
    """Write a firmware to the simulated bootloader."""
    def run(rom, *file):
        return subprocess.run([program, "-d", rom.port, "flash", *file],
                              capture_output=True, text=True, timeout=120)

    # All values, 0xc0 and 0xdb in particular, which need an escape.
    image = bytearray(random.Random(1).randbytes(700001))
    image[0] = 0xe9
    image[12:14] = b"\x0d\0"
    image[0x8000:0x8002] = b"\xaa\x50"
    path = os.path.join(folder, "new.bin")
    with open(path, "wb") as f:
        f.write(image)
    for fault in (None, "lost"):
        rom = Rom(fault)
        r = run(rom, path)
        check(f"flash: {fault or 'whole file'}", r.returncode == 0
              and "Verified" in r.stdout and not rom.errors
              and rom.flash[:len(image)] == image, (r.stdout[-300:], rom.errors))
    for fault, word in (("chip", "different chip"), ("locked", "locked"),
                        ("bits", "differs from the file")):
        rom = Rom(fault)
        r = run(rom, path)
        check(f"flash: {fault}", r.returncode == 1 and word in r.stdout
              and (fault == "bits" or not rom.write), r.stdout[-300:])
    r = run(Board(), path)
    check("flash: no bootloader", r.returncode == 1
          and "hold BOOT" in r.stdout, r.stdout)
    for what, at, value in (("other chip", 12, 5), ("only a part", 0x8000, 0)):
        bad = bytearray(image)
        bad[at] = value
        with open(path, "wb") as f:
            f.write(bad)
        rom = Rom()
        r = run(rom, path)
        check(f"flash: file for {what}" if at == 12 else f"flash: {what}",
              r.returncode == 1 and "not a complete firmware" in r.stdout
              and not rom.log, r.stdout)


def test_registers(folder):
    """Find a divider that only a combination of bits switches on."""
    def run(board):
        r = subprocess.run([program, "-d", board.port, "registers"],
                           cwd=folder, capture_output=True, text=True,
                           timeout=900)
        name = r.stdout.split("Report: ")[-1].split("\n")[0]
        with open(os.path.join(folder, name), encoding="utf-8") as f:
            text = f.read()
        os.remove(os.path.join(folder, name))
        return r, text

    board = Board(xiao=True, hidden=True)
    before = dict(board.registers)
    r, text = run(board)
    found = [line for line in text.split("\n") if line.startswith("Ratio ")]
    check("registers: hidden divider found", r.returncode == 0
          and "search is complete" in text
          and any("Ratio 1/18, LO 119-163 MHz" in line and "received" in line
                  for line in found), text)
    check("registers: normal state again", board.registers == before
          and board.antenna == 0, board.registers)
    p = subprocess.Popen([program, "-d", board.port, "registers"], cwd=folder,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(3)
    p.send_signal(signal.SIGINT)
    said = p.communicate(timeout=30)[0].decode()
    check("registers: Ctrl+C writes a report", "Report: " in said
          and "does not answer" not in said
          and board.registers == before, said)
    r, text = run(Board())
    check("registers: nothing to find", r.returncode == 0
          and "No new ratio was found" in text
          and "search is complete" in text, text)


def test_audio(folder):
    wav = os.path.join(folder, "a.wav")
    p = start(Board(), "-w", wav, "-t", "2", "2440", "cw")
    p.communicate(timeout=20)
    with open(wav, "rb") as f:
        data = f.read()
    size = struct.unpack("<I", data[40:44])[0]
    check("WAV file", p.returncode == 0 and size == len(data) - 44
          and max(sound(data)) > 1000, (p.returncode, size, len(data)))

    peak = []
    for volume in "100", "10":
        p = start(Board(), "-v", volume, "-w", "-", "-t", "2", "2440", "cw",
                  stdout=subprocess.PIPE)
        peak.append(max(sound(p.communicate(timeout=20)[0])))
    check("volume applies to a pipe", 8 < peak[0] / peak[1] < 12, peak)

    board = Board()
    p = start(board, "-w", "-", "2440", stdout=subprocess.PIPE)
    p.stdout.read(4000)
    p.stdout.close()
    said = p.stderr.read().decode()
    check("closed pipe is reported", p.wait(10) == 1 and "cannot write" in said
          and wait_for(lambda: "X" in board.commands, 2), said)


def test_sound():
    """The sound for the browser: complete, and without repetition."""
    def piece(at=None):
        data = request("/sound" + ("" if at is None else f"?from={at}"))
        return struct.unpack("<I", data[:4])[0], array.array("h", data[4:])

    p = start(Board(), "-w", "/dev/null", "web", "2440", "cw")
    wait_for(lambda: state()["board"])
    time.sleep(1)
    first, v = piece()
    at, good, peak = first + len(v), True, 0
    begin = time.time()
    while time.time() < begin + 3:
        n, v = piece(at)
        good = good and n == at
        at += len(v)
        peak = max(peak, max(v, default=0))
    rate = (at - first) / (time.time() - begin)
    check("sound for the browser", good and peak > 1000 and
          24000 < rate < 52000, (good, peak, rate))
    check("sound for the browser: old number", len(piece(at - 90000)[1])
          in range(1, 24001) and len(piece(at + 10 ** 6)[1]) <= 24000)
    request("/set?speaker=0", True)
    check("sound: the program is silent on request",
          wait_for(lambda: state()["speaker"] == 0))
    end(p)


def test_squelch():
    """The automatic squelch opens for a signal and closes after it."""
    board = Board()
    board.quiet = True
    p = start(board, "-w", "/dev/null", "web", "2440", "nfm")
    wait_for(lambda: state()["board"])
    time.sleep(0.5)
    check("auto squelch: off at the start", not state()["quiet"])
    board.quiet = False
    request("/set?sql=2", True)  # also while there is a signal
    check("auto squelch: open", wait_for(
        lambda: state()["sql"] == 2 and not state()["quiet"], 2))
    board.quiet = True
    check("auto squelch: closed", wait_for(lambda: state()["quiet"], 2))
    request("/set?khz=2440010", True)
    time.sleep(1)
    check("auto squelch: closed after tuning", state()["quiet"])
    board.quiet = False
    request("/set?khz=2440000", True)
    check("auto squelch: open again",
          wait_for(lambda: not state()["quiet"], 2))
    end(p)


def test_crystal():
    """The correction moves the signal, and is kept for the board."""
    file = os.path.join(os.path.dirname(os.path.abspath(program)),
                        "crystal.txt")
    kept = None
    if os.path.exists(file):
        with open(file, encoding="utf-8") as f:
            kept = f.read()
        os.remove(file)

    def top():
        now = state()
        spec = now["spec"]
        return now["center"] - 50 + spec.index(max(spec)) * 100 / len(spec)

    try:
        p = start(Board(), "-w", "/dev/null", "web", "2440", "cw")
        wait_for(lambda: state()["board"])
        time.sleep(0.5)
        before = top()
        request("/set?ppm=-500", True)
        time.sleep(1)
        # 5 ppm of 2440 MHz are 12.2 kHz
        check("crystal: corrected", abs(before - top() - 12.2) < 0.5,
              (before, top()))
        end(p)
        p = start(Board(), "-w", "/dev/null", "web", "2440", "cw")
        check("crystal: kept after a restart",
              wait_for(lambda: state()["ppm"] == -500))
        request("/set?ppm=0", True)
        time.sleep(0.5)
        end(p)
        with open(file, encoding="utf-8") as f:
            check("crystal: removed", f.read() == "")
    finally:
        if os.path.exists(file):
            os.remove(file)
        if kept is not None:
            with open(file, "w", encoding="utf-8") as f:
                f.write(kept)


def test_hiccup():
    """A disturbed section is left out, two in a row are not."""
    board = Board()
    p = start(board, "-w", "/dev/null", "web", "2440")
    wait_for(lambda: state()["board"])
    request("/set?scan=1&from=2400&to=2420", True)

    def level():
        return json.loads(request("/sweep"))["level"]

    wait_for(lambda: state()["sweeps"] > 2)
    normal = level()
    worst = 0
    board.hiccups = 1
    for _ in range(40):
        worst = max(worst, max(a - b for a, b in zip(level(), normal)))
        time.sleep(0.01)
    check("sweep: one disturbed section is left out",
          board.hiccups == 0 and worst == 0, worst)
    board.hiccups = 20
    check("sweep: two in a row are shown", wait_for(
        lambda: max(a - b for a, b in zip(level(), normal)) > 40, 2))
    end(p)


def test_stall():
    """The samples are fetched from the board while the program is held up."""
    board = Board()
    p = start(board, "-w", "-", "2440", stdout=subprocess.PIPE)
    p.stdout.read(20000)
    time.sleep(1)  # the pipe is full, writing to it blocks
    before = board.samples
    time.sleep(3)
    sent = board.samples - before
    p.stdout.close()
    end(p)
    check("samples are fetched while the program is held up",
          sent > 2 * RATE, sent)


def test_behind():
    """After being held up, the program continues with the present."""
    board = Board()
    p = start(board, "-w", "-", "web", "2440", stdout=subprocess.PIPE)
    wait_for(lambda: state()["board"])

    def drain():
        while p.stdout.read(4096):
            pass

    time.sleep(4)  # the pipe is full, the program waits
    before = state()
    threading.Thread(target=drain, daemon=True).start()
    good = wait_for(lambda: state()["skipped"] > RATE, 3)
    time.sleep(1)
    now = state()
    check("held up: continues with the present", good and
          now["behind"] < 0.5 and now["skipped"] <= now["lost"],
          [(s["skipped"], s["lost"], s["behind"]) for s in (before, now)])
    request("/set?khz=2440100", True)
    check("held up: nothing lost by tuning", wait_for(
        lambda: state()["khz"] == 2440100) and
        state()["lost"] == now["lost"], state()["lost"])
    end(p)


def test_status_line():
    """One line in any terminal, also after many updates."""
    for width in (64, 110, 200):
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ,
                    struct.pack("4H", 24, width, 0, 0))
        board = Board()
        p = subprocess.Popen([program, "-d", board.port, "-w", "/dev/null",
                              "-t", "2", "2440"], stdin=subprocess.DEVNULL,
                             stderr=slave)
        os.close(slave)
        # Read it all the time: macOS stores only 1 kB, then the program waits.
        text = b""
        limit = time.time() + 20
        while time.time() < limit:
            try:
                part = os.read(master, 1000) if select.select(
                    [master], [], [], 0.2)[0] else b""
            except OSError:  # Linux: closed by the program
                break
            text += part
            if not part and p.poll() is not None:
                break
        p.kill()
        p.wait()
        text = text.decode()
        lines = [part.split("\x1b")[0].split("\n")[0]
                 for part in text.split("\r") if "MHz" in part]
        check(f"status line in {width} columns", len(lines) > 5 and
              all(len(line) < width for line in lines),
              max(map(len, lines), default=0))
        os.close(master)


def test_player(folder):
    """Linux: the page says why there is no sound, and it can come later."""
    if not sys.platform.startswith("linux"):
        return
    bin_ = os.path.join(folder, "bin")
    heard = os.path.join(folder, "heard")
    os.mkdir(bin_)

    def put(name, script):
        path = os.path.join(bin_, name)
        with open(path, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\n" + script + "\n")
        os.chmod(path, 0o755)

    p = start(Board(), "web", "2440", "cw", env={"PATH": bin_})
    wait_for(lambda: state()["board"])
    check("sound: no player", state()["deaf"] == "install alsa-utils",
          state()["deaf"])
    put("pacat", "exit 1")  # no server
    check("sound: no device", wait_for(
        lambda: "no sound device" in state()["deaf"]), state()["deaf"])
    put("aplay", f"exec /bin/cat >{heard}")
    good = wait_for(lambda: state()["deaf"] == "")
    time.sleep(1.5)
    said = end(p)
    with open(heard, "rb") as f:
        peak = max(array.array("h", f.read()[:96000]))
    check("sound: begins when it is possible", good and peak > 1000
          and "through aplay" in said, (peak, said))


def test_recording(folder):
    path = os.path.join(folder, "a.rec")
    board = Board()
    p = start(board, "-w", "/dev/null", "-r", path, "-t", "2", "2440")
    p.communicate(timeout=20)
    size = os.path.getsize(path)
    # 4 bytes per sample. Some remain in the buffers at the end.
    least = max(board.samples * 4 * 0.6, 5000)
    r = subprocess.run([program, "-R", path, "-w", "-"], capture_output=True,
                       cwd=folder, timeout=60)
    check("record and replay", size > least and r.returncode == 0
          and r.stdout[:4] == b"RIFF" and b"packets" in r.stderr,
          (size, least, r.stderr))
    check("-w - does not create a file",
          not os.path.exists(os.path.join(folder, "-")))

    # A start that fails must not touch an existing recording.
    with socket.socket() as busy:
        busy.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        busy.bind(("127.0.0.1", port))
        busy.listen()
        p = start(Board(), "-w", "/dev/null", "-r", path, "web")
        said = p.communicate(timeout=20)[1].decode()
    check("a failed start keeps the recording",
          p.returncode == 1 and os.path.getsize(path) == size)
    check("a port in use is explained", f"port {port}" in said
          and "already running" in said, said)


with tempfile.TemporaryDirectory() as tmp:
    test_web()
    test_cut()
    test_problem()
    test_page_recording(tmp)
    test_folder(tmp)
    test_swap(tmp)
    test_antenna()
    test_occupancy()
    test_slow_clients()
    test_old_firmware()
    test_diagnose(tmp)
    test_flash(tmp)
    test_registers(tmp)
    test_audio(tmp)
    test_sound()
    test_squelch()
    test_crystal()
    test_hiccup()
    test_stall()
    test_behind()
    test_status_line()
    test_player(tmp)
    test_recording(tmp)
sys.exit(failed > 0)
