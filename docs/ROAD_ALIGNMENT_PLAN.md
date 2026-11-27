# Roads as designed alignments: plan

Agreed 2026-10-23. A rethink of the road builder, one step further back than the templates (ROAD_BUILDER_PLAN.md).

## The idea

Real roads are built from a small vocabulary: from above, straights, circular arcs and transition curves (clothoids, where
the bend tightens evenly so the wheel turns evenly); from the side, constant grades joined by smooth crests and dips. Each
piece is sized by the design speed. A road made only of these is drivable by construction.

An OpenStreetMap road is a sketch of such a road: points traced from a photo, a few metres off, with a corner at every point.
Today's builder takes the sketch as the road and polishes it (fillets, spike filters, grade clips, kink checks). The new
builder recovers the designed road the sketch was drawn from, and builds that. The map is the evidence, not the road.

## How

1. **Strokes.** A street is one alignment through its junctions, not a chain of pieces: join the pieces of a road that carry on
   through a junction (same road, nearly straight on).
2. **The line: a turning profile.** Each stroke is described by how much it turns at each point along it (its curvature),
   not by points. The fitted road is the smoothest one (the turning changes as little as it can) that stays within a corridor
   round the map's line (the map's accuracy and the road's own width), never turning tighter than its design speed allows.
   The smoothest such road is made of straights, arcs and clothoids by itself: minimising how fast the turning changes gives
   a turning profile that is straight-line pieces between the places where a limit holds.
3. **The heights: a grade profile.** The same in the side view: the smoothest grade line within a band round the measured
   ground (LiDAR, robust to walls, decks and roofs), never steeper than the class allows, crests and dips no sharper than its
   comfort limit.
4. **Hierarchy.** The biggest road first; each smaller road fits onto the ones already laid (a side road arrives at the main
   road's edge with its height and cross-slope; a ramp leaves its carriageway tangent to it). No big solve trading roads off
   against each other.
5. **The standard is the check.** Every road is tested against the design rules (radius, transition length, grade, crest).
   Where no designed road fits the evidence, the map is wrong there or the place is unusual: flagged, general method, editor.

## Proof first

A prototype in Python (Tools/road_align.py) on Monaco and London, against today's builder:
- the line: distance from the map's line, the tightest radius and the fastest change of turning on every road (design limits
  met or not), kinks gone;
- the heights: against the LiDAR, as the truth test does.

Only if it clearly wins does it go into the game, stage by stage behind the Old/New switch.

## First results (Monaco, 2026-10-23, Tools/road_align.py)

**The line.** Each street (pieces joined through junctions where the same road carries on, hairpins included) fitted by small
sideways steps: 40 rounds at most of at most 0.5 m each, the turning measured afresh each round (one big step breaks down on a
hairpin: the turning estimate is off when the line moves 2-3 m round a 5 m bend). The corridor is the road's half-width (its
real centre line can be anywhere on the carriageway; roads are widened on tight bends), with a pull to the map's line.
The turning profile comes out as the design vocabulary by itself: flat at the 6 m limit (arcs), straight ramps (transitions),
zero (straights).

| | the map | today's builder | fitted |
|---|---|---|---|
| streets with a bend tighter than a car turns (6 m) | 262 | 217 pieces | 14 |
| how suddenly the turning changes (95%) | 0.32 /m2 | 0.12 /m2 | 0.028 /m2 |
| furthest from the map's line (median / 95%) | | | 0.30 / 1.34 m |

615 streets in about a minute (Python). Tried and dropped: the turning itself as the unknown, the line driven from it (exact
limits, but a small change near a long street's start swings its far end tens of metres: the solve didn't settle).

