"""Roads as designed alignments, the line (docs/ROAD_ALIGNMENT_PLAN.md): a prototype.

An OpenStreetMap road is a sketch of a designed road: points traced from a photo, with a corner at every point. This fits
each street with the road it was sketched from: the smoothest line (its turning changes as little as it can) that stays
within a corridor round the map's line and never turns tighter than a car can. The smoothest such line is made of
straights, arcs and clothoids by itself (the turning profile comes out in straight pieces between the places where a
limit holds). Then it measures both, the map's line and the fitted one: how far apart, the tightest radius, how fast the
turning changes (a corner is a jump in it).

    python Tools/road_align.py map.osm.pbf --around=lat,lon,km [--compare=roads.json] [--plot=out.png --street="name"]

The fit, per street: the line is the map's line smoothed (the reference), moved sideways by d at every sample. The turning
there is the reference's own plus d's second difference, so it is linear in d; the fit is a small quadratic problem (the
smoothest turning, near the middle of the corridor) under bounds (the corridor, the tightest turn, the junctions), solved
by ADMM as the game's stacks are. Twice: the second time round the first fit, so the turning is right, not just linearised.
"""

import json
import math
import os
import sys
from collections import defaultdict

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import osmpbf  # noqa: E402

CAR_ROADS = {"motorway", "trunk", "primary", "secondary", "tertiary", "unclassified", "residential", "living_street",
             "service", "road", "motorway_link", "trunk_link", "primary_link", "secondary_link", "tertiary_link"}
STEP = 2.0  # m between samples along a street
CORRIDOR = (1.5, 4.0)  # m either side of the map's line, at least / at most (the road's half-width between: its real centre
# line can be anywhere on the carriageway; a road is widened on its tightest bends); a pull keeps it near the map's line
MIDDLE_PULL = 1.0e-3  # how hard (against how smooth): enough that it leaves the map's line only where its turning has to
JUNCTION_HOLD = 0.5  # m a junction may move from where the map has it
MIN_RADIUS = 6.0  # m: the tightest a car turns (its centre line)
STRAIGHT_ON = 35.0  # degrees: a road carries on through a junction when it bends less than this there
HAIRPIN = 170.0  # degrees: or more, up to this, when it is the road's only way on there
HALF_WIDTH = {"motorway": 5.5, "trunk": 5.0, "primary": 4.5, "secondary": 4.0, "tertiary": 3.5, "residential": 3.0,
              "unclassified": 3.0, "living_street": 2.5, "service": 2.0, "road": 3.0}


# --- reading the map: car roads, cut at junctions, joined into streets ---

def read(path, lat, lon, km):
    nodes, ways = osmpbf.read(path)
    kx = 111320.0 * math.cos(math.radians(lat))
    half = km * 500.0

    def xy(n):
        a, b = nodes[n]
        return ((b - lon) * kx, (a - lat) * 111320.0)

    roads = []
    for wid, (tags, refs) in ways.items():
        h = tags.get("highway")
        if h not in CAR_ROADS or tags.get("area") == "yes":
            continue
        refs = [n for n in refs if n in nodes]
        if len(refs) < 2:
            continue
        pts = [xy(n) for n in refs]
        if not any(abs(x) < half and abs(y) < half for x, y in pts):
            continue
        roads.append({"way": wid, "tags": tags, "nodes": refs, "xy": pts})
    use = defaultdict(int)  # (the arms at a node: two for a road passing through, one for a road ending there)
    for r in roads:
        for i, n in enumerate(r["nodes"]):
            use[n] += 1 if i in (0, len(r["nodes"]) - 1) else 2
    # pieces between junctions
    pieces = []
    for r in roads:
        start = 0
        for i in range(1, len(r["nodes"])):
            if use[r["nodes"][i]] >= 3 or i == len(r["nodes"]) - 1:
                pieces.append({"way": r["way"], "tags": r["tags"], "nodes": r["nodes"][start:i + 1], "xy": r["xy"][start:i + 1]})
                start = i
    return pieces, use, kx


def heading(a, b):
    return math.atan2(b[1] - a[1], b[0] - a[0])


def away(xy, end, reach=10.0):
    """The heading leaving a piece's end (0 its first point, 1 its last), over its first `reach` m"""
    pts = xy if end == 0 else xy[::-1]
    d = 0.0
    for k in range(1, len(pts)):
        d += math.hypot(pts[k][0] - pts[k - 1][0], pts[k][1] - pts[k - 1][1])
        if d >= reach:
            break
    return heading(pts[0], pts[k])


