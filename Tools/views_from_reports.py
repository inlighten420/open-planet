"""A views file for the game's --views, from the bug reports' own .txt files (F-key pictures in Pictures/Open-Planet).

    python Tools/views_from_reports.py out_views.txt [--since=2026-11-22] [--folder=...]

Each report's .txt has a "this view: ... --camat=lat,lon,height,yaw,pitch" line; this writes one line a report, named by
its time. Then one load takes every picture again, from exactly where each report was made:

    Godot --path Godot -- --lat=<the game's start> --lon=<...> --views=out_views.txt --shot=D:/GeodriveMaps/views/after.png
      -> after_<time>.png for each report (about 25 s to load, 3 s a picture)
"""
import glob, os, re, sys

out = sys.argv[1]
since = next((a[8:] for a in sys.argv[2:] if a.startswith('--since=')), '')
folder = next((a[9:] for a in sys.argv[2:] if a.startswith('--folder=')), os.path.join(os.path.expanduser('~'), 'Pictures', 'Open-Planet'))
lines = []
for path in sorted(glob.glob(os.path.join(folder, 'Open-Planet *.txt'))):
    stamp = os.path.basename(path)[len('Open-Planet '):-4]          # 2026-11-22 10-31-43
    if since and stamp < since:
        continue
    found = re.findall(r'--camat=\S+', open(path, encoding='utf-8', errors='replace').read())
    if found:
        lines.append('%s %s' % (stamp.replace(' ', '_'), found[-1]))
open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
print('%d views written to %s' % (len(lines), out))
