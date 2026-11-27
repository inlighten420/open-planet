"""Roads drawn side by side: which are really one road? (docs/JUNCTION_RECIPES.md 6)

Mappers often draw one road as two lines, one per direction. Every road is walked every STEP m; where another road runs alongside
(within ANGLE degrees of parallel, either way) so close that their tarmac overlaps (their lines nearer than their two half widths),
that stretch is counted for the pair. Pairs overlapping for MIN_RUN m or more are sorted:

  already one road      a road the game built from two halves (it has a median)
  two directions        two one-way roads going opposite ways at one height: one road drawn twice, not merged. With why the
                        game's rule (RoadCarriageways: same class, names compatible, 40 m, one level) may have missed it
  different levels      going opposite ways but over HEIGHT m apart: really two roads (one diving to a tunnel)
  same direction        two one-way roads going the same way: a lane splitting off or merging (a gore)
  beside a two-way road at least one is two-way: a slip lane or service road against its road, or a duplicate

  python Tools/road_twins.py <dump.json> [out folder]
The dump: the game's --dumproads (the roads as built).
"""
import csv
import json
import math
import os
import sys
from collections import defaultdict

STEP = 2.0
ANGLE = 25.0
MIN_RUN = 10.0
HEIGHT = 1.5
CELL = 20.0


