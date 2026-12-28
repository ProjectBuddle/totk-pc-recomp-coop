#!/usr/bin/env python3
"""Build Windows and Linux add-on + standalone server releases for TotK Recomp Multiplayer (v2.2.0-rc1 on v0.6.0-rc2).

Usage:
    python3 tools/make_coop_addon.py --os linux --upstream-setup /path/to/unpacked-TotK-Setup-0.6.0-rc2 \
        --out build/coop-release [--sniper-sysroot /path/to/sniper-sysroot] [--astcenc PATH] [--verify]
    python  tools/make_coop_addon.py --os windows --upstream-setup C:\\path\\to\\TotK-Setup-0.6.0-rc2 \
        --out build/coop-release [--astcenc PATH] [--verify]

No Nintendo game files, keys, or saves are read or packaged.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ADDON_SRC = ROOT / 'tools' / 'coop' / 'addon'
sys.path.insert(0, str(ADDON_SRC))
import addon_install  # noqa: E402
import lines as code_lines  # noqa: E402
import modules  # noqa: E402

UPSTREAM_TAG = 'v0.6.0-rc2'
UPSTREAM_URL = 'https://github.com/valentderah/totk-pc-recomp/releases/tag/v0.6.0-rc2'
DEFAULT_UPSTREAM_VERSION = '0.6.0-rc2+233ecfc3'
DEFAULT_VERSION = '2.2.0-rc1-v0.6.0-rc2'
CORE_LEVEL = 10

# Repo paths that belong to repo-only tooling/tests and do not go into the player add-on payload.
SKIP_PREFIXES = (
    '.github/',
    'tests/',
    'docs/',
    'tools/coop/addon/',
)
SKIP_FILES = {
    'tools/make_coop_addon.py',
    'tools/build_coop_server.py',
    'README.md',
    'LICENSE',
    '.gitignore',
    '.gitattributes',
}

# Minimal synthetic headers (no Nintendo code/data) used only for --verify and Linux header discovery.
SYNTH_LAYOUT_H = """#pragma once
#define MOD_COUNT 3
#define MOD_MAIN_BASE 0x7000000000ull
#define MOD_MAIN_SIZE 0x4800000ull
#define MOD_SUBSDK0_BASE 0x7004800000ull
#define MOD_SUBSDK0_SIZE 0x700000ull
#define MOD_SDK_BASE 0x7005000000ull
#define MOD_SDK_SIZE 0xe00000ull
"""

SYNTH_PATCHES_H = """#pragma once
#define RT_PATCH_PAGE 0x700472b000ull
#define RT_PATCH_SET_COUNT 1
#define RT_PLUGINS_COUNT 0
#define RT_PLUGIN_WRITES_COUNT 0
static const char *const rt_patch_set_names[] = {"noop"};
static const char *const rt_patch_set_envs[] = {"TOTK_NOOP"};
static const int rt_patch_set_defaults[] = {0};
"""

SYNTH_ROMFS_CONFIG_H = """#pragma once
#define ROMFS_MISSING 1
#define ROMFS_IMAGE_SIZE 0ull
#define ROMFS_IMAGE_SHA256 ""
#define ROMFS_INDEX_SHA256 ""
#define ROMFS_FILE_COUNT 0ull
"""


def run(cmd, cwd=None, env=None, check=True):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    res = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env)
    if check and res.returncode != 0:
        sys.exit(f'command failed ({res.returncode}): {cmd[0]}')
    return res.returncode


def git_commit():
    out = subprocess.check_output(['git', '-C', str(ROOT), 'rev-parse', '--short=8', 'HEAD'], text=True).strip()
    return out


def git_changed_since_upstream():
    out = subprocess.check_output(
        ['git', '-C', str(ROOT), 'diff', '--name-only', '--diff-filter=ACMR', UPSTREAM_TAG, 'HEAD'],
        text=True,
    )
    return [line.strip() for line in out.splitlines() if line.strip()]


def copy_file(src, dst, executable=False):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    if executable and os.name != 'nt':
        dst.chmod(dst.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def render_readme(upstream_version, addon_version):
    short_up = upstream_version.split('+')[0]
    return f"""# TotK Recomp Multiplayer ({addon_version})

