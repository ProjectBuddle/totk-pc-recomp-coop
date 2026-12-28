#!/usr/bin/env python3
"""Integration and stress tests for Protocol v14 coop_relay.c / totk-coop-server.

Builds totk-coop-server into a temporary directory and exercises real TCP sockets
across 4-player sessions: catch-up snapshots (G..G!), trigger cache & disconnect
release (T), spatial stamp tolerance (M + / M -), reference handoff (c),
cutscene sync & skip votes (e s/v/k/t), Ultrahand glue/unglue & velocity physics
(g +/g -/y), shared battery pool (k s/k d) & device shutoffs (v), and 60 Hz burst
throughput with volatile shedding verification.
"""
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


class Client:
    def __init__(self, port: int):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=5.0)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.s.settimeout(0.25)
        self.buf = b''
        self.lines: list[str] = []
        self.id = -1

    def send(self, text: str) -> None:
        if not text.endswith('\n'):
            text += '\n'
        self.s.sendall(text.encode('utf-8'))

    def pump(self, duration: float = 0.15) -> list[str]:
        end = time.monotonic() + duration
        got = []
        while time.monotonic() < end:
            try:
                chunk = self.s.recv(65536)
                if not chunk:
                    break
                self.buf += chunk
                while b'\n' in self.buf:
                    raw, self.buf = self.buf.split(b'\n', 1)
                    line = raw.decode('utf-8', errors='replace')
                    self.lines.append(line)
                    got.append(line)
            except socket.timeout:
                if got:
                    break
        return got

    def wait_for(self, pred, timeout: float = 3.0) -> str:
        end = time.monotonic() + timeout
        for l in self.lines:
            if pred(l):
                return l
        while time.monotonic() < end:
            for l in self.pump(0.05):
                if pred(l):
                    return l
        raise AssertionError(f'timed out waiting for line; seen={self.lines[-12:]}')

    def handshake(self, proto: int = 14) -> int:
        self.send(f'~proto {proto}')
        line = self.wait_for(lambda l: l.startswith('I '))
        m = re.match(r'^I (\d+) ', line)
        assert m, f'bad hello: {line}'
        self.id = int(m.group(1))
        # Wait for either ~world/G?/G! or X version rejection
        nxt = self.wait_for(lambda l: l.startswith('X ') or l.startswith('~world ') or l.startswith('c '))
        if nxt.startswith('X '):
            raise RuntimeError(nxt)
        return self.id

    def close(self) -> None:
        try:
            self.s.close()
        except OSError:
            pass


class CoopProtocolTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._td = tempfile.TemporaryDirectory()
        cls.td = Path(cls._td.name)
        cls.bin = cls.td / ('totk-coop-server.exe' if os.name == 'nt' else 'totk-coop-server')
        subprocess.run(
            [sys.executable, str(ROOT / 'tools' / 'build_coop_server.py'), '--out', str(cls.bin)],
            check=True,
            capture_output=True,
            text=True,
        )
        ver = subprocess.run([str(cls.bin), '--version'], check=True, capture_output=True, text=True).stdout
        assert 'version 14' in ver, f'expected protocol v14, got: {ver}'

    @classmethod
    def tearDownClass(cls):
        cls._td.cleanup()

    def start_server(self):
        port = free_port()
        sdir = self.td / f'state-{port}'
        sdir.mkdir(exist_ok=True)
        proc = subprocess.Popen(
            [str(self.bin), '--port', str(port), '--status-port', '0', '--control-port', '0', '--state-dir', str(sdir)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        # Wait until the server binds the TCP port (without stealing a client slot)
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f'server exited early: {proc.stdout.read()}')
            line = proc.stdout.readline()
            if 'listening' in line.lower() or f':{port}' in line:
                time.sleep(0.05)
                break
        self.addCleanup(self._stop_proc, proc)
        return port, proc

    @staticmethod
    def _stop_proc(proc):
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        if proc.stdout:
            proc.stdout.close()

    def test_01_four_player_catchup_triggers_stamps_and_ref_handoff(self):
        port, _ = self.start_server()
        c1 = Client(port)
        self.addCleanup(c1.close)
        id1 = c1.handshake()
        self.assertEqual(id1, 1)
        c1.wait_for(lambda l: l == 'G?')
        c1.wait_for(lambda l: l.startswith('c 1 '))

        # Player 1 seeds progress, stamp, and active temple switch trigger T (6-field wire format)
        trg_on = 'T 11223344 9988776655443322 3 a0 1 1'
        trg_off = 'T 11223344 9988776655443322 3 a0 0 1'
        c1.send('G 1234abcd 1')
        c1.send('M + 1 aabbccdd 100.0 200.0')
        c1.send(trg_on)
        c1.send('G!')
        time.sleep(0.08)

        # Players 2, 3, 4 join and must receive cached G, G!, M +, and T
        clients = []
        for expected_id in (2, 3, 4):
            cx = Client(port)
            self.addCleanup(cx.close)
            self.assertEqual(cx.handshake(), expected_id)
            cx.wait_for(lambda l: l == 'G!')
            cx.wait_for(lambda l: l == trg_on)
            self.assertIn('G 1234abcd 1', cx.lines)
            self.assertIn('M + 1 aabbccdd 100.0 200.0', cx.lines)
            clients.append(cx)

        c2, c3, c4 = clients

        # Verify spatial M - tolerance (<1.0m) removes cached stamp
        c1.send('M + 1 aabbccdd nan 200.0'), c1.send('Q 1 5 nan 0 0')   # no place in the world: not kept for who joins
        c2.send('M - aabbccdd 100.4 199.7')
        time.sleep(0.08)

        # Disconnect player 1 (the world reference & trigger holder):
        # 1) Server must broadcast trigger release 'T ... 0 1'
        # 2) Server must hand world reference 'c 2 ...' to player 2
        c1.close()
        c2.wait_for(lambda l: l == trg_off)
        c2.wait_for(lambda l: l.startswith('c 2 '))

        # Reconnect as a new player: stamp must be gone, trigger must be gone
        c1b = Client(port)
        self.addCleanup(c1b.close)
        c1b.handshake()
        c1b.wait_for(lambda l: l == 'G!')
        c1b.pump(0.1)
        self.assertIn('G 1234abcd 1', c1b.lines)
        self.assertFalse(any(l.startswith(('M + 1 aabbccdd', 'Q 1 ')) for l in c1b.lines))
        self.assertFalse(any(l.startswith('T 11223344') for l in c1b.lines))

    def test_02_protocol_version_rejection(self):
        port, _ = self.start_server()
        c = Client(port)
        self.addCleanup(c.close)
        with self.assertRaises(RuntimeError) as ctx:
            c.handshake(proto=10)
        self.assertIn('X version 14', str(ctx.exception))

    def test_03_cutscene_vote_skip_and_routing(self):
        port, _ = self.start_server()
        c1, c2, c3 = Client(port), Client(port), Client(port)
        for c in (c1, c2, c3):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        c2.wait_for(lambda l: l == 'G!')
        c3.wait_for(lambda l: l == 'G!')

        c1.send('e s 1 deadbeef 1 Dm_OP_0035')
        c2.wait_for(lambda l: l == 'e s 1 deadbeef 1 Dm_OP_0035')
        c3.wait_for(lambda l: l == 'e s 1 deadbeef 1 Dm_OP_0035')

        # who watches which pre-rendered video, and where it is: to everyone, wherever they are
        c1.send('B 1 MainField')
        c2.send('B 2 MinusField')
        for line in ('e m 1 Dm_ZE_0004_PreRender.webm 1250 1', 'e m 1 Dm_ZE_0004_PreRender.webm 0 0'):
            c1.send(line)
            c2.wait_for(lambda l: l == line)
            c3.wait_for(lambda l: l == line)

        c2.send('e v 2 deadbeef 1')
        c1.wait_for(lambda l: l == 'e v 2 deadbeef 1')
        c3.wait_for(lambda l: l == 'e v 2 deadbeef 1')

        c1.send('e k 1 deadbeef')
        c2.wait_for(lambda l: l == 'e k 1 deadbeef')
        c3.wait_for(lambda l: l == 'e k 1 deadbeef')

    def test_04_ultrahand_glue_unglue_and_velocity_physics(self):
        port, _ = self.start_server()
        c1, c2 = Client(port), Client(port)
        for c in (c1, c2):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        c2.wait_for(lambda l: l == 'G!')

        glue_line = 'g + a001 0 b002 1 1.00000 0.00000 0.00000 0.50000 0.00000 1.00000 0.00000 0.00000 0.00000 0.00000 1.00000 0.00000 1700000000 1 1 1'
        c1.send(glue_line)
        c2.wait_for(lambda l: l == glue_line)

        phys_line = 'y a001 12.3450 10.0 20.0 30.0 0 0 0 1 0 1 1 2.5 -0.1 4.2 0.0 1.5 0.0 12.1000'
        c1.send(phys_line)
        c2.wait_for(lambda l: l == phys_line)

        # a glue string between the part in the hand and one near it
        string_line = 'g s 1 a001 0 c003 0' + ' 1 0 0 0.5 0 1 0 0 0 0 1 0' * 2
        c1.send(string_line)
        c2.wait_for(lambda l: l == string_line)

        # what a player holds, and the clocks compared
        c1.send('g h 1 1 a001 12.500 0.25 -1.00 0.00')
        c2.wait_for(lambda l: l == 'g h 1 1 a001 12.500 0.25 -1.00 0.00')
        c2.send('g c 2 1 5.0000 0')
        c1.wait_for(lambda l: l == 'g c 2 1 5.0000 0')

        # lines that name another player or make no sense go nowhere, and cost nobody the connection
        for bad in ('g h 2 1 a001 12.500 0 0 0', 'g - a001 b002 1', 'g l 2', 'g - 1 99 1 0 2 0 5 0', 'g h 1 1 a001 nan 0 0 0',
                    glue_line.replace('0.50000', 'nan'), glue_line[:-3] + '2 1',
                    string_line.replace('g s 1', 'g s 2'), string_line.replace('0.5', '900'), string_line + ' 1',
                    'g c 1 2 1e300 0', 'g h 1 1 a001 1e300 0 0 0', phys_line.replace(' 0 1 1 ', ' 0 2 1 '), 'y e a001 7 2'):
            c1.send(bad)
        unglue_line = 'g - 1 2 a001 0 b002 1 1700000001 1 b002 0 c003 0 1700000001 1'
        c1.send(unglue_line)
        c2.wait_for(lambda l: l == unglue_line)
        self.assertEqual([l for l in c2.lines if l.startswith('y ')], [phys_line])
        self.assertEqual([l for l in c2.lines if l.startswith('g ')], [glue_line, string_line, 'g h 1 1 a001 12.500 0.25 -1.00 0.00', unglue_line])

        # a player who leaves: what they held is free
        c1.close()
        c2.wait_for(lambda l: l == 'g l 1')

    def test_05_battery_shared_pool_devices_and_60hz_burst(self):
        port, _ = self.start_server()
        c1, c2 = Client(port), Client(port)
        for c in (c1, c2):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        c2.wait_for(lambda l: l == 'G!')

        # Shared battery pool sync (k s / k d) + device shutoff (v)
        c1.send('k s 6500.00 8000.00 1000.00 0.00 4 1')
        c2.wait_for(lambda l: l == 'k s 6500.00 8000.00 1000.00 0.00 4 1')

        c2.send('k d 120.50 0.00 0.00 0.00 2')
        c1.wait_for(lambda l: l == 'k d 120.50 0.00 0.00 0.00 2')

        c1.send('v a001 0 1')
        c2.wait_for(lambda l: l == 'v a001 0 1')

        # a second of extended P lines at 60 Hz (velocity + carrier + UH/battery) followed by reliable G line
        for i in range(60):
            c1.send(f'P\t1\t{1000 + i * 16}\t1.0\t2.0\t3.0\t0,0,0,1\tRun:{i}\t1.0,0.0,2.0\ta001,0,1,0,0,0,0,1\ta001,500,0,4\t\t1,2,2,0,0,0,0,6500,8000\t\t')
            time.sleep(1 / 60)   # (all at once, the newest would take the place of those still waiting)
        c1.send('G ffedccba 1')
        c2.wait_for(lambda l: l == 'G ffedccba 1', timeout=3.0)
        p_count = sum(1 for l in c2.lines if l.startswith('P\t1\t'))
        self.assertGreaterEqual(p_count, 50)

    def test_06_leaving_player_leaves_its_cutscene(self):
        port, _ = self.start_server()
        c1, c2 = Client(port), Client(port)
        for c in (c1, c2):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        c2.wait_for(lambda l: l == 'G!')
        c1.send('e s 1 deadbeef 1 Dm_OP_0035')
        c2.wait_for(lambda l: l == 'e s 1 deadbeef 1 Dm_OP_0035')
        c1.send('e m 1 Dm_ZE_0004_PreRender.webm 0 1')
        c2.wait_for(lambda l: l == 'e m 1 Dm_ZE_0004_PreRender.webm 0 1')
        c1.close()   # "e t <id> 0" ends its event and its video (coop_cutscene.c)
        c2.wait_for(lambda l: l == 'e t 1 0')

    def test_07_enemy_shots(self):
        port, _ = self.start_server()
        c1, c2, c3 = Client(port), Client(port), Client(port)
        for c in (c1, c2, c3):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        for c in (c2, c3):
            c.wait_for(lambda l: l == 'G!')
        # what any player's enemies shoot, in order and to everyone else, whatever map
        c1.send('B 1 MainField')
        c2.send('B 2 MainField')
        c3.send('B 3 MinusField')
        pose = '1.0 0.0 0.0 0.0 1.0 0.0 0.0 0.0 1.0'
        lines = ['j s 2 a1 5000001230 1 10.0000 20.0000 30.0000 0.50000 -0.25000 9.00000 NormalArrow',
                 'j s 2 a2 5000001230 1 10.0000 20.0000 30.0000 0.50000 -0.25000 9.00000 Octarock_Bullet',
                 f'j p 2 a2 10.500 20.000 30.000 {pose}',
                 'j e 2 a2 12.000 19.000 34.000 3']
        for line in lines:
            c2.send(line)
        for c in (c1, c3):
            c.wait_for(lambda l: l == lines[-1])
            self.assertEqual([l for l in c.lines if l[0] == 'j'], lines)
        c2.pump(0.1)
        self.assertFalse([l for l in c2.lines if l[0] == 'j'])   # never back to its sender

    def test_09_enemies_go_to_the_players_they_name(self):
        port, _ = self.start_server()
        cs = [Client(port) for _ in range(4)]
        for c in cs:
            self.addCleanup(c.close)
            c.handshake()
        cs[0].send('G!')
        for c in cs[1:]:
            c.wait_for(lambda l: l == 'G!')
        key = 'p00112233445566aa'
        cs[1].send(f'E p a 2 {key} 1 4 1000 0 1 2 3 0 0 0 1 0 ;')      # players 1 and 3
        cs[1].send(f'H 10 2 {key} 1 25 ;')                             # player 4
        cs[1].send(f'E p a 3 {key} 1 9 1000 0 1 2 3 0 0 0 1 0 ;')      # not its own name: dropped
        cs[1].send(f'H 10 4 {key} 1 99 ;')
        cs[1].send('P\t3\t1\t0\t0\t0\t0,0,0,1\t\t\t\t\t\t\t\t')        # nor another player's Link, look, thing, shot, cutscene
        cs[1].send('W\t3\tx\t0\t0\t0')
        cs[1].send(f'F 3 {key[1:]} 0 Obj_X 1 2 3 1 0 0 0 1 0 0 0 1')
        cs[1].send('j e 3 a2 12.000 19.000 34.000 3')
        cs[1].send('e t 3 0')
        cs[1].send('w - aa 3')
        for bad in ('E', 'H', 'E p', 'E p zz', 'H 10', 'P', 'j', 'j e'):
            cs[1].send(bad)
        cs[1].send('j e 2 a2 12.000 19.000 34.000 3')
        for c in (cs[0], cs[2], cs[3]):
            c.wait_for(lambda l: l.startswith('j e 2'))
        seen = [[l for l in c.lines if l[0] in 'EHPWFjew'] for c in cs]
        self.assertEqual(seen[0], [f'E p a 2 {key} 1 4 1000 0 1 2 3 0 0 0 1 0 ;', 'j e 2 a2 12.000 19.000 34.000 3'])
        self.assertEqual(seen[2], seen[0])
        self.assertEqual(seen[3], [f'H 10 2 {key} 1 25 ;', 'j e 2 a2 12.000 19.000 34.000 3'])
        self.assertEqual(seen[1], [])

    def test_10_a_line_names_the_player_it_comes_from(self):
        port, _ = self.start_server()
        c1, c2 = Client(port), Client(port)
        for c in (c1, c2):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        c2.wait_for(lambda l: l == 'G!')
        kinds = ['P\t%d\t1.0', 'W\t%d\tx', 'F %d a', 'z a1 0.1 0.2 0.3 %d', 'v a001 0 %d', 'v a001 0 %d g', 'T 1 2 3 a0 1 %d', 'B %d MainField', 'f %d 1',
                 'k s 1 2 0 0 0 %d', 'k d 1 0 0 0 %d', 'i x %d a1', 'i c 2 a1 %d', 'i k 2 a1 %d', 'i g %d a1 2', 'w - a1 %d']
        for k in kinds:
            c1.send(k % 2)   # another's name
            c1.send(k % 7)   # nobody's
        for k in kinds:
            c1.send(k % 1)
        c1.send('G done 1')
        c2.wait_for(lambda l: l == 'G done 1')
        got = [l for l in c2.lines if l[0] in 'PWFzvTBfkiw']
        self.assertEqual(sorted(got), sorted(k % 1 for k in kinds))

    def test_08_dialogue(self):
        port, _ = self.start_server()
        c1, c2, c3 = Client(port), Client(port), Client(port)
        for c in (c1, c2, c3):
            self.addCleanup(c.close)
            c.handshake()
        c1.send('G!')
        for c in (c2, c3):
            c.wait_for(lambda l: l == 'G!')
        c1.send('B 1 MainField')
        c2.send('B 2 MainField')
        c3.send('B 3 MinusField')
        c1.wait_for(lambda l: l == 'B 3 MinusField')   # the server knows every map now
        c2.wait_for(lambda l: l == 'B 3 MinusField')
        # only the players in the line's map hear it: the map is the first '@' field, also when the words hold more of them
        words = ['d s 1 1 @MainField 10.00 20.00 30.00 Impa Mail%20x%40MinusField%0Anow',
                 'd s 1 2 @MainField 10.00 20.00 30.00 - see @MinusField there',      # an unescaped one from a broken game
                 'd s 1 3 @MainField 10.00 20.00 30.00 Impa ' + 'a' * (8192 - 60)]   # near the longest line (8191 with its end)
        for w in words:
            c1.send(w)
        c1.send('d s 1 4 @MainField 10.00 20.00 30.00 Impa ' + 'b' * 9000)           # too long: dropped, and nothing after it
        c1.send('d e 1')                                                              # the end reaches every map
        for c in (c2, c3):
            c.wait_for(lambda l: l == 'd e 1')
        self.assertEqual([l for l in c2.lines if l[0] == 'd'], words + ['d e 1'])
        self.assertEqual([l for l in c3.lines if l[0] == 'd'], ['d e 1'])
        c1.pump(0.1)
        self.assertFalse([l for l in c1.lines if l[0] == 'd'])
        # a player that leaves in the middle of a talk
        c2.lines.clear()
        c1.send(words[0])
        c2.wait_for(lambda l: l == words[0])
        c1.close()
        c2.wait_for(lambda l: l == 'd e 1')


if __name__ == '__main__':
    unittest.main()
