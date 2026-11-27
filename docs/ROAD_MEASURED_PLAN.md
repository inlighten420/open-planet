# The measured map: plan

DRAFT for the user to check in the game (2026-11-17). Nothing in the game's code is changed; four new tools in `Tools/`.

## The idea

The road plan stays as it is: **read → tag → straighten → heights → mesh** (ROAD_BUILDER_PLAN.md, ROAD_ALIGNMENT_PLAN.md).
One step is added in front: **measure**.

OpenStreetMap is hand-drawn. It knows *what* is there (names, classes, what joins what, tunnels, one-ways) and that stays
the base: no other free map of the whole world is better (Overture is the same lines repackaged; surveyed official maps
exist only in a few countries). What the map does not hold is *where exactly the road is* and *how wide it is*. Today the
game guesses both from rules.

A LiDAR scan shows the road itself. So where a scan exists, the game stops guessing: the scan moves the map's road points
onto the real road and gives each road its real width. This is done once, when a map is packed, and written into the map
itself (moved points, a `width` tag). The road builder reads the map as before and needs no change. Where there is no
scan, nothing changes.

## What was measured (Monaco, France's LiDAR HD, 77 km of open road)

The measurer finds a road's two edges in the scan: where the ground steps up going outward (a kerb, a wall's foot) or
stops (a building, a parapet, parked cars), followed along the street. Both edges are found on 67% of the open road,
one edge on another 23%.

| | Today | Measured map |
|---|---|---|
| The game's line from the middle between the real edges (median) | 0.75 m | 0.50 m |
| The game's road pokes over 0.5 m past a real edge | 39% of the length | 25% |
| ... over 1.5 m past a real edge | 18% | 7% |
| Real road left unfilled, over 1 m | 62% | 50% |
| Road board, things to look at (one run each; runs differ by a few) | 115 | 108 |

What it says:
- **Position is mostly fine.** The hand-drawn line is typically 0.6 m from the real middle. Only the worst 5% are 2.75 m
  or more off. 2474 of 7327 road points moved, typically 0.5 m, 96 of them over 2 m.
- **Width is the big miss.** The game's width is a guess from class and lanes, and it is over 2 m wrong on about half
  the roads: too wide (through kerbs, into buildings) or too narrow. 298 of 1230 roads got a measured width so far.
- The measurer agrees with itself: started from a line pushed 1 m aside, it finds the same edge within 0.25 m 94% of
  the time.

Measured widths by kind of road (Monaco; these become the rule tables for places with no scan, step 6):

| Road | Roads | Measured width, median (middle half) |
|---|---|---|
| residential, one-way | 44 | 5.0 m (4.2-6.6) |
| residential, two-way | 36 | 7.3 m (6.4-8.0) |
| service, two-way | 43 | 5.2 m (4.7-6.0) |
| service, one-way | 17 | 4.2 m (3.9-4.8) |
| tertiary, one-way, 2 lanes | 21 | 5.5 m (5.0-7.0) |
| tertiary, two-way, 2 lanes | 16 | 8.6 m (7.4-9.5) |
| secondary, one-way, 2 lanes | 17 | 7.8 m (6.0-8.6) |
| secondary, two-way, 2 lanes | 19 | 9.0 m (8.3-9.5) |
| primary, two-way, 2 lanes | 24 | 8.0 m (7.1-9.1) |

## How it works

