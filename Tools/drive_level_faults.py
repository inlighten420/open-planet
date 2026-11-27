"""Level faults sorted by what the two roads are to each other.

A hole, a headroom fault or a step is nearly always two roads whose tarmac overlaps (or touches) at different heights. For
each such fault: the road it is on (A), the other road there whose height differs most (B), and how the two are related:

  part at a junction   A and B share a junction within REACH m along both: they leave it side by side and part in height
                       while their tarmac still overlaps (a ramp diving beside its road, a fork on a hill). By the junction's tag.
  cross or stack       no junction shared nearby: one passes over the other, or the map draws them on top of each other.
  alone                no other road's tarmac within 3 m.

  python Tools/drive_level_faults.py <dump.json> <faults.csv> [types, default hole,headroom]
"""
import csv, json, math, sys
from collections import Counter, defaultdict

dump, faults = sys.argv[1], sys.argv[2]
types = (sys.argv[3] if len(sys.argv) > 3 else 'hole,headroom').split(',')
REACH = 60.0
d = json.load(open(dump, encoding='utf-8'))
first = d['pieces'][0]['junctions'][0]
lat0, lon0 = first['lat'], first['lon']
C = math.cos(math.radians(lat0))
xy = lambda la, lo: ((lo - lon0) * 111320.0 * C, (la - lat0) * 110574.0)
roads, juncs = {}, {}
for p in d['pieces']:
    for r in p['roads']:
        pts = [(*xy(q[0], q[1]), q[2]) for q in r['points']]
        S = [0.0]
        for a, b in zip(pts, pts[1:]):
            S.append(S[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
        roads[(p['piece'], r['id'])] = (r, pts, S, p['piece'])
    for j in p['junctions']:
        juncs[(p['piece'], j['id'])] = j
CELL = 25.0
grid = defaultdict(set)
for key, (r, pts, S, _) in roads.items():
    for a, b in zip(pts, pts[1:]):
        for gx in range(int(min(a[0], b[0]) // CELL) - 1, int(max(a[0], b[0]) // CELL) + 2):
            for gy in range(int(min(a[1], b[1]) // CELL) - 1, int(max(a[1], b[1]) // CELL) + 2):
                grid[(gx, gy)].add(key)


def near(x, y):
    out = []
    for key in grid.get((int(x // CELL), int(y // CELL)), ()):
        r, pts, S, piece = roads[key]
        best = None
        for i, (a, b) in enumerate(zip(pts, pts[1:])):
            dx, dy = b[0] - a[0], b[1] - a[1]
            L2 = dx * dx + dy * dy
            t = 0 if L2 < 1e-12 else max(0, min(1, ((x - a[0]) * dx + (y - a[1]) * dy) / L2))
            dd = math.hypot(x - a[0] - dx * t, y - a[1] - dy * t)
            if best is None or dd < best[0]:
                best = (dd, a[2] + (b[2] - a[2]) * t, S[i] + (S[i + 1] - S[i]) * t)
        out.append(dict(key=key, r=r, dist=best[0], z=best[1], s=best[2], length=S[-1], piece=piece))
    return sorted(out, key=lambda o: o['dist'])


def kind(r):
    return 'tunnel' if r['tunnel'] else 'bridge' if r['bridge'] else 'open'


rows = [r for r in csv.DictReader(open(faults, encoding='utf-8')) if r['type'] in types]
count = Counter()
examples = defaultdict(list)
apart = defaultdict(list)
for f in rows:
    x, y = xy(float(f['lat']), float(f['lon']))
    ns = near(x, y)
    own = next((o for o in ns if o['r']['highway'] == f['highway']), ns[0] if ns else None)
    if own is None:
        count['?'] += 1
        continue
    others = [o for o in ns if o['key'] != own['key'] and o['dist'] - o['r']['half'] < 3.0]
    if not others:
        count[(f['type'], 'alone', '')] += 1
        continue
    other = max(others, key=lambda o: abs(o['z'] - own['z']))
    # a junction both have an end at, within REACH along each
    shared = None
    for end_a, node_a in (('from', own['r']['from']), ('to', own['r']['to'])):
        for end_b, node_b in (('from', other['r']['from']), ('to', other['r']['to'])):
            if node_a == node_b and own['piece'] == other['piece']:
                da = own['s'] if end_a == 'from' else own['length'] - own['s']
                db = other['s'] if end_b == 'from' else other['length'] - other['s']
                if max(da, db) < REACH and (shared is None or max(da, db) < shared[0]):
                    shared = (max(da, db), juncs[(own['piece'], node_a)])
    pair = '/'.join(sorted((kind(own['r']), kind(other['r']))))
    if shared:
        k = (f['type'], 'part at a junction: ' + shared[1]['place'], pair)
    else:
        k = (f['type'], 'cross or stack', pair + (' layers %d,%d' % tuple(sorted((own['r']['layer'], other['r']['layer']))) if own['r']['layer'] != other['r']['layer'] else ''))
    count[k] += 1
    apart[k].append(abs(other['z'] - own['z']))
    if len(examples[k]) < 2:
        examples[k].append('%s %s | %s %s, %.1f m apart, %s,%s' % (own['r']['highway'], own['r']['name'][:18], other['r']['highway'], other['r']['name'][:18],
                                                                   abs(other['z'] - own['z']), f['lat'], f['lon']))
print(len(rows), 'faults of', types)
for k, n in sorted(count.items(), key=lambda t: -t[1]):
    a = sorted(apart.get(k, [0]))
    print('  %4d  %-8s %-40s %-22s typically %.1f m apart' % (n, k[0], k[1], k[2], a[len(a) // 2]) if k != '?' else '  %4d ?' % n)
    for e in examples.get(k, []):
        print('          ', e)