def strokes(pieces):
    """Pieces joined through junctions where the same road carries on nearly straight (the pair that bends least first)"""
    at = defaultdict(list)
    for i, p in enumerate(pieces):
        at[p["nodes"][0]].append((i, 0))
        at[p["nodes"][-1]].append((i, 1))
    link = {}  # (piece, end) -> (piece, end)

    def name(p):
        return p["tags"].get("name") or p["tags"].get("ref") or ("~" + p["tags"]["highway"])

    for node, ends in at.items():
        cands = []
        for a in range(len(ends)):
            for b in range(a + 1, len(ends)):
                (i, ei), (j, ej) = ends[a], ends[b]
                if i == j or name(pieces[i]) != name(pieces[j]):
                    continue
                hin = away(pieces[i]["xy"], ei) + math.pi  # (towards the node)
                hout = away(pieces[j]["xy"], ej)
                bend = abs((hout - hin + math.pi) % (2 * math.pi) - math.pi)
                cands.append((bend, ends[a], ends[b]))
        # the straightest pairs first; then a road's only continuation of itself, however sharply it bends there (a hairpin
        # with a side road at its apex is still one street)
        for bend, x, y in sorted(cands):
            if math.degrees(bend) < STRAIGHT_ON and x not in link and y not in link:
                link[x], link[y] = y, x
        for bend, x, y in sorted(cands):
            if x in link or y in link or math.degrees(bend) > HAIRPIN:
                continue
            if sum(1 for c in cands if (x in c[1:] or y in c[1:]) and c[1] not in link and c[2] not in link) == 1:
                link[x], link[y] = y, x
    seen, out = set(), []
    for i in range(len(pieces)):
        if i in seen:
            continue
        # walk back to a start, then forward
        cur, end = i, 0
        guard = 0
        while (cur, end) in link and guard < len(pieces):
            nxt, ne = link[(cur, end)]
            if nxt == i:
                break
            cur, end = nxt, 1 - ne
            guard += 1
        start_piece, start_end = cur, end  # the stroke starts at this piece's `end`
        chain, cur, enter = [], start_piece, start_end
        while True:
            seen.add(cur)
            chain.append((cur, enter == 1))  # (reversed when it is entered at its last point)
            out_end = 1 - enter
            if (cur, out_end) not in link:
                break
            nxt, ne = link[(cur, out_end)]
            if nxt in seen:
                break
            cur, enter = nxt, ne
        xy, nodes, owner = [], [], []
        for k, (pi, rev) in enumerate(chain):
            p = pieces[pi]
            pxy, pn = (p["xy"][::-1], p["nodes"][::-1]) if rev else (p["xy"], p["nodes"])
            if k:
                pxy, pn = pxy[1:], pn[1:]
            xy += pxy
            nodes += pn
            owner += [pi] * len(pn)
        out.append({"pieces": [c[0] for c in chain], "tags": pieces[chain[0][0]]["tags"], "xy": np.array(xy), "nodes": nodes,
                    "owner": owner})
    return out


# --- geometry along a line ---

def resample(xy, step):
    seg = np.hypot(*np.diff(xy, axis=0).T)
    s = np.concatenate([[0.0], np.cumsum(seg)])
    n = max(2, int(round(s[-1] / step)) + 1)
    t = np.linspace(0.0, s[-1], n)
    return np.stack([np.interp(t, s, xy[:, 0]), np.interp(t, s, xy[:, 1])], axis=1), t, s


def smooth(xy, sigma_pts):
    if sigma_pts <= 0 or len(xy) < 5:
        return xy.copy()
    k = min(int(3 * sigma_pts) + 1, len(xy) - 2)
    w = np.exp(-0.5 * (np.arange(-k, k + 1) / sigma_pts) ** 2)
    pad = np.concatenate([2 * xy[:1] - xy[k:0:-1], xy, 2 * xy[-1:] - xy[-2:-k - 2:-1]])
    out = np.stack([np.convolve(pad[:, c], w / w.sum(), mode="valid") for c in range(2)], axis=1)
    out[0], out[-1] = xy[0], xy[-1]
    return out


def normals(xy):
    t = np.gradient(xy, axis=0)
    t /= np.maximum(np.hypot(t[:, 0], t[:, 1]), 1e-9)[:, None]
    return np.stack([-t[:, 1], t[:, 0]], axis=1)


def turning(xy):
    """The signed turning (1/m) at every inner point of a line (left positive), 0 at the ends"""
    d = np.diff(xy, axis=0)
    h = np.arctan2(d[:, 1], d[:, 0])
    a = (np.diff(h) + np.pi) % (2 * np.pi) - np.pi
    ds = 0.5 * (np.hypot(*d[:-1].T) + np.hypot(*d[1:].T))
    return np.concatenate([[0.0], a / np.maximum(ds, 1e-9), [0.0]])


def offset_to(line, p, n, reach=15.0):
    """Where the line crosses the normal through p (signed distance along n), the nearest crossing within reach; else the
    line's nearest point, along n (a guide cutting inside a hairpin can pass the map's line without its normal meeting it)"""
    best = None
    a, b = line[:-1], line[1:]
    e = b - a
    # p + t n = a + u e
    den = n[0] * e[:, 1] - n[1] * e[:, 0]
    ok = np.abs(den) > 1e-12
    r = a - p
    t = np.where(ok, (r[:, 0] * e[:, 1] - r[:, 1] * e[:, 0]) / np.where(ok, den, 1), np.inf)
    u = np.where(ok, (r[:, 0] * n[1] - r[:, 1] * n[0]) / np.where(ok, den, 1), -1)
    hit = ok & (u >= -1e-9) & (u <= 1 + 1e-9) & (np.abs(t) <= reach)
    if hit.any():
        best = t[hit][np.argmin(np.abs(t[hit]))]
    else:
        l2 = np.maximum((e ** 2).sum(1), 1e-12)
        w = np.clip(((p - a) * e).sum(1) / l2, 0, 1)
        q = a + e * w[:, None]
        best = float(np.dot(q[np.argmin(((q - p) ** 2).sum(1))] - p, n))
    return best


