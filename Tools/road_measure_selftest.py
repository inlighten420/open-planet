"""Does the measurer find the same kerbs when it starts from a different line? Each street is measured from the map's line and
from the same line pushed 1 m to the right; the edges found (in the world) should be the same."""
import sys, os
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import road_measure as rm, road_align
from pyproj import Transformer
lat, lon, km = 43.7385, 7.4245, 3
pieces, use, kx = road_align.read(sys.argv[1], lat, lon, km)
st = road_align.strokes(pieces)
scan = rm.Scan(sys.argv[2])
tr = Transformer.from_crs("EPSG:4326", "EPSG:2154", always_xy=True)
SHIFT = 1.0
dl, dr = [], []
both0 = both1 = 0
for s in st:
    if not rm.is_open(s["tags"]):
        continue
    line, _, _ = road_align.resample(s["xy"], rm.STEP)
    if len(line) < 4:
        continue
    sl = rm.to_scan(line, lat, lon, kx, tr, scan.origin)
    t = np.gradient(sl, axis=0); t /= np.maximum(np.hypot(t[:, 0], t[:, 1]), 1e-9)[:, None]
    nrm = np.stack([t[:, 1], -t[:, 0]], axis=1)
    a = rm.measure(scan, sl)
    b = rm.measure(scan, sl + nrm * SHIFT)
    for side, out in (("left", dl), ("right", dr)):
        k = np.isfinite(a[side]) & np.isfinite(b[side])
        out.append(a[side][k] - (b[side][k] + SHIFT))
    both0 += int((np.isfinite(a["left"]) & np.isfinite(a["right"])).sum())
    both1 += int((np.isfinite(a["left"]) & np.isfinite(a["right"]) & np.isfinite(b["left"]) & np.isfinite(b["right"])).sum())
d = np.abs(np.concatenate(dl + dr))
print(f"edges found from both lines: {len(d)}; the same within 0.25 m: {100 * (d <= 0.26).mean():.0f}%, within 0.5 m: {100 * (d <= 0.51).mean():.0f}%, "
      f"within 1 m: {100 * (d <= 1.01).mean():.0f}%; 95%: {np.percentile(d, 95):.2f} m")
print(f"sections with both edges from the map's line: {both0}; still both from the pushed line: {both1}")
