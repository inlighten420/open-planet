"""Junction check: find the junctions whose roads lie on top of each other in a way no real junction does (check only,
no fixes). See docs/ROAD_RESTART_AUDIT.md: most holes left in the skin are at junction corners and forks.

Each road arrives at a junction with its own width and its own end. For every pair of neighbouring arms (sorted round
the junction) it sweeps the first ARM metres of each to its width and measures where the two footprints overlap:

  reach   how far from the junction point the overlap goes. Two roads meeting square overlap only in the corner square
          (reach = hypot of their half widths); the sharper they meet, the further it goes.
  excess  reach minus that square-corner reach: how much longer the overlap is than a square junction's.
  rise    the biggest height difference between the two roads inside the overlap.

Each junction then gets the worst of its kinds:
  height clash   the two roads overlap over HEIGHT_AREA m2 or more at heights more than RISE m apart: no surface can join
                 them, the layout must part them.
  sharp meet     two-way roads meet so sharp that they overlap EXCESS m longer than a square junction, and neither is a
                 ramp, slip lane, link, one-way half or ring (where a long tapered overlap is the real shape: a gore).
  split          two junctions joined by a road shorter than their arms' widths: the map drew one junction as two
                 points, so the two plates overlap.
  crowded        CROWD or more roads at one point.
  long gore      (not a fault, counted) a fork or merge whose overlap is long, as real ones are.

To see whether the check points at the real faults, each junction counts the drive check's holes and jolts within NEAR
metres (the --drivecheck CSV).

  python Tools/junction_check.py <dump.json> [drive.csv] [out folder]
The dump: the game's --dumproads. Writes junction_check.csv and junction_check.png to the out folder.
"""
import csv
import json
import math
import os
import sys
from collections import Counter, defaultdict

from shapely.geometry import LineString, Point

ARM = 40.0          # m of each road swept from the junction
EXCESS = 5.0        # m longer than a square junction's overlap: a sharp meet
RISE = 0.5          # m apart in height inside an overlap: a height clash (RoadMesh MaxGapRise)
HEIGHT_AREA = 2.0   # m2 of overlap at least, before a height difference counts
CROWD = 5           # roads at one point
NEAR = 20.0         # m round a junction in which the drive check's faults are counted
FORK_ROLES = {'ramp', 'slip_lane', 'dual_road', 'ring'}


def load(path):
    d = json.load(open(path, encoding='utf-8'))
    roads, juncs = {}, {}
    for piece in d['pieces']:
        for r in piece['roads']:
            roads[r['id']] = r
        for j in piece['junctions']:
            juncs[j['id']] = j
    lat0 = sum(j['lat'] for j in juncs.values()) / max(1, len(juncs))
    lon0 = sum(j['lon'] for j in juncs.values()) / max(1, len(juncs))
    cos = math.cos(math.radians(lat0))
    to_xy = lambda la, lo: ((lo - lon0) * 111320.0 * cos, (la - lat0) * 110574.0)
    for r in roads.values():
        r['xy'] = [to_xy(q[0], q[1]) for q in r['points']]
        r['z'] = [q[2] for q in r['points']]
        r['len'] = LineString(r['xy']).length if len(r['xy']) > 1 else 0.0
    for j in juncs.values():
        j['xy'] = to_xy(j['lat'], j['lon'])
    return roads, juncs, to_xy


def is_fork_road(r):
    return r['role'] in FORK_ROLES or r['highway'].endswith('_link') or r['oneway'] or r['roundabout']


def arms(j, roads):
    """The roads leaving junction j, each as its first ARM metres from the junction outward (a loop gives two)"""
    out = []
    for rid in j['roads']:
        r = roads.get(rid)
        if not r or len(r['xy']) < 2:
            continue
        ends = []
        if r['from'] == j['id']:
            ends.append((r['xy'], r['z']))
        if r['to'] == j['id']:
            ends.append((r['xy'][::-1], r['z'][::-1]))
        for xy, z in ends:
            line = LineString(xy)
            if line.length < 0.5:
                continue
            cut = min(ARM, line.length)
            pts, zs, run = [xy[0]], [z[0]], 0.0
            for k in range(1, len(xy)):
                step = math.dist(xy[k - 1], xy[k])
                if run + step >= cut:
                    t = (cut - run) / step if step > 0 else 0
                    pts.append((xy[k - 1][0] + t * (xy[k][0] - xy[k - 1][0]), xy[k - 1][1] + t * (xy[k][1] - xy[k - 1][1])))
                    zs.append(z[k - 1] + t * (z[k] - z[k - 1]))
                    break
                run += step
                pts.append(xy[k]); zs.append(z[k])
            arm = LineString(pts)
            far = arm.interpolate(min(10.0, arm.length))
            out.append(dict(road=r, line=arm, z=zs, bearing=math.atan2(far.y - pts[0][1], far.x - pts[0][0]),
                            foot=arm.buffer(r['half'], cap_style='flat')))
    return out


