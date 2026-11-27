# Ground heights from a LiDAR point cloud, for a height pack: France's LiDAR HD (2021 flights, ~10 ground points a square metre,
# classified) made into the same 1 km UTM 32 squares ign_fetch.py makes from IGN's older RGE ALTI, so geotile dgm packs them the same.
# Each 1 m cell is the mean of the ground points (class 2) in it. Where the scanner saw no ground (under buildings, dense trees) the
# older squares fill in, moved to meet the scan: the difference scan - old is spread over the gaps (each empty cell the average of
# its neighbours, again and again), so there is no step where they meet. Squares with no older heights are skipped.
# The data is IGN's (LiDAR HD, Licence Ouverte Etalab 2.0): credit it.
#   python Tools/trackpack/lidar_dtm.py <older squares folder> <out folder> <cloud.laz> [more.laz ...] [--crs=EPSG:2154]
#   geotile dgm <Cache/heights/<name>.pmtiles> <out folder> --cell=1 --credit="Altimetrie: (c) IGN LiDAR HD, Licence Ouverte Etalab 2.0"
import glob, os, re, sys
import laspy
import numpy
from PIL import Image
from pyproj import Transformer

GROUND = 2
SPREAD = 400	# rounds of spreading the difference into the gaps (each reaches a cell further)

args = [a for a in sys.argv[1:] if not a.startswith('--')]
opts = dict(a[2:].split('=', 1) for a in sys.argv[1:] if a.startswith('--') and '=' in a)
OLD, OUT, CLOUDS = args[0], args[1], args[2:]
os.makedirs(OUT, exist_ok=True)

# the older squares: their names give their south-west corners (km)
squares = {}
for path in glob.glob(os.path.join(OLD, '*.tif')):
	m = re.search(r'_(\d+)_(\d+)\.tif$', path)
	if m:
		squares[(int(m.group(1)), int(m.group(2)))] = path
e0, e1 = min(k[0] for k in squares), max(k[0] for k in squares) + 1
n0, n1 = min(k[1] for k in squares), max(k[1] for k in squares) + 1
W, H = (e1 - e0) * 1000, (n1 - n0) * 1000
print('%d older squares, UTM 32 %d-%d km E, %d-%d km N' % (len(squares), e0, e1, n0, n1))

# every ground point into its 1 m cell (a sum and a count), on one grid over all the squares
total = numpy.zeros(W * H, dtype=numpy.float64)
count = numpy.zeros(W * H, dtype=numpy.int32)
to_utm = Transformer.from_crs(opts.get('crs', 'EPSG:2154'), 'EPSG:32632', always_xy=True)
for path in CLOUDS:
	with laspy.open(path) as f:
		for chunk in f.chunk_iterator(5_000_000):
			g = numpy.asarray(chunk.classification) == GROUND
			if not g.any():
				continue
			x, y = to_utm.transform(numpy.asarray(chunk.x)[g], numpy.asarray(chunk.y)[g])
			col = numpy.floor(x - e0 * 1000).astype(numpy.int64)
			row = numpy.floor(y - n0 * 1000).astype(numpy.int64)
			ok = (col >= 0) & (col < W) & (row >= 0) & (row < H)
			cell = row[ok] * W + col[ok]
			total += numpy.bincount(cell, weights=numpy.asarray(chunk.z)[g][ok], minlength=W * H)
			count += numpy.bincount(cell, minlength=W * H).astype(numpy.int32)
	print('  read %s' % os.path.basename(path), flush=True)
scan = numpy.where(count > 0, total / numpy.maximum(count, 1), numpy.nan).reshape(H, W)	# (row 0 is the south)
del total, count

written = 0
for (e, n), path in sorted(squares.items()):
	old = numpy.array(Image.open(path), dtype=numpy.float32)[::-1]	# (the file's first row is the north: turned to south first)
	r0, c0 = (n - n0) * 1000, (e - e0) * 1000
	new = scan[r0:r0 + 1000, c0:c0 + 1000]
	have = ~numpy.isnan(new) & ~numpy.isnan(old)
	if have.sum() < 1000:
		continue	# (the scan doesn't reach it: the older square stays)
	# the difference where both have a height, spread into the rest; the edges are held at their neighbours'
	diff = numpy.where(have, new - old, numpy.nan)
	filled = numpy.where(have, diff, 0.0)
	known = have.astype(numpy.float32)
	for _ in range(SPREAD):
		p = numpy.pad(filled * known, 1, mode='edge')
		k = numpy.pad(known, 1, mode='edge')
		s = p[:-2, 1:-1] + p[2:, 1:-1] + p[1:-1, :-2] + p[1:-1, 2:]
		c = k[:-2, 1:-1] + k[2:, 1:-1] + k[1:-1, :-2] + k[1:-1, 2:]
		grow = ~have & (c > 0)
		filled = numpy.where(grow, s / numpy.maximum(c, 1e-6), filled)
		known = numpy.where(grow, numpy.maximum(known, 0.999), known)
		if known.min() > 0:
			break
	out = numpy.where(have, new, old + filled * (known > 0)).astype(numpy.float32)
	out = numpy.where(numpy.isnan(old) & ~have, numpy.nan, out)	# (the sea stays the sea)
	name = 'lhd_%d_%d' % (e, n)
	Image.fromarray(out[::-1].copy(), mode='F').save(os.path.join(OUT, name + '.tif'), compression=None)
	with open(os.path.join(OUT, name + '.tfw'), 'w') as f:
		f.write('1.0\n0.0\n0.0\n-1.0\n%.1f\n%.1f\n' % (e * 1000 + 0.5, n * 1000 + 1000 - 0.5))
	written += 1
	print('  %s: %.0f%% from the scan, the rest the older heights moved to meet it' % (name, 100.0 * have.mean()), flush=True)
# (squares the scan doesn't reach: copied as they are, so the pack covers the same ground)
for (e, n), path in squares.items():
	name = 'lhd_%d_%d' % (e, n)
	if not os.path.exists(os.path.join(OUT, name + '.tif')):
		Image.open(path).save(os.path.join(OUT, name + '.tif'), compression=None)
		with open(path[:-4] + '.tfw') as src, open(os.path.join(OUT, name + '.tfw'), 'w') as dst:
			dst.write(src.read())
print('done: %d squares from the scan, %d as before' % (written, len(squares) - written))
