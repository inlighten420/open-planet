"""The measured map: the map's roads moved onto the roads the scan shows, with their measured widths (docs/ROAD_MEASURED_PLAN.md).

Tools/road_measure.py finds each street's two edges in the scan. This turns them into corrections to the map itself:
- every road point (node) is moved sideways so its road runs down the middle between its edges;
- every road (way) gets its measured width.
Where the scan can't say (a tunnel, no kerbs, a square), the map is left as it is.

    python Tools/road_measured_map.py map.osm.pbf near.npz --around=lat,lon,km --out=measured.json [--png=overview.png --at=lat,lon --m=200]

measured.json: {"nodes": {id: [lat, lon]}, "widths": {way id: m}}. Tools/osmpbf_edit.py writes them into a copy of the map.
"""
import json
import math
import os
import sys
from collections import defaultdict

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import road_align  # noqa: E402
import road_measure as rm  # noqa: E402

STEP = rm.STEP
PARALLEL = 0.8  # the cosine between two roads' directions for them to share one band
FITS = (0.5, 1.75)  # the band is this road's own when its width is between these times the width its class and lanes give
SMOOTH_M = 8.0  # m either side: the middle is the median over this
BRIDGE_GAP = 40.0  # m without a measurement that is bridged between the measurements either side
MAX_MOVE = 4.0  # m: no point moves further
MIN_MOVE = 0.15  # m: smaller moves are left out
JUNCTION_CLEAR = 12.0  # m from a junction where a road's width is not measured (the mouth widens)
MIN_WIDTH_SAMPLES = 6  # cross-sections (12 m) a width needs
AGREE = 0.5  # m: a junction moves only when the move it gets is this close to what every street through it wants
STACK_REACH = 15.0  # m: a tunnel or bridge this near another on another level (in plan) is a knot of levels; it stays
FADE = 20.0  # m along a street over which its move fades out towards a point that stays


