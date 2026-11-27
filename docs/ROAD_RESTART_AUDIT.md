# The road builder: audit for a restart

> **History (2026-11-22).** Kept for what was tried and what it scored. The switches it names for shelved trials
> (`GEODRIVE_OVERLAPS`, `GEODRIVE_HEIGHTS_LAID`, `GEODRIVE_PLATE_INSOLVE` and the old-way switches) were removed in the
> clean-up, with their code: `CONSOLIDATION_PLAN.md`. The code is in git before commit `5a0ba3c`.

2026-11-17. Asked by the owner: audit everything, then decide whether to start the road algorithm again "knowing what we
know and what not to do". Nothing in how roads are built was changed for this audit. Sources: the code read end to end
(layout, heights, surface), the project's own plans and git history, and the new drivability score.

## The law

Every road is drivable by every vehicle (a car up to a 4.5 m lorry), unless the real road isn't (a signed low bridge, a
hairpin a lorry can't turn). The road is built and judged first, on its own. The ground is fitted to it afterwards.

## The judge

`--drivecheck` (docs/DEVELOPER_GUIDE.md §9; Core/GeoWorld/RoadScan.cpp, `bRoadsOnly`) scores the built surface with the
ground ignored. `--roadsonly` makes only the roads solid. Runner: `D:\GeodriveMaps\drive\drive_check.sh` (history in
`results.txt`).

Monaco, 78.5 km, the stored solve: **81.6% drivable**, 20 faults per km.

| Fault | Count | Where | Cause (stage) |
|---|---|---|---|
| Holes | 603 (354 over 30 cm in) | 78% at junctions | Surface: stitched from parts |
| Jolts | 418 | 77% at junctions | Surface: heights differ per part |
| "Headroom" | 29 | most are a second surface 25-45 cm above | Surface: parts overlap (not low bridges) |
| Leaning over 8% | 63 | 71% at junctions | Surface |
| Bends under 10 m | 256 | service and residential | Layout: the map's line is kept |
| Too steep | 191 | main roads at 8-14% | Heights: rules that can be relaxed; partly the real Monaco |
| Launches | 24 | | Heights |

The measured map (ROAD_MEASURED_PLAN.md) scores the same (81.4%): it fixes where a road is and how wide, not these.

## What the audit found

**The road never reads the ground the game builds.** Only the elevation data, as a clue to the road's height. Road-first is
already the structure.

**The surface is stitched from six kinds of part** (Core/GeoMesh/RoadMesh.cpp): a ribbon per road, a fan per junction, a
flat plate per junction cluster, paving in gaps, dead-end caps, skirts. About 40 constants decide where each stops.
Holes are the seams:
- a junction's fan only has corners at each road's mouth, so a road that bends or changes width at the node loses its
  outer corner (no corner is made at all for a gap over 170°);
- corners are worked out as if roads were straight, but mouths sit on the real curved line;
- a fork is clipped point by point, rows 2.5-10 m apart, leaving slivers.

**The shared height field gives different heights for the same spot** depending on which part asks (its own reference
height, the lean limit applies to ribbons but not fans; RoadSurface.cpp:244-259). Cluster plates ignore the field and may
sit 60 cm off. The comments say "touching pieces always agree"; they don't. That is the jolts.

**No height rule is a guarantee.** The grade limit is the only hard one, and three relaxations let it go to 50%
(measured roads 1.5x; never below the land's own slope; the earthworks budget). Crest, dip and headroom are weights.
Headroom aims at exactly 5.0 m surface to surface, the score's own minimum: no margin. After the last clip come the stacks,
the sea clamp, the ramp pass and the seam join, and nothing checks again.

**Time budgets make runs differ.** The stacks step stops on a wall clock (4 s, or 60 s when stored) and writes whatever it
has.

**Crossing roads on the same level rank are never separated**, nor a loop ramp over its own road, nor anything within
45 m of a shared node.

**Bends:** the default builder keeps the map's line; corners may be cut 1.5 m at most (a 90° corner comes out about 3.6 m
radius). The new builder (`--roads=new`) floors at 6 m. Nothing aims at what a lorry can turn.

**A state bug:** "this road is on LiDAR ground" is neither stored nor recomputed, so a stored solve is judged against a
stricter steepness limit than a fresh one (104 vs 191 on the same heights).

**The checks the builder owns are not used by it.** The vehicle sweep runs only in a debug dump.

## The history, in one table