def distance_to(line, pts):
    a, b = line[:-1], line[1:]
    e = b - a
    l2 = np.maximum((e ** 2).sum(1), 1e-12)
    out = np.empty(len(pts))
    for i, p in enumerate(pts):
        u = np.clip(((p - a) * e).sum(1) / l2, 0, 1)
        out[i] = np.sqrt((((a + e * u[:, None]) - p) ** 2).sum(1)).min()
    return out


# --- the fit: a small quadratic problem under bounds, by ADMM ---

def admm(P, q, A, l, u, rho_eq_rows, iters=4000, rho=1.0, sigma=1e-6, alpha=1.6, tol=1e-5):
    """min 1/2 x'Px + q'x with l <= Ax <= u (OSQP's iteration, a dense solve: a street is a few hundred samples)"""
    n = P.shape[0]
    R = np.full(A.shape[0], rho)
    R[rho_eq_rows] = rho * 1e3
    M = np.linalg.inv(P + sigma * np.eye(n) + A.T @ (R[:, None] * A))
    x = np.zeros(n)
    z = np.clip(A @ x, l, u)
    y = np.zeros(A.shape[0])
    for it in range(iters):
        xt = M @ (sigma * x - q + A.T @ (R * z - y))
        zt = A @ xt
        x = alpha * xt + (1 - alpha) * x
        zr = alpha * zt + (1 - alpha) * z
        zn = np.clip(zr + y / R, l, u)
        y = y + R * (zr - zn)
        prim = np.abs(A @ x - zn).max()
        dual = np.abs(R * (zn - z)).max() if it else np.inf
        z = zn
        if prim < tol * 10 and dual < tol * 10:
            break
    return x, it, prim


def fit(stroke, junction_ids, rounds=40, move=0.5):
    """The smoothest line (its turning changes as little as it can, a pull to the map's line) within the corridor round the
    map's line, through its junctions, never turning tighter than MIN_RADIUS. Each round moves the line sideways by at most
    `move` (m) and measures its turning afresh: the turning is linear in a small sideways move, so a few dozen small rounds
    walk to the answer where one big one breaks down on a hairpin (the offset lines of a tight bend fold)."""
    sketch = stroke["xy"]
    half = HALF_WIDTH.get(stroke["tags"]["highway"].replace("_link", ""), 3.0)
    corridor = float(np.clip(half, *CORRIDOR))
    line, t, s = resample(sketch, STEP)
    if len(line) < 5:
        return {"line": line, "corridor": corridor, "short": True}
    line = smooth(line, 3.0)
    seg = np.hypot(*np.diff(sketch, axis=0).T)
    sv = np.concatenate([[0.0], np.cumsum(seg)])
    held = [(sv[k] / sv[-1], sketch[k]) for k, node in enumerate(stroke["nodes"])
            if node in junction_ids or k in (0, len(stroke["nodes"]) - 1)]
    held_nodes = [node for k, node in enumerate(stroke["nodes"]) if node in junction_ids or k in (0, len(stroke["nodes"]) - 1)]
    held_frac = [sv[k] / sv[-1] for k, node in enumerate(stroke["nodes"])]
    kmax = 1.0 / MIN_RADIUS
    iters, prim = 0, 0.0
    for r in range(rounds):
        n = len(line)
        nor = normals(line)
        h = float(np.mean(np.hypot(*np.diff(line, axis=0).T)))
        kref = turning(line)
        c = np.array([offset_to(sketch, line[i], nor[i]) for i in range(n)])  # (the map's line, along each normal)
        lo, hi = c - corridor, c + corridor
        last = 0
        for frac, p in held:
            guess = int(round(frac * (n - 1)))
            a_i, b_i = max(last, guess - 15), min(n - 1, guess + 15)
            j = a_i + int(np.argmin(((line[a_i:b_i + 1] - p) ** 2).sum(1))) if a_i <= b_i else min(max(last, guess), n - 1)
            j = 0 if frac <= 0.0 else n - 1 if frac >= 1.0 else j
            cj = float(np.dot(p - line[j], nor[j]))
            lo[j], hi[j] = cj - JUNCTION_HOLD, cj + JUNCTION_HOLD
            last = j
        # (this round's move: within the corridor and at most `move`)
        lo, hi = np.maximum(lo, -move), np.minimum(hi, move)
        bad = lo > hi
        lo[bad] = hi[bad] = np.clip(0.5 * (lo[bad] + hi[bad]), -move, move)
        K = np.zeros((n, n))
        for i in range(1, n - 1):
            K[i, i - 1] = K[i, i + 1] = 1.0 / h ** 2
            K[i, i] = -2.0 / h ** 2 + kref[i] ** 2
        D = (K[2:-1] - K[1:-2]) / h
        dk = np.diff(kref)[1:-1] / h  # (the change of turning now, inner points)
        P = (D.T @ D) * h + MIDDLE_PULL * np.eye(n)
        q = (D.T @ dk) * h - MIDDLE_PULL * c
        A = np.vstack([np.eye(n), K[1:-1]])
        l = np.concatenate([lo, -kmax - kref[1:-1]])
        u = np.concatenate([hi, kmax - kref[1:-1]])
        x, iters, prim = admm(P, q, A, l, u, [], rho=1.0, iters=1500)
        line = line + nor * x[:, None]
        line, _, _ = resample(line, STEP)
        if np.abs(x).max() < 0.005:
            break
    # (where each junction is on the final line, and how far along each of the map's points is: for the heights)
    n = len(line)
    junction_at, last = {}, 0
    for (frac, p), node in zip(held, held_nodes):
        guess = int(round(frac * (n - 1)))
        a_i, b_i = max(last, guess - 15), min(n - 1, guess + 15)
        j = a_i + int(np.argmin(((line[a_i:b_i + 1] - p) ** 2).sum(1))) if a_i <= b_i else min(max(last, guess), n - 1)
        j = 0 if frac <= 0.0 else n - 1 if frac >= 1.0 else j
        junction_at[node] = j
        last = j
    return {"line": line, "corridor": corridor, "iters": iters, "residual": prim, "rounds": r + 1, "junction_at": junction_at,
            "vertex_frac": held_frac}


