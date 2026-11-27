"""Step 0 of the measured-road test: keep every LiDAR point near a mapped road, with its class and intensity.

    python Tools/road_measure_cloud.py map.osm.pbf --around=lat,lon,km --out=near.npz cloud.laz [more.laz ...] [--crs=EPSG:2154]

Kept: x, y (m east/north of the --around point), z, intensity, class, for every point within NEAR m of a car road.
"""
import math
import os
import sys

import laspy
import numpy as np
from pyproj import Transformer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import road_align  # noqa: E402

NEAR = 14.0
CELL = 4.0


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    lat, lon, km = (float(v) for v in opts["around"].split(","))
    pieces, use, kx = road_align.read(files[0], lat, lon, km)
    to_crs = Transformer.from_crs("EPSG:4326", opts.get("crs", "EPSG:2154"), always_xy=True)
    cells = set()
    reach = int(math.ceil(NEAR / CELL))
    for p in pieces:
        for a, b in zip(p["xy"], p["xy"][1:]):
            n = max(1, int(math.hypot(b[0] - a[0], b[1] - a[1]) // 3.0))
            for k in range(n + 1):
                x, y = a[0] + (b[0] - a[0]) * k / n, a[1] + (b[1] - a[1]) * k / n
                X, Y = to_crs.transform(lon + x / kx, lat + y / 111320.0)
                cx, cy = int(X // CELL), int(Y // CELL)
                for i in range(cx - reach, cx + reach + 1):
                    for j in range(cy - reach, cy + reach + 1):
                        cells.add(i * 10_000_000 + j)
    cells = np.fromiter(cells, dtype=np.int64)
    cells.sort()
    print(f"{len(pieces)} road pieces, {len(cells)} cells")
    X0, Y0 = to_crs.transform(lon, lat)
    out = {k: [] for k in ("x", "y", "z", "i", "c")}
    for path in files[1:]:
        with laspy.open(path) as f:
            for chunk in f.chunk_iterator(5_000_000):
                x, y = np.asarray(chunk.x), np.asarray(chunk.y)
                key = np.floor(x / CELL).astype(np.int64) * 10_000_000 + np.floor(y / CELL).astype(np.int64)
                pos = np.searchsorted(cells, key)
                pos[pos >= len(cells)] = 0
                m = cells[pos] == key
                if not m.any():
                    continue
                out["x"].append((x[m] - X0).astype(np.float32))
                out["y"].append((y[m] - Y0).astype(np.float32))
                out["z"].append(np.asarray(chunk.z)[m].astype(np.float32))
                out["i"].append(np.asarray(chunk.intensity)[m].astype(np.uint16))
                out["c"].append(np.asarray(chunk.classification)[m].astype(np.uint8))
        print(f"  read {os.path.basename(path)}: {sum(len(a) for a in out['x'])} kept", flush=True)
    np.savez(opts["out"], origin=np.array([X0, Y0]), **{k: np.concatenate(v) for k, v in out.items()})


if __name__ == "__main__":
    main(sys.argv[1:])