Online 4-player shared-world co-op for **TotK Recomp {short_up}** (`valentderah/totk-pc-recomp`), upgraded and expanded
from Josh & Saito's MIT-licensed TotK Recomp Multiplayer add-on onto TotK Recomp `{upstream_version}`.

**This is an add-on.** It contains no game code, no game files, and no keys. First install TotK Recomp `{short_up}`
from your own legally dumped copy of *Tears of the Kingdom* **1.4.3** (co-op requires game version **1.4.3**). The
add-on patches that install in place and compiles the co-op runtime on your PC using TotK Recomp's own bundled compiler.

## Requirements

- **TotK Recomp `{short_up}` (`{upstream_version}`)** installed and working with game update **1.4.3**:
  {UPSTREAM_URL}
- **Windows 10/11 (64-bit)** or **Linux (x86-64, glibc 2.34+, kernel 6.7+)**. Windows and Linux players can play together.
- **Same co-op version (`{addon_version}`)** on every player's PC and server.

## Installing

### Windows
1. Keep your unzipped official `TotK-Setup-{short_up}-windows` folder (the one with `TotK-Setup.exe`) and make sure
   your TotK Recomp 1.4.3 install launches normally.
2. Unzip this add-on archive to a writable folder (e.g. `Documents\\TotK-Coop`).
3. Run **`Install TotK Recomp Multiplayer.exe`**, select your official `TotK-Setup-{short_up}-windows` folder when
   prompted, verify your TotK Recomp install folder, and click **Install**.
4. When finished, launch **`TotK Recomp Multiplayer.exe`** to play, or **`TotK Recomp Multiplayer Server.exe`** to host
   a dedicated server.

### Linux
1. Keep your official `TotK-Setup-{short_up}-x86_64-pgo.AppImage` and make sure your TotK Recomp 1.4.3 install launches
   normally.
2. Unzip this add-on archive and run:
   ```sh
   chmod +x install.sh totk-recomp-multiplayer totk-recomp-multiplayer-server
   ./install.sh /path/to/TotK-Setup-{short_up}-x86_64-pgo.AppImage
   ```
   (For headless/CLI install: `./install.sh /path/to/TotK-Setup-{short_up}-x86_64-pgo.AppImage --cli --install /path/to/your/totk-install`)
3. Launch **TotK Recomp Multiplayer** from your app menu or `./totk-recomp-multiplayer` (and `./totk-recomp-multiplayer-server`
   for the dedicated server window).

## Playing & Connecting
- **Host:** default TCP port **5578**. Friends join your LAN / Tailscale / ZeroTier IP or forwarded port.
- **Dedicated server:** run `TotK Recomp Multiplayer Server.exe` (Windows) or `./totk-recomp-multiplayer-server` (Linux),
  or use the standalone Server archive on any PC without game files. Everyone joins the server's address on port **5578**.
- **Note:** There is no server password; prefer a private VPN such as **Tailscale** or **ZeroTier** over public port forwarding.

## Removing
Run the installer again and choose **Remove** (Linux CLI: `./install.sh --cli --remove`) to rebuild plain TotK Recomp `{short_up}`.

## Credits & License
- **TotK Recomp**: Valiantsin Dzerakh and contributors (MIT)
- **TotK Recomp Multiplayer**: Josh, Saito, and contributors (MIT)
- **v0.5.4 Overhaul & Release Automation**: ProjectBuddle/totk-pc-recomp-coop (MIT)