def rolling_median(v, w):
    out = np.full(len(v), np.nan)
    for i in range(len(v)):
        seg = v[max(0, i - w):i + w + 1]
        seg = seg[np.isfinite(seg)]
        if len(seg) >= max(2, w // 2):
            out[i] = np.median(seg)
    return out


def shares(ms):
    """Per street and cross-section: the part of the band between its edges that is this street's own. Another road running
    alongside inside the same band (the other half of a dual road with a painted median, a slip road with no kerb between) gets its
    part, each in proportion to the width its class and lanes give it. Sets m['mid'] (m across from the map's line) and m['own']
    (m wide), nan where there is no band"""
    cell = 8.0
    grid = defaultdict(list)
    for k, m in enumerate(ms):
        t = np.gradient(m["line"], axis=0)
        t /= np.maximum(np.hypot(t[:, 0], t[:, 1]), 1e-9)[:, None]
        m["tan"] = t
        for i, (x, y) in enumerate(m["line"]):
            if m["open"][i]:
                grid[(int(x // cell), int(y // cell))].append((k, i))
    for k, m in enumerate(ms):
        n = len(m["line"])
        m["mid"], m["own"] = np.full(n, np.nan), np.full(n, np.nan)
        for i in range(n):
            l, r = m["left"][i], m["right"][i]
            if not (np.isfinite(l) and np.isfinite(r)):
                continue
            p, t = m["line"][i], m["tan"][i]
            nr = np.array([t[1], -t[0]])
            beside = {}
            cx, cy = int(p[0] // cell), int(p[1] // cell)
            for gx in (cx - 2, cx - 1, cx, cx + 1, cx + 2):
                for gy in (cy - 2, cy - 1, cy, cy + 1, cy + 2):
                    for k2, i2 in grid.get((gx, gy), ()):
                        if k2 == k:
                            continue
                        d = ms[k2]["line"][i2] - p
                        al, ac = float(d @ t), float(d @ nr)
                        if abs(al) <= STEP * 0.75 and l < ac < r and abs(float(ms[k2]["tan"][i2] @ t)) > PARALLEL:
                            if k2 not in beside or abs(al) < beside[k2][0]:
                                beside[k2] = (abs(al), ac, ms[k2]["expect"])
            lanes = sorted([(0.0, m["expect"], True)] + [(ac, e, False) for _, ac, e in beside.values()])
            scale = (r - l) / sum(e for _, e, _ in lanes)
            at = l
            for ac, e, me in lanes:
                if me:
                    m["mid"][i], m["own"][i] = at + scale * e / 2, scale * e
                at += scale * e


def targets(m):
    """Where the street's line should be (m across from the map's line, per cross-section; 0 where the scan can't say) and its
    measured width (nan where it can't): down the middle of its own band where the band fits it, and only pushed inside the band
    where the band is much wider than the road (a square, a forecourt, a pit lane beside it)"""
    n = len(m["line"])
    e = m["expect"]
    want, width = np.full(n, np.nan), np.full(n, np.nan)
    have = np.isfinite(m["mid"])
    ratio = m["own"] / e
    fits = have & (ratio >= FITS[0]) & (ratio <= FITS[1])
    want[fits] = m["mid"][fits]
    width[fits] = m["own"][fits]
    wide = have & (ratio > FITS[1])
    lo, hi = m["mid"] - m["own"] / 2 + e / 2, m["mid"] + m["own"] / 2 - e / 2
    want[wide] = np.clip(0.0, lo[wide], hi[wide])
    narrow = have & (ratio < FITS[0])
    want[narrow] = m["mid"][narrow]
    w = int(round(SMOOTH_M / STEP))
    med = rolling_median(want, w)
    ok = np.isfinite(med)
    if not ok.any():
        return np.zeros(n), width
    idx = np.arange(n)
    near = np.abs(idx[:, None] - idx[ok][None, :]).min(axis=1) * STEP  # (m to the nearest measured cross-section)
    filled = np.interp(idx, idx[ok], med[ok])
    # (between two measurements at most BRIDGE_GAP apart the move carries across; past the last one it fades out over 20 m)
    gap = np.zeros(n)
    prev = -1
    for j in np.flatnonzero(ok):
        if prev >= 0:
            gap[prev:j + 1] = (j - prev) * STEP
        prev = j
    fade = np.where(gap > BRIDGE_GAP, np.clip(1.0 - near / 20.0, 0.0, 1.0), np.where(gap > 0, 1.0, np.clip(1.0 - near / 20.0, 0.0, 1.0)))
    out = filled * fade
    k = np.exp(-0.5 * (np.arange(-4, 5) / 2.0) ** 2)
    out = np.convolve(np.pad(out, 4, mode="edge"), k / k.sum(), mode="valid")
    return np.clip(out, -MAX_MOVE, MAX_MOVE), width


def held_points(pieces, use):
    """The road points the measuring never moves: every point of a bridge (laid from its ends by the levels template), every
    point where three roads or more meet on different levels (a knot of levels: the same), every point of a roundabout's ring
    (its template), and every junction a slip road or ramp meets at. A tunnel's points are not held: they follow its mouths
    (tunnel_moves)"""
    at = defaultdict(list)
    for p in pieces:
        for n in p["nodes"]:
            at[n].append(p["tags"])
    held = set()
    for n, ts in at.items():
        if any(t.get("bridge") or t.get("junction") in ("roundabout", "circular") for t in ts):
            held.add(n)
        elif use[n] >= 3 and len({level(t) for t in ts}) > 1:
            held.add(n)
        elif use[n] >= 3 and any(t["highway"].endswith("_link") for t in ts):
            held.add(n)
    return held


def level(t):
    try:
        return int(t.get("layer", "0"))
    except ValueError:
        return 0


def stacked(pieces):
    """The points of tunnels and bridges with another tunnel or bridge on another level within STACK_REACH m of them (one over
    the other, not meeting): a knot of levels, laid by its own template. Every point of such a piece stays where the map has it"""
    segs = []
    for k, p in enumerate(pieces):
        t = p["tags"]
        if rm.is_open(t) and not t.get("bridge"):
            continue
        for a, b in zip(p["xy"], p["xy"][1:]):
            segs.append((k, level(t), np.asarray(a, float), np.asarray(b, float)))
    cell = 20.0
    grid = defaultdict(list)
    for i, (k, lv, a, b) in enumerate(segs):
        lo, hi = np.minimum(a, b) - STACK_REACH, np.maximum(a, b) + STACK_REACH
        for gx in range(int(lo[0] // cell), int(hi[0] // cell) + 1):
            for gy in range(int(lo[1] // cell), int(hi[1] // cell) + 1):
                grid[(gx, gy)].append(i)
    out = set()
    for k, p in enumerate(pieces):
        t = p["tags"]
        if rm.is_open(t) and not t.get("bridge"):
            continue
        for n, q in zip(p["nodes"], p["xy"]):
            q = np.asarray(q, float)
            for i in grid.get((int(q[0] // cell), int(q[1] // cell)), ()):
                k2, lv, a, b = segs[i]
                if k2 == k or lv == level(t):
                    continue
                ab = b - a
                u = float(np.clip((q - a) @ ab / max(ab @ ab, 1e-9), 0.0, 1.0))
                if np.hypot(*(a + ab * u - q)) <= STACK_REACH:
                    out.update(p["nodes"])  # (the whole piece: its heights are solved with the knot)
                    break
    return out


def tunnel_moves(pieces, moves, held):
    """The moves of the points inside tunnels (and under buildings), from their mouths. The scan can't see in, but it sees both
    mouths: each mouth moved with the measured road outside it. Inside, each point takes a blend of the moves either side of it
    by distance along the tunnel (a tunnel between two mouths: in proportion along it; a junction inside, between the tunnels
    it joins), so the tunnel carries on straight out of each mouth with no step. A mouth or knot that stays, stays at 0 (the
    tunnel fades into it). Returns the inside points' moves and their tunnel pieces' mouths"""
    inside = set()
    on_open = set()
    for p in pieces:
        (on_open if rm.is_open(p["tags"]) else inside).update(p["nodes"])
    free = inside - on_open - held - stacked(pieces)  # (the points whose move is solved here)
    link = defaultdict(list)  # point -> [(neighbour, 1 / length)]
    for p in pieces:
        if rm.is_open(p["tags"]):
            continue
        for a, b, pa, pb in zip(p["nodes"], p["nodes"][1:], p["xy"], p["xy"][1:]):
            w = 1.0 / max(float(np.hypot(pb[0] - pa[0], pb[1] - pa[1])), 0.5)
            link[a].append((b, w))
            link[b].append((a, w))
    fixed = {n: moves.get(n, np.zeros(2)) for n in link if n not in free}
    v = {n: np.zeros(2) for n in free}
    # (each free point the weighted mean of its neighbours: along a tunnel that is the straight blend between its ends)
    for _ in range(3000):
        top = 0.0
        for n in free:
            tot, wsum = np.zeros(2), 0.0
            for m, w in link[n]:
                tot += w * (v[m] if m in v else fixed[m])
                wsum += w
            new = tot / wsum
            top = max(top, float(np.abs(new - v[n]).max()))
            v[n] = new
        if top < 1e-4:
            break
    return {n: x for n, x in v.items() if float(np.hypot(*x)) >= MIN_MOVE}, inside & on_open


def solve_point(cons):
    """One point's move from what each street through it wants (its sideways direction, how far), and how far the move is from
    the street that agrees least"""
    a = np.array([c[0] for c in cons])
    d = np.array([c[1] for c in cons])
    v = np.linalg.solve(a.T @ a + 0.05 * np.eye(2), a.T @ d)
    return v, float(np.abs(a @ v - d).max())


def build(pbf, npz, lat, lon, km, crs="EPSG:2154"):
    ms, pieces, use, kx, scan, tr = rm.run(pbf, npz, lat, lon, km, crs)
    shares(ms)
    held = held_points(pieces, use)
    by_way = defaultdict(list)
    streets = []
    for m in ms:
        s = m["stroke"]
        m["want"], m["width"] = targets(m)
        if s["tags"].get("junction") in ("roundabout", "circular"):
            continue
        m["nr"] = np.stack([m["tan"][:, 1], -m["tan"][:, 0]], axis=1)
        streets.append(m)
        junction = np.array([m["node_arc"][j] for j, nd in enumerate(s["nodes"]) if use[nd] >= 3] + [0.0, m["t"][-1]])
        clear = np.abs(m["t"][:, None] - junction[None, :]).min(axis=1) >= JUNCTION_CLEAR
        seg = np.clip(np.searchsorted(m["node_arc"], m["t"], side="right") - 1, 0, len(s["owner"]) - 1)
        for i in np.flatnonzero(clear & np.isfinite(m["width"])):
            by_way[pieces[s["owner"][min(seg[i] + 1, len(s["owner"]) - 1)]]["way"]].append(m["width"][i])

    def wants(m):
        out = []
        for node, arc in zip(m["stroke"]["nodes"], m["node_arc"]):
            i = min(max(int(round(arc / STEP)), 0), len(m["line"]) - 1)
            # (a tunnel's mouth sits between an open sample and a tunnel one: the open side speaks for it)
            if m["open"][max(i - 1, 0):i + 2].any():
                out.append((node, (m["nr"][i], float(np.interp(arc, m["t"], m["want"])))))
        return out

    # a junction moves only where its streets agree where it should go
    cons = defaultdict(list)
    for m in streets:
        for node, c in wants(m):
            cons[node].append(c)
    for node, c in cons.items():
        if use[node] >= 3 and node not in held and solve_point(c)[1] > AGREE:
            held.add(node)
    # every street's move fades out towards the points that stay, so it never kinks there (a tunnel's mouth isn't one: it moves,
    # and the tunnel follows it)
    cons = defaultdict(list)
    for m in streets:
        stay = np.array([arc for node, arc in zip(m["stroke"]["nodes"], m["node_arc"]) if node in held])
        if len(stay):
            m["want"] = m["want"] * np.clip(np.abs(m["t"][:, None] - stay[None, :]).min(axis=1) / FADE, 0.0, 1.0)
        for node, c in wants(m):
            cons[node].append(c)
    moves = {}
    for node, c in cons.items():
        if node in held:
            continue
        v, _ = solve_point(c)
        size = float(np.hypot(*v))
        if size > MAX_MOVE:
            v *= MAX_MOVE / size
        if size >= MIN_MOVE:
            moves[node] = v
    inner, mouths = tunnel_moves(pieces, moves, held)
    moves.update(inner)
    widths = {w: round(float(np.median(v)), 1) for w, v in by_way.items() if len(v) >= MIN_WIDTH_SAMPLES}
    widths.update(tunnel_widths(pieces, widths, mouths, stacked(pieces)))
    return ms, pieces, use, kx, scan, tr, moves, widths


def tunnel_widths(pieces, widths, mouths, knot):
    """A tunnel's width: the narrower of the roads measured at its two mouths (followed through the tunnel's points with two
    tunnel arms; a junction inside ends the run). A tunnel the map gives a width of its own keeps it, and so does one in a knot
    of levels (the knot's spacing is laid from the map's widths)"""
    tun = [p for p in pieces if not rm.is_open(p["tags"])]
    arms = defaultdict(list)
    for k, p in enumerate(tun):
        arms[p["nodes"][0]].append(k)
        arms[p["nodes"][-1]].append(k)
    outside = defaultdict(list)  # mouth -> measured widths of the open roads there
    for p in pieces:
        if rm.is_open(p["tags"]) and p["way"] in widths:
            for n in (p["nodes"][0], p["nodes"][-1]):
                if n in mouths:
                    outside[n].append(widths[p["way"]])
    out = {}
    for k, p in enumerate(tun):
        if "width" in p["tags"] or knot & set(p["nodes"]):
            continue
        ends = []
        for start in (p["nodes"][0], p["nodes"][-1]):
            prev, node = k, start
            for _ in range(200):
                if node in mouths or len(arms[node]) != 2:
                    break
                nxt = arms[node][0] if arms[node][1] == prev else arms[node][1]
                q = tun[nxt]
                node = q["nodes"][-1] if q["nodes"][0] == node else q["nodes"][0]
                prev = nxt
            if node in mouths and outside[node]:
                ends.append(min(outside[node]))
        if ends:
            out[p["way"]] = round(min(ends), 1)
    return out


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    lat, lon, km = (float(v) for v in opts["around"].split(","))
    ms, pieces, use, kx, scan, tr, moves, widths = build(files[0], files[1], lat, lon, km, opts.get("crs", "EPSG:2154"))
    rm.report(ms)
    size = np.array([np.hypot(*v) for v in moves.values()])
    road_nodes = {n for p in pieces for n in p["nodes"]}
    print(f"road points moved: {len(moves)} of {len(road_nodes)}; by: median {np.median(size):.2f} m, 95% {np.percentile(size, 95):.2f} m, over 2 m: {int((size > 2).sum())}")
    ways = {p["way"]: p["tags"] for p in pieces}
    given = np.array([rm.expected_width(ways[w]) for w in widths])
    got = np.array(list(widths.values()))
    print(f"roads given a measured width: {len(widths)} of {len(ways)}; measured median {np.median(got):.1f} m")
    nodes, _ = road_align.osmpbf.read(files[0]) if False else (None, None)
    out = {"nodes": {}, "widths": {str(w): v for w, v in widths.items()}}
    pos = {}
    for p in pieces:
        for nd, xy in zip(p["nodes"], p["xy"]):
            pos[nd] = xy
    for nd, v in moves.items():
        x, y = pos[nd][0] + v[0], pos[nd][1] + v[1]
        out["nodes"][str(nd)] = [round(lat + y / 111320.0, 7), round(lon + x / kx, 7)]
    if "out" in opts:
        json.dump(out, open(opts["out"], "w"))
        print(f"wrote {opts['out']}")
    if "png" in opts:
        picture(ms, pieces, moves, scan, tr, lat, lon, kx, opts)


def picture(ms, pieces, moves, scan, tr, lat, lon, kx, opts):
    """The scan from above round one spot (how brightly the ground reflects the laser: asphalt dark, paving light, white where no
    ground was seen: buildings, parked cars), with the map's roads, the edges found and the moved roads"""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    alat, alon = (float(v) for v in opts["at"].split(","))
    half = float(opts.get("m", 200)) / 2
    cx, cy = tr.transform(alon, alat)
    cx, cy = cx - scan.origin[0], cy - scan.origin[1]
    i0, j0 = int((cx - half - scan.x0) / rm.CELL), int((cy - half - scan.y0) / rm.CELL)
    n = int(2 * half / rm.CELL)
    cnt = scan.count.reshape(scan.ny, scan.nx)[j0:j0 + n, i0:i0 + n]
    inten = scan.isum.reshape(scan.ny, scan.nx)[j0:j0 + n, i0:i0 + n]
    with np.errstate(invalid="ignore", divide="ignore"):
        img = np.where(cnt > 0, inten / cnt, np.nan)
    f = max(1, n // 1600)
    if f > 1:
        img = img[:n // f * f, :n // f * f].reshape(n // f, f, n // f, f)
        with np.errstate(invalid="ignore"), __import__("warnings").catch_warnings():
            __import__("warnings").simplefilter("ignore")
            img = np.nanmean(img, axis=(1, 3))
    fig, ax = plt.subplots(figsize=(16, 16))
    ax.imshow(img, origin="lower", extent=[-half, half, -half, half], cmap="gray", vmin=np.nanpercentile(img, 2), vmax=np.nanpercentile(img, 98))

    def sc(xy):
        p = rm.to_scan(xy, lat, lon, kx, tr, scan.origin)
        return p[:, 0] - cx, p[:, 1] - cy

    first = True
    for p in pieces:
        xy = np.array(p["xy"], dtype=float)
        x, y = sc(xy)
        if not ((abs(x) < half) & (abs(y) < half)).any():
            continue
        under = not rm.is_open(p["tags"])
        ax.plot(x, y, color="red", lw=1.3, ls=":" if under else "-", label="the map's line (dotted: tunnel)" if first else None)
        new = np.array([xy[k] + moves.get(nd, 0.0) for k, nd in enumerate(p["nodes"])])
        x, y = sc(new)
        ax.plot(x, y, color="lime", lw=1.6, ls=":" if under else "-", label="moved onto the measured road" if first else None)
        first = False
    first = True
    for m in ms:
        nr = np.stack([m["tan"][:, 1], -m["tan"][:, 0]], axis=1)
        for side in ("left", "right"):
            k = np.isfinite(m[side])
            if not k.any():
                continue
            x, y = sc(m["line"][k] + nr[k] * m[side][k, None])
            inside = (abs(x) < half) & (abs(y) < half)
            if inside.any():
                ax.plot(x[inside], y[inside], ".", color="yellow", ms=2.5, label="road edges found in the scan" if first else None)
                first = False
    ax.set_xlim(-half, half)
    ax.set_ylim(-half, half)
    ax.set_xlabel("m")
    ax.set_title(opts.get("title", f"The scan from above at {alat:.4f}, {alon:.4f}"), fontsize=15)
    ax.legend(loc="upper right", fontsize=12, markerscale=4)
    plt.tight_layout()
    plt.savefig(opts["png"], dpi=75)
    print(f"wrote {opts['png']}")


if __name__ == "__main__":
    main(sys.argv[1:])
