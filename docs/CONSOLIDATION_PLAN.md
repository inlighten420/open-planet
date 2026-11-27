# Consolidation plan (2026-11-22)

**Why this exists.** The owner, 2026-11-22: "we've been building and building ... I'm worried there's a lot of dead code and
overlapping ideas ... completely analyze it, take everything that's worked, simplify as much as we can ... these tunnel problems
and road problems are overlapping problems." Agreed: consolidate what works, do not rewrite. This file is the hand-over: read it
first in a fresh session.

## 0. Progress (read this first)

Branch `consolidation` (main untouched, nothing pushed). The safety net is `python Tools/safety_net.py` (Monaco, 40 s),
`... london`, `... capetown`, `--all`, `--save` to record. It solves afresh every run and compares every log line and the
solved roads byte for byte against `Saved/SafetyNet`.

| Step | State |
|---|---|
| 1 Baseline | done, `9d70838` |
| 2 Delete the dead | done bar RoadMesh: shelved experiments, 13 old paths and the old tube builder, the 3 master switches. Monaco and London identical after each |
| 3 One geometry file | done: `Core/GeoRoads/RoadGeometry.h` has `CellKey`, `CellFloor`, `Leaving` and `PieceGrid<Piece>` (tunnel shells and the ramp merge use it). Left on purpose: RoadPlaces' own `Leaving` (measures along the road: differs), the piece grids of Buildings and Markings (other shapes; the space model replaces them) |
| 4 Name the numbers | done: `Core/GeoRoads/RoadRoom.h`. Six numbers that agreed are named once and used; the ones that disagree are listed in the header (that list is step 5's input) |
| 5 The space model | begun: `room::Between` is the one verdict (clear / one surface / one space / impossible / one over another); RoadApart and the tunnel shells ask it, output identical (views compared pixel for pixel). The shells' 1.5 m became `room::OneSpace` (a car's height: no wall or roof fits between; parting shells at 0.5 m instead put 18 more pieces of shell in a road's way); their 4.2 m shared-wall top became `OverAnother` (no change measured). Buildings and ground take the room over a road from `room::ClearOver` (buildings identical; ground over tunnels follows the 5 m tube, Monaco ground in a road's space 50263 -> 34933 triangles, roads unchanged). Plants: their edge + 2.5 m is used nowhere else, left. RoadMerge measured on the verdict's numbers, both worse or mixed, kept (numbers in RoadRoom.h). **Next, each with the views re-shot:** the heights' ties, the skin's levels; then tunnel roads narrowed to the room they have |
| 6 Tests out of main.gd | not begun, and not to be rushed: 88 options and their state live inside the game's `_process`; GDScript does not check a moved function's reach into another object, so each option has to be run before and after. Its own session |
| 7 Docs | done: DEVELOPER_GUIDE has the pass order, the shared files, the switch rule and the safety net; the two finished plans are marked history |

Found on the way (each is a decision, not a clean-up):

- **The quick solve is stopped by the clock.** With no store (`GEODRIVE_NOSTORE`, or a host that gives none) the stacks get
  4 s and the result differs run to run (Monaco 45 holes, then 50). With the store they get 60 s: Monaco and London repeat
  exactly, **Cape Town does not** (239 holes, then 243, same code; everything before the stacks identical). The stacks should
  stop on rounds, not seconds (`RoadStacks.cpp`, `LevelDeadline`). Until then Cape Town is checked as "all lines before the
  stacks the same, score within its spread".
- **A stored solve is rounded**: read back it scores 49 holes / 86 jolts where the fresh solve scored 50 / 85.
- **The stacks' tie weight never took the new value.** `TieWeight` was read as the library loaded, before the game set
  `GEODRIVE_PLATES`: always 1e4, never the 1e6 meant. Kept at 1e4. At 1e6 Monaco: holes 50 -> 43, jolts 85 -> 81,
  launches 9 -> 11, too steep 24 -> 28. To be measured on all three cities and decided.
