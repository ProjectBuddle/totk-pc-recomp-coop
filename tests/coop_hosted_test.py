#!/usr/bin/env python3
"""Hosted co-op sessions (one player's game hosts, no totk-coop-server), without game files.

Usage: python3 tests/coop_hosted_test.py [-v]        CC selects the compiler (default clang)

Every player is a process of tests/coop_fake_game.c: the real relay, shared progress, quest reward and cutscene sources
on real sockets, with stand-ins for the game's memory. The tests cover what only a hosting game does: its guests' reward
ledgers over a restart, what a guest did during the host's cutscene when another guest joins, and votes to skip a
pre-rendered video (never an in-engine scene) also when a player leaves. tests/coop_protocol_test.py covers the server. POSIX only (skipped on Windows).
"""
import os
import queue
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
from coop_protocol_test import Client, free_port  # noqa: E402

FLAG = '000d5d36'                  # a shared bool with no reward
QUEST, QUEST_STEP = '1de56c57', '00b4e036'   # a quest and its Step_ flag
OTHER_QUEST = '0badcafe'           # a quest with no shared Step_ flag
COMPLETE, READY = 0x4c0a63f4, 0x1  # a quest's last step, and any other value
FLOW = 'Dm_ZE_0004'                # a story event every player shares
MOVIE, OTHER_MOVIE = 'Dm_ZE_0004_PreRender.webm', 'Dm_ZE_0005_PreRender.webm'   # pre-rendered videos
PRESSES = ('0', '4', '400')         # what the skip may press at any moment: nothing, X, +


