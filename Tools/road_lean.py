"""How much the game's road surface leans sideways: the slant a car feels driving along it.

A real road leans a little across: about 2% so rain runs off, up to about 5.5% banked in a slip road's curve (measured at Knooppunt
Lunetten, Utrecht, from the AHN LiDAR: Tools/lidar_roads.py). More than that is the game's fault: two lanes at different heights joined
into one tilted surface, a ramp's edge pulled to the height of the road beside it. This reads the road mesh the game exported round a spot
and, for each road, how much its triangles lean across the way it runs; for each junction surface, how much it tilts at all.

    set GEODRIVE_DUMPTRIS=lat,lon,metres     (the triangles round that spot go into the export)
    Open-Planet.exe -- --lat=.. --lon=.. --dumproads=area.json
    python Tools/road_lean.py area.json [--max=6] [--road=id]     (--road: that road's lean metre by metre)
"""

import json
import math
import sys
from collections import defaultdict

MAX_LEAN = 6.0  # % across a road: more is a fault (real slip roads bank up to ~5.5%)
MIN_AREA = 0.05  # m^2: slivers' normals say nothing


def main(path, max_lean, show_road):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    piece = next((p for p in data["pieces"] if p.get("tris")), None)
    if piece is None:
        print("no triangles in the export (set GEODRIVE_DUMPTRIS)"); return
    roads = {r["id"]: r for r in piece["roads"]}
    lat0, lon0 = piece["tris"][0][1], piece["tris"][0][2]
    kx, ky = 111320.0 * math.cos(math.radians(lat0)), 111320.0

    def xy(lat, lon):
        return ((lon - lon0) * kx, (lat - lat0) * ky)

    line = {}  # road -> [(x, y, z)] its centreline

    def centreline(rid):
        if rid not in line:
            line[rid] = [xy(p[0], p[1]) + (p[2],) for p in roads[rid]["points"]]
        return line[rid]

    lean = defaultdict(list)  # road -> (lean %, along m, lat, lon)
    tilt = defaultdict(list)  # junction -> tilt %
    gaps = defaultdict(list)  # road -> lean % of the strips paved between it and a road alongside (a median, a narrow gap)
    for t in piece["tris"]:
        if t[0] >= 3:
            continue  # (skirts)
        a, b, c = (xy(t[1], t[2]) + (t[3],)), (xy(t[4], t[5]) + (t[6],)), (xy(t[7], t[8]) + (t[9],))
        u = (b[0] - a[0], b[1] - a[1], b[2] - a[2]); v = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        nx, ny, nz = u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]
        if 0.5 * math.sqrt(nx * nx + ny * ny + nz * nz) < MIN_AREA or abs(nz) < 1e-9:
            continue
        gx, gy = -nx / nz, -ny / nz  # (the surface's slope: rise per metre east and north)
        tag = t[10]
        if tag < 0:
            tilt[-tag - 1].append(math.hypot(gx, gy) * 100.0)
            continue
        if tag not in roads or len(roads[tag]["points"]) < 2:
            continue
        cx, cy = (a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3
        pts = centreline(tag)
        best, along, s = None, 0.0, 0.0
        for k in range(len(pts) - 1):
            dx, dy = pts[k + 1][0] - pts[k][0], pts[k + 1][1] - pts[k][1]
            length = math.hypot(dx, dy)
            if length < 0.1:
                continue
            u_ = max(0.0, min(1.0, ((cx - pts[k][0]) * dx + (cy - pts[k][1]) * dy) / (length * length)))
            d = math.hypot(cx - pts[k][0] - u_ * dx, cy - pts[k][1] - u_ * dy)
            if best is None or d < best[0]:
                best, along = (d, dx / length, dy / length), s + u_ * length
            s += length
        if best is None:
            continue
        across, ux, uy = best
        lat, lon = lat0 + cy / ky, lon0 + cx / kx
        if across > roads[tag]["half"] * 0.9:
            gaps[tag].append(abs(-gx * uy + gy * ux) * 100.0)
            continue  # (outside the road: the strip paved between it and a road alongside, told apart below)
        lean[tag].append((abs(-gx * uy + gy * ux) * 100.0, along, lat, lon))

    if show_road is not None:
        r = roads[show_road]
        print(f"road {show_road} {r['name'] or 'unnamed'} {r['highway']}: lean across, metre by metre from its start")
        for l, s, lat, lon in sorted(lean[show_road], key=lambda v: v[1]):
            print(f"  {s:6.1f} m  {l:5.1f}%")
        return

    rows = []
    for rid, vals in lean.items():
        vals.sort()
        rows.append((vals[int(0.95 * (len(vals) - 1))][0], vals[-1], rid))
    rows.sort(key=lambda r: -r[0])
    over = [r for r in rows if r[0] > max_lean]
    kinds = defaultdict(list)
    for p95, worst, rid in rows:
        h = roads[rid]["highway"]
        kinds["slip road" if h.endswith("_link") else h].append(p95)
    print(f"{len(rows)} roads measured; leaning over {max_lean:.0f}% across (95% of its surface): {len(over)}")
    for k, v in sorted(kinds.items(), key=lambda kv: -len(kv[1])):
        v.sort()
        print(f"  {k:14s} {len(v):4d} roads, lean (each road's 95%): median {v[len(v) // 2]:4.1f}%, worst {v[-1]:5.1f}%")
    for p95, worst, rid in over[:15]:
        r = roads[rid]
        print(f"  {p95:5.1f}% (up to {worst[0]:.0f}%)  {r['name'] or 'unnamed'} {r['highway']}{' bridge' if r['bridge'] else ''}"
              f"{' tunnel' if r['tunnel'] else ''} (road {rid}, layer {r['layer']}) at {worst[2]:.5f},{worst[3]:.5f}")
    steep_gaps = sorted(((max(v), rid) for rid, v in gaps.items() if max(v) > max_lean), reverse=True)
    print(f"{len(gaps)} roads with a strip paved beside them; strips steeper than {max_lean:.0f}%: {len(steep_gaps)}")
    for v, rid in steep_gaps[:8]:
        print(f"  {v:5.1f}%  beside {roads[rid]['name'] or 'unnamed'} {roads[rid]['highway']} (road {rid})")
    jt = sorted(((sorted(v)[int(0.95 * (len(v) - 1))], j) for j, v in tilt.items()), reverse=True)
    print(f"{len(jt)} junction surfaces; tilting over {max_lean:.0f}%: {sum(1 for v, _ in jt if v > max_lean)}"
          + (f" (worst {jt[0][0]:.0f}%, junction {jt[0][1]})" if jt else ""))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__); sys.exit(1)
    opts = dict(a[2:].split("=", 1) for a in sys.argv[2:] if a.startswith("--") and "=" in a)
    main(sys.argv[1], float(opts.get("max", MAX_LEAN)), int(opts["road"]) if "road" in opts else None)