def height_at(arm, p):
    """The arm's height at its point nearest p"""
    d = arm['line'].project(p)
    coords, run = list(arm['line'].coords), 0.0
    for k in range(1, len(coords)):
        step = math.dist(coords[k - 1], coords[k])
        if run + step >= d or k == len(coords) - 1:
            t = (d - run) / step if step > 0 else 0
            return arm['z'][k - 1] + max(0.0, min(1.0, t)) * (arm['z'][k] - arm['z'][k - 1])
        run += step
    return arm['z'][-1]


def pair(j, a, b):
    """The overlap of two neighbouring arms: reach, excess over a square junction, height difference inside, angle"""
    angle = abs(math.degrees(a['bearing'] - b['bearing'])) % 360
    angle = min(angle, 360 - angle)
    lap = a['foot'].intersection(b['foot'])
    res = dict(a=a, b=b, angle=angle, area=lap.area, reach=0.0, excess=0.0, rise=0.0)
    if lap.is_empty or lap.area < 0.05:
        return res
    centre = Point(j['xy'])
    ring = lap.boundary
    samples = [ring.interpolate(t) for t in frange(0, ring.length, 1.0)] + [lap.representative_point()]
    res['reach'] = max(centre.distance(p) for p in samples)
    res['excess'] = res['reach'] - math.hypot(a['road']['half'], b['road']['half'])
    if lap.area >= HEIGHT_AREA:
        res['rise'] = max(abs(height_at(a, p) - height_at(b, p)) for p in samples)
    return res


def frange(a, b, step):
    x = a
    while x < b:
        yield x
        x += step


def check(roads, juncs):
    found = []
    for j in juncs.values():
        if len(j['roads']) < 3:
            continue
        al = sorted(arms(j, roads), key=lambda arm: arm['bearing'])
        if len(al) < 3:
            continue
        pairs = [pair(j, al[k], al[(k + 1) % len(al)]) for k in range(len(al))]
        kinds, worst = [], max(pairs, key=lambda p: p['excess'])
        clash = [p for p in pairs if p['rise'] > RISE]
        if clash:
            kinds.append('height clash')
        sharp = [p for p in pairs if p['excess'] > EXCESS and not (is_fork_road(p['a']['road']) or is_fork_road(p['b']['road']))]
        if sharp:
            kinds.append('sharp meet')
        gore = [p for p in pairs if p['excess'] > EXCESS and p not in sharp]
        if len(al) >= CROWD:
            kinds.append('crowded')
        found.append(dict(j=j, arms=al, pairs=pairs, kinds=kinds, gore=bool(gore), worst=worst,
                          rise=max((p['rise'] for p in pairs), default=0.0),
                          clash_pair=max(clash, key=lambda p: p['rise']) if clash else None,
                          sharp_pair=max(sharp, key=lambda p: p['excess']) if sharp else None))
    # split: two junctions joined by a road shorter than the widths of the other roads at its ends
    by_id = {f['j']['id']: f for f in found}
    for r in roads.values():
        if r['roundabout'] or r['role'] == 'ring':
            continue
        fa, fb = by_id.get(r['from']), by_id.get(r['to'])
        if not fa or not fb or fa is fb:
            continue
        wa = max((arm['road']['half'] for arm in fa['arms'] if arm['road'] is not r), default=0)
        wb = max((arm['road']['half'] for arm in fb['arms'] if arm['road'] is not r), default=0)
        if r['len'] < wa + wb:
            for f, other in ((fa, fb), (fb, fa)):
                if 'split' not in f['kinds']:
                    f['kinds'].append('split')
                    f['split_len'] = r['len']
    return found


def load_faults(path, to_xy):
    faults = []
    if not path or not os.path.exists(path):
        return faults
    with open(path, encoding='utf-8') as fh:
        for row in csv.DictReader(fh):
            if row['type'] in ('hole', 'jolt'):
                faults.append((row['type'], to_xy(float(row['lat']), float(row['lon']))))
    return faults


def name_of(f):
    names = [a['road']['name'] or a['road']['highway'] for a in f['arms']]
    return ' / '.join(sorted(set(names)))[:80]


