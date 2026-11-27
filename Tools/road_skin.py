"""One skin: the road surface of a place as one piece per level, not stitched from parts (a proof, docs/ROAD_RESTART_AUDIT.md).

Today's surface (Core/GeoMesh/RoadMesh.cpp) is a ribbon per road, a fan per junction, plates, gap paving and caps, each
with its own outline, and each part asks the height field for its own height: the holes and jolts are the seams. Here
the surface is made in three steps that can't leave a seam:

  1. outline: every road's footprint (its line swept to its width) merged into one outline per level; corners rounded by
     the kerb radius round each junction, and gaps narrower than MAX_GAP between roads paved, by one closing each;
  2. mesh: the outline filled with triangles (its edge every metre, a 2 m grid inside);
  3. height: one height per spot per level, from the roads near it, the same whoever asks.

It then scores today's triangles and the skin the same way: points along each road at 0, +-0.55 and +-0.95 of its half
width every 0.5 m, a hole where no triangle covers one; and on the skin, jolts (a height change over one sample beyond
its neighbours' by more than 2.5 cm, as Core/GeoWorld/RoadScan.cpp).

  python Tools/road_skin.py <dump.json> <lat> <lon> <radius m> <picture.png>
The dump: the game's --dumproads with GEODRIVE_DUMPTRIS=lat,lon,metres set (the triangles of today's surface there).
"""
import json
import math
import sys

import numpy as np
import shapely
from shapely.geometry import LineString, MultiPoint, Point, Polygon
from shapely.ops import unary_union

MAX_GAP = 3.0          # m: roads closer than this are paved between (RoadMesh.cpp MaxGap)
KERB = {'motorway': 0.0, 'trunk': 10.0, 'primary': 10.0, 'secondary': 8.0, 'tertiary': 6.0}   # m, kerb radius by class
KERB_DEFAULT = 4.0
REACH = 6.0            # m past a road's edge over which its height fades out of the blend
SAME_HEIGHT = (0.5, 1.5)   # m: roads this close in height at a spot blend fully, fading out by the second (another level)
MAX_GAP_RISE = 0.5     # m: a gap between roads further apart in height than this is a wall, not paved (RoadMesh.cpp MaxGapRise)
LEAN = 0.08            # leaning more than this across the wheel tracks is a fault (Core/GeoWorld/RoadScan.cpp)
CLASS_WEIGHT = {'motorway': 9, 'trunk': 8, 'primary': 7, 'secondary': 6, 'tertiary': 5, 'residential': 3, 'unclassified': 3}
EDGE_STEP, GRID_STEP = 1.0, 2.0
SAMPLE, LINES, JOLT = 0.5, (0.0, -0.55, 0.55, -0.95, 0.95), 0.025


def load(path, lat0, lon0, radius):
    d = json.load(open(path, encoding='utf-8'))
    cos = math.cos(math.radians(lat0))
    xy = lambda la, lo: ((lo - lon0) * 111320.0 * cos, (la - lat0) * 110574.0)
    roads, tris = [], []
    for piece in d['pieces']:
        for r in piece['roads']:
            pts = [xy(q[0], q[1]) for q in r['points']]
            if len(pts) < 2 or min(math.hypot(a, b) for a, b in pts) > radius + 60.0:
                continue
            roads.append(dict(id=r['id'], name=r['name'], highway=r['highway'], half=r['half'], line=LineString(pts),
                              z=np.array([q[2] for q in r['points']]), a=r['from'], b=r['to'],
                              level='bridge' if r['bridge'] else 'tunnel' if r['tunnel'] else 'ground'))
        for t in piece.get('tris', []):
            if t[0] <= 2:   # the three surfaces (3 = skirts, not driven on)
                tris.append([xy(t[1 + 3 * k], t[2 + 3 * k]) for k in range(3)])
    return roads, tris


def levels(roads):
    """Roads joined at a node are one level; bridges and tunnels are each their own (a deck or a tube over or under it)"""
    group = {}
    for i, r in enumerate(roads):
        group[i] = i
    def find(i):
        while group[i] != i:
            group[i] = group[group[i]]
            i = group[i]
        return i
    by_node = {}
    for i, r in enumerate(roads):
        if r['level'] == 'ground':
            for n in (r['a'], r['b']):
                by_node.setdefault(n, []).append(i)
    for members in by_node.values():
        for j in members[1:]:
            group[find(j)] = find(members[0])
    out = {}
    for i in range(len(roads)):
        out.setdefault(find(i), []).append(i)
    return list(out.values())


