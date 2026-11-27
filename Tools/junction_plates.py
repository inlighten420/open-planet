"""Junction plates, checked against the scan: is a real junction a flat, tilted plate? (docs/JUNCTION_RECIPES.md 6)

For every junction of three roads or more on the ground, the LiDAR ground points on its tarmac (inside any of its roads'
widths, within the junction's box: the widest road's half width + BOX m from its point) are fitted with a plane
z = a + b x + c y (least squares, refitted once without the points over OUTLIER from it: kerbs, cars, walls). Reported:
how well the plane fits (the spread of the points off it), how much it tilts and which way against the main road, and how far
the game's own junction height is from it.

  python Tools/junction_plates.py <dump.json> <near.npz> [out folder] [--crs=EPSG:2154]
The dump: the game's --dumproads. near.npz: Tools/road_measure_cloud.py (x, y from its origin in the scan's CRS, z, class).
"""
import csv
import json
import math
import os
import sys

import numpy as np
from pyproj import Transformer

BOX = 4.0        # m past the widest road's half width: the junction's box
OUTLIER = 0.15   # m off the first fit: not tarmac
MIN_POINTS = 60
CELL = 8.0


def main(argv):
    files = [a for a in argv if not a.startswith('--')]
    opts = dict(a[2:].split('=', 1) for a in argv if a.startswith('--') and '=' in a)
    dump, npz = files[0], files[1]
    out = files[2] if len(files) > 2 else os.path.dirname(os.path.abspath(dump))
    tr = Transformer.from_crs('EPSG:4326', opts.get('crs', 'EPSG:2154'), always_xy=True)

    piece = json.load(open(dump, encoding='utf-8'))['pieces'][0]
    roads = {r['id']: r for r in piece['roads']}
    d = np.load(npz)
    origin = d['origin']
    ground = d['c'] == 2
    x, y, z = d['x'][ground].astype(np.float64), d['y'][ground].astype(np.float64), d['z'][ground].astype(np.float64)
    print(f'{len(x)} ground points near roads')
    key = np.floor(x / CELL).astype(np.int64) * 1_000_000 + np.floor(y / CELL).astype(np.int64)
    order = np.argsort(key, kind='stable')
    key, x, y, z = key[order], x[order], y[order], z[order]

    def near(cx, cy, r):
        idx = []
        for i in range(int((cx - r) // CELL), int((cx + r) // CELL) + 1):
            for j in range(int((cy - r) // CELL), int((cy + r) // CELL) + 1):
                k = i * 1_000_000 + j
                a, b = np.searchsorted(key, k, 'left'), np.searchsorted(key, k, 'right')
                if b > a:
                    idx.append(np.arange(a, b))
        return np.concatenate(idx) if idx else np.zeros(0, dtype=np.int64)

    def scan_xy(lat, lon):
        X, Y = tr.transform(lon, lat)
        return X - origin[0], Y - origin[1]

    rows = []
    for j in piece['junctions']:
        arms = [roads[i] for i in j['roads'] if i in roads]
        if len(j['roads']) < 3 or len(arms) < 3 or any(r['tunnel'] or r['bridge'] or r['layer'] != 0 for r in arms):
            continue
        cx, cy = scan_xy(j['lat'], j['lon'])
        widest = max(r['half'] for r in arms)
        radius = widest + BOX
        idx = near(cx, cy, radius)
        if len(idx) < MIN_POINTS:
            continue
        px, py, pz = x[idx] - cx, y[idx] - cy, z[idx]
        inside = px * px + py * py <= radius * radius
        # on the tarmac: within a road's half width of its line (its part within the box)
        on = np.zeros(len(px), dtype=bool)
        main_dir = None
        best_rank = -1
        for r in arms:
            pts = np.array([scan_xy(q[0], q[1]) for q in r['points']]) - np.array([cx, cy])
            if r['to'] == j['id'] and r['from'] != j['id']:
                pts = pts[::-1]
            rank = {'motorway': 6, 'trunk': 5, 'primary': 4, 'secondary': 3, 'tertiary': 2}.get(r['highway'].replace('_link', ''), 1)
            for a, b in zip(pts[:-1], pts[1:]):
                if min(np.hypot(*a), np.hypot(*b)) > radius + 2.0:
                    break
                ab = b - a
                L2 = float(ab @ ab)
                if L2 < 1e-6:
                    continue
                t = np.clip(((px - a[0]) * ab[0] + (py - a[1]) * ab[1]) / L2, 0.0, 1.0)
                dist = np.hypot(px - (a[0] + t * ab[0]), py - (a[1] + t * ab[1]))
                on |= dist <= r['half'] * 0.9
            if rank > best_rank and len(pts) > 1:
                far = pts[min(len(pts) - 1, 1)]
                n = np.hypot(*far)
                if n > 0.5:
                    best_rank, main_dir = rank, far / n
        m = inside & on
        if m.sum() < MIN_POINTS:
            continue
        A = np.stack([np.ones(m.sum()), px[m], py[m]], axis=1)
        zz = pz[m]
        coef, *_ = np.linalg.lstsq(A, zz, rcond=None)
        res = zz - A @ coef
        keep = np.abs(res) <= OUTLIER
        if keep.sum() < MIN_POINTS:
            continue
        coef, *_ = np.linalg.lstsq(A[keep], zz[keep], rcond=None)
        res = zz[keep] - A[keep] @ coef
        tilt = math.hypot(coef[1], coef[2])
        along = abs(coef[1] * main_dir[0] + coef[2] * main_dir[1]) if main_dir is not None else float('nan')
        across = math.sqrt(max(0.0, tilt * tilt - along * along)) if main_dir is not None else float('nan')
        rows.append(dict(lat=j['lat'], lon=j['lon'], place=j['place'], roads=len(arms), points=int(keep.sum()),
                         kept_pct=round(100.0 * keep.sum() / m.sum(), 1), rms_cm=round(100 * float(np.sqrt(np.mean(res ** 2))), 1),
                         p90_cm=round(100 * float(np.percentile(np.abs(res), 90)), 1), tilt_pct=round(100 * tilt, 1),
                         along_main_pct=round(100 * along, 1), across_main_pct=round(100 * across, 1),
                         game_minus_plate_cm=round(100 * (j['height'] - coef[0]), 0), radius_m=round(radius, 1)))

    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'junction_plates.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    n = len(rows)
    rms = np.array([r['rms_cm'] for r in rows])
    p90 = np.array([r['p90_cm'] for r in rows])
    tilt = np.array([r['tilt_pct'] for r in rows])
    along = np.array([r['along_main_pct'] for r in rows])
    across = np.array([r['across_main_pct'] for r in rows])
    kept = np.array([r['kept_pct'] for r in rows])
    off = np.array([r['game_minus_plate_cm'] for r in rows])
    pct = lambda a, q: float(np.percentile(a, q))
    print(f'{n} junctions with enough scan on their tarmac')
    print(f'fit (spread of the tarmac off its plate): median {pct(rms, 50):.1f} cm, 90% of junctions under {pct(rms, 90):.1f} cm;'
          f' under 3 cm: {100 * np.mean(rms < 3):.0f}%, under 5 cm: {100 * np.mean(rms < 5):.0f}%')
    print(f'points within {OUTLIER * 100:.0f} cm of a plane at all (the rest: kerbs, cars, or not flat): median {pct(kept, 50):.0f}%, worst tenth under {pct(kept, 10):.0f}%')
    print(f'tilt: median {pct(tilt, 50):.1f}%, 90% under {pct(tilt, 90):.1f}%, most {tilt.max():.1f}%')
    print(f'  along the main road: median {pct(along, 50):.1f}%, 90% under {pct(along, 90):.1f}%;  across it: median {pct(across, 50):.1f}%, 90% under {pct(across, 90):.1f}%')
    print(f'the game\'s junction height against the plate: median {pct(np.abs(off), 50):.0f} cm off, 90% within {pct(np.abs(off), 90):.0f} cm')
    by = {}
    for r in rows:
        by.setdefault(r['place'], []).append(r)
    for place, rs in sorted(by.items(), key=lambda t: -len(t[1])):
        print(f"  {place:16s} {len(rs):4d}: fit {np.median([r['rms_cm'] for r in rs]):.1f} cm, tilt {np.median([r['tilt_pct'] for r in rs]):.1f}%,"
              f" flat share {np.median([r['kept_pct'] for r in rs]):.0f}%")

    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    fig, ax = plt.subplots(1, 3, figsize=(16, 5), dpi=110)
    ax[0].hist(np.clip(rms, 0, 10), bins=40, color='#1a73e8')
    ax[0].set_title('How flat real junctions are\n(spread of the tarmac off a flat tilted plate, cm)')
    ax[0].set_xlabel('cm'); ax[0].set_ylabel('junctions')
    ax[1].hist(np.clip(tilt, 0, 25), bins=50, color='#f29900')
    ax[1].set_title('How much real junctions tilt (%)')
    ax[1].set_xlabel('% slope of the plate')
    ax[2].scatter(along, across, s=10, color='#188038', alpha=0.6)
    ax[2].plot([0, 20], [0, 20], color='#999', lw=0.8)
    ax[2].set_xlim(0, 20); ax[2].set_ylim(0, 20)
    ax[2].set_title('Which way they tilt\n(below the line: more along the main road than across it)')
    ax[2].set_xlabel('tilt along the main road (%)'); ax[2].set_ylabel('tilt across it (%)')
    fig.tight_layout()
    path = os.path.join(out, 'junction_plates.png')
    fig.savefig(path)
    print('picture:', path)


if __name__ == '__main__':
    main(sys.argv[1:])
