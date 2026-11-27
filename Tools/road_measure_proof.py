"""The proof picture: the game's roads drawn on the scan, today's beside the measured map's.

    python Tools/road_measure_proof.py map.osm.pbf near.npz before.json after.json --around=lat,lon,km --at=lat,lon [--m=140] --png=out.png
    (--at=auto picks the spot where the most road points moved)

The background is the scan from above: how brightly the ground reflects the laser (asphalt dark, paving light), white where no ground
was seen (buildings, walls, parked cars). Yellow: the road edges (kerbs, walls) found in the scan. The game's road surface is drawn as
its two edges (its line, its half width either side)."""
import json, math, os, sys
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from pyproj import Transformer
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import road_align, road_measure as rm, osmpbf


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    lat, lon, km = (float(v) for v in opts["around"].split(","))
    half = float(opts.get("m", 140)) / 2
    ms, pieces, use, kx, scan, tr = rm.run(files[0], files[1], lat, lon, km)
    if opts["at"].startswith("auto"):
        meas = json.load(open(opts["measured"]))
        nodes, _ = osmpbf.read(files[0])
        pts = []
        for k, (la, lo) in meas["nodes"].items():
            a = nodes[int(k)]
            d = math.hypot((lo - a[1]) * kx, (la - a[0]) * 111320.0)
            if d > 1.0:
                pts.append(((a[1] - lon) * kx, (a[0] - lat) * 111320.0))
        pts = np.array(pts)
        score = [(np.hypot(*(pts - p).T) < half * 0.7).sum() for p in pts]
        order = np.argsort(score)[::-1]
        pick = int(opts["at"][4:] or 0)
        chosen = []
        for i in order:
            if all(np.hypot(*(pts[i] - c)) > half * 1.5 for c in chosen):
                chosen.append(pts[i])
            if len(chosen) > pick:
                break
        x, y = chosen[pick]
        alat, alon = lat + y / 111320.0, lon + x / kx
    else:
        alat, alon = (float(v) for v in opts["at"].split(","))
    cx, cy = tr.transform(alon, alat)
    cx, cy = cx - scan.origin[0], cy - scan.origin[1]
    i0, j0 = int((cx - half - scan.x0) / rm.CELL), int((cy - half - scan.y0) / rm.CELL)
    n = int(2 * half / rm.CELL)
    cnt = scan.count.reshape(scan.ny, scan.nx)[j0:j0 + n, i0:i0 + n]
    inten = scan.isum.reshape(scan.ny, scan.nx)[j0:j0 + n, i0:i0 + n]
    with np.errstate(invalid="ignore", divide="ignore"):
        img = np.where(cnt > 0, inten / cnt, np.nan)
    # (holes of one or two cells between scan lines filled from their neighbours, so the ground reads as a surface)
    for _ in range(2):
        pad = np.pad(img, 1, constant_values=np.nan)
        stack = np.stack([pad[1 + dy:1 + dy + n, 1 + dx:1 + dx + n] for dy in (-1, 0, 1) for dx in (-1, 0, 1)])
        with np.errstate(invalid="ignore"), __import__("warnings").catch_warnings():
            __import__("warnings").simplefilter("ignore")
            fill = np.nanmean(stack, axis=0)
        img = np.where(np.isnan(img) & (np.isfinite(stack).sum(axis=0) >= 4), fill, img)

    def sc(xy):
        p = rm.to_scan(xy, lat, lon, kx, tr, scan.origin)
        return p[:, 0] - cx, p[:, 1] - cy

    fig, axes = plt.subplots(1, 2, figsize=(24, 12.6))
    titles = ("Today: the game's roads from the hand-drawn map", "Measured: the same roads after the scan moved and sized them")
    for ax, path, title, col in zip(axes, files[2:4], titles, ("#ff3030", "#20e020")):
        ax.imshow(img, origin="lower", extent=[-half, half, -half, half], cmap="gray", vmin=np.nanpercentile(img, 2), vmax=np.nanpercentile(img, 98))
        first = True
        for m in ms:
            nr = np.stack([m["scan_line"][:, 0] * 0, m["scan_line"][:, 0] * 0], axis=1)
            t = np.gradient(m["scan_line"], axis=0); t /= np.maximum(np.hypot(t[:, 0], t[:, 1]), 1e-9)[:, None]
            nr = np.stack([t[:, 1], -t[:, 0]], axis=1)
            for side in ("left", "right"):
                k = np.isfinite(m[side])
                p = m["scan_line"][k] + nr[k] * m[side][k, None]
                x, y = p[:, 0] - cx, p[:, 1] - cy
                ins = (abs(x) < half) & (abs(y) < half)
                if ins.any():
                    ax.plot(x[ins], y[ins], ".", color="yellow", ms=5, label="real road edges found in the scan (kerbs, walls)" if first else None)
                    first = False
        first = True
        for piece in json.load(open(path))["pieces"]:
            for r in piece["roads"]:
                xy = np.array([((p[1] - lon) * kx, (p[0] - lat) * 111320.0) for p in r["points"]])
                x, y = sc(xy)
                if not ((abs(x) < half + 20) & (abs(y) < half + 20)).any() or len(xy) < 2:
                    continue
                line, _, _ = road_align.resample(xy, 1.0)
                x, y = sc(line)
                p = np.stack([x, y], axis=1)
                t = np.gradient(p, axis=0); t /= np.maximum(np.hypot(t[:, 0], t[:, 1]), 1e-9)[:, None]
                nr = np.stack([t[:, 1], -t[:, 0]], axis=1)
                ls = ":" if r["tunnel"] else "-"
                for sgn in (-1, 1):
                    e = p + sgn * nr * r["half"]
                    ax.plot(e[:, 0], e[:, 1], color=col, lw=2.0, ls=ls, label="the game's road: its two edges (dotted: tunnel)" if first else None)
                    first = False
                ax.plot(x, y, color=col, lw=0.8, ls="--", alpha=0.8)
        ax.set_xlim(-half, half); ax.set_ylim(-half, half)
        ax.set_title(title, fontsize=17)
        ax.set_xlabel("metres")
        ax.legend(loc="upper right", fontsize=12, markerscale=2)
    fig.suptitle(f"Monaco at {alat:.5f}, {alon:.5f}: the LiDAR scan from above (asphalt dark, paving light, white = buildings and walls)", fontsize=16)
    plt.tight_layout()
    plt.savefig(opts["png"], dpi=70)
    print(f"wrote {opts['png']} at {alat:.5f},{alon:.5f}")


main(sys.argv[1:])
