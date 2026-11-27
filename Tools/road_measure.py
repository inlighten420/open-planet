"""The measured road: where the asphalt really is under each mapped road, from a LiDAR scan (docs/ROAD_MEASURED_PLAN.md).

The map's line is a sketch. The scan shows the road itself: ground points whose laser return is dark (asphalt) in an unbroken band
along the street. For every street, every 2 m, a cross-section of the scan is read (ACROSS m either side of the map's line) and the
asphalt band round the line is found: its two edges. From them, the road's measured centre and width.

    python Tools/road_measure_cloud.py map.osm.pbf --around=lat,lon,km --out=near.npz cloud.laz ...     (once)
    python Tools/road_measure.py map.osm.pbf near.npz --around=lat,lon,km [--out=measured.json] [--strip="street name" --png=out.png]
"""
import json
import math
import os
import sys

import numpy as np
from pyproj import Transformer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import road_align  # noqa: E402

CELL = 0.25  # m: the grid the scan is laid on
STEP = 2.0  # m between cross-sections
ACROSS = 12.0  # m either side of the map's line
ALONG = 2.0  # m either side of a cross-section that it reads
WINDOW = 30.0  # m along the street either side that the dark/light split is judged over
MIN_POINTS = 2  # ground points in a cross-section bin for it to count
MIN_BAND = 2.2  # m: narrower is not a road
CLEAR = 0.75  # m: an edge is at least this far from the map's line
KERB_FROM, KERB_FULL = 0.04, 0.10  # m of rise over 0.5 m across: where an edge starts to count, and counts in full
GONE_SCORE = 0.5  # the ground stopping, against a full kerb
MOVE = 0.15  # the cost of the edge moving one bin (0.25 m) between cross-sections
NEARER = 0.02  # per m: of equal edges, the one nearest the road's middle
SURE_OVER, SURE = 10.0, 0.35  # an edge counts where its score, averaged this many m either side, is over this
TIGHT = 25.0  # m: a bend of a smaller radius is not measured
GROUND = (2, 17)


class Scan:
    """The cloud on a grid: ground points per cell, their mean intensity and height"""

    def __init__(self, path):
        d = np.load(path)
        self.origin = d["origin"]
        x, y, c = d["x"], d["y"], d["c"]
        g = np.isin(c, GROUND)
        x, y, z, it = x[g], y[g], d["z"][g], d["i"][g].astype(np.float32)
        self.x0, self.y0 = float(x.min()), float(y.min())
        self.nx, self.ny = int((x.max() - self.x0) / CELL) + 2, int((y.max() - self.y0) / CELL) + 2
        idx = ((y - self.y0) / CELL).astype(np.int64) * self.nx + ((x - self.x0) / CELL).astype(np.int64)
        n = self.nx * self.ny
        self.count = np.bincount(idx, minlength=n).astype(np.float32)
        self.isum = np.bincount(idx, weights=it, minlength=n).astype(np.float32)
        self.zsum = np.bincount(idx, weights=z, minlength=n).astype(np.float32)

    def cells(self, x, y):
        i, j = ((x - self.x0) / CELL).astype(np.int64), ((y - self.y0) / CELL).astype(np.int64)
        ok = (i >= 0) & (i < self.nx) & (j >= 0) & (j < self.ny)
        return np.where(ok, j * self.nx + i, 0), ok

    def sections(self, line):
        """Cross-sections of the scan along a line (N x 2, scan coordinates): per sample and per across-bin, the ground points,
        their mean intensity and height (nan where none). Across runs from -ACROSS (left of the line's direction) to +ACROSS"""
        t = np.gradient(line, axis=0)
        t /= np.maximum(np.hypot(t[:, 0], t[:, 1]), 1e-9)[:, None]
        nrm = np.stack([t[:, 1], -t[:, 0]], axis=1)  # (to the right of the direction of travel)
        b = np.arange(-ACROSS, ACROSS + 1e-6, CELL)
        a = np.arange(-ALONG, ALONG + 1e-6, CELL * 2)
        cnt = np.zeros((len(line), len(b)), dtype=np.float32)
        isum = np.zeros_like(cnt)
        steps = []
        for da in a:
            px = line[:, None, 0] + t[:, None, 0] * da + nrm[:, None, 0] * b[None, :]
            py = line[:, None, 1] + t[:, None, 1] * da + nrm[:, None, 1] * b[None, :]
            k, ok = self.cells(px, py)
            c = self.count[k] * ok
            cnt += c
            isum += self.isum[k] * ok
            with np.errstate(invalid="ignore", divide="ignore"):
                z = np.where(c > 0, self.zsum[k] / c, np.nan)
            steps.append(z[:, 2:] - z[:, :-2])  # (over two bins, 0.5 m: a kerb's face is rarely one clean bin)
        with np.errstate(invalid="ignore", divide="ignore"), __import__("warnings").catch_warnings():
            __import__("warnings").simplefilter("ignore")
            step = np.full(cnt.shape, np.nan, dtype=np.float32)
            step[:, 1:-1] = np.nanmedian(np.stack(steps), axis=0)
            return b, cnt, np.where(cnt > 0, isum / cnt, np.nan), step