# --- the heights: a grade profile along each fitted line, the biggest streets first ---

RANK = {"motorway": 0, "trunk": 1, "primary": 2, "secondary": 3, "tertiary": 4, "unclassified": 5, "residential": 5,
        "road": 5, "living_street": 6, "service": 7}
MAX_GRADE = 0.30  # the steepest a car climbs (rise over run)
SPEED = {"motorway": 120, "trunk": 90, "primary": 50, "secondary": 50, "tertiary": 50, "unclassified": 50, "residential": 40,
         "road": 40, "living_street": 20, "service": 20}  # km/h a road is designed for, where the map gives no limit
SIDE_FRICTION = 0.25  # e + f: how hard a car may corner at its design speed (v^2 = R g (e + f): a 6 m hairpin is ~14 km/h)
SMOOTH_Z = float(os.environ.get("ALIGN_SMOOTH_Z", 2000.0))  # how smooth the grade against how close to the ground
ROBUST = 0.3  # m: ground further off the line than this counts for less (a wall's top, a roof, a car)
JUNCTION_Z = 0.02  # m a street may leave a junction's height laid by a bigger street


def sample_tags(stroke, fitted, pieces):
    """The tags of the map's piece under every sample of the fitted line (by how far along it is)"""
    n = len(fitted["line"])
    frac = np.array(fitted["vertex_frac"])
    owner = stroke["owner"]
    out = []
    for i in range(n):
        f = i / max(n - 1, 1)
        k = min(int(np.searchsorted(frac, f, side="right")) - 1, len(owner) - 1)
        out.append(pieces[owner[max(k, 0)]]["tags"])
    return out


def ground(line, cloud, to_ll, to_crs, near=None, across=None):
    """The LiDAR ground under every point (the level nearest `near` where there are several), nan where there is none; with
    `across` (m), the road's surface there: a plane through the ground across the carriageway at that level, so a line off
    the road's middle doesn't read the kerb or the pavement"""
    from lidar_roads import surface, plane, RADIUS
    lat, lon = to_ll(line)
    xs, ys = to_crs.transform(lon, lat)
    out = np.full(len(line), np.nan)
    for i, (x, y) in enumerate(zip(xs, ys)):
        if near is None:
            idx = cloud.near(x, y, RADIUS)
            if len(idx) >= 3:
                out[i] = float(np.median(cloud.z[idx]))
        else:
            v = surface(cloud, x, y, near[i])
            if v is not None and across:
                pl = plane(cloud, x, y, across, v)
                v = v if pl is None else pl[0]
            out[i] = np.nan if v is None else v
    return out


def design_speed(line, limit_kmh):
    """km/h at every point: the road's own, or slower where it bends (the tightest bend within 20 m either side)"""
    k = np.abs(turning(line))
    reach = int(20.0 / STEP)
    near = np.array([k[max(0, i - reach): i + reach + 1].max() for i in range(len(k))])
    with np.errstate(divide="ignore"):
        v = np.sqrt(9.81 * SIDE_FRICTION / np.maximum(near, 1e-6)) * 3.6
    return np.minimum(v, limit_kmh)


def bend_limit(v_kmh):
    """The sharpest crest or dip at a speed: the grade's change per m (comfort K = V^2 / 395 m per 1%, at least 0.5)"""
    return 0.01 / np.maximum(v_kmh ** 2 / 395.0, 0.5)


