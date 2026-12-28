#!/usr/bin/env python3
"""Whole co-op sessions of the enemy sync's rules (runtime/coop_enemy.h) without the game: tests/coop_enemy_sim.c, one unittest per test,
each for 2, 3 and 4 players, hosted by a player and on a server, over good and bad lines.

Usage: python3 tests/coop_enemy_test.py [-v]        CC selects the compiler (default clang)
SIM_SAY=1 also prints how far the copies were from where their owners had them.
"""
import os
import shutil
import subprocess
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
_td = tempfile.TemporaryDirectory()
EXE = Path(_td.name) / 'coop_enemy_sim'
subprocess.run([os.environ.get('CC') or shutil.which('clang') or 'cc', '-std=gnu17', '-O1', '-g', '-Wall', '-Wextra',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                '-I', str(ROOT / 'runtime'), str(ROOT / 'tests/coop_enemy_sim.c'), '-lm', '-o', str(EXE)], check=True)
_pool = ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2))   # every one is its own process: run side by side


class CoopEnemyTest(unittest.TestCase):
    pass


def _test(name):
    job = _pool.submit(subprocess.run, [str(EXE), name], capture_output=True, text=True, timeout=300)

    def run(self):
        r = job.result()
        if os.environ.get('SIM_SAY') and r.stdout:
            print(r.stdout)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
    return run


for _name in subprocess.run([str(EXE)], capture_output=True, text=True, check=True).stdout.split():
    setattr(CoopEnemyTest, f'test_{_name}', _test(_name))

if __name__ == '__main__':
    unittest.main()