def track(score, bins, inner):
    """The path along the street (one bin per cross-section) that collects the most edge score, moving at most 2 bins a
    cross-section and paying for each move; of equal edges, the one nearest the road's middle. Returns the bin per section
    and the score it found there"""
    n, m = score.shape
    prior = -NEARER * np.abs(bins - inner)
    best = np.zeros((n, m))
    back = np.zeros((n, m), dtype=np.int8)
    best[0] = score[0] + prior
    for i in range(1, n):
        cand = np.full((5, m), -np.inf)
        for k, d in enumerate((-2, -1, 0, 1, 2)):
            src = best[i - 1] - MOVE * abs(d)
            if d < 0:
                cand[k, :d] = src[-d:]
            elif d > 0:
                cand[k, d:] = src[:-d]
            else:
                cand[k] = src
        back[i] = np.argmax(cand, axis=0)
        best[i] = cand[back[i], np.arange(m)] + score[i] + prior
    path = np.zeros(n, dtype=np.int64)
    path[-1] = int(np.argmax(best[-1]))
    for i in range(n - 1, 0, -1):
        path[i - 1] = path[i] - (back[i, path[i]] - 2)
    return path, score[np.arange(n), path]


def measure(scan, line):
    """Along a line: the road's two edges at each sample (nan where the scan can't say). An edge is where the ground steps up
    going outward (a kerb, a wall's foot) or stops (a building, a parapet, parked cars), followed along the street"""
    b, cnt, inten, step = scan.sections(line)
    n = len(line)
    have = cnt >= MIN_POINTS
    out = {"b": b, "inten": inten, "cnt": cnt, "step": step}
    w = max(1, int(round(SURE_OVER / STEP)))
    kernel = np.ones(2 * w + 1) / (2 * w + 1)
    for side, sign in (("left", -1.0), ("right", 1.0)):
        rise = np.nan_to_num(sign * step, nan=0.0)  # (up, going outward)
        score = np.clip((rise - KERB_FROM) / (KERB_FULL - KERB_FROM), 0.0, 1.0)
        # (where the ground stops: the first bin without ground next to one with)
        inward = np.roll(have, int(sign), axis=1)
        score = np.maximum(score, GONE_SCORE * (~have & inward))
        cols = np.flatnonzero(sign * b >= CLEAR)
        path, found = track(score[:, cols], b[cols], sign * CLEAR)
        sure = np.convolve(np.pad(found, w, mode="edge"), kernel, mode="valid")
        edge = b[cols][path].astype(float)
        edge[sure < SURE] = np.nan
        out[side] = edge
    bad = out["right"] - out["left"] < MIN_BAND
    out["left"][bad] = np.nan
    out["right"][bad] = np.nan
    return out