def fit_heights(line, g, open_, fixed, limit_kmh=50.0, bands=None):
    """The heights z along a line: close to the ground g where the road is open (robustly), as smooth a grade as can be,
    never steeper than MAX_GRADE nor bending sharper than its design speed allows (bend_limit); `fixed` {index: height} from the streets laid before,
    `bands` {index: (low, high)} from the height check: what every street through that junction allows"""
    n = len(line)
    h = float(np.mean(np.hypot(*np.diff(line, axis=0).T)))
    have = open_ & ~np.isnan(g)
    gz = np.where(have, g, 0.0)
    if not have.any() and not fixed:
        return None
    D1 = (np.eye(n, k=1) - np.eye(n))[:-1] / h
    D2 = (D1[1:, :] - D1[:-1, :])[:, :] / h
    D3 = (D2[1:, :] - D2[:-1, :]) / h
    rows = [D1, D2[:]]
    bend = bend_limit(design_speed(line, limit_kmh))[1:-1]
    l = [np.full(n - 1, -MAX_GRADE), -bend]
    u = [np.full(n - 1, MAX_GRADE), bend]
    for j, z in fixed.items():
        e = np.zeros((1, n))
        e[0, j] = 1.0
        rows.append(e)
        l.append(np.array([z - JUNCTION_Z]))
        u.append(np.array([z + JUNCTION_Z]))
    for j, (lo, hi) in (bands or {}).items():
        if j in fixed or not (np.isfinite(lo) and np.isfinite(hi)) or lo > hi:
            continue
        e = np.zeros((1, n))
        e[0, j] = 1.0
        rows.insert(2, e)
        l.insert(2, np.array([lo]))
        u.insert(2, np.array([hi]))
    A = np.vstack(rows)
    l, u = np.concatenate(l), np.concatenate(u)
    w = have.astype(float)
    z = None
    for _ in range(3):  # (robust: ground far off the last fit counts for less)
        if z is not None:
            r = np.abs(z - gz)
            w = have / np.maximum(1.0, r / ROBUST)
        P = np.diag(w) + SMOOTH_Z * (D3.T @ D3) * h + 1e-6 * np.eye(n)
        q = -w * gz
        if not have.any():
            # (no ground: an even line between what is fixed)
            q = np.zeros(n)
        x, _, _ = admm(P, q, A, l, u, list(range(len(l) - len(fixed), len(l))), rho=1.0, iters=3000)
        z = x
    return z


def lay_heights(st, fits, pieces, cloud, to_ll, to_crs, node_band=None):
    """Every street's heights, the biggest first; a junction takes the height of the first street laid through it"""
    order = sorted(range(len(st)), key=lambda k: (RANK.get(st[k]["tags"]["highway"].replace("_link", ""), 8),
                                                   -len(fits[k]["line"]) if fits[k] else 0))
    node_z, out = {}, {}
    links = junction_links(fits, [k for k in order if fits[k] and not fits[k].get("short")])
    for k in order:
        f = fits[k]
        if not f or f.get("short"):
            continue
        tags = sample_tags(st[k], f, pieces)
        open_ = np.array([not (t.get("bridge") not in (None, "no") or t.get("tunnel") not in (None, "no", "building_passage")
                               or t.get("covered") == "yes") for t in tags])
        g0 = ground(f["line"], cloud, to_ll, to_crs)
        fixed = {j: node_z[node] for node, j in f["junction_at"].items() if node in node_z}
        h_ = st[k]["tags"]["highway"].replace("_link", "")
        mx = st[k]["tags"].get("maxspeed", "")
        limit = float(mx) if mx.isdigit() else SPEED.get(h_, 40)
        bands = {j: node_band[node] for node, j in f["junction_at"].items() if node_band and node in node_band}
        z = fit_heights(f["line"], g0, open_, fixed, limit, bands)
        if z is None:
            continue
        g = ground(f["line"], cloud, to_ll, to_crs, near=z,  # (the level the road is on, where there are several)
                   across=None if os.environ.get("ALIGN_POINT_GROUND") else max(2.5, HALF_WIDTH.get(h_, 3.0)))
        z = fit_heights(f["line"], g, open_, fixed, limit, bands)
        if os.environ.get("ALIGN_DEBUG") and np.abs(np.diff(z)).max() / STEP > MAX_GRADE + 0.02:
            print(f"  debug {st[k]['tags'].get('name') or h_}: {len(z) * STEP:.0f} m, fixed " +
                  ", ".join(f"{j * STEP:.0f} m={v:.1f} (ground {g[j]:.1f})" for j, v in sorted(fixed.items())) +
                  f"; ground {np.nanmin(g) if (~np.isnan(g)).any() else float('nan'):.1f}..{np.nanmax(g) if (~np.isnan(g)).any() else float('nan'):.1f}, open {open_.mean() * 100:.0f}%")
        for node, j in f["junction_at"].items():
            node_z.setdefault(node, float(z[j]))
        if node_band is not None:
            # (what this street pinned narrows the junctions round it before the next street is laid)
            pinned = [node for node in f["junction_at"] if node in node_band]
            for node in pinned:
                node_band[node] = (node_z[node] - JUNCTION_Z, node_z[node] + JUNCTION_Z)
            spread(node_band, links, pinned)
        out[k] = {"z": z, "g": g, "open": open_, "miss": float(max(0.0, np.abs(np.diff(z)).max() / STEP - MAX_GRADE,
                                                                    max((abs(z[j] - node_z[n]) - JUNCTION_Z for n, j in f["junction_at"].items()), default=0.0)))}
    return out


# --- the height check: where roads can't fit together, found on the lines before any height is solved ---

MEET = 1.0  # m: two roads crossing closer in height than this meet there
CLEAR = 5.5  # m from one road's surface to the one over it (a lorry's 5 m headroom and the deck)
GROUND_TOL = 0.5  # m a road on the ground may sit off the LiDAR (kerbs, verges under a line off the road's middle)
SHARED_NEAR = 15.0  # m: two streets that cross this close to a junction they share are meeting there, not crossing


def level(t):
    """A road's level from its tags: the map's layer, or over / under by its bridge or tunnel"""
    lay = t.get("layer", "")
    if lay.lstrip("-").isdigit():
        return int(lay)
    return 1 if t.get("bridge") not in (None, "no") else -1 if t.get("tunnel") not in (None, "no", "building_passage") else 0


