"""The road lab: one small piece of road, every point of it against the real road (docs/ROAD_BUILDER_PLAN.md).

A whole city is too much to get right at once. The lab takes one street and the roads that join it, and says for each of its
points how far the game's road is from the real one, so the rules can be made right on a piece small enough to look at, then
the next piece added, each one still right after.

    python Tools/road_lab.py roads.json "Avenue de Fontvieille" D:/GeodriveMaps/lidar_monaco/kept_game_lhd.npz [--crs=EPSG:2154] [--arms=40]

roads.json is a --dumproads export (Open-Planet.exe -- --lat=.. --lon=.. --km=.. --dumproads=roads.json); the .npz is the LiDAR's ground
points near the roads, as Tools/lidar_roads.py keeps them. It reports:
- height: the game's road minus the real ground under it, point by point (one offset for the area taken out: the datums can differ)
- slope: the game's over 20 m against the real road's
- bends: the tightest radius along each road, and its corners: points where the line turns with long straight pieces either side,
  so a smooth arc there would pass well inside the point (CORNER or more: a car would have to steer a corner, not a curve; a curve
  drawn with points close together cuts by a few cm)
- junctions: each, the roads meeting there, and the last 20 m of each road into it, game against real
"""

import json
import math
import os
import sys

import numpy as np
from pyproj import Transformer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lidar_roads import Cloud, surface  # noqa: E402

SLOPE_SPAN = 20.0  # m
LANDING = 20.0  # m of a road into a junction
CORNER = 0.3  # m a smooth arc through a point's turn (as wide as fits in the halves of its two pieces) passes inside it: a corner


