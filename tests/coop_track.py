"""Lays the logs of several games of one co-op session side by side and measures what each player saw of the others' enemies.

    python tests/coop_track.py <log of game 0> <log of game 1> [...]

The games must run on one machine with TOTK_COOP_SYNC_TRACK=<ms>: each then logs where every enemy near its Link stands, by the
machine's monotonic clock (runtime/coop_sync_stats.inc). For every enemy one game owns and another shows, the best single delay is
found (0 to 1 s) and the copy is compared with where the owner had it that long before. This is a measurement from outside: it does not
use what the sync believes about itself.
Printed for each pair of games: the delay, the distance while the enemy moves and while it stands, snaps (a copy that moves more than
SNAP_M further between two lines than its owner did), the time both or neither game ran the enemy as its own, and the last life each saw.
"""
import re
import sys
from bisect import bisect_right
from collections import defaultdict

LINE = re.compile(r'track (\d+) enemy (\S+) (\S+) (own|copy)(-?\d+) (\S+) (\S+) (\S+) (-?\d+)')
SNAP_M = 1.0
MOVING_M_S = 0.3


def read(path):
    """identity -> {'name', 'at': [(ms, owner, own, (x, y, z), life)]}"""
    out = defaultdict(lambda: {'name': '', 'at': []})
    with open(path, errors='replace') as f:
        for line in f:
            m = LINE.search(line)
            if m:
                ms, ident, name, kind, owner, x, y, z, life = m.groups()
                out[ident]['name'] = name
                out[ident]['at'].append((int(ms), int(owner), kind == 'own', (float(x), float(y), float(z)), int(life)))
    return out


def dist(a, b):
    return sum((p - q) ** 2 for p, q in zip(a, b)) ** 0.5


def place(rows, times, ms):
    """where the rows have it at ms, between two of them; None outside them or over a hole of more than 300 ms"""
    i = bisect_right(times, ms)
    if i == 0 or i == len(rows) or rows[i][0] - rows[i - 1][0] > 300:
        return None
    a, b = rows[i - 1], rows[i]
    f = (ms - a[0]) / (b[0] - a[0])
    return tuple(p + f * (q - p) for p, q in zip(a[3], b[3]))


def share(values, part):
    values = sorted(values)
    return values[min(len(values) - 1, int(part * len(values)))] if values else float('nan')


def pair(own, copy):
    """one enemy, the rows one game had as its own and the rows another had as a copy: (delay, moving errors, still errors, snaps)"""
    ot = [r[0] for r in own]
    best = None
    # an enemy that stands says nothing about the delay: only the rows around a movement choose it, if there are enough of them
    ends = [(place(own, ot, r[0] - 1000), place(own, ot, r[0])) for r in copy]
    near = [r for r, (p, q) in zip(copy, ends) if p and q and dist(p, q) > 0.3]
    for delay in range(0, 1001, 10):
        errs = []
        for r in near if len(near) >= 10 else copy:
            p = place(own, ot, r[0] - delay)
            if p:
                errs.append(dist(p, r[3]))
        if errs and (best is None or share(errs, 0.7) < best[0]):
            best = (share(errs, 0.7), delay)
    if not best:
        return None
    delay, moving, still, snaps, last = best[1], [], [], 0, None
    for r in copy:
        p = place(own, ot, r[0] - delay)
        q = place(own, ot, r[0] - delay - 200)
        if not p or not q:
            last = None
            continue
        (moving if dist(p, q) > MOVING_M_S * 0.2 else still).append(dist(p, r[3]))
        if last and r[0] - last[0] < 200 and dist(r[3], last[1]) - dist(p, last[2]) > SNAP_M:
            snaps += 1
        last = (r[0], r[3], p)
    return delay, moving, still, snaps


def main(paths):
    games = [read(p) for p in paths]
    bad = 0
    for a in range(len(games)):
        for b in range(len(games)):
            if a == b:
                continue
            for ident, mine in sorted(games[a].items()):
                theirs = games[b].get(ident)
                if not theirs:
                    continue
                own, copy = [r for r in mine['at'] if r[2]], [r for r in theirs['at'] if not r[2]]
                ends = own[-1:] and copy[-1:] and (own[-1][4], copy[-1][4])
                own, copy = [r for r in own if r[4]], [r for r in copy if r[4]]   # a body falls its own way in every game
                got = pair(own, copy) if len(own) > 5 and len(copy) > 5 else None
                if not got:
                    continue
                delay, moving, still, snaps = got
                print(f"{mine['name']} {ident}: game {a}'s, seen in game {b}: {delay} ms behind; moving {len(moving)} rows: "
                      f"{share(moving, .5):.2f} m middle, {share(moving, .95):.2f} 95%, {max(moving, default=0):.2f} worst; still {len(still)} rows: "
                      f"{share(still, .5):.2f} middle, {share(still, .95):.2f} 95%; {snaps} snaps; last life {ends[0]} / {ends[1]}")
    for ident in sorted(set().union(*games)):   # who ran it as its own, over the time every game that knows it had it near
        have = [(k, g[ident]['at']) for k, g in enumerate(games) if ident in g]
        if len(have) < 2:
            continue
        t0, t1 = max(r[0][0] for _, r in have), min(r[-1][0] for _, r in have)
        both = none = total = 0
        for ms in range(t0, t1, 50):
            owns = dead = 0
            for _, rows in have:
                i = bisect_right(rows, (ms, 99))
                dead += i and rows[i - 1][4] == 0
                if i and ms - rows[i - 1][0] < 300:
                    owns += rows[i - 1][2] and rows[i - 1][4] != 0
            if dead:
                continue
            total += 50
            both += 50 * (owns > 1)
            none += 50 * (owns == 0)
        name = games[have[0][0]][ident]['name']
        lives = ' / '.join(str(r[-1][4]) for _, r in have)
        print(f"{name} {ident}: {total / 1000:.1f} s near in {len(have)} games: {both / 1000:.1f} s owned twice, {none / 1000:.1f} s by nobody; "
              f"last life {lives}")
        bad += both > 1000
    return bad


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    main(sys.argv[1:])