def junction_links(fits, keys):
    """node -> [(the next junction along a street, how far)]"""
    links = defaultdict(list)
    for k in keys:
        js = sorted((j, node) for node, j in fits[k]["junction_at"].items())
        for (ja, na), (jb, nb) in zip(js, js[1:]):
            links[na].append((nb, (jb - ja) * STEP))
            links[nb].append((na, (jb - ja) * STEP))
    return links


def spread(node_band, links, start):
    """Narrow each junction's band to what its neighbours' bands reach at MAX_GRADE, from the junctions in `start` on, until
    they settle; a step that would empty a band is a clash the check reports, so it is left out"""
    todo, queued = list(start), set(start)
    while todo:
        na = todo.pop()
        queued.discard(na)
        la, ha = node_band[na]
        if la > ha:
            continue
        for nb, d in links[na]:
            lb, hb = node_band[nb]
            lo, hi = max(lb, la - MAX_GRADE * d), min(hb, ha + MAX_GRADE * d)
            if lo <= hi and (lo > lb + 1e-3 or hi < hb - 1e-3):
                node_band[nb] = (lo, hi)
                if nb not in queued:
                    todo.append(nb)
                    queued.add(nb)


def check_heights(st, fits, pieces, cloud, to_ll, to_crs):
    """The places where the roads can't meet the limits, from the lines and the ground alone. A road on the ground is at the
    ground; off it (a bridge, a tunnel) it can be anywhere it climbs to at MAX_GRADE from where it last touched the ground,
    either side: a band. Then: a junction's streets need a height in all their bands; a street needs to climb from one
    junction to the next; where two roads cross without a junction, the upper one needs to get CLEAR over the lower."""
    info = {}
    for k, f in enumerate(fits):
        if not f or f.get("short"):
            continue
        tags = sample_tags(st[k], f, pieces)
        open_ = np.array([level(t) == 0 and t.get("covered") != "yes" for t in tags])
        g = ground(f["line"], cloud, to_ll, to_crs)
        info[k] = {"line": f["line"], "g": g, "ok": open_ & ~np.isnan(g), "tags": tags}

    def band(k, i):
        d = info[k]
        ok, g = d["ok"], d["g"]
        if ok[i]:
            return g[i] - GROUND_TOL, g[i] + GROUND_TOL
        lo, hi = -np.inf, np.inf
        left, right = np.nonzero(ok[:i])[0], np.nonzero(ok[i + 1:])[0]
        for j in ([left[-1]] if len(left) else []) + ([i + 1 + right[0]] if len(right) else []):
            dist = abs(i - j) * STEP
            lo, hi = max(lo, g[j] - GROUND_TOL - MAX_GRADE * dist), min(hi, g[j] + GROUND_TOL + MAX_GRADE * dist)
        return lo, hi

    def name(k):
        t = st[k]["tags"]
        return t.get("name") or t.get("ref") or t["highway"]

    def where(p):
        la, lo = to_ll(np.array([p]))
        return f"{la[0]:.5f},{lo[0]:.5f}"

    clashes = []
    # 1. a junction: one height in every band of the streets through it
    at = defaultdict(list)
    for k in info:
        for node, j in fits[k]["junction_at"].items():
            at[node].append((k, j))
    node_band = {}
    for node, ks in at.items():
        bands = [band(k, j) for k, j in ks]
        lo, hi = max(b[0] for b in bands), min(b[1] for b in bands)
        node_band[node] = (lo, hi)
        if len(ks) > 1 and lo > hi:
            clashes.append({"kind": "levels don't meet at a junction", "short": lo - hi, "streets": sorted({name(k) for k, _ in ks}),
                            "keys": {k for k, _ in ks}, "at": where(info[ks[0][0]]["line"][ks[0][1]])})
    # 2. a street: from one junction to the next at no more than MAX_GRADE
    for k in info:
        js = sorted((j, node) for node, j in fits[k]["junction_at"].items())
        for (ja, na), (jb, nb) in zip(js, js[1:]):
            (la, ha), (lb, hb) = node_band[na], node_band[nb]
            reach = MAX_GRADE * (jb - ja) * STEP
            gap = max(lb - ha, la - hb) - reach
            if gap > 0 and la <= ha and lb <= hb:
                clashes.append({"kind": "too steep to join", "short": gap, "streets": [name(k)], "keys": {k},
                                "at": where(info[k]["line"][(ja + jb) // 2]), "length": (jb - ja) * STEP})
    # (the bands spread along the streets, junction to junction: a knot with no ground of its own, a roundabout among tunnels,
    # still has its levels tied to where its roads come up)
    spread(node_band, junction_links(fits, info), list(node_band))
    # 3. two roads crossing without a junction: one CLEAR over the other
    cell = 20.0
    grid = defaultdict(list)
    for k, d in info.items():
        for i in range(len(d["line"]) - 1):
            for c in {tuple((d["line"][i] // cell).astype(int)), tuple((d["line"][i + 1] // cell).astype(int))}:
                grid[c].append((k, i))
    seen = set()
    for segs in grid.values():
        for a in range(len(segs)):
            for b in range(a + 1, len(segs)):
                (k, i), (m, j) = segs[a], segs[b]
                if (k == m and abs(i - j) < 10) or (k, i, m, j) in seen:
                    continue
                seen.add((k, i, m, j))
                p, r = info[k]["line"][i], info[k]["line"][i + 1] - info[k]["line"][i]
                q, s = info[m]["line"][j], info[m]["line"][j + 1] - info[m]["line"][j]
                den = r[0] * s[1] - r[1] * s[0]
                if abs(den) < 1e-9:
                    continue
                t_ = ((q - p)[0] * s[1] - (q - p)[1] * s[0]) / den
                u_ = ((q - p)[0] * r[1] - (q - p)[1] * r[0]) / den
                if not (0 <= t_ <= 1 and 0 <= u_ <= 1):
                    continue
                x = p + t_ * r
                shared = set(fits[k]["junction_at"]) & set(fits[m]["junction_at"])
                if any(min(np.hypot(*(info[k]["line"][fits[k]["junction_at"][n]] - x)),
                           np.hypot(*(info[m]["line"][fits[m]["junction_at"][n]] - x))) < SHARED_NEAR for n in shared):
                    continue
                lk, lm = level(info[k]["tags"][i]), level(info[m]["tags"][j])
                if lk == lm:
                    clashes.append({"kind": "crossing with no level and no junction", "short": CLEAR, "streets": sorted({name(k), name(m)}),
                                    "keys": {k, m}, "at": where(x), "x": x, "ij": (k, i, m, j)})
                    continue
                (up, iu), (dn, idn) = ((k, i), (m, j)) if lk > lm else ((m, j), (k, i))
                room = band(up, iu)[1] - band(dn, idn)[0]
                if room < CLEAR:
                    clashes.append({"kind": "no room to pass over", "short": CLEAR - room, "streets": [name(up), name(dn)],
                                    "keys": {k, m}, "at": where(x)})
    return clashes, node_band


# --- measuring a line ---

def measure(line, sketch):
    k = turning(line)
    ds = np.hypot(*np.diff(line, axis=0).T)
    jerk = np.abs(np.diff(k)) / np.maximum(ds, 1e-9)
    return {"length": float(ds.sum()), "off": float(distance_to(sketch, line).max()) if sketch is not None else 0.0,
            "min_radius": float(1.0 / max(np.abs(k[1:-1]).max(), 1e-9)) if len(k) > 2 else float("inf"),
            "jerk": float(jerk[1:-1].max()) if len(jerk) > 2 else 0.0}


def main(argv):
    files = [a for a in argv if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    argv_flags = {a[2:] for a in argv if a.startswith("--") and "=" not in a}
    lat, lon, km = (float(v) for v in opts.get("around", "43.7392,7.4277,3").split(","))
    pieces, use, kx = read(files[0], lat, lon, km)
    junctions = {n for n, c in use.items() if c >= 3}
    st = strokes(pieces)
    print(f"{len(pieces)} road pieces between junctions, {len(st)} streets (pieces joined where a road carries on)")
    rows = []
    for k, s in enumerate(st):
        f = fit(s, junctions)
        if f is None or f.get("short"):
            continue
        sk, _, _ = resample(s["xy"], STEP)
        m0 = measure(sk, None)
        m1 = measure(f["line"], s["xy"])
        rows.append((s, f, m0, m1))
    # the map's line: its corners (a corner = the turning jumps, measured on 2 m samples)
    def pct(v, q):
        return float(np.percentile(v, q)) if len(v) else float("nan")
    for label, idx in (("map's line", 2), ("fitted", 3)):
        rad = np.array([r[idx]["min_radius"] for r in rows])
        jerk = np.array([r[idx]["jerk"] for r in rows])
        print(f"{label:11s}: tightest radius per street median {pct(rad, 50):7.1f} m, 5% {pct(rad, 5):6.1f} m; "
              f"fastest change of turning median {pct(jerk, 50):.4f}/m2, 95% {pct(jerk, 95):.4f}/m2; streets under {MIN_RADIUS:.0f} m: {int((rad < MIN_RADIUS - 0.01).sum())}")
    off = np.array([r[3]["off"] for r in rows])
    cor = np.array([r[1]["corridor"] for r in rows])
    print(f"fitted line from the map's: median of each street's furthest {pct(off, 50):.2f} m, 95% {pct(off, 95):.2f} m; "
          f"streets past their corridor by over 0.2 m: {int((off > cor + 0.2).sum())} of {len(rows)}")
    if "lidar" in opts:
        from pyproj import Transformer
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from lidar_roads import Cloud
        zz = np.load(opts["lidar"])
        cloud = Cloud(zz["ground_x"], zz["ground_y"], zz["ground_z"])
        to_crs = Transformer.from_crs("EPSG:4326", opts.get("crs", "EPSG:2154"), always_xy=True)
        to_ll = lambda xy: (xy[:, 1] / 111320.0 + lat, xy[:, 0] / kx + lon)
        fits = [None] * len(st)
        for s_, f_, m0_, m1_ in rows:
            fits[st.index(s_)] = f_
        clashes, node_band = check_heights(st, fits, pieces, cloud, to_ll, to_crs)
        kinds = defaultdict(int)
        for c in clashes:
            kinds[c["kind"]] += 1
        print(f"height check (lines and ground only): {len(clashes)} places; " + ", ".join(f"{v} {k}" for k, v in sorted(kinds.items())))
        for c in sorted(clashes, key=lambda c: -c["short"])[:int(opts.get("show", 25))]:
            print(f"  {c['kind']:40s} short by {c['short']:5.1f} m at {c['at']}: {' / '.join(c['streets'])}")
        hs = lay_heights(st, fits, pieces, cloud, to_ll, to_crs, None if "no-bands" in argv_flags else node_band)
        # (a crossing the map gives no junction and no levels: the measured heights say which it is)
        ways = defaultdict(int)
        for c in clashes:
            if "ij" in c and c["ij"][0] in hs and c["ij"][2] in hs:
                k, i, m, j = c["ij"]
                dz = abs(hs[k]["z"][i] - hs[m]["z"][j])
                c["kind"] = ("they meet: a junction the map is missing" if dz < MEET else
                             "one under the other: a level the map is missing" if dz > CLEAR - 1.5 else "too close to meet or pass")
                ways[c["kind"]] += 1
                print(f"  crossing at {c['at']}: {' / '.join(c['streets'])}: {dz:.1f} m apart, {c['kind']}")
        if ways:
            print("crossings with no junction and no level: " + ", ".join(f"{v} {k}" for k, v in sorted(ways.items())))
        missed = {k for k, v in hs.items() if v["miss"] > 0.02}
        flagged = set().union(*(c["keys"] for c in clashes)) if clashes else set()
        for k in sorted(missed, key=lambda k: -hs[k]["miss"]):
            z, f_ = hs[k]["z"], fits[k]
            gr = np.abs(np.diff(z)) / STEP
            i = int(gr.argmax())
            la, lo = to_ll(f_["line"][i:i + 1])
            tg = sample_tags(st[k], f_, pieces)[i]
            print(f"  missed: {st[k]['tags'].get('name') or st[k]['tags']['highway']:30s} steepest {gr.max() * 100:4.0f}% at {la[0]:.5f},{lo[0]:.5f} "
                  f"(level {level(tg)}, {i * STEP:.0f} of {len(z) * STEP:.0f} m){' FLAGGED' if k in flagged else ''}")
        print(f"height fit: {len(missed)} streets miss the limits; the check flagged {len(missed & flagged)} of them "
              f"(and {len(flagged - missed)} streets the fit met)")
        err, bend, grade = [], [], []
        for k, hz in hs.items():
            z, g, o = hz["z"], hz["g"], hz["open"]
            ok = o & ~np.isnan(g)
            err += list((z - g)[ok])
            gr = np.diff(z) / STEP
            grade += list(np.abs(gr))
            if len(gr) > 5:
                bend += list(np.abs(gr[5:] - gr[:-5]))  # (the grade's change over 10 m)
        err, bend, grade = np.abs(np.array(err)), np.array(bend), np.array(grade)
        print(f"heights: {len(hs)} streets; against the LiDAR: median {np.median(err):.2f} m, 95% {np.percentile(err, 95):.2f} m; "
              f"steepest {grade.max() * 100:.0f}%; grade change over 10 m: 95% {np.percentile(bend, 95) * 100:.1f}%, worst {bend.max() * 100:.1f}%")
        if "out" in opts:
            json.dump({str(k): {"line": fits[k]["line"].tolist(), "z": v["z"].tolist(), "g": np.nan_to_num(v["g"], nan=-999).tolist(),
                                "name": st[k]["tags"].get("name"), "highway": st[k]["tags"]["highway"]} for k, v in hs.items()},
                      open(opts["out"] + ".heights.json", "w"))
    if "plot" in opts:
        plot(rows, opts["plot"], opts.get("street"))
    if "out" in opts:
        json.dump([{"name": r[0]["tags"].get("name"), "highway": r[0]["tags"]["highway"], "sketch": r[0]["xy"].tolist(),
                    "line": r[1]["line"].tolist(), "corridor": r[1]["corridor"], "fit": r[3], "map": r[2]} for r in rows],
                  open(opts["out"], "w"))


def plot(rows, path, street):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    sel = [r for r in rows if street is None or (r[0]["tags"].get("name") or "") == street]
    fig, ax = plt.subplots(1, 2, figsize=(14, 7))
    for s, f, m0, m1 in sel:
        ax[0].plot(*s["xy"].T, "o-", color="#c44", ms=2, lw=0.8)
        ax[0].plot(*f["line"].T, "-", color="#24a", lw=1.2)
    ax[0].set_aspect("equal")
    ax[0].set_title("map's line (red) and fitted (blue)")
    for s, f, m0, m1 in sorted(sel, key=lambda r: -len(r[1]["line"]))[:1]:
        sk, _, _ = resample(s["xy"], STEP)
        ax[1].plot(np.arange(len(sk)) * STEP, turning(sk), color="#c44", lw=0.8, label="map's line")
        ax[1].plot(np.arange(len(f["line"])) * STEP, turning(f["line"]), color="#24a", lw=1.2, label="fitted")
        ax[1].set_ylim(-0.2, 0.2)
        ax[1].legend()
        ax[1].set_title("turning along the street (1/m)")
    fig.savefig(path, dpi=110)


if __name__ == "__main__":
    main(sys.argv[1:])