| Approach | Gain | Why it stalled |
|---|---|---|
| Solver + repair passes (Oct 12-20) | Monaco board 180 → 114 | fixing one spot broke another |
| Templates (Oct 22-23) | board 178 → 110; rings and T-junctions right | slip lanes, forks, "levels meet" have none; three "scrapped" passes still run |
| Alignment builder (Oct 23-24) | bends under 6 m 262 → 14 in the prototype | only stage 1 in the game; helped Monaco, hurt London |
| Tagger, new order (Oct 25) | 76-93% of junctions template-built | board unchanged |
| Measured map (Nov 17) | past a real kerb over 1.5 m: 18% → 7% | knots; Monaco only |

Seven approaches, and **none changed how the surface is made**: the plans called the mesh "not part of the problem". The
old score (the board) measured heights at junctions, not whether the surface can be driven, and once got worse when
better data went in. The junction surface was the audit's number one fault on 20 October and still is.

## What not to do again

1. Build, then repair. No pass runs after the last check.
2. Laws as weights. A law is a hard limit with a stated order of priority when two can't both hold.
3. Wall-clock budgets. The same input gives the same road.
4. One big solve trading roads against each other (a 31,000-point interchange never settled).
5. A surface stitched from parts with their own outlines. A height that depends on who asks.
6. A score that measures agreement with the ground, or one the builder doesn't aim at. One yardstick, the same for
   builder and judge.
7. Per-spot fixes; a fix that isn't scored on several cities.
8. Trusting elevation data at tunnel mouths, under buildings and decks, or inside a hill.
9. State that is neither stored nor recomputed.
10. Plans kept beside code that says otherwise.

## What to keep

Reading the map (ways, widths, speeds, layers, loose ends, tunnel tidy-up); the tagger; the dual-road, roundabout and
T/crossroads templates; the design tables; the ground-data fixes (under buildings, mouths, canopy); the exact grade clip
(`LimitGrades`); finding stacked pairs (`FindLevelPairs`); the solve store; the measured map as the step in front; the
scan and the sweep as judges.

## Verdict

Not a restart of everything. **Keep the front half (read, tag, templates, measure). Rebuild the back half (heights,
surface) and the bend rule**, new code beside the old (`--roads=`), the old one staying until the new one wins on the
score in five cities.

