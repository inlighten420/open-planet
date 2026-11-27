"""The junction sensors: reads an OpenStreetMap .osm.pbf and tags what it sees, so each kind of place can get its own recipe.

    python Tools/junction_census.py monaco.osm.pbf [tagged.json]

It prints a census (how many of each kind, with where to look) and, if given a file, writes every tagged place there.
What it senses, from the tags and the shapes of the roads alone:

  roundabout          a ring and its arms; "ring too small" when its arms are wider together than the ring is long;
                      "mixed levels" when the arms are not all on the ring's level (a ring inside a tunnel, say)
  ramp_diverge        a *_link road leaving a main road (side: right / left of the way the main road runs)
  ramp_merge          a *_link road joining a main road
  split_implied       a one-way road forking at a shallow angle with no *_link tag (a ramp drawn as a plain road)
  merge_implied       the other way: a one-way road joining another at a shallow angle with no *_link tag (an off-ramp's run-in:
                      Monaco's Tunnel Aureglia ramp, OSM way 176510131, is the reference; see docs/JUNCTION_RECIPES.md)
  dual_carriageway    two one-way roads side by side, running opposite ways: really one road with a median
  underpass / overpass  roads crossing on different levels (tunnel, bridge, layer) with no junction between them
  crossing_unlinked   roads crossing on the same level with no junction between them (a missing junction, or a mistake)
  t_junction, crossroads, complex_junction   plain junctions by how many roads meet
"""

import json
import math
import sys
from collections import defaultdict

import osmpbf

M = 111320.0
DRIVEN = {"motorway", "trunk", "primary", "secondary", "tertiary", "unclassified", "residential", "living_street",
          "service", "motorway_link", "trunk_link", "primary_link", "secondary_link", "tertiary_link"}
RANK = {"motorway": 7, "trunk": 6, "primary": 5, "secondary": 4, "tertiary": 3, "unclassified": 2, "residential": 2,
        "living_street": 1, "service": 1}
LANE = 3.3  # m: a lane
ARM_PROBE = 8.0  # m along a road, to read the way it leaves a junction
SHALLOW = 35.0  # degrees: forks closer than this are a split (a ramp), not a junction of separate roads
PAIR_NEAR, PAIR_FAR = 2.0, 30.0  # m between the two one-way roads of a dual carriageway
CELL = 40.0
RAMP_LOOK = 200.0  # m along a ramp that is looked at for roads it goes under or over


def level(tags):
    """Which level a road is on: its layer, or -1 for a tunnel / +1 for a bridge when no layer is given"""
    try:
        return int(tags["layer"])
    except (KeyError, ValueError):
        return -1 if tags.get("tunnel") in ("yes", "building_passage") else (1 if tags.get("bridge") == "yes" else 0)


def rank(tags):
    """How high a road lies, for which is over which: its level, and on the same level a bridge is over and a tunnel is under"""
    return level(tags) * 10 + (5 if tags.get("bridge") == "yes" else 0) - (5 if tags.get("tunnel") in ("yes", "building_passage") else 0)


def direction(tags):
    """+1 one-way along the way, -1 against it, 0 two-way"""
    value = tags.get("oneway")
    if tags.get("junction") == "roundabout" or value in ("yes", "true", "1"):
        return 1
    return -1 if value == "-1" else 0


def width(tags):
    try:
        lanes = int(tags["lanes"])
    except (KeyError, ValueError):
        lanes = 1 if direction(tags) else 2
    return lanes * LANE


def hw(tags):
    return tags.get("highway", "").replace("_link", "")


def bearing(v):
    return math.degrees(math.atan2(v[0], v[1])) % 360


def angle_between(a, b):
    d = abs(bearing(a) - bearing(b)) % 360
    return min(d, 360 - d)


def cross(a, b):
    return a[0] * b[1] - a[1] * b[0]


