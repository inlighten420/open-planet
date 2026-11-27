"""The jolts at junctions, looked at one by one on the game's own surface triangles: where along the road each is, on
which wheel line, and what shape it is (a step, or a kink where the slope changes).

  python Tools/drive_junction_jolts.py <dump with tris.json> <faults.csv> [owner, default junctions]
The dump: --dumproads with GEODRIVE_DUMPTRIS=lat,lon,metres.
"""
import csv, json, math, sys
from collections import Counter, defaultdict

dump, faults = sys.argv[1], sys.argv[2]
owner = sys.argv[3] if len(sys.argv) > 3 else 'junctions'
d = json.load(open(dump, encoding='utf-8'))
piece = d['pieces'][0]
j0 = piece['junctions'][0]
lat0, lon0 = j0['lat'], j0['lon']
C = math.cos(math.radians(lat0))
xy = lambda la, lo: ((lo - lon0) * 111320.0 * C, (la - lat0) * 110574.0)

CELL = 3.0
grid = defaultdict(list)
tris = []
for t in piece['tris']:
    if t[0] == 3:
        continue
    P = [(*xy(t[1 + 3 * k], t[2 + 3 * k]), t[3 + 3 * k]) for k in range(3)]
    i = len(tris)
    tris.append((P, t[10]))
    xs = [p[0] for p in P]; ys = [p[1] for p in P]
    for gx in range(int(math.floor(min(xs) / CELL)), int(math.floor(max(xs) / CELL)) + 1):
        for gy in range(int(math.floor(min(ys) / CELL)), int(math.floor(max(ys) / CELL)) + 1):
            grid[(gx, gy)].append(i)


def surface(x, y, expect):
    best = None
    for i in grid.get((int(math.floor(x / CELL)), int(math.floor(y / CELL))), ()):
        (a, b, c), tag = tris[i]
        den = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
        if abs(den) < 1e-12:
            continue
        l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / den
        l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / den
        l3 = 1 - l1 - l2
        if min(l1, l2, l3) < -1e-7:
            continue
        z = l1 * a[2] + l2 * b[2] + l3 * c[2]
        if best is None or abs(z - expect) < abs(best[0] - expect):
            best = (z, tag)
    return best


roads = {}
for r in piece['roads']:
    if len(r['points']) >= 2:
        roads[r['id']] = (r, [(*xy(q[0], q[1]), q[2]) for q in r['points']])
juncs = {j['id']: j for j in piece['junctions']}
STEP = 0.5


def walk(pts):
    S = [0.0]
    for a, b in zip(pts, pts[1:]):
        S.append(S[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    L = S[-1]
    n = max(1, math.ceil(L / STEP))
    out = []
    i = 0
    for k in range(n + 1):
        s = L * k / n
        while i + 2 < len(pts) and S[i + 1] < s:
            i += 1
        span = S[i + 1] - S[i]
        t = 0 if span < 1e-9 else max(0, min(1, (s - S[i]) / span))
        x = pts[i][0] + (pts[i + 1][0] - pts[i][0]) * t
        y = pts[i][1] + (pts[i + 1][1] - pts[i][1]) * t
        z = pts[i][2] + (pts[i + 1][2] - pts[i][2]) * t
        ux, uy = pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]
        l = math.hypot(ux, uy) or 1
        out.append((s, x, y, z, -uy / l, ux / l))
    return out, L


rows = [r for r in csv.DictReader(open(faults, encoding='utf-8')) if r['type'] == 'jolt' and r.get('owner', owner) == owner]
where = Counter(); line = Counter(); shape = Counter(); place = Counter(); tags = Counter(); found = 0
examples = defaultdict(list)
for f in rows:
    fx, fy = xy(float(f['lat']), float(f['lon']))
    best = None
    for rid, (r, pts) in roads.items():
        if r['highway'] != f['highway']:
            continue
        for a, b in zip(pts, pts[1:]):
            dx, dy = b[0] - a[0], b[1] - a[1]; L2 = dx * dx + dy * dy
            t = 0 if L2 < 1e-12 else max(0, min(1, ((fx - a[0]) * dx + (fy - a[1]) * dy) / L2))
            dd = math.hypot(fx - a[0] - dx * t, fy - a[1] - dy * t)
            if best is None or dd < best[0]:
                best = (dd, rid)
    if best is None or best[0] > 1.0:
        continue
    r, pts = roads[best[1]]
    W, L = walk(pts)
    j = min(range(len(W)), key=lambda k: math.hypot(W[k][1] - fx, W[k][2] - fy))
    hit = None
    for jj in range(max(2, j - 2), min(len(W) - 2, j + 3)):
        for off in (0.0, -0.55, 0.55):
            z = []
            for k in range(jj - 2, jj + 3):
                s, x, y, e, nx, ny = W[k]
                got = surface(x + nx * r['half'] * off, y + ny * r['half'] * off, e)
                z.append(got)
            if any(q is None for q in z):
                continue
            h = [q[0] for q in z]
            bend = (h[3] - 2 * h[2] + h[1]) * 100
            if abs(bend) > 2.5 and (hit is None or abs(bend) > abs(hit[0])):
                hit = (bend, off, jj, h, [q[1] for q in z])
    if hit is None:
        continue
    found += 1
    bend, off, jj, h, owners = hit
    s = W[jj][0]
    end = min(s, L - s)
    node = r['from'] if s < L - s else r['to']
    where['0-3 m' if end < 3 else '3-6 m' if end < 6 else '6-10 m' if end < 10 else '10-15 m' if end < 15 else 'over 15 m'] += 1
    line['middle' if off == 0 else 'a wheel line'] += 1
    place[juncs[node]['place'] if node in juncs else '?'] += 1
    # a step: the slope is the same before and after, the surface just jumps; a kink: the slope changes
    before = (h[1] - h[0]) * 100; after = (h[4] - h[3]) * 100; across = (h[3] - h[1]) * 100 / 2
    kind = 'kink (the slope changes: %s)' % ('a crest' if after < before else 'a dip') if abs(after - before) > 0.6 * abs(bend) else 'step (same slope either side)'
    shape[kind.split(' (')[0]] += 1
    tags['the surface changes road there' if len(set(owners[1:4])) > 1 else 'one road\'s tarmac'] += 1
    if len(examples[kind.split(' (')[0]]) < 5:
        examples[kind.split(' (')[0]].append('%.1f cm %s %s, %.1f m from its %s end (%s), %s: surface %s, road tags %s' % (
            abs(bend), f['highway'], f['name'][:18], end, 'start' if s < L - s else 'far', juncs[node]['place'] if node in juncs else '?',
            'middle' if off == 0 else 'wheel line', ' '.join('%.3f' % q for q in h), owners))
print(len(rows), 'jolts owned by', owner, '-', found, 'found again on the surface')
print('how far from the road\'s end:', dict(where))
print('on:', dict(line))
print('shape:', dict(shape))
print('at:', dict(tags))
print('junction type:', dict(place))
for k, es in examples.items():
    print(k)
    for e in es:
        print('   ', e)
