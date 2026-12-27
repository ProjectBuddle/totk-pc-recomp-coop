#!/usr/bin/env python3
"""Unit tests of the co-op code that needs neither the game nor a network: tests/coop_units.c, one unittest per test.

Usage: python3 tests/coop_units_test.py [-v]        CC selects the compiler (default clang)

They cover menus that close by themselves and what protects Link (runtime/coop_idle.c),
and whose a piece of gear is (runtime/coop_rules.h), the poses of other games' enemies (runtime/coop_math.h),
their shots (runtime/coop_shots.h), what characters say (runtime/coop_talk.h), who holds and owns which part of a build
(runtime/coop_build.h), whose slow motion slows the world (runtime/coop_time.h), which
pauses stop it (runtime/coop_pause_table.h), and the small window with another player's
video: when it shows (runtime/coop_pip.h) and how its file is read (runtime/webm.c).
"""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ('coop_idle', 'webm')

_td = tempfile.TemporaryDirectory()
EXE = Path(_td.name) / 'coop_units'
subprocess.run([os.environ.get('CC') or shutil.which('clang') or 'cc', '-std=gnu17', '-O1', '-g', '-Wall', '-Wextra',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                '-I', str(ROOT / 'runtime'), str(ROOT / 'tests/coop_units.c'),
                *(str(ROOT / f'runtime/{n}.c') for n in SOURCES), '-lm', '-o', str(EXE)], check=True)


class CoopUnitsTest(unittest.TestCase):
    pass


def _test(name):
    def run(self):
        r = subprocess.run([str(EXE), name], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
    return run


for _name in subprocess.run([str(EXE)], capture_output=True, text=True, check=True).stdout.split():
    setattr(CoopUnitsTest, f'test_{_name}', _test(_name))

if __name__ == '__main__':
    unittest.main()
