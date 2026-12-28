#!/usr/bin/env python3
"""The co-op relay over bad connections (real sockets, tests/coop_bad_line.py between): what must arrive arrives, poses give way.

Usage: python3 tests/coop_net_test.py [-v]      TOTK_COOP_SERVER=<path> tests another server binary

A slow player's queue holds the newest pose of each thing and every line that must arrive; a player that sends without reading does not
stop the others; a player whose line goes dead is given up and the others are told.
"""
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from coop_bad_line import BadLine

ROOT = Path(__file__).resolve().parent.parent
PROTO = next(l.split()[2] for l in (ROOT / 'runtime/coop_relay.h').read_text().splitlines() if l.startswith('#define COOP_PROTO '))
_td = tempfile.TemporaryDirectory()
SERVER = os.environ.get('TOTK_COOP_SERVER')
if not SERVER:
    SERVER = str(Path(_td.name) / 'server')
    subprocess.run([sys.executable, str(ROOT / 'tools/build_coop_server.py'), '--out', SERVER], check=True, capture_output=True)


class Player:
    def __init__(self, port, rcvbuf=0):
        self.s = socket.socket()
        if rcvbuf:
            self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
            self.s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, rcvbuf)
        self.s.settimeout(10)
        self.s.connect(('127.0.0.1', port))
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf, self.lines, self.closed = b'', [], False   # lines: (when, text)
        self.send(f'~proto {PROTO}\n')
        self.id = int(self.until(lambda l: l.startswith('I ')).split()[1])

    def send(self, text):
        self.s.sendall(text.encode())

    def read(self, secs):
        end = time.monotonic() + secs
        while not self.closed and (left := end - time.monotonic()) > 0:
            self.s.settimeout(max(left, 0.001))
            try:
                got = self.s.recv(65536)
            except TimeoutError:
                break
            except OSError:
                got = b''
            if not got:
                self.closed = True
                break
            *whole, self.buf = (self.buf + got).split(b'\n')
            now = time.monotonic()
            self.lines += [(now, l.decode()) for l in whole]
        self.s.settimeout(10)

    def until(self, pred, secs=10):
        seen, end = 0, time.monotonic() + secs
        while True:
            for _, l in self.lines[seen:]:
                if pred(l):
                    return l
            seen = len(self.lines)
            if self.closed or time.monotonic() > end:
                raise AssertionError(f'never came; last lines {[l[:60] for _, l in self.lines[-6:]]}')
            self.read(0.02)


class CoopNetTest(unittest.TestCase):
    def setUp(self):
        with socket.socket() as s:
            s.bind(('127.0.0.1', 0))
            self.port = s.getsockname()[1]
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        p = subprocess.Popen([SERVER, '--port', str(self.port), '--status-port', '0', '--control-port', '0', '--state-dir', self.dir.name],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.addCleanup(lambda: (p.kill(), p.wait(), p.stdout.close()))
        self.log = []
        up = threading.Event()

        def pump():
            for line in p.stdout:
                self.log.append(line)
                if 'listening' in line.lower() or f':{self.port}' in line:
                    up.set()
        threading.Thread(target=pump, daemon=True).start()
        up.wait(5)
        time.sleep(0.05)

    def test_a_slow_reader_gets_the_newest_pose_and_every_important_line(self):
        a, b = Player(self.port), Player(self.port, rcvbuf=8192)
        pad = 'x' * 600
        for i in range(8000):   # over two minutes of poses while b reads nothing, with lines that must arrive between them
            a.send(f'P\t{a.id}\t{i}\t{pad}\n' + (f'j e {a.id} {i}\n' if i % 10 == 0 else ''))
        a.send(f'j e {a.id} 99999\n')
        time.sleep(0.3)
        t0 = time.monotonic()
        b.until(lambda l: l == f'j e {a.id} 99999')
        got = [int(l.split()[3]) for _, l in b.lines if l.startswith('j e')][:-1]
        self.assertEqual(got, list(range(0, 8000, 10)))
        poses = [int(l.split()[2]) for _, l in b.lines if l.startswith('P\t')]
        b.read(0.2)
        poses = [int(l.split()[2]) for _, l in b.lines if l.startswith('P\t')]
        self.assertEqual(poses[-1], 7999)
        self.assertLess(len(poses), 1500, 'old poses were delivered')   # only what was in the system's buffers before the queue
        self.assertLess(time.monotonic() - t0, 3)

    def test_two_that_send_without_reading_do_not_block(self):
        """Both ends full of unread lines: the relay must go on reading, or neither side ever moves again."""
        a, b = Player(self.port, rcvbuf=8192), Player(self.port, rcvbuf=8192)
        done = []

        def flood(p):
            for i in range(9000):
                p.send(f'P\t{p.id}\t{i}\t{"y" * 2500}\nj e {p.id} {i}\n')
            done.append(p.id)
        ts = [threading.Thread(target=flood, args=(p,)) for p in (a, b)]
        t0 = time.monotonic()
        [t.start() for t in ts]
        [t.join(8) for t in ts]
        self.assertEqual(len(done), 2, 'a sender was held up')
        self.assertLess(time.monotonic() - t0, 4)
        for p, other in ((a, b), (b, a)):
            p.until(lambda l: l == f'j e {other.id} 8999')
            self.assertEqual(sum(l.startswith(f'j e {other.id} ') for _, l in p.lines), 9000)

    def test_one_that_never_reads_is_put_out_and_the_others_go_on(self):
        a, b, c = Player(self.port), Player(self.port, rcvbuf=8192), Player(self.port)
        reader = threading.Thread(target=lambda: c.until(lambda l: l == f'j e {a.id} 99999', 20))
        reader.start()
        for i in range(12000):
            a.send(f'j e {a.id} {i} {"z" * 900}\n')
        a.send(f'j e {a.id} 99999\n')
        reader.join(20)
        self.assertEqual(sum(l.startswith('j e ') for _, l in c.lines), 12001)
        a.until(lambda l: l == f'e t {b.id} 0', 3)
        self.assertTrue(any('too slowly' in l for l in self.log), self.log[-5:])

    def test_a_slow_line_stays_current(self):
        """Poses at 90 KB/s over a line with room for a third of them: late by the line, never by a growing queue."""
        a = Player(self.port)
        line = BadLine(0, ('127.0.0.1', self.port), delay=0.05, jitter=0.02, rate=30000)
        b = Player(line.port, rcvbuf=8192)
        t0 = time.monotonic()
        while (t := time.monotonic() - t0) < 9:
            a.send(f'P\t{a.id}\t{t:.4f}\t{"0" * 1500}\n')
            b.read(0.016)
        late = [(w - t0, w - t0 - float(l.split()[2])) for w, l in b.lines if l.startswith('P\t')]
        early, last = (max(d for w, d in late if x <= w < x + 1.5) for x in (4, 7.5))
        self.assertLess(last, early + 0.5, 'the queue grew')
        self.assertLess(last, 3.5)   # about 2.5 s of that is what the proxy's and the system's buffers hold at this rate

    def test_a_cut_line_is_told_to_the_others(self):
        a = Player(self.port)
        line = BadLine(0, ('127.0.0.1', self.port))
        b = Player(line.port)
        b.send('T 1 2 3 4 1 %d\n' % b.id)
        line.cut()
        a.until(lambda l: l == f'e t {b.id} 0', 3)
        self.assertIn(b.id, (Player(self.port).id,))   # its place is free


if __name__ == '__main__':
    import warnings
    warnings.simplefilter('ignore', ResourceWarning)
    unittest.main()
