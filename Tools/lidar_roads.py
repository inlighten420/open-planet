"""The road truth kit: the game's roads against a LiDAR point cloud, bridges, ramps and tunnel mouths included.

The truth test (Tools/road_truth.py) uses bare-earth heights, which have the bridges taken out, so it can't say anything about a ramp
or a flyover. A classified point cloud keeps them: the ground (class 2) and the bridge decks (class 17 in France's LiDAR HD and the US
3DEP, 26 "civil structures" in the Dutch AHN). So every road point gets the real surface under it: a deck for a road the map calls a
bridge, the ground for the rest. Then, by kind of road (motorway, slip road, ... and bridge or not):
- height: the game's height minus the real surface (one offset for the whole area taken out first: sea levels can differ; printed)
- grade over 20 m: how much steeper or flatter than the real road
- bumps: how much the road bends up and down over 10 m (the second difference), the game's against the real road's. A game road
  bumpier than the real one has bumps and dips that aren't there; a smoother one has flattened real hills
- lean: how much the real surface leans across the road (fitted over its width); with the game's road mesh in the export
  (GEODRIVE_DUMPTRIS) the game's lean beside it
And by junction: how much the real ground tilts round it (a plane through 8 m round it) against the game's junction.
And where the real road disappears: a mapped road with no ground under it for 10 m or more (a tunnel's mouth, a covered road, a deck
the scan didn't see), each mouth with the real height there and the game's.

    Open-Planet.exe -- --lat=.. --lon=.. --km=2 [--truth] --dumproads=area.json        (GEODRIVE_DUMPTRIS=lat,lon,m for the lean)
    python Tools/lidar_roads.py area.json cloud.laz [more.laz ...] [--crs=EPSG:2154] [--json=out.json] [--csv=history.csv --label=..]

Needs laspy with lazrs, numpy and pyproj (pip install "laspy[lazrs]" pyproj). --crs is the cloud's coordinates: EPSG:28992 the Dutch
RD (the default), EPSG:2154 France's Lambert 93, or the US tiles' own. Only points within NEAR of a road are kept, so a city's
hundreds of millions of points fit in memory.
"""

import csv
import datetime
import json
import math
import os
import sys
from collections import defaultdict

import laspy
import numpy as np
from pyproj import Transformer

GROUND = 2
DECKS = (17, 26)  # bridge decks: ASPRS 17 (France, US); the AHN's 26 civil structures
RADIUS = 1.5  # m round a road point that its surface is read from
CELL = 1.0  # m
NEAR = 15.0  # m round the roads that points are kept from
GRADE_SPAN = 20.0  # m
BUMP_SPAN = 10.0  # m either side of a point for its bend
CROSS_ALONG = 3.0  # m along the road either side of a point that its cross slope is fitted over
JUNCTION_REACH = 8.0  # m round a junction its tilt is fitted over
GONE = 10.0  # m of mapped road with no ground under it before it counts as the road disappearing
LEVEL_GAP = 1.5  # m between heights within RADIUS that make them two levels (a road and the road or wall top over it)
MOUTH_LEVEL = 5.0  # m: at a tunnel's end, ground this near the game's road height is the road coming out (higher is the hill over it)


class Cloud:
    """Points of one class on a 1 m grid: the heights within a radius of a spot"""

    def __init__(self, x, y, z):
        cx, cy = np.floor(x / CELL).astype(np.int64), np.floor(y / CELL).astype(np.int64)
        key = cx * 10_000_000 + cy
        order = np.argsort(key, kind="stable")
        self.key, self.x, self.y, self.z = key[order], x[order], y[order], z[order]

    def near(self, qx, qy, r):
        """indices of the points within r of (qx, qy)"""
        out = []
        n = int(math.ceil(r / CELL))
        cx, cy = int(math.floor(qx / CELL)), int(math.floor(qy / CELL))
        for i in range(cx - n, cx + n + 1):
            lo = np.searchsorted(self.key, i * 10_000_000 + cy - n)
            hi = np.searchsorted(self.key, i * 10_000_000 + cy + n + 1)
            if hi > lo:
                idx = np.arange(lo, hi)
                d2 = (self.x[idx] - qx) ** 2 + (self.y[idx] - qy) ** 2
                out.append(idx[d2 <= r * r])
        return np.concatenate(out) if out else np.empty(0, dtype=np.int64)


