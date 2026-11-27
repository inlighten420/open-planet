# Road audit: the game's roads against real LiDAR scans (2026-10-20)

What the game builds, measured against what is really there, in three places. The scans are only the measuring tape: they never ship
with the game. Measured with `Tools/lidar_roads.py` (heights, grades, bumps, lean, junction tilt, where the road disappears) and
`Tools/road_lean.py` (the game's own surface, metre by metre). History: `D:\GeodriveMaps\lidar_history.csv`.

| Place | Scan | Licence | What it is |
|---|---|---|---|
| Knooppunt Lunetten, Utrecht | AHN4 tile 31HZ2_19 (bridges: class 26) | public domain | a motorway interchange, flat land |
| Monaco, all of it | France LiDAR HD, 14 tiles of 1 km, 2021 flight (bridges: class 17) | Etalab 2.0 | a dense hill city, tunnels, decks |
| Honolulu downtown | USGS/NOAA 3DEP 2022-23, 30 tiles of 500 m (bridges: class 17) | US public data | a city, the H-1 viaducts and ramps |

The game was run as players see it (dev build of 2026-10-20: ramp builder, 5% lean cap). Honolulu's scan heights stand ~23 m from the
game's (the ellipsoid, not sea level): one offset per area is taken out first, so every number below is a shape error, not a datum.

## The ranking (worst for a driver first)

### 1. Junctions that tilt or spike: the "hiccups"
| | junctions measured | tilting 3%+ more than the real ground | worst (game / real) |
|---|---|---|---|
| Monaco | 330 | 30 (9%) | 55% / 6% at 43.73743, 7.42282 |
| Honolulu | 436 | 32 (7%) | 31% / 3% at 21.31618, -157.86564 |
| Lunetten | 10 | 1 | 4.5% / 0.2% |
Round the Aureglia ramp (Monaco) 16 of 25 junction surfaces tilt over 6% (`road_lean.py`). Along the roads between junctions the game is
*smoother* than the real roads (below), so the jolts a driver feels are at the junctions.
**Stage:** junction heights (the solver at nodes, `RoadHeights.cpp` / `RoadStacks.cpp`) and the junction surfaces (`RoadMesh.cpp` fillers,
which `RoadSurface.cpp`'s lean cap does not cover).

### 2. Bridges are bumpy
How much a road bends up and down over 10 m (95%), game / real:
| | Lunetten | Monaco | Honolulu |
|---|---|---|---|
| motorway bridge | 1.9% / 0.3% | | |
| trunk/primary bridge | | 1.6% / 2.6% | 7.5% / 1.4% |
| secondary/tertiary bridge | | | 4.3% / 1.7% |
| slip road bridge | 2.0% / 0.2% | 5.2% / 4.4% | 2.8% / 1.4% |
| (ground roads, for comparison) | 0.3% / 0.3-0.9% | 1-2% / 3-13% | 0.2-1.1% / 0.6-3.5% |
Real decks are smooth; ours are 2 to 10 times bumpier, while our ground roads are as smooth as or smoother than the real ones.
**Stage:** bridge heights in `RoadStacks.cpp` (spans are held weakly, `SpanWeight` 1, and pulled by their approaches).

### 3. Roads under decks and covers (Monaco's "underground")
Mapped roads with no ground under them for 10 m or more, that the map does not call tunnels: Monaco 77 spots, Honolulu 72. Worst:
Boulevard du Larvotto by the beach decks 10 m too high (43.74932, 7.43723); Rue Louis Auréglia 10 m too low (43.73654, 7.41971);
Liaison Marquet 8 m off; Honolulu's Lunalilo Freeway 3-4 m too high where it runs under structures (21.3074, -157.8511).
**Stage:** the graph (`RoadNetwork.cpp` never reads `covered=*`; `building_passage` is an ordinary road) and the heights (nothing
special for decks, car parks or landfill).

### 4. Ramp and bridge heights
- Lunetten: ramps 2-2.6 m wrong both ways: the ramps up to a flyover don't climb enough, the ones that stay down are lifted.
- Monaco: Pont Sainte-Dévote 10 m too high (43.73784, 7.42034); Avenue Princesse Grace's bridge 6 m too low; Rue du Portier's ramps 2-4 m.
- Honolulu: slip roads to the H-1 2-4 m too high; Nuuanu Avenue's bridge 5 m too high; Pali Highway's 3 m.
**Stage:** `RoadStacks.cpp` (clearances and approaches), `LevelRampHeights` / `FindRampSites` (`RoadReroute.cpp`): no rule knows which ramp
goes up to a bridge.

### 5. Slopes on short ramps and main roads (Monaco)
Grade error over 20 m (95%): Monaco slip roads 10.8%, trunk/primary 8.7%, streets 8%; Honolulu 2-5.5%; Lunetten 2-4%. Monaco's short,
steep, stacked roads are where the slope is most wrong. **Stage:** heights (design grades and the stack solver).

### 6. No camber
Real roads lean 2-4% across (95%: 4-7%: the crown that sheds rain, more in a slip road's curve); ours are flat (0.5% motorway, 0.4-1%
streets). The extreme leans (a ramp's half at 83-98%) are fixed by the 5% cap. **Stage:** `RoadSurface.cpp` / `RoadMesh.cpp` (no crown).

### Good already
- Heights on ground roads: median 0.4-0.5 m, 95% 2.3-3 m (Monaco 0.42 / 2.86, Honolulu 0.51 / 2.40, Lunetten 0.85 / 2.56).
- Tunnel mouths in Monaco: median 0.9 m off, 95% 4.7 m.

## How the kit reads a scan (and its limits)
- The real surface under a road point is the median of the scan's points within 1.5 m, split into levels 1.5 m apart (a road and the road
  or wall over it): the level nearest the road's own height. Where two levels are close this can pick the wrong one.
- Lean and junction tilt are planes through one level's points only (round the road's real height, outliers dropped).
- Over a tunnel the scan sees the hill: a tunnel's mouths are its ends, where the ground comes down to within 5 m of the road.
- Junctions whose roads' points lie almost in a line are skipped (no plane says how they tilt).
- Under a bridge the scan sees the deck: those stretches are left out.

## Next
`docs/ROAD_PATTERNS.md`: the numbers real roads keep (junction plateaus, deck smoothness, ramp climbs, camber), then templates in the
order above, each measured with this kit before and after, learned on Lunetten + Monaco and checked on Honolulu.