def main(source, target=None):
    nodes, all_ways = osmpbf.read(source)
    ways = {i: (t, r) for i, (t, r) in all_ways.items() if t.get("highway") in DRIVEN and t.get("area") != "yes"
            and t.get("access") not in ("no", "private") or (t.get("highway") in DRIVEN and t.get("junction") == "roundabout")}
    used = {n for t, r in ways.values() for n in r if n in nodes}
    lat0 = sum(nodes[n][0] for n in used) / len(used)
    lon0 = sum(nodes[n][1] for n in used) / len(used)
    k = math.cos(math.radians(lat0))
    xy = {n: ((nodes[n][1] - lon0) * M * k, (nodes[n][0] - lat0) * M) for n in used}

    def latlon(p):
        return (round(lat0 + p[1] / M, 6), round(lon0 + p[0] / (M * k), 6))

    at = defaultdict(list)  # node -> [(way, index)]
    for i, (t, r) in ways.items():
        for j, n in enumerate(r):
            if n in xy:
                at[n].append((i, j))

    def arm_vector(i, j, step):
        """From the node at index j of way i, the way a road leaves it (step +1 / -1): towards a point ARM_PROBE away"""
        r = ways[i][1]
        p = xy[r[j]]
        j += step
        while 0 <= j < len(r):
            if r[j] in xy:
                q = xy[r[j]]
                if math.hypot(q[0] - p[0], q[1] - p[1]) >= ARM_PROBE or not (0 <= j + step < len(r)):
                    return (q[0] - p[0], q[1] - p[1])
            j += step
        return None

    def arms_at(n, skip=()):
        out = []
        for i, j in at[n]:
            if i in skip:
                continue
            r = ways[i][1]
            d = direction(ways[i][0])
            for step in (1, -1):
                if not 0 <= j + step < len(r):
                    continue
                v = arm_vector(i, j, step)
                if v is None or (abs(v[0]) < 0.01 and abs(v[1]) < 0.01):
                    continue
                # (does traffic leave the node along this arm? one-way roads only)
                leaves = None if d == 0 else (step * d > 0)
                out.append({"way": i, "vec": v, "leaves": leaves, "node": n, "at": j, "step": step})
        return out

    found = []

    def note(kind, p, **extra):
        found.append({"kind": kind, "at": latlon(p), **extra})

    # --- roundabouts: rings joined from their ways ---
    parent = {}

    def find(a):
        while parent.setdefault(a, a) != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    ring_ways = [i for i, (t, r) in ways.items() if t.get("junction") == "roundabout"]
    for i in ring_ways:
        for n in ways[i][1]:
            parent[find(("n", n))] = find(("w", i))
    rings = defaultdict(list)
    for i in ring_ways:
        rings[find(("w", i))].append(i)
    ring_nodes = set()
    for group in rings.values():
        members = set(group)
        nset = [n for i in group for n in ways[i][1] if n in xy]
        ring_nodes.update(nset)
        pts = [xy[n] for n in dict.fromkeys(nset)]
        cx = sum(p[0] for p in pts) / len(pts)
        cy = sum(p[1] for p in pts) / len(pts)
        radius = sum(math.hypot(p[0] - cx, p[1] - cy) for p in pts) / len(pts)
        ring_level = level(ways[group[0]][0])
        arms, levels, total = 0, set(), 0.0
        for n in dict.fromkeys(nset):
            for a in arms_at(n, skip=members):
                arms += 1
                levels.add(level(ways[a["way"]][0]))
                total += width(ways[a["way"]][0])
        flags = []
        if total > 2 * math.pi * radius:
            flags.append("ring too small")
        if levels and levels != {ring_level}:
            flags.append("mixed levels")
        note("roundabout", (cx, cy), radius=round(radius, 1), arms=arms, arms_width=round(total, 1), points=len(pts),
             name=next((ways[i][0].get("name", "") for i in group if ways[i][0].get("name")), ""), flags=flags)

    # --- plain junctions, ramps and splits, node by node ---
    for n, entries in at.items():
        if n in ring_nodes or len({i for i, j in entries}) < 1:
            continue
        arms = arms_at(n)
        if len(arms) < 3:
            continue
        links = [a for a in arms if ways[a["way"]][0]["highway"].endswith("_link")]
        mains = [a for a in arms if a not in links]
        if links and mains:
            for link in links:
                # the main road's arm the ramp runs along: leaving (diverge) or the one traffic would carry on into (merge)
                if link["leaves"] is False:
                    target_dir = (-link["vec"][0], -link["vec"][1])
                    kind = "ramp_merge"
                else:
                    target_dir = link["vec"]
                    kind = "ramp_diverge"
                through = min(mains, key=lambda m: angle_between(m["vec"], target_dir))
                if angle_between(through["vec"], target_dir) > 75:
                    continue
                side = "right" if cross(through["vec"], link["vec"]) < 0 else "left"
                note(kind, xy[n], side=side, main=ways[through["way"]][0].get("name", ""), link=link["way"],
                     level_change=level(ways[link["way"]][0]) - level(ways[through["way"]][0]))
            continue
        if len(arms) == 3:
            arriving = [a for a in arms if a["leaves"] is False]
            joined = [(a, b) for x, a in enumerate(arriving) for b in arriving[x + 1:] if angle_between(a["vec"], b["vec"]) < SHALLOW]
            if joined:
                a, b = joined[0]
                narrower = min((a, b), key=lambda m: width(ways[m["way"]][0]))
                note("merge_implied", xy[n], name=ways[a["way"]][0].get("name", "") or ways[b["way"]][0].get("name", ""),
                     ramp_way=narrower["way"], level_change=level(ways[narrower["way"]][0]) - level(ways[(b if narrower is a else a)["way"]][0]))
                continue
            leaving = [a for a in arms if a["leaves"]]
            forked = [(a, b) for x, a in enumerate(leaving) for b in leaving[x + 1:] if angle_between(a["vec"], b["vec"]) < SHALLOW]
            if forked:
                a, b = forked[0]
                side = "right" if cross(a["vec"], b["vec"]) > 0 else "left"
                note("split_implied", xy[n], side=side, name=ways[a["way"]][0].get("name", ""))
                continue
        note({3: "t_junction", 4: "crossroads"}.get(len(arms), "complex_junction"), xy[n], arms=len(arms))

    # --- crossings with no junction between them, and dual carriageways: through a grid of road segments ---
    grid = defaultdict(list)
    segments = []
    for i, (t, r) in ways.items():
        pts = [n for n in r if n in xy]
        for a, b in zip(pts, pts[1:]):
            s = (i, a, b)
            segments.append(s)
            (x0, y0), (x1, y1) = xy[a], xy[b]
            for cx in range(int(min(x0, x1) // CELL), int(max(x0, x1) // CELL) + 1):
                for cy in range(int(min(y0, y1) // CELL), int(max(y0, y1) // CELL) + 1):
                    grid[(cx, cy)].append(s)

    def crossing(p, q, r, s):
        d = cross((q[0] - p[0], q[1] - p[1]), (s[0] - r[0], s[1] - r[1]))
        if abs(d) < 1e-9:
            return None
        t = cross((r[0] - p[0], r[1] - p[1]), (s[0] - r[0], s[1] - r[1])) / d
        u = cross((r[0] - p[0], r[1] - p[1]), (q[0] - p[0], q[1] - p[1])) / d
        return (p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1])) if 0 < t < 1 and 0 < u < 1 else None

    events = defaultdict(list)  # (way, the piece's two nodes) -> what crosses it: where, which road, over or under
    seen = set()
    for cell in grid.values():
        for x, (i, a, b) in enumerate(cell):
            for (j, c, d) in cell[x + 1:]:
                if i == j or {a, b} & {c, d} or (i, a, b, j, c, d) in seen:
                    continue
                seen.add((i, a, b, j, c, d))
                p = crossing(xy[a], xy[b], xy[c], xy[d])
                if p is None:
                    continue
                gap = level(ways[i][0]) - level(ways[j][0])
                if rank(ways[i][0]) == rank(ways[j][0]):
                    note("crossing_unlinked", p, roads=[ways[i][0].get("name", ""), ways[j][0].get("name", "")])
                else:
                    upper, lower = (i, j) if rank(ways[i][0]) > rank(ways[j][0]) else (j, i)
                    note("underpass" if ways[lower][0].get("tunnel") == "yes" else "overpass", p,
                         upper=ways[upper][0].get("name", ""), lower=ways[lower][0].get("name", ""))
                    for me, other, relation, my_piece in ((i, j, "over" if upper == i else "under", (a, b)), (j, i, "over" if upper == j else "under", (c, d))):
                        events[(me, frozenset(my_piece))].append({"at": p, "relation": relation, "road": ways[other][0].get("name", "") or ways[other][0]["highway"],
                                                                 "road_way": other, "levels": abs(gap) if gap else 1})

    pairs = defaultdict(lambda: defaultdict(int))
    apart = defaultdict(list)  # (way, twin) -> the distances between their lines at each sample
    samples = defaultdict(int)
    for i, (t, r) in ways.items():
        d = direction(t)
        if d == 0 or t.get("junction") == "roundabout":
            continue
        pts = [xy[n] for n in (r if d > 0 else r[::-1]) if n in xy]
        for a, b in zip(pts, pts[1:]):
            length = math.hypot(b[0] - a[0], b[1] - a[1])
            for step in range(max(1, int(length // 10))):
                f = (step + 0.5) / max(1, int(length // 10))
                p = (a[0] + f * (b[0] - a[0]), a[1] + f * (b[1] - a[1]))
                heading = (b[0] - a[0], b[1] - a[1])
                samples[i] += 1
                hit = set()
                for cx in range(int((p[0] - PAIR_FAR) // CELL), int((p[0] + PAIR_FAR) // CELL) + 1):
                    for cy in range(int((p[1] - PAIR_FAR) // CELL), int((p[1] + PAIR_FAR) // CELL) + 1):
                        for (j, c, e) in grid.get((cx, cy), ()):
                            tj = ways[j][0]
                            if j == i or direction(tj) == 0 or tj.get("junction") == "roundabout" or hw(tj) != hw(t) or j in hit:
                                continue
                            pc, pe = xy[c], xy[e]
                            # (the other road's own way of travel)
                            along = (pe[0] - pc[0], pe[1] - pc[1]) if direction(tj) > 0 else (pc[0] - pe[0], pc[1] - pe[1])
                            if angle_between(heading, along) < 150:
                                continue
                            dx, dy = pe[0] - pc[0], pe[1] - pc[1]
                            L = dx * dx + dy * dy
                            u = 0 if L == 0 else max(0, min(1, ((p[0] - pc[0]) * dx + (p[1] - pc[1]) * dy) / L))
                            gap = math.hypot(p[0] - (pc[0] + u * dx), p[1] - (pc[1] + u * dy))
                            if PAIR_NEAR <= gap <= PAIR_FAR and level(tj) == level(t):
                                hit.add(j)
                                pairs[i][j] += 1
                                apart[(i, j)].append(gap)
    done = set()
    for i, others in pairs.items():
        for j, count in others.items():
            if (j, i) in done or samples[i] < 2 or ways[i][0].get("name", "") != ways[j][0].get("name", ""):
                continue  # (side-by-side one-way streets with different names are separate streets, not one road)
            if count / samples[i] >= 0.6 and pairs.get(j, {}).get(i, 0) / max(1, samples[j]) >= 0.4:
                done.add((i, j))
                mid = xy[ways[i][1][len(ways[i][1]) // 2]]
                seps = sorted(apart[(i, j)] + apart.get((j, i), []))
                sep = seps[len(seps) // 2]
                free = sep - (width(ways[i][0]) + width(ways[j][0])) / 2  # (what the median is wide, if each half is its lanes wide)
                note("dual_carriageway", mid, roads=[ways[i][0].get("name", ""), ways[j][0].get("name", "")], ways=[i, j],
                     tunnel=ways[i][0].get("tunnel") == "yes", highway=ways[i][0].get("highway"), apart_m=round(sep, 1), median_m=round(free, 1))

    # --- ramps with something in the way: each ramp followed along its length (through the short ways it is drawn in) ---
    def follow(i, j, step, limit=RAMP_LOOK):
        """The pieces of road from index j of way i going step, on through any road that simply carries on (up to limit m):
        [(way, node a, node b, metres along to a)]"""
        out, total, used = [], 0.0, set()
        while total < limit and i not in used:
            used.add(i)
            r = ways[i][1]
            while 0 <= j + step < len(r) and total < limit:
                a, b = r[j], r[j + step]
                if a in xy and b in xy:
                    out.append((i, a, b, total))
                    total += math.hypot(xy[b][0] - xy[a][0], xy[b][1] - xy[a][1])
                j += step
            end = r[j]
            onward = [(w, k) for w, k in at[end] if w != i]
            if len(onward) != 1 or end in ring_nodes:
                break
            i, j = onward[0]
            r = ways[i][1]
            step = 1 if j == 0 else (-1 if j == len(r) - 1 else 0)
            if step == 0:
                break
        return out

    starts = []  # (kind, way, index, step, the junction's place)
    for n in ring_nodes:
        for arm in arms_at(n, skip=ring_ways):
            if arm["leaves"] is not False:
                starts.append(("ring_exit", arm["way"], arm["at"], arm["step"], xy[n]))
    for n, entries in at.items():
        if n in ring_nodes:
            continue
        for arm in arms_at(n):
            if ways[arm["way"]][0]["highway"].endswith("_link") and len(arms_at(n)) >= 3:
                starts.append(("ramp_out" if arm["leaves"] is not False else "ramp_in", arm["way"], arm["at"], arm["step"], xy[n]))
    for kind, i, j, step, place in starts:
        met = []
        for (w, a, b, along) in follow(i, j, step):
            for event in events.get((w, frozenset((a, b))), ()):
                met.append({"relation": event["relation"], "road": event["road"], "levels": event["levels"],
                            "along_m": round(along + math.hypot(event["at"][0] - xy[a][0], event["at"][1] - xy[a][1]), 1)})
        met.sort(key=lambda e: e["along_m"])
        note("ramp_path", place, ramp=kind, way=i, name=ways[i][0].get("name", ""), level=level(ways[i][0]), in_the_way=bool(met), meets=met)

    # --- the census ---
    kinds = defaultdict(list)
    for item in found:
        kinds[item["kind"]].append(item)
    print("%d roads, %d places tagged" % (len(ways), len(found)))
    for kind, items in sorted(kinds.items(), key=lambda kv: -len(kv[1])):
        extra = ""
        if kind == "roundabout":
            small = sum("ring too small" in x["flags"] for x in items)
            mixed = sum("mixed levels" in x["flags"] for x in items)
            extra = "   (ring too small: %d; mixed levels: %d)" % (small, mixed)
        elif kind in ("ramp_diverge", "ramp_merge"):
            left = sum(x["side"] == "left" for x in items)
            extra = "   (on the right: %d, on the left: %d)" % (len(items) - left, left)
        print("%5d  %-18s%s" % (len(items), kind, extra))
    print()
    blocked = [x for x in kinds.get("ramp_path", []) if x["in_the_way"]]
    print("ramps followed: %d, with a road to go under or over within %d m: %d" % (len(kinds.get("ramp_path", [])), RAMP_LOOK, len(blocked)))
    for x in blocked[:8]:
        print("  %-9s %.5f, %.5f  %-24s level %d  meets %s" % (x["ramp"], x["at"][0], x["at"][1], x["name"], x["level"],
              "; ".join("%s %s (%d level) at %.0f m" % (m["relation"], m["road"], m["levels"], m["along_m"]) for m in x["meets"])))
    print()
    for kind in ("roundabout", "ramp_diverge", "ramp_merge", "split_implied", "dual_carriageway", "underpass", "crossing_unlinked"):
        for x in kinds.get(kind, [])[:5]:
            print("  %-17s %.5f, %.5f  %s" % (kind, x["at"][0], x["at"][1], {k: v for k, v in x.items() if k not in ("kind", "at", "ways", "link")}))
    if target:
        with open(target, "w", encoding="utf-8") as f:
            json.dump(found, f, ensure_ascii=False)
        print("\nwritten:", target)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(*sys.argv[1:3])
