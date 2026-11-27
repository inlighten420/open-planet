"""The tag sheet: what the game recognised every junction and road as (RoadPlaces.h TagPlaces), from a road dump.

Each junction carries its tag (t_junction, crossroads, roundabout, off_ramp, on_ramp, on_dual_road, dual_road_end, slip_lane, fork,
no_road_through, levels_meet, busy) and whether it was built to that tag's template; each road its part (plain, dual_road, ring,
ramp, slip_lane) and its sharpest bend (straight, gentle, bend, tight, hairpin). The tags are read from the map as drawn, before
anything is laid. This counts them, says how much of the map the templates built, lists the junctions left to the general method
(the to-do list for the next tag or template), and writes every junction to a CSV and a GeoJSON to look at.

    python Tools/road_tags.py dump.json [more dumps...] [--csv=tags.csv] [--geojson=tags.geojson] [--list=20]

A dump is what the game writes with --dumproads=FILE (Tools/road_board.ps1 makes them in D:\\GeodriveMaps\\board).
"""

import csv
import json
import os
import sys
from collections import Counter

PLACES = ["t_junction", "crossroads", "roundabout", "off_ramp", "on_ramp", "on_dual_road", "dual_road_end", "slip_lane", "fork",
          "no_road_through", "levels_meet", "busy"]
BENDS = ["straight", "gentle", "bend", "tight", "hairpin"]
ROLES = ["plain", "dual_road", "ring", "ramp", "slip_lane"]


def read(path):
    with open(path, encoding="utf-8") as f:
        dump = json.load(f)
    junctions, roads = [], []
    for piece in dump["pieces"]:
        edges = piece["roads"]
        for road in edges:
            roads.append(road)
        for node in piece["junctions"]:
            if node.get("place", "none") == "none":
                continue
            names = sorted({edges[e]["name"] or edges[e]["highway"] for e in node["roads"]})
            junctions.append({"piece": piece["piece"], "id": node["id"], "lat": node["lat"], "lon": node["lon"],
                              "place": node["place"], "built": node.get("built", 0), "roads": len(node["roads"]),
                              "names": " / ".join(names)})
    return junctions, roads


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
    if not args:
        print(__doc__)
        sys.exit(1)
    show = int(opts.get("list", 20))
    everything = []
    for path in args:
        junctions, roads = read(path)
        name = os.path.splitext(os.path.basename(path))[0]
        for j in junctions:
            j["area"] = name
        everything += junctions
        places = Counter(j["place"] for j in junctions)
        built = Counter(j["place"] for j in junctions if j["built"])
        bends = Counter(r.get("bend", "straight") for r in roads if not r.get("roundabout"))
        roles = Counter(r.get("role", "plain") for r in roads)
        total = len(junctions)
        made = sum(built.values())
        print("== %s: %d junctions, %d (%.0f%%) built from a template" % (name, total, made, 100.0 * made / max(total, 1)))
        for p in PLACES:
            if places[p]:
                print("  %-16s %5d  built %5d" % (p, places[p], built[p]))
        print("  roads by their part: " + ", ".join("%s %d" % (r, roles[r]) for r in ROLES))
        print("  roads by their sharpest bend: " + ", ".join("%s %d" % (b, bends[b]) for b in BENDS))
        left = [j for j in junctions if not j["built"]]
        if left and show > 0:
            print("  left to the general method (first %d of %d):" % (min(show, len(left)), len(left)))
            for j in sorted(left, key=lambda j: (j["place"], -j["roads"]))[:show]:
                print("    %-16s %.5f, %.5f  %d roads  %s" % (j["place"], j["lat"], j["lon"], j["roads"], j["names"]))
    if "csv" in opts:
        with open(opts["csv"], "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=["area", "piece", "id", "lat", "lon", "place", "built", "roads", "names"])
            w.writeheader()
            w.writerows(everything)
        print("wrote", opts["csv"])
    if "geojson" in opts:
        features = [{"type": "Feature", "geometry": {"type": "Point", "coordinates": [j["lon"], j["lat"]]},
                     "properties": {k: j[k] for k in ("area", "place", "built", "roads", "names")}} for j in everything]
        with open(opts["geojson"], "w", encoding="utf-8") as f:
            json.dump({"type": "FeatureCollection", "features": features}, f)
        print("wrote", opts["geojson"])


if __name__ == "__main__":
    main()