1. **Score first.** One steepness yardstick (the class limit, or the real road's own slope where a scan measured it);
   store the measured flag; label each road with the biggest vehicle that fits, so real hairpins and signed low bridges
   are limits, not faults; put the score on the board's five cities.
2. **One skin.** Per level, merge every road's footprint into one outline, triangulate it, and take heights from one
   field that gives one height per spot per level. Junction corners, forks, gap paving and caps become the outline, not
   parts. Prove it on one Monaco junction (holes and jolts to zero there) before the rest.
3. **Heights by hard rules.** Junction heights agreed first; each road smoothed between them; the grade clip with no
   relaxation it can't justify from measured ground; a fixed box between levels with margin (5.5 m, not 5.0); the score's
   own check as the last step. No clock.
4. **Bends.** A lorry's turning circle where the road's class carries lorries, else the vehicle label.
5. **A robot drives it** (car and lorry, every road and every turn, roads only) as the final proof.
6. **Then the ground**, by one rule: clear of every vehicle box, meeting the road's edge, filling the rest.

## Progress

**Step 1 (score first), done 2026-11-17.**
- "On LiDAR ground" is now worked out before a saved solve is read back (Terrain::ComputeRoadProfiles). Fresh and saved
  runs agree: too steep 104/191 → 101 on both.
- Each road gets the biggest vehicle that fits it (car, van, lorry: Core/GeoWorld/RoadScan.h `RoadVehicles`) and the one
  it should take (a lorry on through roads and streets, a van on service roads and `hgv=no`). A bend or low ceiling is a
  fault only below what the road should take; `maxheight` lowers the room needed.
- Monaco, three runs each, all within 0.1%: today 84.2% drivable (603 holes, 418 jolts, 101 too steep, 199 too tight, 28
  headroom); measured map 84.2%. Lorry roads a lorry can't use: 13.7 km today, 12.8 km measured.

**Step 2, one skin: the proof** (`Tools/road_skin.py`, Python, on the game's own roads and today's triangles).

| Junction | Today: hole samples | One skin: holes | Skin: jolts over 2.5 cm | Skin: worst lean |
|---|---|---|---|---|
| Avenue Albert II (flat, 55 roads) | 81 | 0 | 0 | 0.6% |
| Boulevard d'Italie (hill, 6-48 m) | 64 | 0 | 0 | 2.7% |

The skin also paves a service road that today has only its end cap, and follows the roads where today a junction plate
paves more than they do. Its rules: the roads swept to width and merged per level; gaps under 3 m paved only between
roads within 0.5 m in height; corners rounded at each junction by its kerb radius, using only the roads that meet there
(rounding the whole outline filled real islands); heights blended by class and closeness, only between roads at about
the same height there (a hairpin's other arm never tilts a road). Not yet tested: crossings at different levels, tunnel
mouths, bridges.

**Step 2 in the game** (Core/GeoMesh/RoadSkin.cpp, `--surface=skin`; Clipper2 1.5.4 and CDT 1.4.5 in Core/third_party).
It runs after BuildRoads and replaces only the drivable surface and its skirts (markings, junction areas unchanged).
First Monaco run (today's map): 84.2% → 86.3% drivable; holes 603 → 253; headroom 28 → 11; jolts 418 → 409; leaning
62 → 110; 9-10 s to build (too slow for loading).

What the remaining faults are:
- 142 of the 253 holes are where two roads of one level are drawn on top of each other at different heights (Boulevard
  du Larvotto: its two halves 4.5 m apart, each 9.5 m wide, one 3-5 m lower diving to its tunnel). No surface can fix
  that: the layout must (widths, positions, or the two made separate levels).
- Jolts are not in the road heights (77 km of profiles have 14 slope breaks over 5% in 0.5 m). They come from building
  the surface: wherever it blends between roads at different heights over a few metres, its slope changes faster than
  a wheel takes (the old surface does the same at its seams).

Tried and taken back out (each made it worse, measured): fading neighbours out inside a road over 1 m (jolts 409 → 817);
a smooth "level here" instead of the nearest road (→ 458); each road's own height inside it with a soap film between
(→ 717). Each made sharper transitions somewhere else.

Slits (2026-11-17): where two roads of one level touch at heights over 50 cm apart, the skin leaves a 10 cm slit
instead of a wall of triangles (445 in Monaco). 86.4% drivable; jolts 364, leaning 52, headroom 9; holes 303 (the slits).

Load time: the game had been running a Debug build of the extension since late October (unoptimised). Built Release,
Monaco loads in 9.5 s with stored road heights (was 50-61 s) and 16 s with a fresh solve (was 110 s); the skin takes
1.7 s (was 9-12 s). Same score.

Stacked roads (2026-11-17): roads of one kind whose footprints overlap more than 1.5 m apart in height (the Rocher
tunnels: Albert Ier 7 m under Rocher Nice) are never joined into one level, so no skin spans the drop (89 pairs in
Monaco). 87.9% drivable, holes 303 → 149, launches 34 → 23, leaning 52 → 45; "headroom" 9 → 35: where the two now
separate skins still overlap near the fork they part at, and the map's too-close roads (Larvotto). Tried and taken out:
letting only the more important road's skin pave that overlap (headroom 21, but holes 201, 87.7%).

Next: heights from one smooth solve over the whole skin (a fitted surface that keeps slope changes gentle, every
road's centre held to its own height), and the build made fast (coarser grid where flat, levels in parallel).

Junctions and widths (2026-11-18): `Tools/junction_check.py` finds junctions whose roads overlap at different heights (43),
drawn as two points (78), sharp or crowded; the "junction platform" (Core/GeoRoads/RoadMeet.cpp, docs/JUNCTION_RECIPES.md
section 5: the main road keeps its profile, side roads land on it, close points are one junction) took height clashes to 35
but holes only 150 -> 136. Reading RoadScan showed a "hole" is surface at the wrong height (over 0.5 m above or 1 m below
the road), not missing surface: 71 were sampled past the skin's edge, where a road tapers out wider (HalfWidthAt) but the
skin swept its plain width, so the check landed on the skirt. The skin now sweeps the tapered width: 136 -> 67 holes,
87.7% -> 88.6% drivable, skin 1.31 -> 1.41 s. Left: roads overlapping or touching others at different heights (layout),
and hairpin arms overlapping themselves.

Heights laid road by road, a trial (2026-11-18; Core/GeoRoads/RoadLay.cpp, `GEODRIVE_HEIGHTS_LAID=1`, never stored; the
whole-network solve still runs first and is the default). Streets are chained through junctions, laid biggest first, each
once (a banded smooth fit to its ground, clipped to its grade limits, twice); points already laid by a bigger road are fixed,
and a point on a laid road's surface (the overlap ties) takes its height. Monaco, same drive check: whole-network solve 88.7%
(66 holes, 351 jolts, 30 launches); laid 86.0% at first, 87.4% with the ties (90 holes, 443 jolts, 44 launches). The lay itself
takes under 0.2 s (the smooth solve it would replace: seconds). Why it is behind: the stacks' solve still moves 9988 of 12804
points in Monaco (everything leading on to a bridge or tunnel), so the lay is only its starting point there; and where the
ground data is wrong for the road (Boulevard du Larvotto's east end reads 6 m then 21 m, Entree Parking de la Costa) a street
laid alone follows it, where the network solve was held by its neighbours. Next: reject ground readings a road could not
follow before laying, lay bridges and tunnels by rule too, and test a city with few stacks.

## 2026-11-21: split by fault, five algorithms

The owner's direction: one algorithm per kind of fault, each built beside the old code, scored on the drive check in Monaco,
Cape Town and London before the next. Every fault was first sorted by its cause on the real surface
(`Tools/drive_jolt_causes.py`, `Tools/drive_fault_where.py`, `Tools/drive_level_faults.py`).

| # | Algorithm | What it decides | Where | State |
|---|---|---|---|---|
| 1 | Roads | each road's height along its line | RoadHeights.cpp (kept) | 9 kinks left in Monaco; the whole-network solve stays until the road-by-road lay (RoadLay.cpp) is tested behind plates |
| 2 | Junctions | one plate where roads meet, every road locked on; a road leaving in a narrow V stays on the bigger road until clear (the gore) | RoadPlates.cpp (`GEODRIVE_PLATES=1`), RoadMeet.cpp | T-junctions and crossroads as plates; ramps, slip lanes, forks by the gore rule |
| 3 | Surface | the height of the whole skin, solved at once | RoadSkin.cpp `SolveSurface` (`GEODRIVE_SKIN_SOLVE=1`) | built |
| 4 | Levels | roads over each other kept apart with room | RoadSkin.cpp slits and stacked pairs | a hairpin's own arms kept apart; crossings short of room and roads drawn on top of each other still to do |
| 5 | Shape from above | bends a vehicle can turn | RoadAlign.cpp (`--roads=new`, October's) | scored for the first time: it helps all three cities |

**The surface solve.** Per level, every corner of the mesh gets its height at once: what is paid for is the kink across each
edge between two triangles (a flat tilted surface costs nothing, however steep); each road is held level across its width and
let go over the last quarter to its edge and in the paving between roads; a junction's plate is held across its whole area.
Smoothing length 1.2 m (longer is worse: 5 m 88.6%, 3 m 89.8%, 2 m 90.6%, 1.2 m 91.0% on Monaco), 300 rounds of conjugate
gradients from the blended heights. Jolts from blending between roads: 160 -> 54 in Monaco.

**The judge, corrected four times** (each made old scores look worse than the roads were):
- even steps along the whole road (uneven steps read as jolts on steep roads);
- a road's end sample looked for 10 cm in from its end line (65 of London's 90 holes were the end line itself);
- real hills (the owner, 2026-11-21): a road no steeper than the land under it (within 2%, never over 33%, not a bridge or a
  tunnel) is counted, not a fault. Cape Town: 2056 stretches;
- lorries keep to the through roads (the owner, 2026-11-21): a lorry must fit motorway to tertiary; every street and lane
  below needs a van. A back street too tight for a lorry is not a fault.

**Scores** (drive check, roads only, one skin; `D:\GeodriveMaps\plates\cities.sh`):

| | Monaco | Cape Town | London |
|---|---|---|---|
| Today's surface, old judge (morning) | 88.7% | 88.0% | 97.2% |
| Today's surface, corrected judge | 90.2% | 91.4% | 97.8% |
| + plates + surface solve | 92.5% | 94.6% | 97.9% |
| + the bend builder | 93.0% | 95.7% | 99.2% |

Cape Town: jolts 1739 -> 236, holes 320 -> 187, too tight 433 -> 222. London: jolts 127 -> 35, too tight 1063 -> 466.

**Speed.** The outline's curves are drawn to 1 cm (they were drawn to a quarter of a millimetre: 490 points a circle at a
12 m kerb radius) and a road's straight runs go in as straight lines: London's outline 57 s -> 21 s. Left: London's skin is
still about 65 s with the solve (outline 29 s, mesh 11 s, solve 22 s): it belongs in the bake (solve once, store).

**Left** (Monaco, everything on, about 460 faults): jolts 137 (steps where one road's wheel line runs onto another at a
different height; slip lanes), too steep 85, too tight 81, leaning 45, holes 40, launches 33, headroom 30. Next: roads that
cross or lie on top of each other (about 38 holes and headroom faults), then the launches (the bend builder adds 5).

### 2026-11-21, afternoon: one speed yardstick, the gore, a step shelved

- **How fast a road is driven is one rule** (`georoads::DrivenSpeed`, RoadDesign.h): its signed limit and 10 km/h over it;
  its class's typical speed only where the map has none. The drive check judged a town's main road signed 50 at its class's
  100 (four times the lift): Monaco's launches 33 -> 7. And whoever lays a landing (RoadPlates, RoadMeet) now asks the same
  rule: they laid for 40 km/h what the check judged at 70.
- **The gore** (RoadMeet.cpp): a road leaving a bigger one in a narrow V stays on its surface until its tarmac, edge to
  edge, is clear of it (not just its middle), ramps and slip lanes included, tunnels' and bridges' own forks too; landed up
  to twice as sharp as comfortable where there is no room, left as it was beyond that. Monaco holes 48 -> 40; about level
  overall.
- **Shelved: one level, one surface as a pass after the heights** (RoadOverlaps.cpp, `GEODRIVE_OVERLAPS=1`). The smaller
  road taking the bigger road's height wherever their tarmac overlaps. Forced: Cape Town holes 216 -> 152, launches
  206 -> 395, jolts 247 -> 397. Only where it can be done gently: nothing (holes 212). The overlaps that make holes are the
  ones with no room to ease. **A pass after the heights cannot fix them** (what not to do, 1).

**Final scores of the day** (corrected judge on both columns):

| | Monaco | Cape Town | London |
|---|---|---|---|
| Today's surface | 90.6% | 91.1% | 97.8% |
| Plates + surface solve + bends + gore | 93.3% | 95.3% | 99.2% |
| Jolts | 333 -> 143 | 1777 -> 247 | 128 -> 33 |
| Holes | 56 -> 44 | 357 -> 216 | 25 -> 22 |
| Too tight | 126 -> 81 | 433 -> 223 | 1060 -> 466 |
| Launches | 7 -> 7 | 85 -> 206 | 0 -> 0 |

**Worse with the new steps: Cape Town's launches, 85 -> 206.** 235 of 246 (before the speed rule) were made by the junction
steps about 10 m from a road's end (`Tools/drive_launch_causes.py`): a steep street landing on a plate that may lean no more
than 6% across any road meeting it, with no room to ease. The solver's own line is smooth there.

**What it points to.** The holes left (Monaco 44, Cape Town 216) and Cape Town's launches have one root: roads disagree
about height when their heights are first solved, and nothing after can fully mend it. The next step is the one the owner
asked about: replace the whole-network solve. Junction plates set first (from the scan where there is one, else from the
ground under the junction), then each road laid between its plates (RoadLay.cpp, the 18 November trial), roads whose
tarmac overlaps laid as one.

### 2026-11-21, evening: the height solver, corrected where it was weak (not replaced)

The owner asked for a new height solver. Measured first:
- **The road-by-road lay (RoadLay.cpp) is worse than the whole-network solve**, plates and all: Monaco 92.1% against 93.3%,
  Cape Town 93.8% against 95.3%. Each road fixed for good once laid pins later roads between points they cannot reach
  (Cape Town: 128 stretches "as steep as they must be", the worst 583%). Not built on.
- **The whole-network solve's design is sound** (one balance of rules, roads give and take). Two settings were weak:
  1. **It never settled**: it stopped at 400 iterations, 16 times short of its own aim in Cape Town. Now each whole
     street (its pieces chained straight through their junctions) is settled exactly as one line by the preconditioner, and
     the solve runs to its aim: about 2500 iterations, 5 s for Cape Town's 51 000 points. Settled, the answer is the same
     to the centimetre (so that alone changed nothing).
  2. **Overlapping tarmac was tied too weakly** (`TieGaps` in the log: after the first solve, 5835 of Cape Town's 22 506
     ties over 15 cm apart, 821 over 50 cm). Tied 20 times more firmly, in the solve, where the roads round them can give
     way: Cape Town holes 220 -> 85, jolts 266 -> 175, leaning 53 -> 28, launches 212 -> 180, too steep 419 -> 488 (the
     table by strength is in RoadHeights.cpp `FindOverlapTies`). The same rule as a pass after the heights (RoadOverlaps,
     shelved) could only trade holes for launches.
  Both behind the new stack's switch (`HeightOptions::bFirm`, GEODRIVE_PLATES=1; the stored solve's name says which).
- **The stacks step undoes ties** (Monaco: 77 over 50 cm after the solve, 179 after the stacks): the levels are the one
  algorithm still to write, as rules inside the solve.
- `GEODRIVE_NOSTORE=1` for trying a solver setting: the stored solve's name does not cover an environment setting, and two
  runs read the same stored solve.

**The plate's lean** (RoadPlates.cpp `MaxAcross`, `MaxAcrossSide`): 6% across the road through, 7.5% across a side road.
Cape Town, launches / leaning / holes: 6% across every road 173 / 21 / 90 (121 of the launches on the road through: a 9%
main street flattened at each side turning); no limit across side roads 44 / 464 / 245; 7.5%: 118 / 27 / 118. And the
drive check judges a road's lean on its own tarmac only (not a side road's first metres on the road it joins).

**Scores at the end of the day** (today's game / the new stack):

| | Monaco | Cape Town | London |
|---|---|---|---|
| Drivable | 90.6% / 93.6% | 91.1% / 95.8% | 97.8% / 99.2% |
| Holes | 56 / 42 | 357 / 118 | 25 / 21 |
| Jolts | 333 / 128 | 1777 / 140 | 128 / 31 |
| Launches | 7 / 6 | 85 / 118 | 0 / 0 |
| Leaning | 32 / 36 | 37 / 27 | 2 / 4 |
| Too tight | 126 / 81 | 433 / 223 | 1060 / 466 |
| Too steep | 90 / 90 | 385 / 444 | 0 / 0 |
| Headroom | 35 / 26 | 39 / 26 | 2 / 2 |

**Still to write:** the levels inside the solve (clearance as a rule, not a pass after, and no clock); the bends' second
pass; a side road's mouth twisting from the main road's slope to level over a set length (Cape Town's 118 launches);
roundabouts and ramps as plates; the skin in the bake.

### 2026-11-21, night: the levels, from above

The stacks step (RoadStacks.cpp) does keep crossing roads apart: all 703 of Monaco's level pairs clear, settled. The headroom
faults left were not short clearances but **layout**: the map draws a ramp, a slip lane or a tunnel on top of the road it
leaves while the two are still 0.5 to 4 m apart in height (Rue du Portier's bridge over Boulevard du Larvotto at 0.5 m).
Half a metre to five apart on one spot is nothing a height rule can make drivable.

- **Apart sideways until apart in height** (Core/GeoRoads/RoadApart.cpp `PartRoads`, with GEODRIVE_PLATES=1, before the
  junctions; GEODRIVE_NOAPART=1 to compare). Where one road lies along another (within 32 degrees) with their tarmac
  overlapping at between 0.5 and 5 m apart in height, the lesser (a tunnel before a road in the open, then its class, then
  its width) moves sideways until their edges are 0.5 m apart: none within 3 m of its own ends, easing at 1 in 6 from
  there, its heights going with it. A stretch needing over 6 m, and two lines that truly cross at such a height, are left
  whole and counted (the layout's, for the editor): Monaco 4 and 70, Cape Town 51 and 584, London 1 and 16.
  Monaco: headroom 30 -> 16, jolts 122 -> 114, too tight 81 -> 78, 93.7% -> 93.9%. The first version (let in over 3 m at
  a road's ends, and moved as far as allowed where that was not enough) made bends no vehicle turns: too tight 81 -> 115.
- **The stacks step holds overlaps as firmly as the solve** (TieWeight 1e4 -> 1e6 with the new stack): it had let go what
  the solve tied (Monaco, ties over 50 cm apart: 12 going in, 101 coming out; now 45). Holes 41 -> 32.

**Scores** (today's game / the new stack): Monaco 90.6% / 93.9%, Cape Town 91.1% / 95.8%, London 97.8% / 99.2%.

**What the road still lost is made of** (the share of each city's undrivable length, from the fault lists):

| | Monaco (4.7 km) | Cape Town (15.9 km) | London (5.8 km) |
|---|---|---|---|
| Too tight | 22% | 20% | 90% |
| Too steep | 27% | 42% | 0% |
| Jolts | 30% | 13% | 5% |
| Launches | 4% | 11% | 0% |
| Holes | 7% | 10% | 4% |
| Leaning | 7% | 3% | 1% |
| Headroom | 4% | 2% | 0% |

Three kinds of gap: a module not finished (the bends: junctions kept exactly where the map has them, the road's width
never used); seams between modules (a road steeper than the land under it, made so by the solve's other rules: Cape Town's
biggest; a steep street landing on a plate; tunnels buying clearance with slope); and the map itself (roads crossing at a
height that is neither joined nor clear). Next: the bends' second pass, then the steepness seam.

### 2026-11-21, late: the bends for the road's vehicle, and the checker's list

- **One turning circle for whoever lays a bend and whoever judges it** (`georoads::TurningRadius`, `TakesLorries`,
  RoadDesign.h): a lorry's 10 m on the roads that carry traffic through, a van's 7 m on every street below. The bend builder
  (RoadAlign.cpp) had aimed at a car's 6 m since October: 375 of London's 466 too-tight bends were 5 to 7 m on streets a van
  uses. With the new stack it lays to the road's own circle and 10% over. Too tight: London 466 -> 175, Cape Town 224 -> 109,
  Monaco 78 -> 64.
- **A street still too tight is laid again** with twice the room either side of the map's line (8 m at most), kept only if
  it cures the bend: London 223 streets, Cape Town 67, Monaco 22 (by the builder's own measure; the drive check's count moves
  less: London 175 -> 166). The checker's pattern, inside the module that made the fault.
- **The checker's list** (RoadScan.cpp `OwnerOf`; the `[Check]` log line, the fault list's `owner` column): each fault under
  the module that made it.

| Faults owned by | Monaco | Cape Town | London |
|---|---|---|---|
| Levels (roads over, under and beside each other) | 214 | 205 | 40 |
| Heights (a road steeper than its land, a crest in the open) | 13 | 411 | 0 |
| Junctions (a landing or a lean at a junction) | 42 | 195 | 5 |
| Bends | 64 | 107 | 166 |
| Surface (a kink in one road's own tarmac) | 28 | 45 | 1 |

Each city is held back by a different module. The skin is done.

**Scores** (today's game / the new stack): Monaco 90.6% / 94.3%, Cape Town 91.1% / 96.2%, London 97.8% / 99.7%.

**The owner's rule for what comes next (2026-11-21):** the modules in an order where each builds on the one before and none
goes back; then no checker is needed to mend, only to report. The order: read and tag; the lines from above; the junctions'
areas (shape only); **the heights with the junctions' plates and the levels' clearance inside the one solve** (today both
still run after it, as passes: that is Cape Town's 195 junction faults and Monaco's 214 level ones); apart sideways (it
needs the heights, and carries them with the road); the skin; the check, reporting only. A junction cannot come last: it is
where roads must agree, and decided after them it has to bend finished roads.

### 2026-11-21, the owner's first drive of the new stack, and what it found

"I can't even tell you how much better Monaco is", and new bumps where a tunnel meets a road in the open. Three picks
pasted from the game's road editor, each a general fault ("fix the algo, not Monaco"):

- **Ties that should not exist.** The firm ties (above) held roads together that are not one surface: the road out of
  Boulevard du Larvotto's tunnel, its ground at 19.2 m, tied to three roads over it at 24.5 m, its mouth standing 3 m in the
  air and its 40 m tunnel sagging 3 m and climbing 41% to it. Now two roads in the open are tied only where the ground the
  solve pulls them to agrees within 1 m, measured or not (`FirmLevelsApart`; at 2 m a chain of ties up a stepped hillside
  drew the lowest road up 1.8 m).
- **A really low tunnel stays as it is** (RoadStacks.cpp `RealLeast`): under a measured road, a tunnel that would pass
  with 3.5 m or more running straight between its ends keeps that room, and is not coaxed down to 5 m. 92 rules in Monaco.
- **A junction is one piece of tarmac, whatever meets there** (RoadSkin.cpp, the stubs): the sheets are made a level at a
  time, and where a tunnel met two open roads each level paved the junction: two sheets 30 cm apart, a lip under the wheel.
  Each road of another kind than its junction's is cut where its tarmac clears the junction; the stub joins the junction's
  sheet (99 in Monaco). At the cut both sheets are PINNED to the road (`SeamPin`), not merely held: "held" is weighed
  against smoothness, and with a roundabout 30 cm lower a few metres off the junction's sheet was laid 8 to 18 cm under what
  it was asked. Monaco jolts 101 -> 82.
- **Which road is on top comes from the heights where they are clearly apart** (RoadStacks.cpp): the map's layers are a
  local hint. Tunnel Albert II, tagged a layer under Tunnel Rainier III and passing 27 m over it, dived 33 m below its own
  line. **Monaco 94.1% -> 96.0%**, too steep 98 -> 31.
- **A tunnel or bridge no steeper than the straight line between its own ends is real** (the drive check), as a hill is.
- **A side road's lean at its mouth is real** (the owner): the road through keeps its slope at every side turning, the side
  road leans with it and twists level past its mouth; no slit is cut between two roads on one plate. Cape Town 96.4% ->
  97.0%, launches 107 -> 39; Monaco and London unchanged. GEODRIVE_MOUTH_FLAT=1 is how it was.
- **Faults are graded** (RoadScan `GradeOf`; the `[Grade]` line, the fault list's `grade`): minor, moderate, severe. More
  than half of all jolts are 2.5 to 5 cm. Monaco 99.3% free of severe faults, Cape Town 99.2%, London 100.0%.

Tried and left out, with the numbers in the code: every junction type as a plate (no gain); the plates' slope limits
inside the height solve (Cape Town's launches doubled); the plate's hand-over to the road at 1.5 to 15 m (5 m stays); the
skin's smoothing under 1.2 m (more jolts at each step down); two plates on one short road blended, not switched (kept:
right, though it changed no count).

`GEODRIVE_SKINWATCH=<road>` prints what shapes every corner of the skin on one road; `GEODRIVE_WATCH=lat,lon` now lists the
ties on the roads at the watched junction. Tools/drive_junction_jolts.py looks at each junction jolt on the triangles.

## 2026-11-21, last: the land over the road, and the tunnels you could see out of

Two old faults the owner wanted gone before the next release. Neither came from the new road steps.

- **Land over the road was the far horizon** (Horizon.h `BuiltLowest`, Terrain `LowestIn`). The horizon is plain land
  from a 120 m raster, sunk 15 m, and it overlaps each built piece by up to 800 m inside its edge. On Monaco's cliffs it
  stood 1.3 m over a road in a cutting until the next piece of the world was built, some 40 s. Now each of its points is
  at most the lowest built ground or road near it, less 3 m: 12.8 m under that road. Two guesses came first and were
  wrong (slow ground chunks, the 250 m distant blocks); what settled it was asking the game what is drawn at the spot
  (`GEODRIVE_WHATSHERE=1` with `--shot`).
- **The ground reads the road's line, not its every point** (Terrain.cpp `GroundLine`). The new road steps lay a point
  every metre; the ground built a row across the road at each and asked the road surface its height for each. Monaco's
  busiest square: 11.4 s -> 2.2 s (the released game: 3.3 s), 1.24 M -> 0.68 M triangles. Ground through the road, by
  the scan: 1 spot before, the same 1 after.
- **A distant block goes a square at a time** (geodrive_world.cpp `SplitBlock`), each part when its own chunk is in, not
  all 16 together. Not measured on its own.
- **One shell for each set of tunnel roads that join underground** (TunnelShell.cpp), not a tube a road. The tubes left
  wall and roof out wherever another road ran near, so an underground junction or roundabout was open to the underside of
  the world. Monaco: 96 tunnel roads, 27 shells, 14.4 km of wall, 84 openings where a road comes in.
  `GEODRIVE_OLDTUBES=1` is how it was; `--tunneltest=<folder>` takes the pictures.

Left: a road far under the ground with no tunnel tag (Liaison Marquet's ramp, layer -2) still has the ground's ragged
edge over it. It needs a rule for "covered, but not tagged so".

## Decisions for the owner

1. The order when laws clash. Proposed: a continuous surface, then headroom, then steepness, then matching the real
   road's height.
2. A real road steeper than its class limit (Monaco's streets): keep it as measured (proposed), or flatten it?
3. A link the map draws that no vehicle could drive (a 100% service link): leave it out (proposed), or reroute it?
