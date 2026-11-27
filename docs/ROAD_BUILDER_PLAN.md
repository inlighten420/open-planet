# The new road builder: plan

> **History (2026-11-22).** This plan was carried out; the builder it describes is the game's. How the roads are built
> now: `DEVELOPER_GUIDE.md`, "The road passes, in order". What is next: `CONSOLIDATION_PLAN.md`.

DRAFT for the user to read and change (2026-10-22). No code is written yet.

## The idea

The map (OpenStreetMap) is the hard work: millions of hours of people drawing every road, its class, its lanes, its tunnels
and bridges. We don't make roads up. We write a small, smart script that reads that data well and lays the right road for what
it sees.

The old builder is a long chain of fixes, each repairing what the step before got wrong. That is why fixing one spot breaks
another (the dual-road merge cut a roundabout; then it mangled Boulevard du Larvotto at Sainte-Dévote). The new one recognises
each place first and builds it right the first time. It never builds something and then repairs it.

## How it works: six steps

1. **Read.** Take the map's roads as drawn: where each road is, its class, lanes, width, one-way, tunnel, bridge and layer.
   Join the ends the map plainly meant to join. Measure streets between the buildings.
2. **Recognise.** Give every stretch and every junction a label: a plain road, a dual road, a tunnel, a bridge, a T-junction, a
   crossroads, a roundabout, a ramp, the end of a dual road. Whatever fits no label is **unusual**.
3. **Lay the stretches.** Each stretch is built from its template: its line, its width, its median.
4. **Lay the junctions.** Each junction is built from its template, joined onto the stretches around it.
5. **Solve the heights once.** All roads together, close to the ground, every template's height rule in the same solve
   (level rings, side roads landing level, ramps level then up or down). Measured LiDAR ground beats every rule.
6. **Unusual places** keep the general method, as today: the map's line, smoothed. A template never bends a strange place
   to fit (Monaco's twisty hillside roads, gyratories, rings with their roads in tunnels).

The rule for every template is the same: **recognise it, check it really fits, then lay it.** If it doesn't fit, it is
unusual. There is no step 7 that repairs things.

## What we keep from the old builder

| Part | Where it is now | Why it stays |
|---|---|---|
| Reading the map: classes, widths, lanes, speeds, country rules | RoadNetwork.cpp, RoadDesign, Country | It reads the data, it doesn't patch it |
| Joining loose ends, measuring streets, tidying tunnel slips | RoadNetwork.cpp | Reading what the map meant |
| The frame: labelling every place, the "unusual" list, the log | RoadPlaces.cpp | It is step 2 already |
| Roundabout template | RoadPlaces.cpp | Works ("much better wow") |
| T-junction and crossroads template | RoadPlaces.cpp, RoadHeights.cpp | Works; moves into the solve (step 5) |
| Dual road: one road with a median | RoadCarriageways.cpp | The idea works; rewritten as a template (below) |
| Ramp detection and its own lane | RoadReroute.cpp (FindRampSites, ShapeRamps) | Becomes the ramp template |
| The height solver itself | RoadHeights.cpp, RoadStacks.cpp | The core is sound; the patches around it go |
| Road surface, mesh, seams, markings | RoadSurface, RoadSweep, RoadSeams | Not part of the problem |
| The tests: LiDAR truth test, road board, headless dumps | Tools/ | How we know the new one is better |

## What we scrap

| Old pass | What it does | What replaces it |
|---|---|---|
| NarrowTwins | squeezes two halves that overlap | the dual-road template sets the widths |
| WidenRoundabouts | stretches small rings after the fact | the roundabout template sizes the ring |
| FairUnderground | smooths tunnel lines after the fact | a tunnel stretch template |
| SeparateStacked | moves roads drawn on top of each other, then solves again | stacked roads are recognised in step 2 (unusual if they don't fit) |
| RerouteRamps | slides a ramp that didn't fit, then solves again | the ramp template makes room before the solve |
| SplitRampsByHeight, LevelRampHeights | fix ramp heights after the solve | the ramp template's height rule, inside the one solve |
| The T-junction landing pass after the clip | lays side roads level after the solve | the landing rule inside the one solve |
| The second solve | solving everything again after repairs | none: one solve |

## The templates, in the order we build them

Stretches:
1. **Plain road.** The map's line, its width, its camber.
2. **Dual road.** Two one-way halves, the same road going opposite ways, side by side on **the same level**. Laid as one road
   with a median. Where one half goes into a tunnel or onto a bridge and the other doesn't, they are two roads there (today's
   Larvotto rule, built in from the start). Where they part, they split in a clean Y; never on a roundabout.
3. **Tunnel and bridge.** One level the whole way; mouths and ends eased onto the road outside.

Junctions:
4. **T-junction and crossroads.** The road through keeps its line; side roads land level.
5. **Roundabout.** Round, level, sized for its roads.
6. **Ramp.** Its own lane out of the main road, level first, then up or down, room to clear what it passes under.
7. **End of a dual road.** Where the median closes, or the halves split onto other roads.

Everything else is unusual and keeps the general method.

## The switch

A setting, next to the Road style one: **Road builder: Old / New.** The old one stays the default until the new one scores
better everywhere. Then the old one is deleted. Baked maps note which builder made them.

## How we know it's better

For every step, on London, Cape Town and Monaco, both builders:
- the LiDAR truth test (how close the roads are to the measured ground; D:\GeodriveMaps\lidar_history.csv);
- the road board (roads over their slope limit, kinks, lanes overlapping at different heights);
- the `[Places]` log: how much of each map the templates built, and the list of unusual places;
- your eye, at the test spots below.

A step only goes in when it is better and breaks nothing elsewhere.

## Order of work

1. **Skeleton and switch.** The new builder with step 1 and step 6 only: every place unusual, the general method everywhere. It
   should look like the old builder without its patches. This is the baseline, scored.
2. **London** (flat, dense: the junctions). Plain road, dual road, T-junctions, roundabouts.
3. **Cape Town** (hills). Heights: side roads landing, level rings, ramps.
4. **Monaco** (tunnels, levels, twisty). Tunnels and bridges, ramps, dual-road ends, and making sure the twisty bits stay
   with the general method.
5. **Delete the old builder** once the new one wins everywhere.

Before step 1: today's uncommitted work (the T-junction template, the Larvotto rule) is committed after your test, so the old
builder's best state is saved to compare against.

## Test spots in Monaco

| Spot | Where | What to look at |
|---|---|---|
| Sainte-Dévote / Boulevard du Larvotto | 43.7362, 7.4197 | the halves parting into a tunnel and up a hill |
| Tunnel Aureglia meets Larvotto | 43.7353, 7.4186 | one road joining another, no height step |
| Giratoire Aureglia | 43.7344, 7.4182 | a ring with a dual road arriving |
| The tunnel ring | 43.7319, 7.4168 | a small ring underground, ramps going under the road |
| Rond-Point Canton | by the port, at the foot of the Rocher | a ring on the ground, its roads in tunnels (unusual) |

London and Cape Town spots are added as we get to them.

## Done so far (2026-10-22)

- The repair passes deleted; their good parts moved into the templates (BuildPlaces, Core/GeoRoads/RoadPlaces.cpp).
- **Bend template**: a corner of the map's line laid as an arc (at most 1.5 m inside the map's point).
- Heights: the spike filter keeps a road's end's own height; on LiDAR ground the second smoothing aims at the ground again.
  Monaco against the LiDAR: typical height error 0.43 -> 0.32 m, worst 5% 2.89 -> 2.48 m.