def to_scan(xy, lat, lon, kx, tr, origin):
    xy = np.asarray(xy, dtype=float)
    X, Y = tr.transform(lon + xy[:, 0] / kx, lat + xy[:, 1] / 111320.0)
    return np.stack([np.asarray(X) - origin[0], np.asarray(Y) - origin[1]], axis=1)


def is_open(tags):
    return not tags.get("tunnel") and tags.get("covered") != "yes"


def expected_width(tags):
    try:
        return float(tags["width"])
    except (KeyError, ValueError):
        pass
    half = road_align.HALF_WIDTH.get(tags["highway"].replace("_link", ""), 3.0)
    try:
        return max(float(tags["lanes"]) * 3.0, 3.0)
    except (KeyError, ValueError):
        return half * 2 if tags.get("oneway") != "yes" else max(half, 3.0)


def run(pbf, npz, lat, lon, km, crs="EPSG:2154"):
    pieces, use, kx = road_align.read(pbf, lat, lon, km)
    st = road_align.strokes(pieces)
    scan = Scan(npz)
    tr = Transformer.from_crs("EPSG:4326", crs, always_xy=True)
    print(f"{len(pieces)} pieces, {len(st)} streets; scan grid {scan.nx} x {scan.ny}")
    out = []
    for s in st:
        line, t, arc = road_align.resample(s["xy"], STEP)
        if len(line) < 4:
            continue
        # (open to the sky, cross-section by cross-section: a street's pieces can be tunnels part of the way)
        seg = np.clip(np.searchsorted(arc, t, side="right") - 1, 0, len(s["owner"]) - 2)
        open_ = np.array([is_open(pieces[s["owner"][k + 1]]["tags"]) for k in seg])
        if not open_.any():
            continue
        # (and not on a tight bend: a cross-section reaches ACROSS m either side, so inside a bend tighter than about twice that
        # it reads the bend's other arm, not this road's edges)
        turn = np.abs(road_align.turning(road_align.smooth(line, 2.0)))
        tight = np.convolve(np.pad(turn > 1.0 / TIGHT, 3), np.ones(7), mode="valid") > 0
        sl = to_scan(line, lat, lon, kx, tr, scan.origin)
        m = measure(scan, sl)
        m["left"][~open_ | tight] = np.nan
        m["right"][~open_ | tight] = np.nan
        m.update(stroke=s, line=line, scan_line=sl, expect=expected_width(s["tags"]), open=open_, t=t, node_arc=arc)
        out.append(m)
    return out, pieces, use, kx, scan, tr


def game_roads(path, scan, lat, lon, kx, tr):
    """The game's own roads (a --dumproads file) measured the same way: its line and its width against the scan's edges"""
    out = []
    for piece in json.load(open(path))["pieces"]:
        for r in piece["roads"]:
            if r["tunnel"] or len(r["points"]) < 2:
                continue
            xy = np.array([((p[1] - lon) * kx, (p[0] - lat) * 111320.0) for p in r["points"]])
            line, _, _ = road_align.resample(xy, STEP)
            if len(line) < 4:
                continue
            m = measure(scan, to_scan(line, lat, lon, kx, tr, scan.origin))
            m.update(stroke={"tags": {"highway": r["highway"], "name": r["name"]}}, line=line, expect=2.0 * r["half"])
            out.append(m)
    # the game's road surface (its line, its half width either side) against the edges, and against the bare scan
    over, spare, off, n = [], [], 0, 0
    for m in out:
        half = m["expect"] / 2
        k = np.isfinite(m["left"]) & np.isfinite(m["right"])
        over.append(np.maximum(0, half - m["right"][k]) + np.maximum(0, half + m["left"][k]))
        spare.append(np.maximum(0, m["right"][k] - half) + np.maximum(0, -m["left"][k] - half))
        on = np.abs(m["b"]) <= half
        off += int((m["cnt"][:, on] < MIN_POINTS).sum())
        n += int(on.sum()) * len(m["line"])
    over, spare = np.concatenate(over), np.concatenate(spare)
    print(f"the game's road surface past the real edges (kerb, wall): over 0.5 m on {100 * (over > 0.5).mean():.0f}% of the measured length, "
          f"over 1.5 m on {100 * (over > 1.5).mean():.0f}%; mean {over.mean():.2f} m")
    print(f"real road left unfilled between the edges: over 1 m on {100 * (spare > 1.0).mean():.0f}%, mean {spare.mean():.2f} m")
    print(f"the game's road surface where the scan saw no ground (a building, a wall, parked cars, trees): {100 * off / max(n, 1):.1f}%")
    return out