def along(xy):
    out = [0.0]
    for a, b in zip(xy, xy[1:]):
        out.append(out[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    return out


def at(s, v, d):
    if d < 0 or d > s[-1]:
        return None
    k = max(0, min(len(s) - 2, int(np.searchsorted(s, d)) - 1))
    if v[k] is None or v[k + 1] is None:
        return None
    t = (d - s[k]) / (s[k + 1] - s[k]) if s[k + 1] > s[k] else 0.0
    return v[k] + (v[k + 1] - v[k]) * t


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    roads_file, street, cloud_file = files
    arms = float(opts.get("arms", 40))
    to_xy = Transformer.from_crs("EPSG:4326", opts.get("crs", "EPSG:2154"), always_xy=True)
    piece = json.load(open(roads_file, encoding="utf-8"))["pieces"][0]
    roads = piece["roads"]
    for r in roads:
        xs, ys = to_xy.transform([p[1] for p in r["points"]], [p[0] for p in r["points"]])
        r["xy"] = list(zip(xs, ys))
        r["z"] = [p[2] for p in r["points"]]

    # the street, and the roads joining it (their first `arms` m from the junction)
    main_roads = [r for r in roads if r["name"] == street]
    if not main_roads:
        print(f"no road called {street}"); return
    nodes = {n for r in main_roads for n in (r["from"], r["to"])}
    joining = [r for r in roads if r not in main_roads and (r["from"] in nodes or r["to"] in nodes)]

    saved = np.load(cloud_file)
    ground = Cloud(saved["ground_x"], saved["ground_y"], saved["ground_z"])

    lab = main_roads + joining
    for r in lab:
        r["real"] = [None if r["tunnel"] or r["bridge"] else surface(ground, x, y, z) for (x, y), z in zip(r["xy"], r["z"])]
    diffs = [z - t for r in lab for z, t in zip(r["z"], r["real"]) if t is not None]
    offset = float(np.median(diffs)) if diffs else 0.0
    for r in lab:
        r["z"] = [z - offset for z in r["z"]]

    length = sum(along(r["xy"])[-1] for r in main_roads)
    print(f"{street}: {len(main_roads)} pieces, {length:.0f} m, {sum(len(r['xy']) for r in main_roads)} points; "
          f"{len(joining)} roads join it; the game's heights sit {offset:+.2f} m from the LiDAR's (taken out)")

    def report(r, label, limit=None):
        s = along(r["xy"])
        n = len(s)
        keep = [i for i in range(n) if limit is None or min(s[i], s[-1] - s[i]) <= limit or True]
        errs = [r["z"][i] - r["real"][i] for i in keep if r["real"][i] is not None]
        slope = []
        for i in keep:
            g2, t2 = at(s, r["z"], s[i] + SLOPE_SPAN), at(s, r["real"], s[i] + SLOPE_SPAN)
            if g2 is not None and t2 is not None and r["real"][i] is not None:
                slope.append((abs(g2 - r["z"][i]) / SLOPE_SPAN * 100, abs(t2 - r["real"][i]) / SLOPE_SPAN * 100))
        # the turn at each inner point, and the radius it gives with its neighbours
        kinks, tightest = [], None
        for i in range(1, n - 1):
            a, b, c = r["xy"][i - 1], r["xy"][i], r["xy"][i + 1]
            h1, h2 = math.atan2(b[1] - a[1], b[0] - a[0]), math.atan2(c[1] - b[1], c[0] - b[0])
            turn = math.degrees(abs((h2 - h1 + math.pi) % (2 * math.pi) - math.pi))
            if turn < 0.5:
                continue
            arc = 0.5 * (math.dist(a, b) + math.dist(b, c))
            radius = arc / math.radians(turn)
            if tightest is None or radius < tightest[0]:
                tightest = (radius, r["points"][i][:2], turn)
            cut = 0.5 * min(math.dist(a, b), math.dist(b, c)) * math.tan(math.radians(turn) / 4)
            if cut >= CORNER:
                kinks.append((turn, cut, r["points"][i][:2]))
        e = np.abs(errs) if errs else np.array([float("nan")])
        sl = max((g for g, _ in slope), default=float("nan")), max((t for _, t in slope), default=float("nan"))
        print(f"  {label:34s} {s[-1]:5.0f} m {n:3d} pts  height off: median {np.median(e):4.2f} m, worst {e.max():4.2f} m  "
              f"steepest 20 m: game {sl[0]:4.1f}%, real {sl[1]:4.1f}%  "
              + (f"tightest bend r {tightest[0]:4.0f} m" if tightest else "straight") + f", {len(kinks)} corners")
        for turn, cut, (lat, lon) in kinks:
            print(f"      corner: turns {turn:.0f} deg at one point (an arc would pass {cut:.2f} m inside it) at {lat:.6f}, {lon:.6f}")

    print("\nthe street:")
    for r in sorted(main_roads, key=lambda r: r["id"]):
        report(r, f"piece {r['id']} ({r['highway']}{', oneway' if r['oneway'] else ''})")

    print("\nthe junctions:")
    for node in sorted(nodes):
        here = [r for r in lab if node in (r["from"], r["to"])]
        if len(here) < 3:
            continue
        ends = []
        for r in here:
            first = r["from"] == node
            xy, z, real = (r["xy"], r["z"], r["real"]) if first else (r["xy"][::-1], r["z"][::-1], r["real"][::-1])
            s = along(xy)
            g20, t20 = at(s, z, LANDING), at(s, real, LANDING)
            gw = r["giveway"] & (1 if first else 2)
            ends.append((r, z[0], real[0], None if g20 is None else (g20 - z[0]) / LANDING * 100, None if t20 is None or real[0] is None else (t20 - real[0]) / LANDING * 100, gw))
        lat, lon = here[0]["points"][0][:2] if here[0]["from"] == node else here[0]["points"][-1][:2]
        print(f"  junction {node} at {lat:.6f}, {lon:.6f}: {len(here)} roads")
        for r, gz, rz, gs, rs, gw in ends:
            fmt = lambda v: "  -  " if v is None else f"{v:+5.1f}"
            print(f"      {(r['name'] or 'unnamed')[:28]:28s} {r['highway']:12s} {'gives way' if gw else 'through  '}  "
                  f"height here: game {gz:6.2f}, real {'  -   ' if rz is None else f'{rz:6.2f}'}  "
                  f"slope of its last 20 m: game {fmt(gs)}%, real {fmt(rs)}%")

    print("\nthe roads joining it (whole pieces):")
    for r in joining:
        report(r, f"{(r['name'] or 'unnamed')[:22]} {r['id']} ({r['highway']})", arms)


if __name__ == "__main__":
    if len(sys.argv) < 4:
        print(__doc__); sys.exit(1)
    main(sys.argv[1:])
