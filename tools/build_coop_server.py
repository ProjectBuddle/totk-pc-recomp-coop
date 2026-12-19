#!/usr/bin/env python3
"""Build the stand-alone TotK Recomp co-op relay server (totk-coop-server) from MIT sources.

    python3 tools/build_coop_server.py [--out PATH] [--cc COMPILER]

Compiles tools/coop/server/totk_coop_server.c and runtime/coop_relay.c natively on Linux or Windows
without needing game files or the full game build.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WIN = os.name == 'nt'


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    default_out = ROOT / 'build' / 'coop-server' / ('totk-coop-server.exe' if WIN else 'totk-coop-server')
    ap.add_argument('--out', type=Path, default=default_out, help=f'output executable (default: {default_out})')
    ap.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang') or shutil.which('cc') or 'clang',
                    help='C compiler (default: clang / $CC)')
    args = ap.parse_args()

    out = args.out.resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        args.cc, '-O2', '-Wall',
        '-I', str(ROOT / 'runtime'),
        str(ROOT / 'tools' / 'coop' / 'server' / 'totk_coop_server.c'),
        str(ROOT / 'runtime' / 'coop_relay.c'),
        *(('-lws2_32', '-lbcrypt') if WIN else ('-lpthread',)),
        '-o', str(out),
    ]
    print('build_coop_server:', ' '.join(cmd), flush=True)
    res = subprocess.run(cmd, cwd=ROOT)
    if res.returncode:
        sys.exit(res.returncode)
    print(f'built {out}')


if __name__ == '__main__':
    main()
