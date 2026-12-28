"""A bad internet connection for co-op tests: a TCP proxy that delays, jitters, stalls, limits and cuts what goes through it.

    python tests/coop_bad_line.py <listen port> <host:port> [--delay 200] [--jitter 100] [--stall 2@10] [--rate 64000] [--cut 20,35]

delay, jitter  milliseconds each way; every chunk waits delay plus 0..jitter, in order, as TCP hands a late packet's followers over late
stall          <seconds>@<every seconds>: nothing moves for that long (a lost packet and its retransmissions)
rate           bytes a second each way; the proxy stops reading when it holds a fifth of a second more than the delay takes, so the sender's own
               buffers fill as they would behind a slow router
cut            both ends are closed that many seconds after the first connection; the next connection goes through again
Used by tests/coop_net_test.py and by the two-game runs.
"""
import argparse
import random
import socket
import threading
import time


class BadLine:
    def __init__(self, port, target, delay=0.0, jitter=0.0, stall=None, rate=0, cuts=(), seed=1):
        self.target, self.delay, self.jitter, self.stall, self.rate = target, delay, jitter, stall, rate
        self.cuts, self.seed, self.first, self.open, self.lock = sorted(cuts), seed, None, [], threading.Lock()
        self.srv = socket.create_server(('127.0.0.1', port))
        self.port = self.srv.getsockname()[1]
        threading.Thread(target=self.accept, daemon=True).start()
        threading.Thread(target=self.cutter, daemon=True).start()

    def accept(self):
        n = 0
        while True:
            try:
                a, _ = self.srv.accept()
            except OSError:
                return
            try:
                b = socket.create_connection(self.target, 5)
            except OSError:
                a.close()
                continue
            self.first = self.first or time.monotonic()
            for s in (a, b):   # small buffers: a slow line must be felt by the sender, not hidden here
                s.settimeout(None)
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 16384)
            with self.lock:
                self.open += [a, b]
            for src, dst in ((a, b), (b, a)):
                n += 1
                threading.Thread(target=self.pipe, args=(src, dst, random.Random(self.seed * 1000 + n)), daemon=True).start()

    def cut(self):
        with self.lock:
            socks, self.open = self.open, []
        for s in socks:
            for fn in (lambda: s.shutdown(socket.SHUT_RDWR), s.close):
                try:
                    fn()
                except OSError:
                    pass

    def cutter(self):
        while self.cuts:
            if self.first and time.monotonic() - self.first >= self.cuts[0]:
                self.cuts = self.cuts[1:]
                self.cut()
            time.sleep(0.05)

    def pipe(self, src, dst, rng):
        waiting, held, cv, done = [], [0], threading.Condition(), [False]
        most = max(4096, int(self.rate * (self.delay + 0.2))) if self.rate else 4 << 20

        def deliver():
            free_at = 0.0
            while True:
                with cv:
                    while not waiting and not done[0]:
                        cv.wait()
                    if not waiting:
                        break
                    due, data = waiting.pop(0)
                now = time.monotonic()
                due = max(due, free_at)
                if self.stall and self.first:
                    length, every = self.stall
                    into = (max(now, due) - self.first) % every
                    if max(now, due) - self.first > every and into < length:
                        due = max(now, due) + length - into
                if due > now:
                    time.sleep(due - now)
                if self.rate:
                    free_at = max(due, time.monotonic()) + len(data) / self.rate
                try:
                    dst.sendall(data)
                except OSError:
                    break
                with cv:
                    held[0] -= len(data)
                    cv.notify_all()
            try:
                dst.shutdown(socket.SHUT_WR)
            except OSError:
                pass
            with cv:
                done[0] = True
                cv.notify_all()

        threading.Thread(target=deliver, daemon=True).start()
        while True:
            with cv:
                while held[0] >= most and not done[0]:
                    cv.wait()
                if done[0]:
                    break
            try:
                data = src.recv(4096)
            except OSError:
                data = b''
            with cv:
                if not data:
                    done[0] = True
                    cv.notify_all()
                    break
                held[0] += len(data)
                waiting.append((time.monotonic() + self.delay + rng.random() * self.jitter, data))
                cv.notify_all()

    def close(self):
        self.srv.close()
        self.cut()


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('port', type=int)
    ap.add_argument('target')
    ap.add_argument('--delay', type=float, default=0)
    ap.add_argument('--jitter', type=float, default=0)
    ap.add_argument('--stall')
    ap.add_argument('--rate', type=int, default=0)
    ap.add_argument('--cut', default='')
    ap.add_argument('--seconds', type=float, default=3600)
    a = ap.parse_args()
    host, port = a.target.rsplit(':', 1)
    BadLine(a.port, (host, int(port)), a.delay / 1000, a.jitter / 1000, tuple(map(float, a.stall.split('@'))) if a.stall else None, a.rate,
            [float(x) for x in a.cut.split(',') if x])
    time.sleep(a.seconds)
