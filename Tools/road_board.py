"""The road board: how many problems of each kind each area's roads have, kept as a history so a fix shows its before and after, in EVERY
area, not just the one it was written for (a recipe has to improve its own problem and hurt nowhere).

    python Tools/road_board.py "label" monaco=a1.json,a2.json,a3.json honolulu=b1.json,b2.json ...
    powershell Tools/road_board.ps1 -Label "what changed" [-Areas monaco,honolulu,...] [-Runs 3]   (runs the game on each area, then this)

Each file is from Open-Planet.exe -- --lat=.. --lon=.. --km=.. --dumproads=roads.json. The solver works to a time budget, so two runs of the
same code differ by a few: a kind's count is the MEDIAN of an area's runs, with their range shown; a change smaller than the range is noise.

Counts come from Tools/road_levels.py's own checks. The history is board_history.csv beside the first roads file (one line per area per
run: date, label, area, runs, then each kind's count). A history written with other columns is set aside, never mixed in.
"""

import csv
import datetime
import json
import os
import re
import sys
from collections import Counter

KINDS = ["merge not level", "kinked junction", "tilted junction", "in the ground or the air", "too steep", "on top of each other",
         "stops short of a road", "car: climb (truck)", "car: climb (hatchback)", "levels too close"]


def count(roads_file):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import road_levels

    page = roads_file + ".board.html"
    road_levels.main(roads_file, page)
    text = open(page, encoding="utf-8").read()
    data = json.loads(re.search(r"const D = (\{.*?\});\s*\n", text, re.S).group(1))
    os.remove(page)
    return Counter(p["kind"] for p in data["problems"])


def median(values):
    values = sorted(values)
    return values[len(values) // 2]


def main(label, *groups):
    areas = []
    for group in groups:
        name, files = group.split("=", 1)
        areas.append((name, [f for f in files.split(",") if f]))
    first_file = areas[0][1][0]
    history = os.path.join(os.path.dirname(os.path.abspath(first_file)), "board_history.csv")
    columns = ["when", "label", "area", "runs"] + KINDS + ["total"]
    previous = {}
    if os.path.exists(history):
        with open(history, newline="", encoding="utf-8") as f:
            reader = csv.DictReader(f)
            if reader.fieldnames == columns:
                for row in reader:
                    previous[row["area"]] = row  # (the last line for each area)
        if not previous:
            with open(history, newline="", encoding="utf-8") as f:
                header = next(csv.reader(f), [])
            if header != columns:
                os.replace(history, history.replace(".csv", "_" + datetime.datetime.now().strftime("%Y%m%d_%H%M%S") + ".csv"))
    now = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
    results = {}
    for name, files in areas:
        runs = [count(f) for f in files]
        row = {"when": now, "label": label, "area": name, "runs": len(runs)}
        spread = {}
        for kind in KINDS + ["total"]:
            values = [sum(c.values()) if kind == "total" else c.get(kind, 0) for c in runs]
            row[kind] = median(values)
            spread[kind] = (min(values), max(values))
        results[name] = (row, spread)
    new = not os.path.exists(history)
    with open(history, "a", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=columns)
        if new:
            writer.writeheader()
        for name, files in areas:
            writer.writerow(results[name][0])

    def cell(name, kind):
        row, spread = results[name]
        low, high = spread[kind]
        text = "%d" % row[kind] if low == high else "%d (%d-%d)" % (row[kind], low, high)
        was = previous.get(name, {}).get(kind)
        if was not in (None, ""):
            change = row[kind] - int(was)
            text += " %+d" % change if change else " ="
        return text

    names = [a[0] for a in areas]
    width = max(18, max(len(cell(n, k)) for n in names for k in KINDS + ["total"]) + 1)
    print("%-26s" % "kind" + "".join("%-*s" % (width, n) for n in names))
    for kind in KINDS + ["total"]:
        print("%-26s" % kind + "".join("%-*s" % (width, cell(n, kind)) for n in names))
    print("(median of %s runs; range in brackets; the change from the last line for that area; a change inside the range is noise)" %
          "/".join(str(results[n][0]["runs"]) for n in names))
    print("history:", history)


if __name__ == "__main__":
    if len(sys.argv) < 3 or "=" not in sys.argv[2]:
        sys.exit(__doc__)
    main(sys.argv[1], *sys.argv[2:])