- The road lab (Tools/road_lab.py), and GEODRIVE_WATCH=lat,lon to follow one junction through the height solve.
- Monaco's scorecard moves 178-185 between runs of the same code (the stacks step stops on a 4 s budget): score it on 3 runs.

## Done in the second template loop (2026-10-23)

- **Bridge ends** (RoadStacks): the crest and dip rules now also hold across a junction where one road carries on into the next
  in a line, so a deck lifted for its clearance no longer ends in a hump. Bridge ends in Monaco: mean slope jump 3.9% -> 2.2%,
  over 6%: 4 -> 1. London's board 47 -> 28 (kinks 6 -> 1, too steep 11 -> 1).
- **Junctions inside the hill** (RoadHeights): where tunnels (or decks) meet with no open road there, the height data at that
  node is the hilltop, not the road. Its height now comes from the portals either side, along the tunnels between. Pont
  Sainte-Devote 10 m too high -> 1 m; Tunnel Albert II no longer climbs to 195 m inside the mountain; tunnel pieces steeper than
  allowed 351 -> 177. Monaco's board 171 -> 151.
- **Roads over tunnels** (RoadStacks): a road over a tunnel may rise into a short bridge only where the tunnel starts within 13.5 m
  of it. Before, every road over any tunnel was treated as a deck and smoothed off its measured line (Chemin des Revoires, 100 m
  over Tunnel Albert II, lifted 6 m).
- **Tunnel mouths** (RoadHeights): the height data at a portal reads the hillside it's cut into. The open road's last 8 m takes its
  ground from its own line carried on from the 10 m beyond (never higher than the data), and the tunnel's line starts there too.
  Mouths against the LiDAR: median 0.92 -> 0.82 m, worst 5% 4.20 -> 3.70 m.