def road_cells(roads, size):
    """the size-m cells within NEAR of any road (its line walked every 5 m)"""
    cells = set()
    reach = int(math.ceil(NEAR / size))
    for r in roads:
        pts = r["xy"]
        dense = []
        for a, b in zip(pts, pts[1:]):
            n = max(1, int(math.hypot(b[0] - a[0], b[1] - a[1]) // 5.0))
            dense += [(a[0] + (b[0] - a[0]) * k / n, a[1] + (b[1] - a[1]) * k / n) for k in range(n)]
        dense.append(pts[-1])
        for x, y in dense:
            cx, cy = int(math.floor(x / size)), int(math.floor(y / size))
            for i in range(cx - reach, cx + reach + 1):
                for j in range(cy - reach, cy + reach + 1):
                    cells.add(i * 10_000_000 + j)
    return np.fromiter(cells, dtype=np.int64)


def load_cloud(paths, keep_cells, size):
    """ground and deck points near the roads; the deck class is whichever of DECKS this cloud has"""
    parts = defaultdict(list)
    counts = defaultdict(int)
    for path in paths:
        with laspy.open(path) as f:
            for chunk in f.chunk_iterator(5_000_000):
                cls = np.asarray(chunk.classification)
                for c, n in zip(*np.unique(cls, return_counts=True)):
                    counts[int(c)] += int(n)
                want = (cls == GROUND) | np.isin(cls, DECKS)
                if not want.any():
                    continue
                x, y = np.asarray(chunk.x)[want], np.asarray(chunk.y)[want]
                key = np.floor(x / size).astype(np.int64) * 10_000_000 + np.floor(y / size).astype(np.int64)
                m = np.isin(key, keep_cells)
                z, c = np.asarray(chunk.z)[want][m], cls[want][m]
                x, y = x[m], y[m]
                for k in [GROUND] + list(DECKS):
                    s = c == k
                    if s.any():
                        parts[k].append((x[s], y[s], z[s]))
        print(f"  read {os.path.basename(path)}")
    print("point classes: " + ", ".join(f"{c}: {n}" for c, n in sorted(counts.items())))
    deck = max(DECKS, key=lambda k: sum(len(p[0]) for p in parts.get(k, [])))
    out = {}
    for name, k in (("ground", GROUND), ("deck", deck)):
        if parts.get(k):
            out[name] = Cloud(*(np.concatenate([p[i] for p in parts[k]]) for i in range(3)))
    print(f"kept near the roads: {len(out['ground'].z) if 'ground' in out else 0} ground, "
          f"{len(out['deck'].z) if 'deck' in out else 0} deck points (class {deck})")
    return out


def surface(c, x, y, near_z, within=None):
    """the real surface height at a spot: the points within RADIUS, split into levels LEVEL_GAP apart (a road and the one over it, a
    wall's top), the level nearest near_z (the game's height there: which level the road is on). None where there is none, or none
    within `within` m of near_z"""
    if c is None:
        return None
    idx = c.near(x, y, RADIUS)
    if len(idx) < 3:
        return None
    z = np.sort(c.z[idx])
    cuts = np.where(np.diff(z) > LEVEL_GAP)[0] + 1
    levels = [lv for lv in np.split(z, cuts) if len(lv) >= 3]
    if not levels:
        return None
    best = float(np.median(min(levels, key=lambda lv: abs(float(np.median(lv)) - near_z))))
    return None if within is not None and abs(best - near_z) > within else best


def plane(c, x, y, r, around_z):
    """a plane through the points within r at one level (round around_z: first those within 2.5 m of it, then those within 0.5 m of
    that fit): (height, slope east, slope north), or None"""
    if c is None:
        return None
    idx = c.near(x, y, r)
    idx = idx[np.abs(c.z[idx] - around_z) <= 2.5]
    for _ in range(2):
        if len(idx) < 20:
            return None
        dx, dy = c.x[idx] - x, c.y[idx] - y
        coef, *_ = np.linalg.lstsq(np.column_stack([np.ones(len(idx)), dx, dy]), c.z[idx], rcond=None)
        keep = np.abs(c.z[idx] - (coef[0] + coef[1] * dx + coef[2] * dy)) <= 0.5
        idx = idx[keep]
    return tuple(float(v) for v in coef)


def along(xy):
    out = [0.0]
    for a, b in zip(xy, xy[1:]):
        out.append(out[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    return out


def at_distance(s, values, d):
    """the value at distance d along (linear between points), or None outside or where missing"""
    if d < 0 or d > s[-1]:
        return None
    k = max(0, min(len(s) - 2, int(np.searchsorted(s, d)) - 1))
    a, b = values[k], values[k + 1]
    if a is None or b is None:
        return None
    t = (d - s[k]) / (s[k + 1] - s[k]) if s[k + 1] > s[k] else 0.0
    return a + (b - a) * t


def game_lean(piece, to_xy):
    """the game's lean across each road (%, every triangle on it), from its exported mesh"""
    tris = piece.get("tris") or []
    if not tris:
        return {}
    roads = {r["id"]: r for r in piece["roads"] if "xy" in r}
    out = defaultdict(list)
    for t in tris:
        if t[0] >= 3 or t[10] < 0 or t[10] not in roads:
            continue
        xs, ys = to_xy.transform([t[2], t[5], t[8]], [t[1], t[4], t[7]])
        a, b, c = (xs[0], ys[0], t[3]), (xs[1], ys[1], t[6]), (xs[2], ys[2], t[9])
        u = (b[0] - a[0], b[1] - a[1], b[2] - a[2]); v = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        nx, ny, nz = u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]
        if 0.5 * math.sqrt(nx * nx + ny * ny + nz * nz) < 0.05 or abs(nz) < 1e-9:
            continue
        r = roads[t[10]]
        cx, cy = (a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3
        best = None
        for p, q in zip(r["xy"], r["xy"][1:]):
            dx, dy = q[0] - p[0], q[1] - p[1]
            L = math.hypot(dx, dy)
            if L < 0.1:
                continue
            w = max(0.0, min(1.0, ((cx - p[0]) * dx + (cy - p[1]) * dy) / (L * L)))
            d = math.hypot(cx - p[0] - w * dx, cy - p[1] - w * dy)
            if best is None or d < best[0]:
                best = (d, dx / L, dy / L)
        if best is None or best[0] > r["half"] * 0.9:
            continue  # (the strip paved beside a road, not the road)
        gx, gy = -nx / nz, -ny / nz
        out[t[10]].append(abs(-gx * best[2] + gy * best[1]) * 100.0)
    return out


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    roads_file, clouds = files[0], files[1:]
    to_xy = Transformer.from_crs("EPSG:4326", opts.get("crs", "EPSG:28992"), always_xy=True)
    with open(roads_file, encoding="utf-8") as f:
        data = json.load(f)
    roads, junctions = [], []
    for piece in data["pieces"]:
        roads += piece["roads"]
        junctions += piece["junctions"]
    for r in roads:
        xs, ys = to_xy.transform([p[1] for p in r["points"]], [p[0] for p in r["points"]])
        r["xy"] = list(zip(xs, ys))
        r["z"] = [p[2] for p in r["points"]]
    lean_game = {}
    for piece in data["pieces"]:
        lean_game.update(game_lean(piece, to_xy))

    # only the roads over the clouds (each cloud's box from its header)
    boxes = []
    for path in clouds:
        with laspy.open(path) as f:
            boxes.append((f.header.mins[0], f.header.mins[1], f.header.maxs[0], f.header.maxs[1]))

    def inside(x, y, m=0.0):
        return any(b[0] + m <= x <= b[2] - m and b[1] + m <= y <= b[3] - m for b in boxes)

    roads = [r for r in roads if sum(inside(x, y, 5.0) for x, y in r["xy"]) >= 0.8 * len(r["xy"])]
    # (the points kept are saved beside the clouds for this export: reading hundreds of millions of points again takes minutes)
    cache = os.path.join(os.path.dirname(os.path.abspath(clouds[0])), "kept_" + os.path.splitext(os.path.basename(roads_file))[0] + ".npz")
    if os.path.exists(cache) and os.path.getmtime(cache) > max(os.path.getmtime(p) for p in clouds + [roads_file]):
        saved = np.load(cache)
        cloud = {name: Cloud(saved[name + "_x"], saved[name + "_y"], saved[name + "_z"]) for name in ("ground", "deck") if name + "_x" in saved}
        print(f"points near the roads from {cache}")
    else:
        cloud = load_cloud(clouds, road_cells(roads, 5.0), 5.0)
        np.savez(cache, **{f"{name}_{a}": getattr(c, a) for name, c in cloud.items() for a in "xyz"})
    ground, deck = cloud.get("ground"), cloud.get("deck")

    # the game's heights and the cloud's can stand on different zeros (sea level, or the ellipsoid: Hawaii's 3DEP is ~23 m apart):
    # first a rough offset from every 10th ground road point, so the level a road is on is looked for at the right height
    rough = [r["z"][i] - surface(ground, x, y, r["z"][i]) for r in roads if not (r["bridge"] or r["tunnel"])
             for i, (x, y) in list(enumerate(r["xy"]))[::10] if surface(ground, x, y, r["z"][i]) is not None]
    pre = float(np.median(rough)) if rough else 0.0

    # every road point: the real surface under it, and how much it leans across
    for r in roads:
        c = deck if r["bridge"] else ground
        r["real"], r["lean"] = [], []
        for i, (x, y) in enumerate(r["xy"]):
            real = None if r["tunnel"] else surface(c, x, y, r["z"][i] - pre)
            r["real"].append(real)
            a, b = r["xy"][max(i - 1, 0)], r["xy"][min(i + 1, len(r["xy"]) - 1)]
            dx, dy = b[0] - a[0], b[1] - a[1]
            L = math.hypot(dx, dy)
            half = max(1.5, min(r["half"] * 0.8, 8.0))
            p = plane(c, x, y, max(half, CROSS_ALONG), real) if (L > 0.5 and real is not None) else None
            r["lean"].append(None if p is None else abs(-p[1] * dy / L + p[2] * dx / L) * 100.0)

    diffs = [z - t for r in roads if not r["bridge"] for z, t in zip(r["z"], r["real"]) if t is not None]
    if not diffs:
        print("no road point has LiDAR under it"); return
    offset = float(np.median(diffs))
    print(f"{len(roads)} roads over the cloud; the game's heights sit {offset:+.2f} m from the LiDAR's (taken out below)")

    def kind(r):
        h = r["highway"]
        base = ("motorway" if h == "motorway" else "trunk/primary" if h in ("trunk", "primary") else "slip road" if h.endswith("_link")
                else "secondary/tertiary" if h in ("secondary", "tertiary") else "street")
        return base + (" bridge" if r["bridge"] else "")

    rows = defaultdict(lambda: defaultdict(list))
    per_road = []
    for r in roads:
        s = along(r["xy"])
        z = [v - offset for v in r["z"]]
        real = r["real"]
        k = kind(r)
        errs = [zz - t for zz, t in zip(z, real) if t is not None]
        for i in range(len(s)):
            if real[i] is None:
                continue
            g2, t2 = at_distance(s, z, s[i] + GRADE_SPAN), at_distance(s, real, s[i] + GRADE_SPAN)
            if g2 is not None and t2 is not None:
                rows[k]["grade"].append(((g2 - z[i]) - (t2 - real[i])) / GRADE_SPAN * 100.0)
            # the bend 10 m either side: (before + after - 2 x here) / 10 m, in % (a 1% bend: the grade changes by 1% over 10 m)
            gb, ga = at_distance(s, z, s[i] - BUMP_SPAN), at_distance(s, z, s[i] + BUMP_SPAN)
            tb, ta = at_distance(s, real, s[i] - BUMP_SPAN), at_distance(s, real, s[i] + BUMP_SPAN)
            if None not in (gb, ga, tb, ta):
                rows[k]["bump_game"].append(abs(gb + ga - 2 * z[i]) / BUMP_SPAN * 100.0)
                rows[k]["bump_real"].append(abs(tb + ta - 2 * real[i]) / BUMP_SPAN * 100.0)
        rows[k]["err"] += errs
        rows[k]["lean_real"] += [v for v in r["lean"] if v is not None]
        rows[k]["lean_game"] += lean_game.get(r["id"], [])
        if errs:
            per_road.append((max(abs(e) for e in errs), r, errs))

    def p(values, q):
        return float(np.percentile(np.abs(values), q)) if len(values) else float("nan")

    print(f"\n{'kind':24s} {'points':>6s} {'height med':>10s} {'95%':>6s} {'grade 95%':>9s}"
          f" {'bumps game':>10s} {'real':>5s} {'lean game':>9s} {'real':>5s}  (bumps and lean: 95%)")
    summary = {}
    for k in sorted(rows):
        v = rows[k]
        summary[k] = (len(v["err"]), p(v["err"], 50), p(v["err"], 95), p(v["grade"], 95), p(v["bump_game"], 95), p(v["bump_real"], 95),
                      p(v["lean_game"], 95), p(v["lean_real"], 95))
        n, a, b, g, bg, br, lg, lr = summary[k]
        print(f"{k:24s} {n:6d} {a:8.2f} m {b:6.2f} {g:7.1f} % {bg:8.1f} % {br:5.1f} {lg:7.1f} % {lr:5.1f}")
    allerr = [e for v in rows.values() for e in v["err"]]
    print(f"{'all':24s} {len(allerr):6d} {p(allerr, 50):8.2f} m {p(allerr, 95):6.2f}")

    # junctions of 3+ roads: the real tilt round each (the ground, or the deck when all its roads are bridges) against the game's
    # (a plane through its roads' points within the same reach)
    by_id = {r["id"]: r for r in roads}
    tilts = []
    for j in junctions:
        members = [by_id[i] for i in j["roads"] if i in by_id]
        if len(members) < 3 or any(m["tunnel"] for m in members):
            continue
        jx, jy = to_xy.transform(j["lon"], j["lat"])
        if not inside(jx, jy, JUNCTION_REACH):
            continue
        real = plane(deck if all(m["bridge"] for m in members) else ground, jx, jy, JUNCTION_REACH, j["height"] - offset)
        if real is None:
            continue
        pts = [(x - jx, y - jy, zz) for m in members for (x, y), zz in zip(m["xy"], m["z"]) if math.hypot(x - jx, y - jy) <= JUNCTION_REACH]
        if len(pts) < 4:
            continue
        xy = np.array([[x, y] for x, y, _ in pts])
        if np.linalg.eigvalsh(np.cov(xy.T))[0] < 1.0:
            continue  # (its points all but in a line, two roads carrying straight on: no plane says how it tilts across)
        coef, *_ = np.linalg.lstsq(np.array([[1, x, y] for x, y, _ in pts]), np.array([zz for _, _, zz in pts]), rcond=None)
        tilts.append((math.hypot(coef[1], coef[2]) * 100.0, math.hypot(real[1], real[2]) * 100.0, j))
    if tilts:
        game_t = [t[0] for t in tilts]; real_t = [t[1] for t in tilts]
        print(f"\n{len(tilts)} junctions of 3+ roads: tilt game median {np.median(game_t):.1f}%, 95% {p(game_t, 95):.1f}%;"
              f" real median {np.median(real_t):.1f}%, 95% {p(real_t, 95):.1f}%; tilting 3%+ more than the real: {sum(1 for t in tilts if t[0] - t[1] > 3)}")
        for g, rl, j in sorted(tilts, key=lambda t: -(t[0] - t[1]))[:5]:
            print(f"  junction {j['id']}: game {g:.1f}%, real {rl:.1f}% at {j['lat']:.5f},{j['lon']:.5f}")

    # where the real road disappears: GONE m or more of a mapped road (not a bridge) with no ground under it
    mouths, under = [], 0
    for r in roads:
        if r["bridge"]:
            continue
        if r["tunnel"]:
            # (over a tunnel the scan sees the hill: its mouths are its ends, where the ground comes down to the road's level)
            for end in (0, len(r["xy"]) - 1):
                x, y = r["xy"][end]
                rl = surface(ground, x, y, r["z"][end] - offset, MOUTH_LEVEL)
                if rl is not None:
                    mouths.append((r, end, rl, r["z"][end] - offset))
            continue
        s = along(r["xy"])
        has = [t is not None for t in r["real"]]
        i = 0
        while i < len(has):
            if has[i]:
                i += 1
                continue
            j = i
            while j < len(has) and not has[j]:
                j += 1
            if s[min(j, len(s) - 1)] - s[i] >= GONE:
                # (under a bridge the scan sees the deck, not the road: not a mouth)
                gap_mid = r["xy"][(i + j - 1) // 2]
                under_deck = deck is not None and len(deck.near(gap_mid[0], gap_mid[1], 4.0)) > 0
                for end in (i - 1, j):  # (the mouths: the last point with ground before the gap, the first after)
                    if 0 <= end < len(has) and has[end] and not under_deck:
                        x, y = r["xy"][end]
                        mouths.append((r, end, r["real"][end], r["z"][end] - offset))
                under += under_deck
            i = j
    tunnels = [m for m in mouths if m[0]["tunnel"]]
    other = [m for m in mouths if not m[0]["tunnel"]]
    print(f"\nwhere the real road disappears: {len(tunnels)} tunnel mouths, {len(other)} on roads the map doesn't call tunnels"
          f" (covered, decks, under buildings); {under} stretches under a bridge (not counted)")
    if tunnels:
        e = [g - rl for _, _, rl, g in tunnels if rl is not None]
        print(f"  tunnel mouths: the game's height off by median {p(e, 50):.2f} m, 95% {p(e, 95):.2f} m")
    for r, end, rl, g in sorted(other, key=lambda m: -abs(m[3] - m[2]))[:8]:
        print(f"  {r['name'] or 'unnamed'} {r['highway']} (road {r['id']}, layer {r['layer']}): real {rl:.1f} m, game {g:.1f} m"
              f" at {r['points'][end][0]:.5f},{r['points'][end][1]:.5f}")

    print("\nfurthest from the real surface (slip roads and bridges first):")
    per_road.sort(key=lambda t: (-(t[1]["highway"].endswith("_link") or t[1]["bridge"]), -t[0]))
    for worst, r, errs in per_road[:12]:
        mid = r["points"][len(r["points"]) // 2]
        print(f"  {worst:5.1f} m  {r['name'] or 'unnamed'} {r['highway']}{' bridge' if r['bridge'] else ''} (road {r['id']}, layer {r['layer']})"
              f"  median {np.median(errs):+.1f} m at {mid[0]:.5f},{mid[1]:.5f}")

    if "json" in opts:
        out = [{"id": r["id"], "name": r["name"], "highway": r["highway"], "bridge": r["bridge"], "tunnel": r["tunnel"],
                "xy": [[round(x, 1), round(y, 1)] for x, y in r["xy"]], "z": [round(z - offset, 2) for z in r["z"]],
                "real": [None if t is None else round(t, 2) for t in r["real"]]} for r in roads]
        with open(opts["json"], "w", encoding="utf-8") as f:
            json.dump(out, f)
        print(f"written {opts['json']}")
    if "csv" in opts:
        new = not os.path.exists(opts["csv"])
        with open(opts["csv"], "a", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            if new:
                w.writerow(["when", "label", "area", "kind", "points", "height_med", "height_95", "grade_95", "bumps_game_95", "bumps_real_95",
                            "lean_game_95", "lean_real_95"])
            when = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
            for k, v in summary.items():
                w.writerow([when, opts.get("label", ""), os.path.basename(roads_file), k] + [f"{x:.2f}" for x in v])
        print(f"added to {opts['csv']}")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print(__doc__); sys.exit(1)
    main(sys.argv[1:])
