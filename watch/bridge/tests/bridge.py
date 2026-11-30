#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The bridge between a computer and two services made here: bridge.py <bridge with its sockets in its directory>"""
import os
import pathlib
import random
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

BRIDGE = os.path.abspath(sys.argv[1])
GREETING = b"\xa2\x66bridge\x01\x68services"


def packet(service, channel, value):
    return struct.pack("<BBH", service, channel, len(value)) + value


class Bridge:
    def __init__(self, settings=True, files=True, socketpair=False):
        self.dir = tempfile.TemporaryDirectory()
        self.listening, self.services = {}, {}
        for number, name in ((1, "settings"), (2, "files")):
            if settings if number == 1 else files:
                self.listening[number] = s = socket.socket(socket.AF_UNIX)
                s.bind(f"{self.dir.name}/{name}")
                s.listen(1)
        if socketpair:
            ours, its = socket.socketpair()
            self.process = subprocess.Popen([BRIDGE], stdin=its, stdout=its, stderr=subprocess.PIPE, cwd=self.dir.name, bufsize=0)
            its.close()
            self.process.stdin = self.process.stdout = open(ours.detach(), "r+b", buffering=0)
        else:
            self.process = subprocess.Popen([BRIDGE, "ignored"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=self.dir.name, bufsize=0)
        listed = bytes([0x80 | len(self.listening)]) + bytes(self.listening)
        assert self.read(4 + len(GREETING) + len(listed)) == packet(0, 2, GREETING + listed)
        for number, s in self.listening.items():
            s.settimeout(5)
            self.services[number] = s.accept()[0]
            self.services[number].settimeout(5)

    def read(self, n):
        data = b""
        while len(data) < n:
            assert select.select([self.process.stdout], [], [], 5)[0], "nothing to read"
            part = os.read(self.process.stdout.fileno(), n - len(data))
            assert part, (data, self.process.stderr.read())
            data += part
        return data

    def write(self, data):
        os.write(self.process.stdin.fileno(), data)

    def fill(self, service):
        """Until nothing more goes in for a service that does not read; what went in"""
        fd = self.process.stdin.fileno()
        os.set_blocking(fd, False)
        data, sent, quiet = packet(service, 3 if service == 2 else 1, b"y" * 512) * 8000, 0, time.monotonic()
        while time.monotonic() - quiet < 0.5:
            try:
                n = os.write(fd, data[sent:])
                sent, quiet = sent + n, time.monotonic()
            except BlockingIOError:
                time.sleep(0.01)
        assert 0 < sent < len(data)
        return data[:sent]

    def received(self, service, n):
        data = b""
        while len(data) < n:
            part = self.services[service].recv(n - len(data))
            assert part
            data += part
        return data

    def end(self, code, why=""):
        assert self.process.wait(8) == code, (self.process.returncode, self.process.stderr.read())
        err = self.process.stderr.read().decode()
        assert why in err and "Sanitizer" not in err and "runtime error" not in err, err

    def close(self):
        self.process.stdin.close()
        self.end(0)


def test_both_ways():
    b = Bridge()
    out = packet(1, 1, b"a") + packet(2, 3, b"x" * 512) + packet(2, 1, b"bc")
    for piece in (1, 3, len(out)):
        for at in range(0, len(out), piece):
            b.write(out[at:at + piece])
        assert b.received(1, 5) == packet(1, 1, b"a")
        assert b.received(2, 516 + 6) == packet(2, 3, b"x" * 512) + packet(2, 1, b"bc")
    for service in (1, 2):
        answer = packet(service, 2, bytes([service]) * 500)
        for byte in answer:
            b.services[service].sendall(bytes([byte]))
        assert b.read(len(answer)) == answer
    b.close()


def test_not_mixed():
    """Packets of two services that come in pieces, much of it, with a computer that reads slowly"""
    b = Bridge()
    rnd = random.Random(1)
    streams = {s: b"".join(packet(s, 2, bytes([i % 251]) * rnd.randint(1, 512)) for i in range(3000)) for s in (1, 2)}
    at, got, data = {1: 0, 2: 0}, {1: b"", 2: b""}, b""
    for s in b.services.values():
        s.setblocking(False)
    os.set_blocking(b.process.stdout.fileno(), False)
    while any(len(got[s]) < len(streams[s]) for s in got):
        for s in at:
            try:
                at[s] += b.services[s].send(streams[s][at[s]:at[s] + rnd.randint(1, 9000)])
            except BlockingIOError:
                pass
        if rnd.random() < 0.3:
            try:
                data += b.process.stdout.read(rnd.randint(1, 60000)) or b""
            except BlockingIOError:
                pass
        while len(data) >= 4 and len(data) >= 4 + int.from_bytes(data[2:4], "little"):
            n = 4 + int.from_bytes(data[2:4], "little")
            got[data[0]] += data[:n]
            data = data[n:]
        assert b.process.poll() is None, b.process.stderr.read()
    assert got == streams
    b.close()


def test_blocked_service():
    """One that does not read holds up what comes after it, and nothing is lost"""
    b = Bridge()
    data = b.fill(2)
    b.services[1].sendall(packet(1, 2, b"still"))
    assert b.read(9) == packet(1, 2, b"still")
    whole = len(data) // 516 * 516
    assert b.received(2, whole) == data[:whole]
    b.process.kill()


def test_refused():
    for bad in (packet(0, 1, b"a"), packet(0, 2, b"a"), packet(1, 2, b"a"), packet(2, 2, b"a"), packet(1, 3, b"a"), packet(3, 1, b"a"), packet(1, 4, b"a"),
                b"\x01\x01\x00\x00", b"\x01\x01\x01\x02", b"GET / HTTP/1.1\r\n\r\n", b"\xff" * 4000):
        b = Bridge()
        b.write(bad)
        b.end(1, "packet")
    b = Bridge(files=False)
    b.write(packet(2, 1, b"a"))
    b.end(1, "not there")


def test_services_end():
    for s in (1, 2):
        b = Bridge()
        b.services[s].close()
        b.end(1, "ended")
        b = Bridge()
        b.services[s].sendall(packet(s, 1, b"a"))
        b.end(1, "something else")
        b = Bridge()
        b.services[s].sendall(packet(3 - s, 2, b"a"))
        b.end(1, "something else")
    # What it said before is still passed on
    b = Bridge()
    out = packet(2, 2, b"w" * 512) * 25
    b.services[2].sendall(out)
    b.services[2].close()
    assert b.read(len(out)) == out
    b.end(1, "ended")
    Bridge(settings=False).close()
    Bridge(settings=False, files=False).close()


def test_last_words():
    """What the computer sent before it went is still given to the service"""
    b = Bridge()
    out = packet(1, 1, b"z" * 400) * 20
    b.write(out)
    b.process.stdin.close()
    assert b.received(1, len(out)) == out
    b.end(0)
    # But not for ever
    b = Bridge()
    b.fill(1)
    start = time.monotonic()
    b.process.stdin.close()
    b.process.stdout.close()
    b.end(0)
    took = time.monotonic() - start
    assert 4 < took < 7, took


def test_reader_gone():
    b = Bridge()
    b.process.stdout.close()
    b.end(0)


def test_hang_up():
    """Both ways of a socket end at once, when nothing more is read from it: noticed, not waited for and not busy"""
    b = Bridge(socketpair=True)
    b.fill(1)
    start = time.monotonic()
    b.process.stdin.close()
    time.sleep(2)
    with open(f"/proc/{b.process.pid}/stat") as f:
        ticks = sum(map(int, f.read().rsplit(")", 1)[1].split()[11:13]))
    assert ticks < 50, ticks
    b.end(0)
    took = time.monotonic() - start
    assert 4 < took < 7, took


def test_idle():
    b = Bridge()
    for _ in range(4):
        time.sleep(1.5)
        b.write(packet(1, 1, b"a"))
    for _ in range(3):
        time.sleep(1.5)
        b.services[2].sendall(packet(2, 2, b"a"))
    assert b.process.poll() is None
    # Half a packet is none
    time.sleep(1.5)
    b.write(b"\x01")
    time.sleep(1)
    assert b.process.poll() is None
    b.end(1, "idle")


def test_noise():
    rnd = random.Random(2)
    for _ in range(150):
        b = Bridge()
        try:
            for _ in range(20):
                b.write(rnd.choice([bytes(rnd.randrange(256) for _ in range(rnd.randint(1, 40))), packet(rnd.randint(1, 2), 1, bytes(rnd.randint(1, 512)))]))
        except BrokenPipeError:
            pass
        b.process.stdin.close()
        assert b.process.wait(8) in (0, 1)
        err = b.process.stderr.read().decode()
        assert "Sanitizer" not in err and "runtime error" not in err, err


for name, test in list(globals().items()):
    if name.startswith("test_"):
        test()
        print("ok  ", name[5:], flush=True)