- Altogether, Monaco against the LiDAR: worst 5% 2.43 -> 2.37 m (streets 2.00 -> 1.96, street bridges 9.9 -> 1.2 m), median
  0.32 m. Board: Monaco about 178 -> 153 (3 runs, now 152-154), London 47 -> 29, Cape Town 312 -> 309.

## Done in the third template loop (2026-10-23, after 332b2cc)

- **Two tunnels leaving one junction part** (RoadHeights, overlap ties): one surface within 45 m of the fork, two tubes beyond,
  however close the map draws them (decks stay tied: two decks may be one viaduct).
- **Two open roads measured at different levels are two levels** (RoadHeights, overlap ties): where they overlap but the LiDAR
  ground under them differs by over 2 m, they aren't tied as one surface (Larvotto and Bretelle Ostende just out of their mouths).
- **The mouth window never reads the other mouth**: a short road between two tunnels takes its line from its middle only (the
  open stretch between Tunnel Pasteur and Tunnel du Millenium had been tilted by the far mouth's hillside).
- Larvotto's tunnel mouth (43.7376, 7.4225): 3.8 m too high -> 0.6 m; the road from it runs down to the bridge at the real height.
- Monaco board 153 -> 128 (too steep 28 -> 17). Monaco vs LiDAR: worst 5% 2.37 -> 1.98 m (streets 1.96 -> 1.70, slip roads
  2.21 -> 1.70), mouths median 0.82 -> 0.75 m. London, Cape Town, the 6 truth areas: unchanged.
- Worse: main roads' worst 5% 4.65 -> 5.67 m, from one stretch of Boulevard du Larvotto at the east end (43.7496, 7.4380), now
  5.7 m over the real road (was 3.7). Its ground data jumps 6 -> 21 m (a wall), and a tie that held it down was cut. Tried:
  keeping ties between roads that meet, and only cutting where the data is steady: both made the rest worse. Left on the list.

## Done in the fourth template loop (2026-10-23, after 57b63cb)

- **A road under a building** (Terrain, before the solve): where an open road runs inside a building's outline on LiDAR ground,
  or the map says it's under a roof (tunnel=building_passage, covered=yes), the height data there is the building, not the road.
  Its ground there comes from the road either side, never higher than the data. Monaco: 59 stretches. Liaison Marquet (135 m
  under a building that read 22 m over the road) 4.2 m too high -> 0.7 m.
- Outlines count only on LiDAR ground: coarser data never saw the roof (in Cape Town the outline test flattened real hills).
- Monaco vs LiDAR: worst 5% 1.98 -> 1.96 m, main roads 5.67 -> 4.82 m, median 0.31 -> 0.30 m, mouths 0.75 -> 0.70 m. Board and the
  six truth areas unchanged; Cape Town moves no more than two runs of the same code do.

## Done in the fifth template loop (2026-10-23, after b24149c): interchanges laid level by level, solved once and kept

- **Levels template** (RoadStacks): a stack is laid level by level, never all at once. The ground first, where the main solve
  left it; then each level of decks over it with everything under it laid and held; then the tunnels down from the ground; then
  all of them together from where they were laid, so a lower one can make room. A road over another is a level over it, a
  tunnel under one a level under; a deck's approach and ramps go with the nearest level. Spaghetti Junction's one problem of
  31 000 points (never solved, even in 240 s) became levels of 3 000, 330, 160 and 450 points that settle.
- **Solve once and keep** (Piece, the game's Cache/roads): a piece's roads are solved with up to 60 s for its stacks, then
  stored (Monaco 30 KB, London 331 KB). Next load reads them back (Monaco's road heights: 6.2 s first, 0.04 s after, release
  build). The name covers the box, the road style, the truth test, the map and height data, and a stamp of the road code: any
  rebuild of the road code solves afresh. Pieces are named by their place in the network (the layout splits one way's parts).
- **Roads over tunnels stay on the ground**: a road only becomes a deck where the map says it's a bridge (lifting roads over
  tunnels into short bridges lifted Aldwych, Millennium Way and others once the solve ran to the end).
- Board: Monaco 128 -> 110, Cape Town ~323 -> 276, London 30 -> 33 (too steep 5 -> 0, tilted 5 -> 9: Aldwych over the Strand
  underpass, no LiDAR there). Monaco vs LiDAR 1.96 -> 1.91 m, mouths 0.70 -> 0.63 m, slip roads 1.69 -> 1.96 m (worse). Truth test:
  3.44 -> 3.45 m, too steep 159 -> 136; Spaghetti 1.42 -> 1.36 m, too steep 105 -> 81, ramps 1.35 -> 0.45 m too low, worst 5% 5.5 -> 3.5 m, steep 70 -> 59; Greenwich
  1.42 -> 1.51 m (the Blackwall approach rises).
- Tried and undone: holding the whole ground fixed in the last pass (decks can't meet their junctions: Monaco 257); holding
  every LiDAR road even as a bridge's approach (Monaco's LiDAR 1.91 -> 2.03 m).

## Found in the template loop, still to do

1. **Bridge ends**: done (above).
2. **The Sainte-Devote knot**: done (the bridge in the second loop, Larvotto's mouth in the third).
3. **Side roads on bad ground** (Monaco, about 40 junctions tilt 3%+ more than the real ground): a driveway or car park ramp whose
   "ground" is a roof or a wall pulls its junction. Freeing side roads in the solve (and laying them last) brings the main roads
   20% closer to the real ones, but leaves the side roads following the bad ground into the junction (tilts 40 -> 88): tried and
   undone. Needs a way to tell a side road's ground is wrong near the junction.
4. **Car park entrances**: a service road leading to a road one level down is a ramp under a building, not a road on its roof.
5. Checked and fine as they are: roundabout entries (two-way roads arrive within 15 degrees of the centre line; one-way halves
   splay out round their splitter, as real ones do); bridges where the scan sees the deck (within 0.5 m).
6. **Links no car can drive**: the map draws a few short service roads between two roads at very different heights (Monaco,
   43.7374, 7.4262: 16 m long between Boulevard Louis II and Boulevard du Larvotto, 15 m apart in height: 101%). Today they're built
   that steep. Proposed: a service link whose ends' ground needs over 25% is not built (the closest layout a car can drive).
   Your call: it takes roads out of the network.
7. **The stacks solve doesn't finish**: done (fifth loop: levels, solved once and kept). Left: London's Aldwych over the Strand
   underpass and Greenwich's Blackwall approach rise 2-3 m in the last pass (approach roads may rise; with no LiDAR there);
   Monaco's slip roads came out worse (1.69 -> 1.96 m).
8. **Boulevard du Larvotto at the east end** (43.7496, 7.4380): the building passage there is fixed (fourth loop); the way just
   after it (OSM 1435532402, no tag) is still 4.6 m high: its data jumps to 21 m halfway, under something the map doesn't mark.
9. **The Avenue Pasteur knot** (43.7303, 7.4140): Tunnel Pasteur dives 5 m to pass under Avenue Pasteur, and the short open road
   between it and Tunnel du Millenium hangs 1.8 m under the real one.

## Decisions for you

1. Is the order right: London, then Cape Town, then Monaco?
2. Anything in "What we scrap" that you think worked and should stay?
3. Any template missing from the list?

## The tagger (2026-10-25): every place tagged first, then built by its tag

Step 2 ("Recognise") is now its own step, TagPlaces (Core/GeoRoads/RoadPlaces.cpp). It runs once the stretches are laid (dual
roads, tunnels, bends) and before any junction is built; it builds nothing. Every junction gets one tag (RoadNode::Place) and every
road its sharpest bend (RoadEdge::Bend); the junction templates read the tag and never detect anything themselves.

- Junctions, in this order: roundabout (on a ring); off ramp / on ramp (a one-way road leaving or joining a more important road in
  a narrow V); on a dual road / end of a dual road (its halves carry on in a Y); three or four roads on one level by their shape:
  T-junction, crossroads, **slip lane** (a one-way road cutting the corner at a slant), fork (a two-way road at a slant, or a side
  road bigger than the road through), no road through; the rest: levels meet (roads on different levels), busy (five or more).
- Bends: straight (nowhere under 1000 m radius), gentle (200-1000 m), bend (50-200 m), tight (under 50 m), hairpin (turning back
  135 degrees or more within 50 m).
- The load log has a `[Tags]` line; the road dump has `place`/`built` on each junction and `bend` on each road; the tag sheet is
  `python Tools/road_tags.py <dumps> [--csv=] [--geojson=]`: counts, how much the templates built, and the to-do list.
- Board unchanged by the move (Monaco 110, London 33, Cape Town 276).

| Area | Junctions | Built from a template | Left: slip lane | fork | no road through | levels meet | busy | roundabout not fitting |
|---|---|---|---|---|---|---|---|---|
| Monaco | 697 | 533 (76%) | 78 | 35 | 17 | 10 | 3 | 21 nodes |
| London | 8059 | 7288 (90%) | 453 | 154 | 61 | 39 | 28 | 36 nodes |
| Cape Town | 3127 | 2909 (93%) | 118 | 81 | 9 | 5 | 5 | 0 |

Slip lanes are the biggest group left everywhere (London: 453 of 771). Next template: the slip lane (its own lane cut across
the corner, like the ramp's, then landing on the road it joins).
