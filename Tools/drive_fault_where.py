"""Where a kind of fault sits: beside another road (and how far apart in height the two are there), near a junction, or alone.
  python where.py <dump.json> <faults.csv> <type> [<faults2.csv> ...]"""
import csv, json, math, sys
from collections import Counter

dump, typ, files = sys.argv[1], sys.argv[2], sys.argv[3:]
d = json.load(open(dump, encoding='utf-8'))
lat0, lon0 = 43.7392, 7.4277
C = math.cos(math.radians(lat0))
xy = lambda la, lo: ((lo - lon0) * 111320.0 * C, (la - lat0) * 110574.0)
roads = []
juncs = []
for p in d['pieces']:
    for r in p['roads']:
        roads.append((r, [(*xy(q[0], q[1]), q[2]) for q in r['points']]))
    for j in p['junctions']:
        if len(j['roads']) >= 3:
            juncs.append((xy(j['lat'], j['lon']), j['place']))
CELL = 25.0
grid = {}
for i, (r, pts) in enumerate(roads):
    for a, b in zip(pts, pts[1:]):
        for gx in range(int(min(a[0], b[0]) // CELL) - 1, int(max(a[0], b[0]) // CELL) + 2):
            for gy in range(int(min(a[1], b[1]) // CELL) - 1, int(max(a[1], b[1]) // CELL) + 2):
                grid.setdefault((gx, gy), set()).add(i)


def near(x, y):
    out = []
    for i in grid.get((int(x // CELL), int(y // CELL)), ()):
        r, pts = roads[i]
        best = None
        for a, b in zip(pts, pts[1:]):
            dx, dy = b[0] - a[0], b[1] - a[1]
            L2 = dx * dx + dy * dy
            t = 0 if L2 < 1e-12 else max(0, min(1, ((x - a[0]) * dx + (y - a[1]) * dy) / L2))
            dd = math.hypot(x - a[0] - dx * t, y - a[1] - dy * t)
            if best is None or dd < best[0]:
                best = (dd, a[2] + (b[2] - a[2]) * t)
        if best:
            out.append((best[0] - r['half'], best[0], best[1], r))
    return sorted(out, key=lambda t: t[1])


for f in files:
    k = Counter()
    n = 0
    for row in csv.DictReader(open(f, encoding='utf-8')):
        if row['type'] != typ:
            continue
        n += 1
        x, y = xy(float(row['lat']), float(row['lon']))
        ns = near(x, y)
        own = ns[0] if ns else None
        others = [o for o in ns[1:] if o[0] < 3.0]   # another road's tarmac within 3 m of this spot
        jd, jp = min(((math.hypot(x - a, y - b), pl) for (a, b), pl in juncs), default=(999, ''))
        if others and own:
            apart = max(abs(o[2] - own[2]) for o in others)
            where = 'beside another road, %s' % ('over 50 cm apart in height' if apart > 0.5 else '15-50 cm apart' if apart > 0.15 else 'same height')
        else:
            where = 'alone'
        k[(where, 'at a junction' if jd < 15 else 'away from junctions')] += 1
    print(f, typ, n)
    for (a, b), c in sorted(k.items(), key=lambda t: -t[1]):
        print('   %4d  %-48s %s' % (c, a, b))