1. `Tools/road_measure_cloud.py`: keeps every scan point within 14 m of a mapped road (once per area).
2. `Tools/road_measure.py`: every 2 m along every street, a cross-section of the scan 12 m either side. The two edges
   are followed along the street. Not measured: tunnels and covered roads, bends tighter than 25 m radius (the
   cross-section reads the bend's other arm), roundabout rings (their template lays them).
3. `Tools/road_measured_map.py`: turns edges into corrections.
   - A road goes down the middle between its edges, when the space fits it (0.5 to 1.75 times its expected width).
   - Two roads side by side in one space (the halves of a dual road with a painted median) share it.
   - A space much wider than the road (a square, a pit lane beside it): the road is only pushed inside it.
   - A junction's point is moved to suit every street through it. No point moves over 4 m.
   - A road's width is the median between its edges, away from junctions (12 m), from at least 12 m of road.
4. `Tools/osmpbf_edit.py`: writes a copy of the map with the points moved and `width` + `width:source=lidar` set.
   Everything else in the file is carried over byte for byte.
5. `geotile packpbf` packs it as a region, as for any map.

Proof picture: `Tools/road_measure_proof.py` (the game's roads on the scan, today's beside the measured map's).
Self-check: `Tools/road_measure_selftest.py`. Everything for Monaco is in `D:\GeodriveMaps\measure` (`run_after.sh`
rebuilds and scores it; `look.ps1 measured|today` starts the game on either map and puts the game's own map back after).

## First look in the game (2026-11-17)

The user drove it: widths look right, curves better; complex junctions worse (a roundabout with one road into a tunnel
and one over it, junctions inside tunnels), and some areas under tunnels. Cause: 70 tunnel and bridge end points and 13
junctions where levels meet had been moved while the tunnel or bridge itself was not, so the line kinked at the mouth.
Rules added (Tools/road_measured_map.py `held_points`, AGREE, FADE):
- never moved: any point of a tunnel, bridge or covered road; a point where roads on different layers meet; a
  roundabout's ring; a junction a `_link` road meets;
- a junction moves only when every street through it agrees on the move within 0.5 m;
- each street's move fades out over 20 m towards a point that stays.

Points moved 2474 → 2214 (over 2 m: 96 → 58); the game's road past a real edge by over 0.5 m: 25% → 26% (the fit
kept). The road board only measures heights at junctions, not their shape, so the user's eye is the test here.

Second look (the user): "better, not perfect". Monaco's knots of levels are the hard case; most places should be fine.
So the next test is an ordinary city (step 3), not more Monaco.

## Tunnels fitted to their mouths (2026-11-17, the user's idea)

The scan can't see inside a tunnel, but it sees both mouths. Tools/road_measured_map.py `tunnel_moves`, `tunnel_widths`,
`stacked`:
- a tunnel's mouth moves with the measured road outside it; "levels meet, stay" now only holds real knots (three roads or
  more on different levels);
- each point inside takes a blend of the moves either side of it by distance along the tunnel (a junction inside sits
  between the tunnels it joins); a tunnel ending in a knot that stays fades to 0 there;
- a tunnel gets the narrower of the widths measured at its two mouths;
- a tunnel or bridge with another on a different level within 15 m (stacked, not meeting) stays whole as the map has it,
  position and width: moving or resizing a stacked tunnel (the Rocher's Albert Ier / Rocher-Fontvieille / Rocher Nice)
  changed the knot's spacing, 8 places a truck no longer fitted under the tunnel above.

Monaco: 116 of 1181 tunnel points moved (median 0.66 m, at most 2.25 m), 22 of 323 tunnels given a width. Board 111
(today's map 115). The fit to the kerbs is unchanged (26% of the length over 0.5 m past a real edge).

**Fallen through the world, in a deep tunnel** (Godot/main.gd): the rescue looked for the nearest road by distance along
the ground, which where a street crosses over a tunnel is the street, and put the car on it. Now a car only counts as
fallen with nothing solid under it, and R in a tunnel on a solid floor rights the car where it is. Test:
`--deeptunneltest=lat,lon,height`. Before: thrown out of 3 of 4 tunnels tested (Rocher Albert Ier 0.7 m over the sea, under
Avenue de la Porte Neuve; Albert II under Avenue Pasteur; Rainier III under Rue Plati). After: all 4 stay, after R too; a
car 40 m under the ground with no tunnel is still put back on the road.

## Known weak spots (found, not yet solved)

1. **Dual roads recognised less often**: stretches tagged dual road 73 → 55. With real (often narrower) widths the gap
   between two halves can pass the 6 m limit in RoadCarriageways. Look at which stretches, and whether they really have
   a wide median.
2. **Only 298 of 1230 roads have a width.** A width is per whole map road (way), needs both edges and is skipped near
   junctions, so short roads get none.
3. **Hairpins, tight bends and knots of roads** are left to the map. The Fairmont hairpin gets its straights' width.
4. **Parked cars count as an edge.** Right for where a car can drive, wrong for the kerb-to-kerb width.
5. **Kerbs only.** A road with no kerb and no wall (a country road with grass verges) has no step to find. Monaco
   doesn't test that. The scan's brightness (asphalt is dark) was tried first and works where the pavement is a
   different material; it is the second clue to add for kerbless roads.

## Steps for whoever carries this on

Each step is scored on Monaco with `run_after.sh` (the table above) and three board runs, and goes in only when it is
better and breaks nothing. General rules only, no per-spot fixes.

1. **The user's look** (`look.ps1`): done twice; better, not perfect. Monaco's knots are left to the levels template.
2. **Weak spots 1 and 2**: widths per piece between junctions, not per way; a road with one edge found takes its width
   from the other side's expected half; explain the dual-road change and fix the rule that is wrong.
3. **A second country, a different scan**: the Netherlands (AHN4 Lunetten, already in `D:\GeodriveMaps\lidar_nl`) and
   Honolulu (`lidar_honolulu`). The same code, the same table. England needs a check first: the game's England heights
   are a 1 m ground grid, too coarse for kerbs; the Environment Agency's point clouds may do.
4. **Kerbless roads**: add the brightness clue (weak spot 5), tested on a country road in a scan.
5. **Into the packer**: `geotile measure` beside `geotile lidar`, so `geotile region` measures wherever a scan is on
   disk. Scans never ship; only the measured map does.
6. **Rules learned from measurements**: `Tools/make_rules.py` fills each country's width table from the measured roads
   (the table above), so places with no scan get widths that were measured somewhere, not guessed.
7. **Junctions from the scan**: the kerb line round a corner gives the real corner radius and the junction's real
   outline: the numbers for the junction templates (JUNCTION_RECIPES.md).
8. **The new builder's corridor**: where a road is measured, RoadAlign's corridor shrinks from the road's half width to
   0.5 m round the measured middle.

## Decisions for you

1. Does the measured Monaco look better in the game? (step 1)
2. Parked cars as an edge (weak spot 4): keep "where a car can drive", or aim for kerb to kerb?
3. Is the order of the steps right?