def main(argv):
    dump = argv[0]
    out = argv[1] if len(argv) > 1 else os.path.dirname(os.path.abspath(dump))
    piece = json.load(open(dump, encoding='utf-8'))['pieces'][0]
    roads = piece['roads']
    lat0 = sum(r['points'][0][0] for r in roads) / len(roads)
    lon0 = sum(r['points'][0][1] for r in roads) / len(roads)
    cos = math.cos(math.radians(lat0))
    xy = lambda q: ((q[1] - lon0) * 111320.0 * cos, (q[0] - lat0) * 110574.0)

    # every road walked every STEP: (x, y, z, heading, distance along)
    walked = {}
    grid = defaultdict(list)
    for r in roads:
        pts = [xy(q) for q in r['points']]
        zs = [q[2] for q in r['points']]
        samples = []
        run = 0.0
        nxt = 0.0
        for k in range(1, len(pts)):
            L = math.dist(pts[k - 1], pts[k])
            if L < 1e-6:
                continue
            h = math.atan2(pts[k][1] - pts[k - 1][1], pts[k][0] - pts[k - 1][0])
            while nxt <= run + L:
                t = (nxt - run) / L
                samples.append((pts[k - 1][0] + t * (pts[k][0] - pts[k - 1][0]), pts[k - 1][1] + t * (pts[k][1] - pts[k - 1][1]),
                                zs[k - 1] + t * (zs[k] - zs[k - 1]), h, nxt))
                nxt += STEP
            run += L
        walked[r['id']] = samples
        r['len'] = run
        for i, s in enumerate(samples):
            grid[(int(s[0] // CELL), int(s[1] // CELL))].append((r['id'], i))
    by_id = {r['id']: r for r in roads}

    pairs = defaultdict(lambda: dict(run=0.0, gap=0.0, rise=0.0, anti=0, n=0))
    for r in roads:
        for s in walked[r['id']]:
            best = {}
            cx, cy = int(s[0] // CELL), int(s[1] // CELL)
            for gx in (cx - 1, cx, cx + 1):
                for gy in (cy - 1, cy, cy + 1):
                    for oid, i in grid[(gx, gy)]:
                        if oid == r['id']:
                            continue
                        o = walked[oid][i]
                        dist = math.hypot(o[0] - s[0], o[1] - s[1])
                        if dist < best.get(oid, (1e9,))[0]:
                            best[oid] = (dist, o)
            for oid, (dist, o) in best.items():
                other = by_id[oid]
                if dist >= r['half'] + other['half']:
                    continue
                turn = abs((o[3] - s[3] + math.pi) % (2 * math.pi) - math.pi)
                anti = turn > math.pi / 2
                if min(turn, math.pi - turn) > math.radians(ANGLE):
                    continue
                # (beside it, not carrying on from its end: the other's nearest point is across from here, not ahead)
                ahead = abs((o[0] - s[0]) * math.cos(s[3]) + (o[1] - s[1]) * math.sin(s[3]))
                if dist < 0.5 or ahead > 0.7 * dist + 1.0:
                    continue
                p = pairs[(min(r['id'], oid), max(r['id'], oid))]
                p['run'] += STEP / 2.0     # (each pair is seen from both roads)
                p['gap'] += dist
                p['rise'] += abs(o[2] - s[2])
                p['anti'] += 1 if anti else 0
                p['n'] += 1

    rows = []
    for (a, b), p in pairs.items():
        if p['run'] < MIN_RUN:
            continue
        A, B = by_id[a], by_id[b]
        gap, rise, anti = p['gap'] / p['n'], p['rise'] / p['n'], p['anti'] > p['n'] / 2
        both_one = A['oneway'] and B['oneway']
        if both_one and anti and rise <= HEIGHT and A['layer'] == B['layer'] and not (A['tunnel'] or B['tunnel'] or A['bridge'] or B['bridge']):
            kind = 'two directions of one road (not merged)'
        elif both_one and anti:
            kind = 'different levels (really two roads)'
        elif both_one:
            kind = 'same direction (a lane splitting off or merging)'
        else:
            kind = 'beside a two-way road'
        why = []
        if kind.startswith('two directions'):
            cls = lambda r: r['highway'].replace('_link', '')
            if A['highway'] != B['highway']:
                why.append('classes differ' if cls(A) != cls(B) else 'one is a link')
            if A['name'] and B['name'] and A['name'] != B['name']:
                why.append('names differ')
            if p['run'] < 40.0:
                why.append('under 40 m together')
            if rise > 0.5:
                why.append(f'{rise:.1f} m apart in height')
            if not why:
                why.append('fits the rule: look closer')
        rows.append(dict(kind=kind, why='; '.join(why), run_m=round(p['run'], 1), gap_m=round(gap, 1), rise_m=round(rise, 2),
                         a=a, a_name=A['name'], a_class=A['highway'], a_oneway=A['oneway'], b=b, b_name=B['name'], b_class=B['highway'],
                         b_oneway=B['oneway'], lat=round(A['points'][len(A['points']) // 2][0], 6), lon=round(A['points'][len(A['points']) // 2][1], 6)))
    rows.sort(key=lambda r: (r['kind'], -r['run_m']))
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'road_twins.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)

    total = sum(r['len'] for r in roads) / 1000.0
    merged = [r for r in roads if r.get('median', 0) > 0]
    print(f'{len(roads)} roads, {total:.1f} km')
    print(f'already one road (built from two halves, with a median): {len(merged)} roads, {sum(r["len"] for r in merged) / 1000.0:.2f} km')
    kinds = defaultdict(list)
    for r in rows:
        kinds[r['kind']].append(r)
    for kind, rs in sorted(kinds.items(), key=lambda t: -sum(r['run_m'] for r in t[1])):
        print(f'{kind}: {len(rs)} pairs, {sum(r["run_m"] for r in rs) / 1000.0:.2f} km side by side')
        if kind.startswith('two directions'):
            whys = defaultdict(lambda: [0, 0.0])
            for r in rs:
                for w_ in r['why'].split('; '):
                    key = 'apart in height' if 'apart in height' in w_ else w_
                    whys[key][0] += 1
                    whys[key][1] += r['run_m']
            for w_, (n, m) in sorted(whys.items(), key=lambda t: -t[1][1]):
                print(f'    {w_}: {n} pairs, {m:.0f} m')
        for r in rs[:6]:
            print(f"    {r['run_m']:6.1f} m  {r['a_name'] or r['a_class']} / {r['b_name'] or r['b_class']}  lines {r['gap_m']} m apart,"
                  f" {r['rise_m']} m in height  {r['why']}  ({r['lat']},{r['lon']})")


if __name__ == '__main__':
    main(sys.argv[1:])