**The heights.** Along each fitted line, biggest streets first, a junction taking the height of the first street through it:
the LiDAR ground (robust), grade at most 30%, crests and dips by the design speed (from the line's own bends: a 6 m hairpin is
~14 km/h; comfort K = V^2/395 m per 1%).
- Against the LiDAR: median 0.01 m, 95% 0.23 m (today's builder: 0.30 / 1.91 m, on its own roads).
- But bumpier: the grade changes 4.2% over 10 m (95%) along streets and 8.9% within 15 m of their ends (today's: 1.2%). It
  follows the real ground's ups and downs as tightly as slow design speeds allow; at the ends, a smaller street bends to meet
  the height a bigger one left. The LiDAR itself along the lines changes 9.5% over 10 m (95%): kerbs and verges under a line
  that may sit off the road's centre, as well as real terraces.
- 14 of 595 streets can't meet the limits: Monaco's multi-level knots (no levels in the prototype yet).

Next: junction landings (a smaller street arrives level over its last metres, as real side roads do), reading the ground only
where it is road (inside the carriageway, at the level of its neighbours), then judging the bumpiness by driving it.

## The height check: clashes found before the heights are solved (2026-10-23)

The same move as the line, for the heights: from the fitted lines and the ground alone, before any height is solved, find
where the roads can't fit together. A road on the ground is at the ground (±0.5 m); off it (bridge, tunnel) it can be
anywhere it climbs to at the steepest grade from where it last touched the ground: a band. Then:
- a junction needs one height inside the bands of every street through it ("levels don't meet at a junction");
- a street needs to climb from one junction to the next ("too steep to join");
- two roads crossing without a junction need one 5.5 m over the other, the way round their bridge/tunnel/layer tags say
  ("no room to pass over"; "crossing with no level and no junction" where the tags say they are on the same level);
- the bands spread along the streets junction to junction, so a knot with no ground of its own (Monaco's Aureglia: a
  roundabout among tunnels) is still tied to where its roads come up.

The bands then guide the height fit: every street, the first one through a junction too, keeps each junction inside its
band, and what a street pins spreads to the junctions round it before the next is laid.

Monaco:

| | before | with the check's bands |
|---|---|---|
| streets that can't meet the limits | 14 | 6 (5 of them predicted by the check) |
| against the LiDAR (median / 95%) | 0.01 / 0.20 m | 0.01 / 0.15 m |

Most of the 14 were the laying order, not the ground: a big street through a tunnel set a shared junction tens of metres
under the street-level road it meets (Boulevard Louis II's junction at -13 m, its ground 8 m). The 5 left are real: two
levels a few metres apart on one street (Rond-Point du Sporting, 15 m in 12 m), streets steeper than 30% on the LiDAR.
The check also finds 11 crossings the fit never sees (two roads through each other at one height: a junction or a
bridge/tunnel tag missing in the map), and 2 bridges with too little room. These are the hot spots for templates and the
editor.

Found on the way: a crossroads where two roads pass through each other was counted as two arms, not four, so it was neither
a junction for the heights nor held by the line fit; fixed (12 streets with a bend under 6 m, was 14).

**Crossings the map gives no junction and no level** (Monaco's 11): in every one the map's own lines cross, with no shared
node and no bridge, tunnel or layer tag; the fit didn't make them. The measured heights say which each is, a general rule:
under 1 m apart, they meet (a junction the map is missing: 6); over 4 m, one passes under the other (a level the map is
missing, or two tunnels both tagged layer -1 tens of metres apart: 4); between, too close to meet or pass (Avenue d'Ostende /
Boulevard du Larvotto, 2.7 m: 1, a hot spot).

**Bumpiness is Monaco's own.** Of the stretches whose grade changes more than 3% over 10 m, 82% are within the comfort
limit for their design speed and two thirds have the real surface changing as much under them. Reading the surface as a
plane across the carriageway (not the ground under the line) changed nothing, so it isn't kerbs. Against the real surface:

| grade change over 10 m (95%) | the fitted road | the real surface |
|---|---|---|
| street middles | 4.7% | 7.1% |
| within 15 m of a street's end | 9.6% | 13.1% |

The fitted road is smoother than the real one everywhere; today's builder's 1.2% is smooth by being up to 1.9 m off the
ground. Only 3-4% of the road bumps where the surface doesn't. Junction landings (ends flatter than the real ones) are left
out: the data says real ends aren't flat. The last word on bumpiness is driving it.

**London** (3 km round Trafalgar Square, 1 m Environment Agency LiDAR: Tools/geotile `lidar`, the 1 km squares made into
points): 1617 streets.

| | the map | fitted |
|---|---|---|
| streets with a bend tighter than 6 m | 478 | 9 |
| against the LiDAR (median / 95%) | | 0.01 / 0.06 m |
| streets that can't meet the limits | | 0 |
| clashes the check finds | | 0 (its 19 bridges and 145 tunnel pieces are tagged and have room) |
| grade change over 10 m (95%): middles / ends | | 2.0% / 5.0% (real surface 3.3% / 8.2%) |

As in Monaco the road is smoother than the real surface; it bumps where the surface doesn't on 0.7% of the middles.

## In the game, stage 1: the lines (2026-10-24)

Core/GeoRoads/RoadAlign.cpp, run in BuildRoadGraph before the templates (BuildPlaces), behind the switch: `--roads=new`
(Godot `set_aligned_roads`, PieceRequest::bAlignRoads, part of the stored solve's key; Tools/road_board.ps1 `-Roads new`).
The prototype's fit, with the step solved on a band matrix (a street costs time in proportion to its length), streets in
parallel; the laid line thinned to the points it needs within 3 cm. Junctions (three roads or more) and street ends stay where
the map has them (within 0.5 m); a node between two pieces of one street moves onto the line; roundabout rings are left to
their template; another road's loose end within 3.5 m of a street holds it there (London: 1).

| | Monaco | London (2 km) | Cape Town |
|---|---|---|---|
| streets laid / time | 563, 0.63 s | 6360, 2.83 s | |
| a bend tighter than 6 m: map / laid | 241 / 20 | 2173 / 84 | |
| board, old builder / new | 110 / 107 | 33 / 44 | 260 / 259 |

Heights are still the old solver's. Kinks and tilted junctions went down (Monaco 4 -> 2, 23 -> 21; Cape Town 1 -> 0,
98 -> 85). London's 11 more are at the board's thresholds: the 6 new "stops short" are the same unjoined ends, 3.07-3.68 m
from their road before, 2.2-3.0 m now (the line within half a metre or so); the 4 "too steep" are underpass ramps that
were 11.5% before and 12-15% now over the board's 10% (a smoothed corner is a little shorter). "In the ground or the air"
(Monaco and Cape Town +7) is the old height solver on Monaco's terraces: Rue Augustin Vento's junction, 0.5 m moved, came out
4.7 m lower (the plan's "side roads on bad ground"). Stage 3 (the heights) is what answers those.
