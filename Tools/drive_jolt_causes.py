"""Sort every drive-check jolt by its cause, on the game's own surface triangles.

For each jolt: find its road, walk the road's three lines (centre, wheel tracks at +-0.55 of the half width) at an even
step like the drive check, sample the surface, find the jolt there, and say why:
  road heights   the road's own height line already kinks there (the height solve / a landing)
  corner         the road's line turns sharply there (the wheel line sweeps across the bend: a layout thing)
  blend          the surface leaves the road's own height there (another road or a plate pulls it)
  triangles      none of those: the flat triangles themselves
"""
import csv, json, math, sys
from collections import Counter, defaultdict

dump, faults = sys.argv[1], sys.argv[2]
d = json.load(open(dump, encoding='utf-8'))
piece = d['pieces'][0]
lat0, lon0 = 43.7392, 7.4277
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
    tris.append(P)
    xs = [p[0] for p in P]; ys = [p[1] for p in P]
    for gx in range(int(math.floor(min(xs) / CELL)), int(math.floor(max(xs) / CELL)) + 1):
        for gy in range(int(math.floor(min(ys) / CELL)), int(math.floor(max(ys) / CELL)) + 1):
            grid[(gx, gy)].append(i)


def surface(x, y, expect):
    best = None
    for i in grid.get((int(math.floor(x / CELL)), int(math.floor(y / CELL))), ()):
        a, b, c = tris[i]
        den = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
        if abs(den) < 1e-12:
            continue
        l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / den
        l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / den
        l3 = 1 - l1 - l2
        if min(l1, l2, l3) < -1e-7:
            continue
        z = l1 * a[2] + l2 * b[2] + l3 * c[2]
        if best is None or abs(z - expect) < abs(best - expect):
            best = z
    return best


roads = []
for r in piece['roads']:
    if len(r['points']) < 2:
        continue
    pts = [(*xy(q[0], q[1]), q[2]) for q in r['points']]
    roads.append((r, pts))

STEP = 0.5


def walk(pts, half):
    S = [0.0]
    for a, b in zip(pts, pts[1:]):
        S.append(S[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    L = S[-1]
    n = max(1, math.ceil(L / STEP))
    # corner normals as the check makes them
    N = []
    for i in range(len(pts)):
        din = (pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]) if i > 0 else (0, 0)
        dout = (pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]) if i + 1 < len(pts) else (0, 0)
        def nm(v):
            l = math.hypot(*v); return (v[0] / l, v[1] / l) if l > 1e-9 else (0, 0)
        a = nm(din); b = nm(dout); s = nm((a[0] + b[0], a[1] + b[1]))
        N.append((-s[1], s[0]))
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
        nx = N[i][0] + (N[i + 1][0] - N[i][0]) * t; ny = N[i][1] + (N[i + 1][1] - N[i][1]) * t
        l = math.hypot(nx, ny) or 1
        out.append((s, x, y, z, nx / l, ny / l))
    return out


def turn_near(pts, x, y, reach=3.0):
    """the sharpest change of heading within reach metres of (x, y), degrees"""
    worst = 0.0
    for i in range(1, len(pts) - 1):
        if math.hypot(pts[i][0] - x, pts[i][1] - y) > reach:
            continue
        a = math.atan2(pts[i][1] - pts[i - 1][1], pts[i][0] - pts[i - 1][0])
        b = math.atan2(pts[i + 1][1] - pts[i][1], pts[i + 1][0] - pts[i][0])
        worst = max(worst, abs((b - a + math.pi) % (2 * math.pi) - math.pi))
    return math.degrees(worst)


rows = [r for r in csv.DictReader(open(faults, encoding='utf-8')) if r['type'] == 'jolt']
cause = Counter()
examples = defaultdict(list)
sizes = defaultdict(list)
for f in rows:
    fx, fy = xy(float(f['lat']), float(f['lon']))
    # its road: same class and name, nearest line
    best = None
    for r, pts in roads:
        if r['highway'] != f['highway'] or (r['name'] or '') != f['name'].replace("'", "'"):
            if r['highway'] != f['highway']:
                continue
        for a, b in zip(pts, pts[1:]):
            dx, dy = b[0] - a[0], b[1] - a[1]; L2 = dx * dx + dy * dy
            t = 0 if L2 < 1e-12 else max(0, min(1, ((fx - a[0]) * dx + (fy - a[1]) * dy) / L2))
            dd = math.hypot(fx - a[0] - dx * t, fy - a[1] - dy * t)
            if best is None or dd < best[0]:
                best = (dd, r, pts)
    if best is None or best[0] > 1.0:
        cause['road not found'] += 1
        continue
    _, r, pts = best
    W = walk(pts, r['half'])
    j = min(range(len(W)), key=lambda k: math.hypot(W[k][1] - fx, W[k][2] - fy))
    if j < 1 or j + 1 >= len(W):
        cause['at a road end'] += 1
        continue
    found = None
    # (the fault's place is rounded and the dump's points too: look a sample or two either side)
    for jj in range(max(1, j - 2), min(len(W) - 1, j + 3)):
        for off in (0.0, -0.55, 0.55):
            z = []
            for k in (jj - 1, jj, jj + 1):
                s, x, y, e, nx, ny = W[k]
                px, py = x + nx * r['half'] * off, y + ny * r['half'] * off
                z.append((surface(px, py, e), e))
            if any(q[0] is None for q in z):
                continue
            bend = (z[2][0] - 2 * z[1][0] + z[0][0]) * 100
            if abs(bend) > 2.5 and (found is None or abs(bend) > abs(found[1])):
                found = (off, bend, z)
    if found is None:
        cause['not reproduced'] += 1
        continue
    off, bend, z = found
    own = (z[2][1] - 2 * z[1][1] + z[0][1]) * 100
    gap = [(q[0] - q[1]) * 100 for q in z]
    gapbend = gap[2] - 2 * gap[1] + gap[0]
    turn = turn_near(pts, fx, fy)
    if abs(own) > 2.0:
        c = 'road heights'
    elif off != 0.0 and turn > 30:
        c = 'corner (wheel line across a sharp turn)'
    elif abs(gapbend) > 2.0 and max(abs(g) for g in gap) > 3:
        c = 'blend (surface pulled off the road)'
    else:
        c = 'triangles'
    cause[c] += 1
    sizes[c].append(abs(bend))
    if len(examples[c]) < 5:
        examples[c].append('%.1f cm %s %s at %s,%s line %+.2f turn %.0f deg, surface-road %s' % (abs(bend), f['highway'], f['name'][:20], f['lat'], f['lon'], off, turn, ' '.join('%.1f' % g for g in gap)))

print(len(rows), 'jolts')
for c, n in cause.most_common():
    s = sorted(sizes[c])
    print('  %-42s %4d   median %.1f cm' % (c, n, s[len(s) // 2] if s else 0))
    for e in examples[c]:
        print('      ', e)
