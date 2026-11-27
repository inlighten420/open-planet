"""Launches sorted by where the crest or dip comes from.

For each launch the drive check found: the same measure (the change of slope over 10 m each side, times speed squared) on
the road's own height line, in two road dumps: the solver alone, and everything on. Then:
  solver        the crest is already in the solver's heights
  junction step the solver's line is fine there; the junction steps (plates, the gore rule) made it
  surface       neither road line has it: the surface does

  python Tools/drive_launch_causes.py <solver dump.json> <all dump.json> <faults.csv>
"""
import csv, json, math, sys
from collections import Counter, defaultdict

solver, full, faults = sys.argv[1:4]
SCAN = {'motorway': 33, 'trunk': 33, 'primary': 28, 'secondary': 22, 'tertiary': 19, 'residential': 16, 'unclassified': 16, 'road': 16}
DESIGN = {'motorway': 120, 'trunk': 100, 'primary': 100, 'secondary': 80, 'tertiary': 80, 'unclassified': 60, 'road': 60, 'residential': 40}


def scan_speed(h):
    return 19.0 if h.endswith('_link') else SCAN.get(h, 11.0)


def design_speed(h):
    return (60.0 if h.endswith('_link') else DESIGN.get(h, 30.0)) / 3.6


def load(path):
    d = json.load(open(path, encoding='utf-8'))
    j0 = d['pieces'][0]['junctions'][0]
    return d, (j0['lat'], j0['lon'])


dA, _ = load(solver)
dB, _ = load(full)
lat0, lon0 = dA['pieces'][0]['junctions'][0]['lat'], dA['pieces'][0]['junctions'][0]['lon']
C = math.cos(math.radians(lat0))
xy = lambda la, lo: ((lo - lon0) * 111320.0 * C, (la - lat0) * 110574.0)


def roads_of(d):
    out = []
    for p in d['pieces']:
        for r in p['roads']:
            pts = [(*xy(q[0], q[1]), q[2]) for q in r['points']]
            S = [0.0]
            for a, b in zip(pts, pts[1:]):
                S.append(S[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
            out.append((r, pts, S))
    return out


def height(pts, S, s):
    s = max(0.0, min(S[-1], s))
    for i in range(len(S) - 1):
        if S[i + 1] >= s:
            t = 0 if S[i + 1] - S[i] < 1e-9 else (s - S[i]) / (S[i + 1] - S[i])
            return pts[i][2] + (pts[i + 1][2] - pts[i][2]) * t
    return pts[-1][2]


def accel_at(roads, x, y, highway):
    """the worst launch within 3 m along the road of the spot, on the road's own heights (m/s2 at the scan's speed), and how far from its nearer end"""
    best = None
    for r, pts, S in roads:
        if r['highway'] != highway:
            continue
        for i, (a, b) in enumerate(zip(pts, pts[1:])):
            dx, dy = b[0] - a[0], b[1] - a[1]
            L2 = dx * dx + dy * dy
            t = 0 if L2 < 1e-12 else max(0, min(1, ((x - a[0]) * dx + (y - a[1]) * dy) / L2))
            dd = math.hypot(x - a[0] - dx * t, y - a[1] - dy * t)
            if best is None or dd < best[0]:
                best = (dd, r, pts, S, S[i] + (S[i + 1] - S[i]) * t)
    if best is None or best[0] > 2.0:
        return None
    _, r, pts, S, s0 = best
    worst = 0.0
    s = s0 - 3.0
    while s <= s0 + 3.0:
        if s - 10 >= 0 and s + 10 <= S[-1]:
            g0 = (height(pts, S, s) - height(pts, S, s - 10)) / 10.0
            g1 = (height(pts, S, s + 10) - height(pts, S, s)) / 10.0
            worst = max(worst, abs(g1 - g0) / 10.0)
        s += 0.5
    return worst, min(s0, S[-1] - s0), r


RA, RB = roads_of(dA), roads_of(dB)
rows = [r for r in csv.DictReader(open(faults, encoding='utf-8')) if r['type'] == 'launch']
count = Counter()
at_design = Counter()
ex = defaultdict(list)
for f in rows:
    x, y = xy(float(f['lat']), float(f['lon']))
    # (the speed the check judged it at is in its detail; older fault lists: its class's)
    import re
    m = re.search(r'(\d+) km/h', f['detail'])
    v = float(m.group(1)) / 3.6 if m else scan_speed(f['highway'])
    a = accel_at(RA, x, y, f['highway'])
    b = accel_at(RB, x, y, f['highway'])
    if b is None:
        count['road not found'] += 1
        continue
    in_solver = a is not None and a[0] * v * v > 2.5
    in_all = b[0] * v * v > 2.5
    c = 'solver' if in_solver else 'junction step' if in_all else 'surface'
    where = 'within 30 m of its end' if b[1] < 30 else 'mid-road'
    count[(c, where)] += 1
    vd = design_speed(f['highway'])
    still = float(f['size']) * (vd / v) ** 2 > 3.0
    at_design[(f['highway'], 'still a launch at its design speed' if still else 'fine at its design speed')] += 1
    if len(ex[c]) < 4:
        ex[c].append('%.1f m/s2 %s %s at %s,%s, %.0f m from its end; road line: solver %.1f, all %.1f m/s2' % (
            float(f['size']), f['highway'], f['name'][:20], f['lat'], f['lon'], b[1], (a[0] if a else 0) * v * v, b[0] * v * v))
print(len(rows), 'launches')
for k, n in sorted(count.items(), key=lambda t: -t[1]):
    print('  %4d  %s' % (n, k))
for c, es in ex.items():
    print(' ', c)
    for e in es:
        print('      ', e)
print('judged at the road\'s design speed instead of the check\'s (residential 58 km/h against 40):')
for k, n in sorted(at_design.items()):
    print('  %4d  %-14s %s' % (n, k[0], k[1]))