- **RoadMesh.cpp cannot simply go.** With the skin on, the old stages still run: the skin replaces only the road and skirt
  triangles; the markings, the junction areas the buildings are cut by, and the shared surface still come from the old
  stages. Untangling that belongs with step 5 (junction areas are "space"). `--surface=old` is still a live option.
- Baseline numbers, fresh solve: Monaco 96.2% (50 holes, 85 jolts, 9 launches, 24 too steep, 30 leaning, 66 too tight,
  15 headroom); London 99.6% (22 / 26 / 1 / 0 / 3 / 166 / 0); Cape Town 98.8% (about 240 holes, 390 jolts).

## 1. Where things stand

- **Nothing since commit `b24149c` is committed.** 86 files changed (about +3,300 lines). The owner tests, then says when to commit.
- **Test build:** `D:\GeodriveBuild\none\Open-Planet`, packaged 2026-11-22 11:12. Game start for Monaco: `--lat=43.7390 --lon=7.4276`.
- **Build:** `cmake --build C:\GeodriveData\godot\build --config Release` (dev library), `...\build_release` (the packaged game's).
  cmake is at `C:\Program Files\Microsoft Visual Studio\18\Enterprise\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`.
- **Package (only when the game is closed):** `pwsh -File Tools\package_godot.ps1 -Places none -NoZip`.

## 2. The safety net (must come out the same after every clean-up step)

| Check | How | Monaco today |
|---|---|---|
| Drive score | `--headless --fixed-fps 60 ... --drivecheck` (the `[Drive]` line; faults in `Saved/RoadReports`) | 96.2%: 50 holes, 85 jolts, 9 launches, 24 too steep, 30 leaning, 66 too tight, 15 headroom |
| Same, Cape Town / London | `--lat=-33.9206 --lon=18.4182` / `--lat=51.5074 --lon=-0.1278` | 98.8% / 99.6% |
| In a road's way | the `[Clear]` lines of any run | tunnels 19 places, buildings 31 |
| Tunnel tangle | `--dumproads=x.json` then `python Tools/tunnel_tangle.py x.json` (Rocher knot) | 20 m |
| Pictures | `python Tools/views_from_reports.py v.txt --since=2026-11-22` then `--views=v.txt --shot=out.png` (one load, every report re-shot) | sheet of 13 views |

Scores log: `D:\GeodriveMaps\drive\results.txt`. Run checks one at a time (several games at once fight over the processor).
A clean-up step that changes any number is not a clean-up: stop and find out why.

## 3. What is piled up (measured)

- **31 `GEODRIVE_` switches** in Core and the host. Three kinds:
  - *Old paths kept to compare* (delete the old side once the owner has driven the new): `OLDBANDS`, `OLDCOVER`, `OLDROOF`,
    `OLDTUBES`, `TUBETIES`, `NOAPART`, `NOMEET`, `NOMERGE`, `NOFORKMERGE`, `MERGE_NOSHIFT`, `NOSTUBS`, `NOCLEARCHECK`, `MOUTH_FLAT`.
  - *Shelved experiments* (delete the code, keep one line in the docs saying what was tried and what it scored): `OVERLAPS`
    (RoadOverlaps.cpp, 440 lines), `PLATE_INSOLVE`, `SHELL_OPEN`, `HEIGHTS_LAID`, `TUNNELCHECK_KEEP`.
  - *The new stack's master switches*, now always on (`register_types.cpp` sets them): `PLATES`, `SKIN_SOLVE`, `ALIGN_RULES`.
    Every `if (getenv("GEODRIVE_PLATES"))` has a dead else-branch: the old junction and road-surface path.
  - *Readouts* (keep, they are the diagnosis tools): `MERGEWATCH`, `BUILDINGWATCH`, `CLEARWATCH`, `GROUNDWATCH`, `SKINWATCH`,
    `READYWATCH`, `STACKLOG`, `WATCH`, `DUMPTRIS`, and `WHATSHERE` in main.gd.
- **Two tunnel builders:** the old tube per road is still in `Buildings.cpp` (about lines 1495-1615) beside `TunnelShell.cpp`.
- **Two road surfaces:** `RoadMesh.cpp` (ribbons and junction fans, 1,508 lines) and `RoadSkin.cpp` (one skin per level, 1,551).
- **The same helpers copied:** grid `Key`, `Floor`, a `Piece` of road with a grid to find the nearest, `Leaving` (which way a
  road leaves a node), point-to-segment distance: in 4 to 9 files each.
- **main.gd:** 5,232 lines, 83 command-line test options mixed into the game.
- **19 road pass files** in `Core/GeoRoads`, run in this order from `Core/GeoWorld/Piece.cpp`: network (RoadNetwork,
  RoadCarriageways, RoadPlaces tags, RoadAlign, RoadRamps) -> heights (RoadHeights with RoadStacks, or the stored solve) ->
  RoadMerge -> RoadApart -> RoadPlates -> RoadMeet -> (RoadOverlaps, off) -> RoadSeams -> meshes (RoadMesh/RoadSkin) ->
  RoadScan -> Buildings + TunnelShell -> Vegetation -> ground.

## 4. The overlap that matters: "whose space is this?"

Every fault chased on 2026-11-22 was this one question, answered separately, with its own numbers, in each of these:

| Where | Its own idea of a road's space |
|---|---|
| RoadHeights (ties) | one surface if tarmac overlaps within 0.8 x the half widths; dual halves across a 6 m median; two tunnel tubes never |
| RoadStacks | levels from layer tags; a deck and a vehicle apart |
| RoadCarriageways `FitTwins` | twins share the gap, 30 cm between; skips tunnels of different layers |
| RoadApart | 0.5 to 5 m apart in height on one spot is impossible: move sideways, 6 m at most |
| RoadMerge | 2.5 m = another level; 4.7 m room; 0.5 m between edges; forks as ramps |
| RoadSkin | its own levels (86 stacked pairs in Monaco) |
| TunnelShell | 1.5 m = another shell; roof 5 m; shared wall at 1.5 to 4.2 m apart, alongside 30 m; then drives every road through and drops what is in the way |
| RoadSpace | a vehicle: middle and wheel lines, 0.4 to 3 m over the tarmac |
| Buildings | 4.5 m passage; 5.6 m over a tunnel, 3 m wider than its tarmac, above the highest tunnel |
| Terrain | corridors, tunnel cover, and a check that drops ground triangles in a road's space |
| Vegetation | nothing within the road's edge + 2.5 m |
| RoadScan (the judge) | 4.5 m headroom |

**The simplification:** one **space model**, built once straight after the heights are final. For every road, along its length:
its width, its floor, its clear height, which level/shell it belongs to, and for every pair of roads near each other one
verdict: *one surface*, *side by side (wall between)*, *one over the other*, or *impossible (the layout's fault)*. Then:
heights ties, RoadApart, RoadMerge, the skin's levels, tunnel shells, building cuts, ground and plants **ask it** and stop
deciding for themselves. One set of numbers (lane clearance, wall width, deck thickness) in one header. Builders generate only
what the model allows ("avoid even generating the things in this position in the first place", the owner, 2026-11-21); the
drop-what-is-in-the-way checks become asserts that should find nothing.

## 5. The steps

Each step: do it, run section 2, numbers the same (step 5 excepted: they may only improve), commit.

1. **Baseline.** The owner drives the 11:12 build and says commit. Record section 2's numbers in the commit message.
2. **Delete the dead.** Shelved experiments, then old paths, then the else-branches of `PLATES` / `SKIN_SOLVE` /
   `ALIGN_RULES`, the old tube builder, and whatever of `RoadMesh.cpp` only the old surface used. One switch per commit.
   Before deleting an old path: grep for its switch, run once with it on and once off to be sure which side is live.
3. **One geometry file.** `Core/GeoRoads/RoadGeometry.h`: the grid, nearest piece of road to a point, `Leaving`, a road
   sampled every N metres with heights. Replace the copies. No behaviour change.
4. **Name the numbers.** Every clearance, margin and "another level" threshold from the table in section 4 into one header,
   with the reason beside it. Where two files use different values for the same thing, do not unify yet: list them. That list
   is the design input for step 5.
5. **The space model.** Build it; move the consumers onto it one at a time in this order, checking after each:
   tunnel shells -> building cuts -> ground and plants -> RoadApart/RoadMerge -> heights ties -> the skin's levels.
   Also here: tunnel roads narrowed to the room they have (FitTwins for tubes), which removes most shared-wall special cases.
6. **Tests out of main.gd.** The 83 options into their own script(s); the game file keeps the game.
7. **Docs.** `DEVELOPER_GUIDE.md` gets the pass order and the space model; the plans that are done
   (`ROAD_BUILDER_PLAN.md`, `ROAD_RESTART_AUDIT.md`) are marked as history.

## 5b. Tunnels: a tube per road, a recipe per join (the owner, 2026-11-22)

"We're getting the whole tunnel thing wrong. It's supposed to just encompass a road, and then if it overlaps with another
road ... different algorithms for different joins within tunnels." Two readouts in TunnelShell.cpp measure it:
`[TunnelScan]` (kept shell in a road's whole space; pieces the old check cut out) and `[TunnelJoins]` (every place a tunnel
road's tarmac meets another road's, sorted by `room::Between`). Census 2026-11-22 (metres):

| Join | Monaco | London | Cape Town |
|---|---|---|---|
| mouths, plain / at a junction | 60 / 10 | 72 / 8 | 4 / 0 |
| junctions inside tunnels | 29 | 6 | 0 |
| fork or merge, one level | 1038 | 510 | 18 |
| under an open road | 844 | 572 | 0 |
| alongside, one level / levels apart (shared wall) | 208 / 82 | 62 / 24 | 2 / 0 |
| crossing at one level (rings in tunnels) | 156 | 50 | 2 |
| tunnel over tunnel, alongside / crossing | 144 / 64 | 0 | 0 |
| impossible (fork parting or crossing 0.5-5 m apart) | 56 | 0 | 0 |
| scan: shell in a road's space, places | 140 | 58 | 2 |

(Join counts are inflated where one road is split at a node and simply carries on; the metres are the measure.)
**Step 1 built (2026-11-22), behind `GEODRIVE_TUBES` (off: the old shells, identical).** A tube per road, ends cut on one line
where two tunnel roads carry on, a round roof at junctions inside tunnels, nothing built in another road's space, roofs join
where tubes overlap (raised to the higher). Monaco: shell in a road's space 140 -> 49 places, by open roads 41 -> 0, walls
618 -> 34. Views: the wall across 10-01-40, the loose panels of 10-22-19 and the slabs of 10-22-30 / 10-01-19 gone. Left:
striped holes in the roof round the Tunnel Dorsale's ring (11-02-52, 11-02-57), where ring roads and a ramp cross 3-5 m apart
(the roof is pulled under the road over it and so stands in that road's space): the tunnel-over-tunnel recipe.

**Tried and set aside: "alongside" by halfway lines.** Each tube stopping on the halfway line to its neighbour fixed
10-01-19's wall but opened the ring to the sea: each tube decided alone, and where the neighbour did not come to meet it
nothing covered the strip. Lesson: pairwise one-sided rules leave gaps.

**Step 2 built (2026-11-22, same switch): the shared space.** Every tube's outline and a round piece at every node where two
tubes or more meet are claimed in one map first. Each tube builds its whole roof and floor; a wall only where just outside its
edge is nobody's at its level (`room::Stacked` OneSurface/OneSpace), found to a centimetre where that changes, so two walls
meet and the outline's edge is walled everywhere (checked: 14 of 1658 edge cells open in the ring). The roof is one rule for
a place and a level, whichever tube asks. Recipes in it: **alongside, levels apart** (a wall-or-roof apart, `Impossible`):
one shared wall on the line where a point is as deep in one tarmac as the other, only in the margin, never on the tarmac
(a road 4-5 m under is no road beside); floors stay their own side. **Dead end** (a road that stops inside the hill): a wall
across. A wall piece that cannot be built whole is built in 50 cm bands, each if clear.
New readout `[TunnelLeaks]`: sight lines from inside every tube; one that reaches a place no tube holds (not a mouth) is a
leak. Monaco: 398 -> 162 sight lines out of 112 428 (82 places, the most 7). Scan: shell in a road's space 49 -> 38 places
(walls 165: mostly the scan's own 4 m chords cutting tight bends, e.g. Rocher Canton; roofs 142). Views: 10-01-19 open to the
road beside, 11-02-45 closed (its spikes were a wall foot pulled down through the ramp under it), 11-02-57's opening gone.
Left: 10-31-43's dark wedge under the roof (old shells too); a slit over the ring's middle island (11-03-05); a low wall top
on the right of 11-02-52; stepped wall tops far down 10-22-19 / 10-30-39; the ledges between side-by-side roads (10-01-19,
10-01-40) are the road layout's (for RoadApart / the editor list).

**Step 2, second round (2026-11-22).** The leak scan had a bug (its hit test skipped cells a sight line cut the corner of):
the true count was 27, not 162. Then: walls run 15 cm past a cut so two meeting walls overlap (corner slits); the tube builder
reads roads off a piece per point, not 4 m chords (on a tight bend the chords took the ground beside the road for tarmac and a
wall there was refused: the ring's island corner); a roof is not refused for standing in the space of a tunnel road at its
own level (it shares the roof; too low is the layout's headroom fault, already counted); floors not over a lower tube's
outline; the roof read at 9 points across, not 3. Monaco: **7 sight lines out of 112 428, at 5 places.** Left, not yet
understood: the dark wedge under the roof in 10-31-43 (Rocher Albert Ier) and the dark piece over the ring in 11-03-05. A
single-ray probe found the roof as the first shell piece on that line, and neither the higher road's floor, its surface, its
skirt nor the ground cut explained it (three tries, each undone): needs a view that colours by kind of mesh, not more guesses.

**2026-11-25 (uncommitted, checked 2026-11-27):** tubes ON by default (`GEODRIVE_TUBES=0` = old shells), after the owner's
reports at the Rocher fork. Mouth recipe: a tube ends on one line across where open roads leaving the mouth climb into its roof
(`[TunnelMouths]`, `GEODRIVE_MOUTHTRIM=0` = off), except where another tube or the hillside is beside it. Buildings: a part raised
off the ground with no road under it stands on the ground; raised parts are cut for roads too (`GEODRIVE_RAISEDCUT=0` = old;
Boulevard Charles III tunnel). Safety net: Monaco drive score and fault list identical; shells in a road's way 20 -> 2 places,
in a road's space 140 -> 39 (open roads 41 -> 1), leaks 8 sight lines at 5 places. London: drive 99.6% as before; shells in a
road's way 9 -> 3, buildings 248 -> 213. Test build packaged 2026-11-27 09:57 for the owner to drive; baselines not re-saved.

Proposed order: tube per road with the "under an open road" recipe; then forks, merges and junctions inside tunnels; mouths;
alongside (shared wall); tunnel over tunnel. Impossible places go to the road clean-up / editor list, not to a recipe.

## 6. Open faults (do not lose these while cleaning)

- **The owner's "tiny issues" (2026-11-22, Monaco):** all tunnels. Shells standing over roads they should not cover, and
  shells merging across from one road to another, by the Grand Prix tunnel at the pit entry (the views of 10-01).
- Rocher junction 225 (Albert Ier / Intermediaire fork): left as solved; needs a sideways answer.
- Loose wall panels at the Rocher east join (Noghes / Cathedrale / Intermediaire stub), view 10-22-19.
- Dark strips under the roof in some tubes (views 10-31-43, 11-02-57, 11-03-05): an upper road's edge or floor showing.
- A flapping wall panel, left of view 11-03-05 (Tunnel Dorsale's ring).
- "Road slip" at an off-ramp-type road by the Tunnel Dorsale ring (the owner saw it; not looked at).
- Roads far under the ground with no tunnel tag (Liaison Marquet ramp, 43.7270, 7.4130): ragged ground ceiling.
- Buildings: 31 places still in a road's space (mostly a corner in a street's edge). Not checked from the street: how
  buildings over shallow tunnels look after the wider tunnel cut.
- `--shot` and `--views` runs crash on exit after saving (harmless; worth fixing in step 6).

## 6b. To do after the clean-up (the owner, 2026-11-22)

- **A new line painter.** "The lines are very wonky, especially at intersections, circles." The painted lines
  (`Core/GeoMesh/Markings.cpp`, fed by the old stages of `RoadMesh.cpp`: the shared surface and each road's trim at its
  junction) were written for the old junctions. With the plates, the forks laid as ramps and the roundabout template they
  need their own pass that reads the junctions as built now: where a plate's mouth is, which road runs through, the ring.
  This is also what frees `RoadMesh.cpp`'s old stages to go. Start by reading what Markings takes from RoadMesh.

  **Started 2026-11-22 (the owner: "multiple algorithms for laying out the lines ... intersections and circles are going to be
  a bit more tricky").** Agreed shape: one brush (solid/dashed/double at an offset), one recipe for the open road, a recipe
  per kind of junction (`Node.Place`). Readout `[MarkingJoins]` in Markings.cpp counts per kind. Census (Monaco / London / Cape
  Town): T-junctions 295 / 5876 / 9651, crossroads 16 / 737 / 1816, roundabouts 142 / 92 / 581 (rings 1.7 / 1.9 / 8.1 km),
  ramps and slip lanes 5 / 16 / 59 km; only T-junctions and crossroads are on plates. Before: lines ~2 m off the plate's mouth
  (onto it or short of it); give way lines missing on 9 in 10 side roads the template says give way (by size only: two
  streets of one class got none).
  **Recipe 1, T-junctions and crossroads (built):** lines end at the plate's mouth; a road wholly inside a plate gets none; at a
  template's junction the give way / stop line goes on the road the template names, and that road's lines run on to where
  it meets the road through's tarmac (London: 6308 of 7350, 1.1 m past the mouth on average). London give way lines at
  T-junctions 1415 -> 4886, crossroads 464 -> 1116; driving numbers unchanged. ("Lines run into the plate" in the readout
  now counts those side roads, by design.) **The road through (built):** at a
  template's T-junction or crossroads the two roads that do not give way are one chain whatever their names; its centre and
  lane lines run on across the junction, each edge line stops at the mouth only on the side a road joins from. **Recipe 2, roundabouts (built):**
  the same two rules shared (`HasRecipe`, `GivesWayAt` in Markings.cpp): on a ring every road but the ring gives way, the ring
  is the road through (one chain round, its lines unbroken; edge lines break only where a road joins). Entries with a give way
  line: Monaco 30 -> 92 of 94, London 9 -> 45 of 46; the inner line round an island now one circle. Next: ramps and forks
  (the gore between them), then dual roads' ends. (Cape Town's pictures: the windowed game crashes loading "the ground round the start";
  headless loads fine. Not from the lines; to look into.) Kinks where a road's centre line bends to lock onto a plate show in its
  lines (Monaco view monaco_same_residential_1): a road-shape fault, for the road list.

## 7. Rules for the clean-up

- No behaviour change in steps 2, 3, 4, 6: identical numbers are the proof.
- General rules, never per-spot patches. Diagnose with the readouts before changing anything; no guess-and-retry.
- After any shell, road or ground change: re-shoot all the views in one load, not just the place being fixed.
- Commit only when the owner says. "Build" means package to `D:\GeodriveBuild`; publishing is separate.