def main():
    dump = sys.argv[1]
    drive = sys.argv[2] if len(sys.argv) > 2 else ''
    out = sys.argv[3] if len(sys.argv) > 3 else os.path.dirname(os.path.abspath(dump))
    roads, juncs, to_xy = load(dump)
    found = check(roads, juncs)
    faults = load_faults(drive, to_xy)

    # faults near each junction (holes and jolts), and which are near no junction at all
    grid = defaultdict(list)
    for kind, (x, y) in faults:
        grid[(int(x // NEAR), int(y // NEAR))].append((kind, x, y))
    for f in found:
        x, y = f['j']['xy']
        near = Counter()
        for gx in range(int(x // NEAR) - 1, int(x // NEAR) + 2):
            for gy in range(int(y // NEAR) - 1, int(y // NEAR) + 2):
                for kind, fx, fy in grid[(gx, gy)]:
                    if math.hypot(fx - x, fy - y) <= NEAR:
                        near[kind] += 1
        f['holes'], f['jolts'] = near['hole'], near['jolt']

    kinds = ['height clash', 'sharp meet', 'split', 'crowded']
    print(f'{len(found)} junctions of 3 roads or more checked ({len(roads)} roads)')
    for k in kinds:
        n = [f for f in found if k in f['kinds']]
        print(f'  {k:13s} {len(n):4d} junctions, {sum(f["holes"] for f in n):4d} holes and {sum(f["jolts"] for f in n):4d} jolts within {NEAR:.0f} m')
    flagged = [f for f in found if f['kinds']]
    clean = [f for f in found if not f['kinds']]
    print(f'  any of them    {len(flagged):4d} junctions')
    print(f'  long gores (real shape, not a fault): {sum(1 for f in found if f["gore"])}')
    if faults:
        per = lambda fs, key: sum(f[key] for f in fs) / max(1, len(fs))
        print(f'faults per junction within {NEAR:.0f} m: flagged {per(flagged, "holes"):.2f} holes, {per(flagged, "jolts"):.2f} jolts;'
              f' not flagged {per(clean, "holes"):.2f} holes, {per(clean, "jolts"):.2f} jolts')
        h = Counter(k for k, _ in faults)
        print(f'drive check total: {h["hole"]} holes, {h["jolt"]} jolts')

    rows = []
    for f in sorted(flagged, key=lambda f: (-(f['holes'] + f['jolts']), -f['rise'])):
        j = f['j']
        cp, sp = f['clash_pair'], f['sharp_pair']
        rows.append(dict(kinds='+'.join(f['kinds']), lat=j['lat'], lon=j['lon'], place=j['place'], roads=len(f['arms']),
                         names=name_of(f), rise_m=f'{f["rise"]:.1f}',
                         sharp_angle=f'{sp["angle"]:.0f}' if sp else '', sharp_excess_m=f'{sp["excess"]:.1f}' if sp else '',
                         split_len_m=f'{f.get("split_len", 0):.1f}' if 'split' in f['kinds'] else '',
                         holes=f['holes'], jolts=f['jolts']))
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'junction_check.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()) if rows else ['kinds'])
        w.writeheader()
        w.writerows(rows)
    print('\nworst 15 (by faults near):')
    for r in rows[:15]:
        print(f"  {r['kinds']:28s} {r['lat']:.5f},{r['lon']:.5f} {r['place']:13s} {r['names'][:55]:55s} rise {r['rise_m']} m,"
              f" sharp {r['sharp_angle'] or '-'} deg, {r['holes']} holes {r['jolts']} jolts")

    picture(roads, found, os.path.join(out, 'junction_check.png'))


def picture(roads, found, path):
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    fig, ax = plt.subplots(figsize=(14, 14), dpi=110)
    for r in roads.values():
        xs, ys = zip(*r['xy'])
        lw = max(0.4, r['half'] * 0.35)
        col = '#9aa0a6' if not r['tunnel'] else '#c9ccd1'
        ax.plot(xs, ys, color=col, lw=lw, solid_capstyle='butt', zorder=1)
    style = {'height clash': ('#d93025', 'o'), 'sharp meet': ('#f29900', '^'), 'split': ('#1a73e8', 's'), 'crowded': ('#9334e6', 'D')}
    for k, (col, mk) in style.items():
        pts = [f['j']['xy'] for f in found if f['kinds'] and f['kinds'][0] == k]
        if pts:
            xs, ys = zip(*pts)
            ax.scatter(xs, ys, s=[30 + 6 * (f['holes'] + f['jolts']) for f in found if f['kinds'] and f['kinds'][0] == k],
                       c=col, marker=mk, edgecolors='white', linewidths=0.6, label=f'{k} ({len(pts)})', zorder=3)
    ax.set_aspect('equal')
    ax.axis('off')
    ax.legend(loc='upper left', fontsize=12, title='Junctions flagged (size = faults within 20 m)', title_fontsize=12)
    fig.tight_layout()
    fig.savefig(path)
    print(f'picture: {path}')


if __name__ == '__main__':
    main()