*The Legend of Zelda: Tears of the Kingdom* is a trademark of Nintendo. Independent, non-commercial fan project.
"""


def compile_coop_server(target_os, upstream_setup, out_path, sniper_sysroot=None):
    out_path.parent.mkdir(parents=True, exist_ok=True)
    src_server = ROOT / 'tools' / 'coop' / 'server' / 'totk_coop_server.c'
    src_relay = ROOT / 'runtime' / 'coop_relay.c'
    if target_os == 'windows':
        clang = upstream_setup / 'llvm' / 'bin' / 'clang.exe'
        cmd = [
            clang, '-O2', '-Wall', '-static',
            '-I', ROOT / 'runtime',
            src_server, src_relay,
            '-lws2_32', '-lbcrypt', '-o', out_path,
        ]
    else:
        clang = upstream_setup / 'llvm' / 'bin' / 'clang'
        sysroot = Path(sniper_sysroot) if sniper_sysroot else (upstream_setup / 'llvm' / 'sysroot')
        if clang.is_file() and sysroot.is_dir() and (
            (sysroot / 'usr' / 'include' / 'arpa' / 'inet.h').is_file()
        ):
            cmd = [
                clang, '--target=x86_64-linux-gnu', f'--sysroot={sysroot}', '-fuse-ld=lld',
                '-O2', '-Wall', '-I', ROOT / 'runtime',
                src_server, src_relay, '-lpthread', '-o', out_path,
            ]
        else:
            cmd = [
                shutil.which('clang') or 'cc',
                '-O2', '-Wall', '-I', ROOT / 'runtime',
                src_server, src_relay, '-lpthread', '-o', out_path,
            ]
    run(cmd)
    if target_os != 'windows':
        out_path.chmod(0o755)


def compile_win_starters(upstream_setup, addon_dir):
    clang = upstream_setup / 'llvm' / 'bin' / 'clang.exe'
    starters = [
        ('install_starter.c', 'Install TotK Recomp Multiplayer.exe', ['-lshell32', '-lole32', '-luser32']),
        ('launcher_starter.c', 'TotK Recomp Multiplayer.exe', ['-luser32']),
        ('server_starter.c', 'TotK Recomp Multiplayer Server.exe', ['-luser32']),
    ]
    for src_name, exe_name, libs in starters:
        src = ADDON_SRC / 'win_starters' / src_name
        dst = addon_dir / exe_name
        run([clang, '-O2', '-Wall', '-static', '-mwindows', '-municode', src, *libs, '-o', dst])


def runtime_sources_for_compile(rt_dir, target_os):
    """Exact runtime source list matching tools/build_game.py runtime_sources() for target_os."""
    pats = (
        '*.c', '*.cpp', 'platform/*.c', 'ui/*.cpp',
        'third_party/imgui/*.cpp', 'third_party/imgui/backends/*.cpp',
        'third_party/FidelityFX/sdk/src/shared/*.cpp',
        'third_party/FidelityFX/sdk/src/backends/vk/*.cpp',
        'third_party/FidelityFX/sdk/src/components/*/*.cpp',
    )
    skip = {'fma.c'}
    sources = []
    for pat in pats:
        for p in sorted(rt_dir.glob(pat)):
            if not p.is_file() or p.name in skip:
                continue
            stem = p.name.rsplit('.', 1)[0]
            if target_os == 'windows':
                if stem.endswith('_sdl') or p.name == 'linux.c':
                    continue
            else:
                if stem.endswith('_win') or p.name in ('win32.c', 'totk.rc'):
                    continue
            sources.append(p)
    return sources


def parse_depfile(dep_path):
    """Parse a clang -MD depfile into a set of dependency file paths."""
    text = dep_path.read_text(encoding='utf-8', errors='replace')
    text = text.replace('\\\n', ' ')
    if ':' not in text:
        return set()
    rhs = text.split(':', 1)[1]
    # Handle backslash-escaped spaces if any
    tokens = re.findall(r'(?:\\ |[^\s])+', rhs)
    return {Path(t.replace('\\ ', ' ')) for t in tokens}


def test_compile_setup(setup_dir, target_os, extra_sysroot=None, collect_deps_into=None):
    """Compile every runtime source in setup_dir/runtime using setup_dir's bundled clang and headers.
    If extra_sysroot is given on Linux, compile against extra_sysroot first and copy every header/lib
    referenced outside setup_dir/llvm/sysroot into collect_deps_into/llvm/sysroot."""
    rt_dir = setup_dir / 'runtime'
    deps_inc = rt_dir / 'deps' / 'include'
    vma_inc = deps_inc / 'vma'
    clang = setup_dir / 'llvm' / 'bin' / ('clang.exe' if target_os == 'windows' else 'clang')
    if not clang.is_file():
        sys.exit(f'verify: missing compiler {clang}')

    sysroot = Path(extra_sysroot) if extra_sysroot else (setup_dir / 'llvm' / 'sysroot')
    sources = runtime_sources_for_compile(rt_dir, target_os)
    print(f'verify ({target_os}): compiling {len(sources)} runtime sources with {clang}...', flush=True)

    with tempfile.TemporaryDirectory(prefix='coop-verify-') as td:
        tmp = Path(td)
        gen = tmp / 'gen'
        obj = tmp / 'obj'
        gen.mkdir()
        obj.mkdir()
        (gen / 'layout.h').write_text(SYNTH_LAYOUT_H, encoding='utf-8')
        (gen / 'patches.h').write_text(SYNTH_PATCHES_H, encoding='utf-8')
        (gen / 'romfs_config.h').write_text(SYNTH_ROMFS_CONFIG_H, encoding='utf-8')

        common = [
            str(clang), '-O2', '-fno-strict-aliasing', '-march=x86-64-v3',
            '-DRT_CPU_LEVEL=3', '-DRT_NO_VR', '-DRT_NO_QOL', '-DRT_NO_GYRO',
            '-I', str(rt_dir), '-I', str(gen),
            '-I', str(deps_inc),
            '-I', str(rt_dir / 'third_party' / 'imgui'),
            '-I', str(rt_dir / 'third_party' / 'FidelityFX' / 'sdk' / 'include'),
            '-I', str(rt_dir / 'third_party' / 'FidelityFX' / 'sdk' / 'src' / 'backends' / 'shared'),
            '-I', str(rt_dir / 'third_party' / 'FidelityFX' / 'spirv'),
        ]
        if vma_inc.is_dir():
            common += ['-I', str(vma_inc)]
        if target_os == 'windows':
            common += ['-D_WIN32_WINNT=0x0A00']
        else:
            common += ['--target=x86_64-linux-gnu', f'--sysroot={sysroot}']

        # Run compiles in parallel with a ThreadPoolExecutor
        import concurrent.futures

        ffx = rt_dir / 'third_party' / 'FidelityFX'

        def compile_one(src):
            rel = src.relative_to(rt_dir).as_posix()
            out_o = obj / (rel.replace('/', '_') + '.o')
            out_d = obj / (rel.replace('/', '_') + '.d')
            extra = []
            if rel.startswith('third_party/FidelityFX/sdk/src/'):
                extra = ['-include', 'ffx_compat.h', '-I', str(ffx), '-I', str(ffx / 'sdk' / 'src' / 'shared'), '-w']
            cmd = common + extra + ['-MD', '-MF', str(out_d), '-c', str(src), '-o', str(out_o)]
            res = subprocess.run(cmd, capture_output=True, text=True)
            return rel, res.returncode, res.stderr, out_d

        failed = []
        used_deps = set()
        workers = min(os.cpu_count() or 4, 16)
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
            for rel, rc, err, depfile in ex.map(compile_one, sources):
                if rc != 0:
                    failed.append((rel, err))
                elif depfile.is_file() and collect_deps_into and extra_sysroot:
                    used_deps.update(parse_depfile(depfile))

        if failed:
            for rel, err in failed[:10]:
                print(f'FAILED: {rel}\n{err}', file=sys.stderr)
            sys.exit(f'verify: {len(failed)}/{len(sources)} runtime sources failed to compile')

        print(f'verify ({target_os}): ALL {len(sources)} runtime sources compiled cleanly!', flush=True)

        if collect_deps_into and extra_sysroot:
            extra_sr = Path(extra_sysroot).resolve()
            orig_sr = (setup_dir / 'llvm' / 'sysroot').resolve()
            dst_sr = Path(collect_deps_into) / 'llvm' / 'sysroot'
            copied = 0
            for dep in sorted(used_deps):
                try:
                    p_abs = dep if dep.is_absolute() else (Path.cwd() / dep)
                    # Record the path clang opened inside extra_sr (copying its resolved file content
                    # so zip extraction and addon_install.lay_over never hit dangling relative symlinks).
                    rels = []
                    if p_abs.is_relative_to(extra_sr):
                        rels.append(p_abs.relative_to(extra_sr))
                    p_res = p_abs.resolve()
                    if p_res.is_relative_to(extra_sr):
                        r = p_res.relative_to(extra_sr)
                        if r not in rels:
                            rels.append(r)
                except OSError:
                    continue
                for rel in rels:
                    if (orig_sr / rel).exists():
                        continue
                    src_p = (extra_sr / rel).resolve()
                    if not src_p.is_file():
                        continue
                    dst_p = dst_sr / rel
                    if dst_p.exists():
                        continue
                    dst_p.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(src_p, dst_p)
                    copied += 1
            print(f'build-deps: captured {copied} missing Linux sysroot headers into {dst_sr}', flush=True)


def make_zip(src_dir, zip_path):
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for p in sorted(src_dir.rglob('*')):
            if p.is_dir():
                continue
            arc = p.relative_to(src_dir).as_posix()
            info = zipfile.ZipInfo(arc)
            st = p.stat()
            info.date_time = (2026, 12, 19, 0, 0, 0)
            info.compress_type = zipfile.ZIP_DEFLATED
            if p.is_symlink():
                info.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(info, os.readlink(p))
            else:
                mode = stat.S_IMODE(st.st_mode)
                info.external_attr = (stat.S_IFREG | mode) << 16
                zf.writestr(info, p.read_bytes())
    print(f'wrote {zip_path} ({zip_path.stat().st_size / (1024 * 1024):.2f} MiB)')


def make_targz(src_dir, tar_path):
    tar_path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tar_path, 'w:gz') as tf:
        for p in sorted(src_dir.rglob('*')):
            arc = p.relative_to(src_dir).as_posix()
            tf.add(p, arcname=arc, recursive=False)
    print(f'wrote {tar_path} ({tar_path.stat().st_size / (1024 * 1024):.2f} MiB)')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--os', dest='target_os', choices=('linux', 'windows'),
                    default='windows' if os.name == 'nt' else 'linux')
    ap.add_argument('--upstream-setup', type=Path, required=True,
                    help='unpacked official TotK-Setup-0.6.0-rc2 folder')
    ap.add_argument('--sniper-sysroot', type=Path,
                    help='optional full Steam Runtime 3 sniper sysroot (Linux) to auto-capture missing build-deps headers')
    ap.add_argument('--astcenc', type=Path, help='optional astcenc / astcenc.exe binary to bundle')
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'coop-release')
    ap.add_argument('--version', default=DEFAULT_VERSION)
    ap.add_argument('--verify', action='store_true',
                    help='build a merged setup on --upstream-setup and compile every runtime source')
    args = ap.parse_args()

    upstream_setup = args.upstream_setup.resolve()
    vf = upstream_setup / 'VERSION'
    if not vf.is_file():
        sys.exit(f'{upstream_setup}: missing VERSION file')
    upstream_ver = vf.read_text(encoding='utf-8').strip()
    print(f'upstream setup: {upstream_setup} (VERSION={upstream_ver})')

    # Verify patch-page slots across runtime/ before packaging
    rt_files = [p.relative_to(ROOT).as_posix() for p in sorted((ROOT / 'runtime').rglob('*')) if p.is_file()]
    slots = code_lines.slots(rt_files, lambda rel: (ROOT / rel).read_text(encoding='utf-8', errors='replace'))
    print('patch-page slots ok:', {k: len(v) for k, v in slots.items()})

    out_root = args.out.resolve()
    addon_dir = out_root / f'TotK-Recomp-Multiplayer-{args.version}-{args.target_os}'
    server_dir = out_root / f'TotK-Recomp-Multiplayer-Server-{args.version}-{args.target_os}'
    for d in (addon_dir, server_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)

    payload = addon_dir / 'payload'
    p_addon = payload / 'addon'
    p_core = payload / 'core'
    p_mod = payload / 'module'
    for d in (p_addon, p_core, p_mod):
        d.mkdir(parents=True)

    # 1. payload/addon/
    for name in ('addon_install.py', 'lines.py', 'modules.py'):
        copy_file(ADDON_SRC / name, p_addon / name)

    # 2. payload/remove.txt & payload/ADDON.json
    (payload / 'remove.txt').write_text(
        '# files of the upstream setup the add-on setup does not have\n'
        'runtime/libtotkrt-v2.a\n'
        'runtime/libtotkrt.a\n',
        encoding='utf-8',
    )
    addon_json = {
        'name': 'TotK Recomp Multiplayer',
        'module': 'coop',
        'version': args.version,
        'core': CORE_LEVEL,
        'commit': git_commit(),
        'os': args.target_os,
        'upstream': {
            'version': upstream_ver,
            'url': UPSTREAM_URL,
        },
    }
    (payload / 'ADDON.json').write_text(json.dumps(addon_json, indent=1) + '\n', encoding='utf-8')

    # 3. Populate payload/core/runtime and payload/module/runtime with ALL runtime/ sources
    #    (official TotK-Setup ships prebuilt libtotkrt.a, not the core runtime .c/.cpp sources)
    for p in sorted((ROOT / 'runtime').rglob('*')):
        if not p.is_file():
            continue
        rel = p.relative_to(ROOT).as_posix()
        owner = modules.owner(rel)
        if owner is None:
            copy_file(p, p_core / rel)
        elif owner == 'coop':
            copy_file(p, p_mod / rel)

    # 4. Populate non-runtime changed/added files vs v0.6.0-rc2
    for rel in git_changed_since_upstream():
        if rel.startswith('runtime/') or rel in SKIP_FILES or any(rel.startswith(px) for px in SKIP_PREFIXES):
            continue
        src = ROOT / rel
        if not src.is_file():
            continue
        owner = modules.owner(rel)
        if owner is None:
            copy_file(src, p_core / rel)
        elif owner == 'coop':
            copy_file(src, p_mod / rel)

    # Ensure root-level Linux helper scripts exist where addon_install.py PROGRAMS expects them
    if args.target_os == 'linux':
        copy_file(ROOT / 'tools' / 'launcher' / 'totk-recomp-launcher', p_core / 'totk-recomp-launcher', executable=True)
        for name in ('totk-coop', 'totk-coop-launcher', 'totk-coop-server-view'):
            copy_file(ROOT / 'tools' / 'coop' / name, p_mod / name, executable=True)
        copy_file(ROOT / 'tools' / 'coop' / 'server' / 'totk-coop-server-app',
                  p_mod / 'server' / 'totk-coop-server-app', executable=True)

    # 5. Compile totk-coop-server (+ Windows starters)
    exe = '.exe' if args.target_os == 'windows' else ''
    srv_bin = p_mod / 'server' / f'totk-coop-server{exe}'
    compile_coop_server(args.target_os, upstream_setup, srv_bin, sniper_sysroot=args.sniper_sysroot)
    copy_file(srv_bin, p_mod / 'bin' / f'totk-coop-server{exe}', executable=(args.target_os == 'linux'))

    # Optional astcenc binary (character portraits in launcher)
    if args.astcenc and args.astcenc.is_file():
        copy_file(args.astcenc, p_mod / 'bin' / f'astcenc{exe}', executable=(args.target_os == 'linux'))

    # 6. Top-level starters, README, LICENSE, THIRD_PARTY_NOTICES
    if args.target_os == 'windows':
        compile_win_starters(upstream_setup, addon_dir)
    else:
        for name in ('install.sh', 'totk-recomp-multiplayer', 'totk-recomp-multiplayer-server'):
            copy_file(ADDON_SRC / 'linux_starters' / name, addon_dir / name, executable=True)

    (addon_dir / 'README.md').write_text(render_readme(upstream_ver, args.version), encoding='utf-8')
    copy_file(ROOT / 'LICENSE', addon_dir / 'LICENSE.txt')
    copy_file(ROOT / 'THIRD_PARTY_NOTICES.md', addon_dir / 'THIRD_PARTY_NOTICES.md')

    # 7. Linux build-deps discovery + full compile verification against real upstream setup
    if args.target_os == 'linux' and args.sniper_sysroot:
        with tempfile.TemporaryDirectory(prefix='coop-deps-') as td:
            fake_inst = Path(td) / 'inst'
            (fake_inst / 'addons' / 'coop').mkdir(parents=True)
            shutil.copytree(payload, fake_inst / 'addons' / 'coop', dirs_exist_ok=True)
            addon_install.INFO = addon_json
            setup_out = addon_install.build_setup(upstream_setup, fake_inst, {'coop': addon_json}, print)
            test_compile_setup(setup_out, 'linux', extra_sysroot=args.sniper_sysroot,
                               collect_deps_into=payload / 'build-deps')

    if args.verify:
        with tempfile.TemporaryDirectory(prefix='coop-verify-inst-') as td:
            fake_inst = Path(td) / 'inst'
            (fake_inst / 'addons' / 'coop').mkdir(parents=True)
            shutil.copytree(payload, fake_inst / 'addons' / 'coop', dirs_exist_ok=True)
            addon_install.INFO = addon_json
            setup_out = addon_install.build_setup(upstream_setup, fake_inst, {'coop': addon_json}, print)
            test_compile_setup(setup_out, args.target_os)

    # 8. Standalone Server package
    copy_file(srv_bin, server_dir / f'totk-coop-server{exe}', executable=(args.target_os == 'linux'))
    copy_file(ROOT / 'server' / 'coop_server_view.py', server_dir / 'coop_server_view.py')
    copy_file(ROOT / 'server' / 'README.md', server_dir / 'README.md')
    copy_file(ROOT / 'LICENSE', server_dir / 'LICENSE.txt')
    shutil.copytree(ROOT / 'server' / 'sv_ttk', server_dir / 'sv_ttk')
    if args.target_os == 'linux':
        copy_file(ROOT / 'tools' / 'coop' / 'server' / 'totk-coop-server-app',
                  server_dir / 'totk-coop-server-app', executable=True)

    # 9. Pack final archives
    addon_archive = out_root / f'TotK-Recomp-Multiplayer-{args.version}-{args.target_os}.zip'
    make_zip(addon_dir, addon_archive)
    if args.target_os == 'windows':
        srv_archive = out_root / f'TotK-Recomp-Multiplayer-Server-{args.version}-windows.zip'
        make_zip(server_dir, srv_archive)
    else:
        srv_archive = out_root / f'TotK-Recomp-Multiplayer-Server-{args.version}-linux.tar.gz'
        make_targz(server_dir, srv_archive)

    for a in (addon_archive, srv_archive):
        h = hashlib.sha256(a.read_bytes()).hexdigest()
        print(f'sha256 {h}  {a.name}')


if __name__ == '__main__':
    main()