def report(out):
    tot = sum(int(m["open"].sum()) if "open" in m else len(m["left"]) for m in out)
    both = [np.isfinite(m["left"]) & np.isfinite(m["right"]) for m in out]
    one = sum(int((np.isfinite(m["left"]) ^ np.isfinite(m["right"])).sum()) for m in out)
    got = sum(int(k.sum()) for k in both)
    print(f"open streets {len(out)}: {tot * STEP / 1000:.1f} km; both edges found on {100 * got / max(tot, 1):.0f}%, one edge on {100 * one / max(tot, 1):.0f}%")
    c = np.concatenate([(m["left"] + m["right"])[k] / 2 for m, k in zip(out, both)])
    wd = np.concatenate([(m["right"] - m["left"])[k] for m, k in zip(out, both)])
    ex = np.concatenate([np.full(int(k.sum()), m["expect"]) for m, k in zip(out, both)])
    print(f"map's line from the middle between the edges: median {np.median(abs(c)):.2f} m, 75% {np.percentile(abs(c), 75):.2f}, 95% {np.percentile(abs(c), 95):.2f} m")
    print(f"width between the edges: median {np.median(wd):.1f} m (5% {np.percentile(wd, 5):.1f}, 95% {np.percentile(wd, 95):.1f}); "
          f"given: median {np.median(ex):.1f} m; measured minus given: median {np.median(wd - ex):+.1f} m, "
          f"25% {np.percentile(wd - ex, 25):+.1f}, 75% {np.percentile(wd - ex, 75):+.1f}")


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    lat, lon, km = (float(v) for v in opts["around"].split(","))
    out, pieces, use, kx, scan, tr = run(files[0], files[1], lat, lon, km, opts.get("crs", "EPSG:2154"))
    report(out)
    if "game" in opts:
        print("the game's roads (" + os.path.basename(opts["game"]) + "):")
        report(game_roads(opts["game"], scan, lat, lon, kx, tr))
    if "strip" in opts:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        ms = [m for m in out if (m["stroke"]["tags"].get("name") or "") == opts["strip"]]
        ms.sort(key=lambda m: -len(m["line"]))
        rows = min(3, len(ms))
        fig, axes = plt.subplots(rows, 1, figsize=(22, 4 * rows), squeeze=False)
        for ax, m in zip(axes[:, 0], ms):
            n = len(m["line"])
            img = m["inten"].T
            ax.imshow(img, origin="lower", aspect="auto", extent=[0, n * STEP, -ACROSS, ACROSS], cmap="gray",
                      vmin=np.nanpercentile(img, 2), vmax=np.nanpercentile(img, 98))
            s_ = np.arange(n) * STEP
            ax.axhline(0, color="red", lw=1, label="the map's line")
            ax.plot(s_, m["left"], color="lime", lw=1, label="road edges found")
            ax.plot(s_, m["right"], color="lime", lw=1)
            ax.set_ylabel("m across")
            ax.set_title(f"{opts['strip']} straightened out: {n * STEP:.0f} m, {m['stroke']['tags']['highway']}, "
                         f"expected {m['expect']:.1f} m wide, split quality {np.median(m['quality']):.2f}")
            ax.legend(loc="upper right")
        plt.tight_layout()
        plt.savefig(opts["png"], dpi=70)


if __name__ == "__main__":
    main(sys.argv[1:])