def outline(roads, members):
    """1. One outline per level: the roads swept to their width, gaps under MAX_GAP closed, corners rounded at junctions"""
    bands = [roads[i]['line'].buffer(roads[i]['half'], cap_style='flat', join_style='round') for i in members]
    raw = unary_union(bands)
    # (paving between roads closer than MAX_GAP, where they're at about the same height there: else it's a wall)
    field = Heights(roads, members, gate=False)
    fills = raw.buffer(MAX_GAP / 2).buffer(-MAX_GAP / 2).difference(raw)
    kept = []
    for piece in getattr(fills, 'geoms', [fills]):
        if piece.is_empty or piece.area < 1e-4:
            continue
        c = piece.representative_point()
        heights = [field.road_height(roads[i], c) for i in members if roads[i]['line'].distance(c) < roads[i]['half'] + MAX_GAP]
        if heights and max(heights) - min(heights) <= MAX_GAP_RISE:
            kept.append(piece)
    shape = unary_union([raw] + kept)
    ends = {}
    for i in members:
        for n, p in ((roads[i]['a'], roads[i]['line'].coords[0]), (roads[i]['b'], roads[i]['line'].coords[-1])):
            ends.setdefault(n, []).append((i, p))
    corners = []
    for n, meeting in ends.items():
        if len(meeting) < 3 and not (len(meeting) == 2 and meeting[0][0] != meeting[1][0]):
            continue
        r = max(KERB.get(roads[i]['highway'], KERB_DEFAULT) for i, _ in meeting)
        widest = max(roads[i]['half'] for i, _ in meeting)
        if r <= 0.0:
            continue
        # (the corners between the roads at this node, filled to a kerb of radius r: a closing by r of these roads alone, near
        # the node, so an island between this junction and the next stays an island)
        node = Point(meeting[0][1])
        near = node.buffer(widest + r)
        local = unary_union([roads[i]['line'].intersection(node.buffer(widest + 3 * r)).buffer(roads[i]['half'], cap_style='flat')
                             for i, _ in meeting])
        corners.append(local.buffer(r).buffer(-r).intersection(near))
    return unary_union([shape] + corners)


def mesh(shape):
    """2. The outline filled with triangles: its edge every EDGE_STEP, a GRID_STEP grid inside"""
    shape = shape.segmentize(EDGE_STEP)
    pts = []
    for poly in getattr(shape, 'geoms', [shape]):
        for ring in [poly.exterior] + list(poly.interiors):
            pts.extend(ring.coords[:-1])
    x0, y0, x1, y1 = shape.bounds
    gx, gy = np.meshgrid(np.arange(x0, x1, GRID_STEP), np.arange(y0, y1, GRID_STEP))
    grid = shapely.points(gx.ravel(), gy.ravel())
    inside = shapely.contains(shape.buffer(-0.5), grid)
    pts.extend([(p.x, p.y) for p in grid[inside]])
    tris = [t for t in shapely.delaunay_triangles(MultiPoint(pts)).geoms if shape.buffer(1e-6).contains(t.centroid)]
    return [list(t.exterior.coords)[:3] for t in tris]


class Heights:
    """3. One height per spot per level: the roads near it blended by class and closeness, the same whoever asks"""
    def __init__(self, roads, members, gate=True):
        self.roads = [roads[i] for i in members]
        self.gate = gate
        for r in self.roads:
            if 'along' not in r:
                c = r['line'].coords
                r['along'] = np.concatenate([[0.0], np.cumsum([math.dist(a, b) for a, b in zip(c[:-1], c[1:])])])

    @staticmethod
    def road_height(r, p):
        """The road's own height at the nearest point of its line"""
        return float(np.interp(r['line'].project(p), r['along'], r['z']))

    def at(self, x, y):
        p = Point(x, y)
        near = []
        for r in self.roads:
            d = r['line'].distance(p)
            if d < r['half'] + REACH or not near:
                near.append((d, r))
        near.sort(key=lambda t: t[0])
        # the level here: the nearest road's height; roads at another height there (a hairpin's other arm, a road passing
        # close above) fade out of the blend, so one road never tilts towards another level
        z0 = self.road_height(near[0][1], p)
        total = weight = 0.0
        for d, r in near:
            z = self.road_height(r, p)
            beyond = max(0.0, d - r['half']) / REACH
            if beyond >= 1.0:
                continue
            w = CLASS_WEIGHT.get(r['highway'], 2) * (1.0 - beyond) ** 3
            if self.gate:
                apart = abs(z - z0)
                w *= 1.0 if apart <= SAME_HEIGHT[0] else max(0.0, (SAME_HEIGHT[1] - apart) / (SAME_HEIGHT[1] - SAME_HEIGHT[0]))
            total += w * z
            weight += w
        return total / weight if weight > 0.0 else z0


def covered(tris):
    polys = [Polygon(t) for t in tris]
    return shapely.STRtree(polys), polys