class Game:
    """One player's game."""

    def __init__(self, exe: Path, role: str, port: int, profile: Path):
        profile.mkdir(exist_ok=True)
        self.p = subprocess.Popen([str(exe), role, str(port), str(profile)], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.log: list[str] = []
        self.answers: queue.Queue = queue.Queue()
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.p.stdout:
            if line.startswith('= '):
                self.answers.put(line[2:].strip())
            else:
                self.log.append(line.rstrip())

    def ask(self, command: str) -> str:
        self.p.stdin.write(command + '\n')
        self.p.stdin.flush()
        try:
            return self.answers.get(timeout=5)
        except queue.Empty:
            raise AssertionError(f'no answer to {command!r}; log:\n' + '\n'.join(self.log[-20:])) from None

    def flag(self, name: str) -> int:
        return int(self.ask(f'get {name}'))

    def wait(self, command: str, want: str, timeout: float = 10):
        end = time.monotonic() + timeout
        while (got := self.ask(command)) != want:
            if time.monotonic() > end:
                raise AssertionError(f'{command!r} is {got}, not {want}; log:\n' + '\n'.join(self.log[-20:]))
            time.sleep(0.02)

    def wait_log(self, text: str, count: int = 1, timeout: float = 10):
        end = time.monotonic() + timeout
        while sum(text in line for line in self.log) < count:
            if time.monotonic() > end:
                raise AssertionError(f'{text!r} not logged {count} times:\n' + '\n'.join(self.log[-20:]))
            time.sleep(0.02)

    def stop(self):
        self.p.kill()   # a crash or a pulled plug: the others get no goodbye
        self.p.wait()
        self.reader.join(5)
        self.p.stdin.close()
        self.p.stdout.close()


@unittest.skipIf(os.name == 'nt', 'tests/coop_fake_game.c is POSIX only')
class CoopHostedTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._td = tempfile.TemporaryDirectory()
        cls.exe = Path(cls._td.name) / 'coop_fake_game'
        cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
        subprocess.run([cc, '-std=gnu17', '-O1', '-Wall', '-I', str(ROOT / 'runtime'), str(ROOT / 'tests/coop_fake_game.c'),
                        *(str(ROOT / f'runtime/coop_{n}.c') for n in ('relay', 'progress', 'rewards', 'cutscene')),
                        '-lpthread', '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls._td.cleanup()

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=self._td.name))
        self.port = free_port()

    def host(self, **flags) -> Game:
        g = self.start('host', 'host', **flags)
        end = time.monotonic() + 10   # until the relay listens; a connection to find out would be a player
        while self.port_free():
            self.assertLess(time.monotonic(), end, 'the host does not listen')
            time.sleep(0.02)
        return g

    def port_free(self) -> bool:
        with socket.socket() as s:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)   # old connections of a stopped host don't count
            try:
                s.bind(('127.0.0.1', self.port))
            except OSError:
                return False
        return True

    def start(self, role: str, name: str, **flags) -> Game:
        g = Game(self.exe, role, self.port, self.dir / name)
        self.addCleanup(g.stop)
        for flag, v in flags.items():
            g.ask(f'set {flag[1:]} {v}')
        return g

    def guest(self, name: str, **flags) -> Game:
        g = self.start('join', name, **flags)
        g.wait_log("the host's snapshot is in")
        return g

    def ledger(self, name: str) -> list[str]:
        return (self.dir / name / 'coop-quest-rewards.txt').read_text().splitlines()

    def host_ledger(self, quest: str):
        """The host finished this quest earlier: its event paid 100 rupees."""
        (self.dir / 'host').mkdir()
        (self.dir / 'host' / 'coop-quest-rewards.txt').write_text(f'me 00000099\nrec {quest} e r rupee 100 00000099\nown {quest}\n')

    # ---- a guest's quest rewards over a restart of the hosting game

    def test_a_reward_is_paid_once_over_host_restarts(self):
        self.host_ledger(OTHER_QUEST)
        line = f'{OTHER_QUEST} e r rupee'
        for session in range(3):
            host = self.host()
            guest = self.guest('guest')
            if session == 0:
                guest.wait('paid', '1')
                guest.ask('save')
                time.sleep(0.3)   # the next tick writes "paid"
            else:
                time.sleep(2)     # longer than a payment takes to come
                self.assertEqual(guest.ask('paid'), '0', f'paid again in session {session + 1}')
            guest.stop(), host.stop()
            led = self.ledger('guest')
            self.assertEqual(sum(l.startswith('rec ' + line) for l in led), 1, led)
            self.assertEqual(sum(l.startswith('paid ' + line) for l in led), 1, led)

    def test_a_reward_still_owed_is_paid_after_a_host_restart(self):
        self.host_ledger(QUEST)
        step = {'_' + QUEST_STEP: COMPLETE}
        host = self.host(**step)
        guest = self.start('join', 'guest')
        guest.ask('scene 1')   # nothing is paid during an event
        guest.wait_log("the host's snapshot is in")
        guest.wait(f'get {QUEST_STEP}', str(COMPLETE))
        time.sleep(0.3)
        self.assertEqual(guest.ask('paid'), '0')
        guest.stop(), host.stop()

        self.host(**step)
        guest = self.guest('guest', **step)   # its save has the quest Complete now
        guest.wait('paid', '1')

    def test_a_hosting_game_names_no_world(self):
        self.host()
        c = Client(self.port)
        self.addCleanup(c.close)
        c.handshake()
        c.wait_for(lambda l: l == 'G!')
        self.assertFalse([l for l in c.lines if l.startswith('~world')])

    # ---- a guest joins during the host's cutscene

    def test_progress_made_during_the_hosts_cutscene_survives_a_join(self):
        host = self.host()
        a, b = self.guest('a'), self.guest('b')
        host.ask('scene 1')
        time.sleep(0.1)
        a.ask(f'set {FLAG} 1')
        b.wait(f'get {FLAG}', '1')
        host.wait_log('held until this game')
        self.assertEqual(host.flag(FLAG), 0, 'the host takes it after its cutscene')

        late = Client(self.port)
        self.addCleanup(late.close)
        late.handshake()
        late.wait_for(lambda l: l == 'G!')
        self.assertIn(f'G {int(FLAG, 16):x} 1', late.lines)
        self.assertNotIn(f'G {int(FLAG, 16):x} 0', late.lines)
        time.sleep(0.5)
        self.assertEqual((a.flag(FLAG), b.flag(FLAG)), (1, 1), 'undone by the snapshot')

        host.ask('scene 0')
        host.wait(f'get {FLAG}', '1')
        time.sleep(0.5)
        self.assertEqual((a.flag(FLAG), b.flag(FLAG)), (1, 1))

    def test_a_held_step_back_out_of_complete_is_not_in_the_snapshot(self):
        host = self.host(**{'_' + QUEST_STEP: COMPLETE})
        a, late = Client(self.port), Client(self.port)
        self.addCleanup(a.close), self.addCleanup(late.close)
        a.handshake()
        a.wait_for(lambda l: l == 'G!')
        host.ask('scene 1')
        time.sleep(0.1)
        a.send(f'G {int(QUEST_STEP, 16):x} {READY}')
        host.wait_log('held until this game')
        late.handshake()
        late.wait_for(lambda l: l == 'G!')
        self.assertIn(f'G {int(QUEST_STEP, 16):x} {COMPLETE}', late.lines)
        host.ask('scene 0')
        host.wait_log('already Complete here')
        self.assertEqual(host.flag(QUEST_STEP), COMPLETE)

    # ---- votes to skip a pre-rendered video

    def watch_together(self, *games: Game, movie: str = MOVIE):
        for g in games:
            g.ask(f'movie {movie}')
        for g in games:
            g.wait('hud', f'{len(games)} 0')

    def in_scene(self, *games: Game):
        """The games run the same story event, an in-engine cutscene, and each knows the others do."""
        for g in games:
            g.ask(f'scene 1 {FLOW}')
        for g in games:
            g.wait_log(f'entered {FLOW}', len(games))   # its own and the others'

    def wait_skip(self, *games: Game):
        """Every game skips: it counted the last vote itself, or another one told it."""
        deadline = time.monotonic() + 5
        while not all(any('executing skip' in l or 'synchronized skip' in l for l in g.log) for g in games):
            self.assertLess(time.monotonic(), deadline, 'no skip')
            time.sleep(0.02)

    def test_an_in_engine_scene_never_takes_plus_or_votes(self):
        host = self.host()
        a = self.guest('a')
        self.in_scene(host, a)
        for g in (host, a):
            self.assertEqual(g.ask('hud'), '0 0')
            for _ in range(3):
                self.assertEqual(g.ask('plus'), '1', "'+' is the game's in an in-engine scene")
        time.sleep(0.4)
        for g in (host, a):
            self.assertEqual(g.ask('poll'), '0', 'pressed something')
            self.assertEqual(g.ask('prot'), '1', 'an in-engine scene protects as before')
            self.assertFalse([l for l in g.log if 'skip quorum' in l or 'synchronized skip' in l])

    def test_a_video_takes_plus_for_a_vote_and_skips_together(self):
        host = self.host()
        a = self.guest('a')
        self.watch_together(host, a)
        self.assertEqual(host.ask('plus'), '0')
        a.wait('hud', '2 1')
        self.assertEqual(a.ask('poll'), '0', 'one vote of two')
        self.assertEqual(a.ask('plus'), '0')
        self.wait_skip(host, a)
        self.assertIn(a.ask('poll'), PRESSES)

    def test_a_video_in_the_middle_of_an_event_switches_votes_on_and_off(self):
        host = self.host()
        a = self.guest('a')
        self.in_scene(host, a)
        self.assertEqual(a.ask('plus'), '1')
        self.watch_together(host, a)            # the same event goes on: no new e s
        self.assertEqual(a.ask('plus'), '0')
        host.wait('hud', '2 1')
        for g in (host, a):
            g.ask('movie -')
        for g in (host, a):
            g.wait('hud', '0 0')
            self.assertEqual(g.ask('plus'), '1', 'the video is over, the event is not')
            self.assertEqual(g.ask('prot'), '1')

    def test_a_skip_stops_pressing_when_the_video_ends(self):
        self.host()
        a = self.guest('a')
        b = self.guest('b')
        self.watch_together(a, b)
        a.ask('plus'), b.ask('plus')
        self.wait_skip(a, b)
        a.ask('movie -')
        time.sleep(0.05)
        for _ in range(40):
            self.assertEqual(a.ask('poll'), '0', 'a press after the video')

    def test_players_on_different_videos_do_not_share_a_vote(self):
        host = self.host()
        a, b = self.guest('a'), self.guest('b')
        b.ask(f'movie {OTHER_MOVIE}')
        self.watch_together(host, a)
        b.wait('hud', '0 0')
        self.assertEqual(b.ask('plus'), '1', 'alone in its video')
        self.assertEqual(a.ask('plus'), '0')
        host.wait('hud', '2 1')
        time.sleep(0.6)                          # a repeated e m does not lose the vote or add a player
        self.assertEqual(host.ask('hud'), '2 1')
        self.assertEqual(b.ask('hud'), '0 0')

    def test_a_blood_moon_video_is_no_video(self):
        host = self.host()
        a = self.guest('a')
        for g in (host, a):
            g.ask('movie DmT_SY_BloodyMoon_PreRender.webm')
        time.sleep(0.8)
        for g in (host, a):
            self.assertEqual(g.ask('hud'), '0 0')
            self.assertEqual(g.ask('plus'), '1')
            self.assertEqual(g.ask('prot'), '1')
        self.assertEqual(a.ask('video 0'), '-')

    def test_a_video_is_told_with_its_position_also_to_a_later_player(self):
        host = self.host()
        a = self.guest('a')
        host.ask(f'movie {MOVIE} 90000')
        a.wait_log(f'watches video {MOVIE}')
        late = self.guest('late')
        late.wait_log(f'watches video {MOVIE}')
        for g in (a, late):
            name, ms = g.ask('video 0').split()
            self.assertEqual(name, MOVIE)
            self.assertTrue(90000 <= int(ms) < 100000, ms)
        host.ask('movie -')
        for g in (a, late):
            g.wait('video 0', '-', 2)

    def test_names_that_are_no_movie_are_not_taken(self):
        host = self.host()
        c = Client(self.port)
        self.addCleanup(c.close)
        c.handshake()
        for name in ('../../etc/passwd.webm', 'a/b.webm', 'x.webm.exe', '.webm', 'A' * 70 + '.webm', 'a%s%n.webm'):
            c.send(f'e m 1 {name} 0 1')
        time.sleep(0.2)
        self.assertEqual(host.ask('video 1'), '-')
        c.send(f'e m 1 {MOVIE} -5 1')
        host.wait_log(f'watches video {MOVIE}')
        self.assertTrue(host.ask('video 1').startswith(MOVIE + ' '))
        c.send(f'e m 77 {MOVIE} 0 1')            # no such player
        c.send(f'e m 1 {MOVIE}')                  # cut short
        self.assertTrue(host.ask('video 1').startswith(MOVIE + ' '))
        host.wait('video 1', '-', 7)              # nothing heard for a few seconds

    def test_a_guest_alone_in_a_video_after_a_drop_can_skip(self):
        self.host()
        a, b = self.guest('a'), self.guest('b')
        self.watch_together(a, b)
        self.assertEqual(a.ask('plus'), '0', "one player's '+' is a vote")
        self.assertEqual(a.ask('plus'), '0')   # taken back
        b.stop()
        a.wait('hud', '0 0')
        self.assertEqual(a.ask('plus'), '1')

    def test_a_drop_completes_the_vote_of_those_left(self):
        host = self.host()
        a, b, c = self.guest('a'), self.guest('b'), self.guest('c')
        self.watch_together(a, b, c)
        a.ask('plus'), b.ask('plus')
        a.wait('hud', '3 2'), b.wait('hud', '3 2')
        self.assertFalse([l for l in a.log + b.log if 'executing skip' in l])
        c.stop()
        a.wait('hud', '2 2'), b.wait('hud', '2 2')
        self.wait_skip(a, b)
        self.assertEqual(host.ask('hud'), '0 0')

    def test_a_video_goes_on_with_a_host_that_came_back(self):
        host = self.host()
        a = self.guest('a')
        self.watch_together(host, a)
        host.stop()
        a.wait('hud', '0 0')
        self.assertEqual(a.ask('plus'), '1', 'nobody else to wait for')
        host = self.host()
        a.wait_log("the host's snapshot is in", 2)
        host.ask(f'movie {MOVIE}')
        host.wait('hud', '2 0')
        a.wait('hud', '2 0')


if __name__ == '__main__':
    unittest.main()