def score(roads, tris, radius, heights=None):
    """Holes (and jolts, with heights) along every road's five lines inside the window"""
    tree, polys = covered(tris)
    holes, jolts, faults = 0, 0, []
    leans = []
    for r in roads:
        line = r['line']
        n = int(line.length / SAMPLE)
        if n < 3:
            continue
        for off in LINES:
            zs = []
            for k in range(n + 1):
                s = k * SAMPLE
                p, q = line.interpolate(s), line.interpolate(min(s + 0.25, line.length))
                if s + 0.25 > line.length:
                    p, q = line.interpolate(s - 0.25), p
                dx, dy = q.x - p.x, q.y - p.y
                L = math.hypot(dx, dy) or 1.0
                c = line.interpolate(s)
                pt = Point(c.x - dy / L * r['half'] * off, c.y + dx / L * r['half'] * off)
                if math.hypot(pt.x, pt.y) > radius:
                    zs.append(None)
                    continue
                hit = any(polys[i].buffer(1e-3).contains(pt) for i in tree.query(pt))
                if not hit:
                    holes += 1
                    faults.append(('hole', pt.x, pt.y))
                zs.append(heights.at(pt.x, pt.y) if heights and hit and abs(off) < 0.9 else None)
                if heights and hit and off == 0.55:
                    other = Point(c.x + dy / L * r['half'] * off, c.y - dx / L * r['half'] * off)
                    if any(polys[i].buffer(1e-3).contains(other) for i in tree.query(other)):
                        leans.append(abs(zs[-1] - heights.at(other.x, other.y)) / (1.1 * r['half']))
            for k in range(1, len(zs) - 1):
                if None in (zs[k - 1], zs[k], zs[k + 1]):
                    continue
                if abs(zs[k + 1] - 2 * zs[k] + zs[k - 1]) > JOLT:
                    jolts += 1
                    faults.append(('jolt', 0, 0))
    faults += [('lean', 0, 0)] * sum(v > LEAN for v in leans)
    score.worst_lean = max(leans + [getattr(score, 'worst_lean', 0.0)]) if heights else 0.0
    return holes, jolts, faults


def main():
    path, lat0, lon0, radius, picture = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]), float(sys.argv[4]), sys.argv[5]
    roads, today = load(path, lat0, lon0, radius)
    skins, fields = [], []
    for members in levels(roads):
        shape = outline(roads, members)
        skins.append((members, shape, mesh(shape)))
    skin_tris = [t for _, _, ts in skins for t in ts]
    # (one level here: the score's heights from the level the road is on)
    field_of = {}
    for members, _, _ in skins:
        f = Heights(roads, members)
        for i in members:
            field_of[i] = f
    h_today, _, f_today = score(roads, today, radius)
    h_skin, j_skin, f_skin = 0, 0, []
    for i, r in enumerate(roads):
        h, j, f = score([r], skin_tris, radius, field_of[i])
        h_skin, j_skin, f_skin = h_skin + h, j_skin + j, f_skin + f
    print(f'{len(roads)} roads, {len(skins)} levels; today {len(today)} triangles, skin {len(skin_tris)}')
    print(f'holes (samples with no surface, within {radius:.0f} m): today {h_today}, skin {h_skin}')
    print(f'jolts on the skin over {JOLT * 100:.1f} cm: {j_skin}')
    print(f'leaning over {LEAN * 100:.0f}% on the skin: {sum(k == "lean" for k, _, _ in f_skin)} samples, worst {score.worst_lean * 100:.1f}%')

    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    fig, axes = plt.subplots(1, 2, figsize=(18, 9.4))
    for ax, tris, faults, title in ((axes[0], today, f_today, f'Today: parts stitched together ({h_today} hole samples)'),
                                    (axes[1], skin_tris, f_skin, f'One skin ({h_skin} hole samples)')):
        for t in tris:
            ax.add_patch(plt.Polygon(t, closed=True, fc='#6b6b6b', ec='#2b2b2b', lw=0.12))
        for r in roads:
            xs, ys = r['line'].xy
            ax.plot(xs, ys, color='#3a7bd5', lw=0.7)
        hx = [x for k, x, y in faults if k == 'hole']
        hy = [y for k, x, y in faults if k == 'hole']
        ax.plot(hx, hy, 'o', color='#e0412b', ms=4)
        ax.set_xlim(-radius, radius)
        ax.set_ylim(-radius, radius)
        ax.set_aspect('equal')
        ax.set_title(title)
    fig.suptitle('The same junction, today\'s surface and one skin (red: a wheel line with no road under it)')
    fig.tight_layout()
    fig.savefig(picture, dpi=100)


if __name__ == '__main__':
    main()
