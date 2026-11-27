# Junction recipes: what a good junction looks like

DRAFT for review. Nothing here is built yet. The idea: the junction sensors (`Tools/junction_census.py`) say what kind of
place a junction is; each kind has one recipe below, written once, that the road builder follows in a single pass (no
building, checking and rebuilding). Where a place can't meet its recipe, it is flagged and the generic solver handles it:
it is never bent out of shape silently.

Every number is marked:
- **[repo]** is already in `docs/ROAD_RESEARCH.md` (SANRAL / Red Book, checked there)
- **[source]** was found in a published guide (link at the end), but from a search summary: check against the full text
  before the builder relies on it
- **[proposed]** is my suggestion, to be corrected by someone who knows the real roads

Right-hand traffic is written out; left-hand countries (UK, South Africa) mirror it (`Country.h`).

## 1. Off-ramp (a road leaving a main road)

**Trigger.** The sensors see `ramp_diverge`: a `*_link` road (or an implied split: a one-way fork under 35 degrees) leaving a
main road, on the kerb side of the way the main road runs. A ramp on the wrong side is flagged: wrong map or wrong country.

**Plan view, in order, from the main road:**

| Part | Rule |
|---|---|
| Taper | the ramp lane opens out from the main road's lane edge, straight, a lane wide (3.7 m) [repo]. Rate 1:25 to 1:40 on a 60+ km/h road [source: Florida DOT, a state cross-check]; short and sharp on slow urban roads [proposed] |
| Easing curve in | the radius eases from straight down to the arc's radius over a length of about 0.6 s of travel at the ramp's speed [proposed] |
| Arc | one steady radius, from the ramp's design speed and banking: R = V^2 / 127 (e + f) [repo] |
| Easing curve out | as the way in |
| Join | straight for the last stretch into whatever it meets (a ring, a side road), at a right angle to it where it meets a ring [repo: roads meet at 75 to 120 degrees] |

**Which design speed.** The ramp's, not the main road's:
- **Freeway ramp:** 50 to 60 km/h, banking 6 to 8%, minimum radius 80 to 130 m [repo]
- **Slow urban ramp:** 30 km/h, or 40 where there is room: minimum radius 30 to 40 m [repo: the 30 km/h row, residential and
  service]. It applies where the main road's limit is 50 or less [proposed]. Monaco's default limit is 50 km/h, 30 in
  residential streets and 70 on a few roads [source: Driverspedia, ANWB, The Car Expert]; its OSM tags say the same (234
  roads 50, 90 roads 30, 15 roads 70). Its roads are narrow, so ramps take 30 km/h (the user, 2026-10-20)
- **Deceleration length on a freeway** (the straight run before the arc): 150 to 215 m (500 to 700 ft) at 55 to 70 mph [source: USF study]. None on an urban ramp [proposed]

**Height:**

| Part | Rule |
|---|---|
| Slope | 6% preferred, 8% at most [repo: SANRAL ramps] |
| Top and bottom | rounded with K crest 7 to 12 and K sag 13 to 18 [repo] |
| Clearance | 6.5 m between the road surfaces where it crosses under or over another road [repo: the game's BridgeClearance, which includes the road above's thickness] |
| Tunnel | the same rules, with the tunnel's roof as the road above [proposed] |
| Landing | the last 20 m at 3% at most before it meets a bigger road [repo: LandingLength, LandingGrade] |

**Cross-section.** Lane 3.7 m, shoulder 1.0 m, camber 2% [repo].

**Nothing in the way: follow the map.** A ramp with no road to go under or over keeps the map's line (smoothed, nothing
more): the recipe below only starts when something is actually in the way (the user, 2026-10-20).

**A ramp that has to go under (or over) another road: go straight until there is room, then turn.** It can take more than
one go: straighten, turn, straighten and descend, turn again, until the clearance is reached ("go down a little, go straight, then
go left", as the Monaco ring's drawn line does). The ramp does not
bend toward the road it joins as soon as it can; it runs on straight (in line with where it left) while it climbs or
descends, and only turns once it has the clearance. The turn point comes at the later of:
- the distance the height change needs: **(how far the ramp's start is above the depth it must reach) / the slope**, where
  that depth is the road above's surface minus the 6.5 m clearance between road surfaces (the game's BridgeClearance,
  which already includes the road above's thickness). For the Monaco tunnel ring's Dsc Fontvieille ramp that is 5.4 m
  down, so 68 m at 8%, and the first road over it starts 76 m along: the map's line already has the room. At 6% it
  would need 90 m and would not; a ramp with too little room has to be lengthened before it reaches the road (not yet
  in the prototype), and
- the far edge of the road above, plus the easing curve's length, so the turn never starts under the road above.

Then it eases into its arc and joins the other road. This is the Monaco tunnel ring: of the two ramps that go under the
road, the first has room and works; the second must run on straight down until it is deep enough, then turn left to join
(the user, 2026-10-20: "you can even see it in the OSM map": the drawn line already runs on straight before it turns, so
the recipe follows the map). `RerouteRamps` (Core/GeoRoads/RoadReroute.cpp) does the first half of this today (it slides the
join along); the recipe adds the turn that comes after.

**Checks it must pass:** radius at least the minimum; slope at most the limit; clearance at least 6.5 m; its lanes never overlap
another road's lanes on the same level; the join angle is within 75 to 120 degrees where it meets a ring.

**If it can't fit:** flag "off-ramp doesn't fit its space" with where it is, and let the generic solver carry on.

## 0. The frame (BUILT)

`BuildPlaces` (Core/GeoRoads/RoadPlaces.cpp) runs once the road graph is built, before any height is solved. It labels every
junction: on a roundabout, on a dual road, a ramp end, a plain T-junction or crossroads (three or four roads on one level), or
**unusual** (five roads or more, or roads meeting on different levels). A place whose shape clearly fits its template is built to
it; anything else is left to the general method, never bent to fit. Each load logs the share, e.g. Monaco: `[Places] 584 junctions:
108 (18%) built from a template, 461 plain T-junctions and crossroads (no template yet), 13 unusual`, and names each roundabout that
doesn't fit and why. The plain T-junctions and crossroads are most of every map: the next template to write.

## 2. Roundabout (BUILT: section 0's frame)

**Built so far** (2026-10-22): a closed ring up to 100 m across (bigger is a gyratory: unusual), one level (a ring in a tunnel is a
tunnel all round), its roads on its level (else unusual: Rond-Point Canton, Rond-Point du Portier) and room round it for their mouths
plus a 1.5 m splitter each (else unusual: too small). Built: a true circle where the map drew one within 15% of its radius (ovals kept
as drawn), the roads joining it following their ends; level all round (`RingGrade` 2% in both height solvers, kept in the "land"
style too, up to the earthworks budget; a ring on measured LiDAR ground keeps the measured heights). Result: worst ring Cape Town
11.4% -> 3.1%, Percy Circus 4.0% -> 2.1%; 25 of 27 rings in Monaco, 8 of 10 in London, 19 of 19 in Cape Town built from it;
whole-map slopes within run-to-run noise. Not built yet: splitter islands, flared entries, roads meeting the ring at right angles.

**Trigger.** The sensors see `roundabout`: a ring (`junction=roundabout`) and the roads meeting it.

**Size, from above.** The ring is a true circle (fitted through the drawn points), a circle because that is what a car steers
round [proposed]. Its size:

| Part | Rule |
|---|---|
| Inscribed circle diameter, compact urban | 60 to 120 ft: 18 to 37 m [source: Delaware DOT, quoting the FHWA guide] |
| Inscribed circle diameter, single lane | 90 to 180 ft: 27 to 55 m [source: Delaware DOT]; 105 to 150 ft [source: South Carolina DOT] |
| Inscribed circle diameter, UK "normal" | 100 m at most [source: DMRB CD 116] |
| Central island | at least 4 m across [source: TD 16/07, replaced by CD 116: check] |
| Circulating lane | 16 to 20 ft: 4.9 to 6.1 m, single lane [source: Delaware DOT]. In the UK, 1.0 to 1.2 times the widest entry [source: a drawing citing CD 116 clause 3.6] |
| Entry lane | 18 to 22 ft: 5.5 to 6.7 m [source: Tennessee DOT] |
| Entry speed | 20 to 25 mph: 32 to 40 km/h [source: Delaware and South Carolina DOT] |
| Roads' room round the ring | the arms' widths added up, plus a splitter island of about 1.5 m between neighbours, must be no more than the ring's length [proposed] |

**Which size.** The drawn ring's size where that obeys the rules; otherwise the smallest ring that fits all its arms (never
smaller than the compact minimum of 18 m across, which is also the smallest ring that isn't a mini-roundabout [proposed]).
The roads that join it move with it and run straight into it (so a bigger ring never gives roads a late swerve).

**Height.** The ring is flat and level (a roundabout is built on a plateau; a slope of 2% at most across it [proposed]); every road meeting it takes
the ring's height at the join, with the landing rule above. A ring in a tunnel is a tunnel for its whole circle, whatever its
arms say (a ring is one place).

**Entries.** Each road meets the ring at a right angle, with a splitter island and a flared entry (the entry lane opens out to
the width above) [source: FHWA, Exhibit 6-4; proposed for the flare].

**If it can't fit:** flag "ring too small for its roads" (arms wider together than the ring is long), or "mixed levels" (arms
on different levels from the ring), and carry on with the generic solver.

**What the sensors already flag in Monaco** (census of 2026-10-20): the tunnel ring at 43.7320, 7.4167 is 5.8 m in radius (11.6 m
across) with 6 arms needing 39.6 m of a 36.5 m ring: smaller than the compact minimum, so by these rules it is a mini-roundabout that
cannot carry its roads. Rond-Point Canton has a ring on the ground and arms in tunnels ("mixed levels").

## 2b. T-junction and crossroads (BUILT: section 0's frame)

**Trigger.** Three or four roads meeting on one level (not a ring, a dual road or a ramp end). The road through is the most
important pair of arms that carries on within 45 degrees of straight; every other road must meet it within 45 degrees of square and
be no bigger than it. Otherwise: a fork, or no road through (unusual, general method). About 9 junctions in 10 in London and Cape
Town fit; Monaco's hillside forks are most of its 136 that don't.

**Rule.** The road through keeps its line and its profile. Every other road gives way, whatever its class, and lands on it: its last
LandingLength (20 m below 80 km/h, 40 m above) no steeper than LandingGrade (6%, 3% above 80 km/h) [repo: docs/ROAD_RESEARCH.md].
Its heights are laid from the junction out, after the main solve (`RoadHeights.cpp`, after the final grade clip), so the junction
itself never moves for it: a first try that put the landing into the solve pulled the junction and kinked the road through (Cape Town
kinks over 4%: 57 -> 201). Past the landing it climbs back to its own heights at its own limit. A side road whose landing would take
more earthworks than the budget (1.5 m in the land style), or on measured LiDAR ground, keeps its heights.

**Result** (Cape Town; Monaco's side roads are all measured, London is flat): side roads over 6.5% in their last 20 m 602 -> 353,
road-through kinks unchanged (57 -> 59); the price: the climb just past the landing is steeper (20-60 m out over 12%: 136 -> 193),
as on real hill streets. 328 side roads kept their heights (too steep for a landing within the budget).

**Not built yet:** the side road meeting the main road's camber; turning a fork into a T (realigning a side road's last stretch to
meet square); kerb radii by class (the mesh's kerb returns are one size).

## 3. Dual carriageway (two one-way roads side by side)

**Trigger.** The sensors see `dual_carriageway`: two one-way roads, opposite ways, the same name and class, 2 to 30 m apart,
side by side for more than 60% of their length.

**Rule.** One road with a median: each carriageway on its OSM line, lanes 3.7 m wide [repo], and the strip between them
paved and marked as a median (a kerb or a barrier at least 0.6 m wide [proposed]), never left as a gap. At each end, where
the two roads join into one, the median closes in a taper [proposed]. The median's width is what the map gives between the roads.

## 4. Ramps: detect what it is, then build one (BUILT)

The approach the user asked for: don't repair what the map drew, **detect that a thing is an off-ramp or an on-ramp and build a proper
one around it.** Up or down is read from the heights; the map's exact line doesn't matter.

**Detect** (`FindRampSites`, Core/GeoRoads/RoadReroute.cpp; the sensor `merge_implied` / `split_implied` / `ramp_*` in
`Tools/junction_census.py` is the same idea in Python). A one-way road that leaves, or arrives at, a more important road's junction in a
narrow V with it (within 35 degrees), whatever the map tagged: no `*_link` needed. The other road is "more important" by the same trust
rule as `SeparateStacked` (in the open over in a tunnel, then class, then width).

**Build its shape: its own lane** (`ShapeRamps`, run first in `Terrain::ComputeRoadProfiles`, before any height is solved, so it does not
depend on the solve's time budget). The map often draws a ramp squeezed against its carriageway, its lane over the carriageway's. The ramp
is moved out from the junction until its lane edge is 1 m from the carriageway's, and eases back to its own far junction, which stays:
- a ramp that stays on the carriageway's level opens out over **40 m** (while the two are level their lanes may overlap: the ramp is the
  carriageway's widening);
- a ramp that **changes level** (its layer, tunnel or bridge differs) opens out over **15 m**, because its surface leaves the carriageway's
  height within a few metres, and lanes lying over each other at different heights tilt the surface across them;
- never into a road that is in the way (it is left as mapped).

**Build its profile: level first, then up or down** (`LevelRampHeights`, after the heights are solved). A ramp that changes level and is not
on measured ground starts level with its carriageway for as long as it can afford (up to 12 m, keeping the rest under 8%) and then rises or
falls evenly to its far end; if even that would be over 14% the solved heights stay. Ramps on the ground follow the ground.

**Reference example.** Monaco's Tunnel Aureglia ramp, OSM way 176510131, sent by the user with the words "this should just be its own
run-off, a third road, a joining road" (`Tools/road_edits/monaco-aureglia-offramp.txt`). It runs 30 m from the surface 3.5 m down to the
carriageway and was tagged a level lower, so its lane lay over the carriageway's from 5 m along at up to 1.8 m of height difference (the
surface tilted sideways). Now it is 5.7 m from the carriageway for the first 18 m (no overlap) and merges in the last 6 m. Its drawn line
is illustrative (it moves the ramp closer): do not tune to its edit score.

**Checks.** The road diagram's "merge not level" (`Tools/road_levels.py`): two roads that share a junction, lanes overlapping for 12 m or
more, over 1 m apart in height: 6 in Monaco, now 5. The truth test on all seven areas is unchanged (6.37 m, 230 too steep).

**What it does not do yet.** The 5 left are the same family without a layer difference: a ramp on the same level whose heights still
differ from the carriageway's by 1 to 4 m (two Canton tunnels, a Rocher tunnel pair, Jardin Exotique, Avenue Pasteur with a primary), so
the 40 m gore lets their lanes overlap at different heights. They are the next cases to look at (the editor's Shift+click picks them).
A tried-and-dropped alternative: blending a ramp's heights onto the carriageway where their lanes overlap gives a level surface but forces
steep slopes (it put 70 roads over their limits).

## 5. The junction platform: what the standards say (2026-11-18)

Every junction of three roads or more on one level is built as one unit (Core/GeoRoads/RoadMeet.cpp `MeetMainRoads`, after the
heights; found by `Tools/junction_check.py`):

1. **One junction, however the map drew it.** Junction points joined by a road shorter than their other roads' widths are one
   junction (CD 123 2.20: a minor road whose centreline falls within the opposite junction's carriageway is a crossroads).
2. **The main road keeps its profile** through it: the most important pair of roads, then the straightest.
3. **Every side road lands on it**: on the main road's tarmac it takes the main road's height; past the edge it eases back to its
   own over a landing (at least 20 m, long enough to lift or drop a car no more than 3 m/s2 at its speed).
4. **If it can't land within the rules, it is flagged, not forced** (over 3 m apart: not one level; no room: a short steep street).

What the standards say, and how we compare (sources below; Germany's RASt 06 is paywalled and was not read):

| Rule | Standard | Ours | |
|---|---|---|---|
| Main road through a junction | Keeps its grade and camber; the minor road is graded into its channel line (CD 123 5.2; AASHTO; Cape Town 3.3.8) | Main road kept, side roads land on it | matches |
| Main road grade at a junction | Level, or downhill approach at most 2% (CD 123 2); avoid over 3%, 6% at most (AASHTO) | Not checked: Monaco's main roads are steeper | to flag only |
| Side road's last stretch (platform) | At most 2% desirable, 4% absolute, over 15 m from the main road's edge (CD 123 5.4); at most 5% over 20 m (Cape Town 3.3.8) | RoadDesign LandingGrade 6% (town) / 3% (fast) over 20 / 40 m; MeetMainRoads carries the main road's slope across, then curves | **ours is steeper than the standard: kept on purpose** (owner, 2026-11-18: allow more than 4%; real old-town streets are steeper) |
| Angle | 90 desirable, 70 minimum (CD 123 5.5; Cape Town); 75 preferred, 60 never less (AASHTO, Kentucky) | junction_check flags "sharp meet" by overlap, not by angle | add the 70/60 degree check |
| Spacing | Staggered junctions at least 40-60 m apart in towns, more with speed (CD 123 Table 2.25); driveways at least 10 m from a junction (Cape Town) | Grouped only when their tarmac overlaps | close junctions under 40 m: to measure |
| Corner (kerb) radius | 6 m urban, 10 m rural (CD 123 5.6.1); 10-15 m where lorries turn (5.6.2); arterial 12-14, collector 10-12, residential collector 8-10, residential access 5-8 m, never under 5 m (Cape Town Table 3-8) | primary 12, secondary 10, tertiary 8, residential 6, service 3 m (RoadMesh KerbRadius) | matches, except service 3 m (driveways: fine) |
| Grade change needing a vertical curve | Over 2% on local streets, 1% on bigger ones (Cape Town 3.2.4) | Landing sized by the 3 m/s2 lift | similar in spirit |
| Arms at different heights | No rule: the minor road is always the one regraded; if the platform can't be met, move the junction or limit turns ("hill starts", CD 123 5.4; Red Book I) | Flagged, not forced | matches |

Monaco (drive check, roads only, skin surface): before 150 holes, 369 jolts, 24 launches, 87.8%; with the platform 136 holes,
361 jolts, 32 launches, 87.7%; height clashes 43 -> 35. The holes left are 97% at the outer wheel track and half away from
junctions: the surface's outline, not the heights. The extra launches are on residential streets that the drive check judges at
58 km/h, where the design speed is 40.

## 6. The junction builder: one plate per junction (2026-11-21, behind GEODRIVE_PLATES=1)

The owner's rule: when roads meet, one step for junctions alone builds the whole area at once, so every road that meets
there is connected, and the type (already tagged) picks the recipe. Core/GeoRoads/RoadPlates.cpp `BuildJunctionPlates`, run
after the heights, before `MeetMainRoads` (which keeps every junction the plates don't build).

1. **The area.** The junction's points (one junction drawn as several is one place: `JunctionGroups`) and each road out to
   its **mouth**, where its tarmac edge to edge is clear of every other road's, plus 1 m.
2. **The type.** So far T-junctions and crossroads (274 of 287 in Monaco). Left to the older rule: a tunnel, bridge, ramp or
   ring among its roads (10), a road over 1.5 m off the plate (3), a road running along another past 25 m (a gore).
3. **One plate.** The plane nearest every road's heights in the area (bigger roads count more, the road through most), never
   leaning over 6% across any road that meets it: a side road's lean is the plate's slope across it, and the drive check's
   limit is 8%. Monaco: tilt typically 4.2%, as the scan's real plates (4%).
4. **Every road locked on.** Inside its mouth a road is the plate; between two plates it is a smooth curve from one to the
   other; from one plate it eases back to its own heights over a landing (1 m/s2 of lift at its speed). Every plate is fitted
   before any road is moved, so no junction depends on the order.
5. **The surface** (one skin) takes the plate's height inside each mouth and fades it out over 5 m, along and sideways.

**Measured (Monaco, drive check, roads only, skin):** no worse and slightly better at the junctions it builds: jolts within
25 m of a T-junction or crossroads 119 -> 107; overall 340 -> 338 jolts, 60 holes, 45 leaning, 89.3% either way. The
junction heights are no closer to the real ones (median 31 cm off the scan's plate, both): a plate fitted to the game's own
solved roads is only as right as they are.

**The drive check was wrong on steep roads** (fixed the same day, Core/GeoWorld/RoadScan.cpp): it cut each piece between two
points into its own steps, so steps of 34 cm then 49 cm read as a jolt on any steep road however smooth. Any step that adds
points (this one, `MeetMainRoads`) made false jolts. It now steps evenly along the whole road: today's Monaco 88.7% -> 89.3%,
jolts 351 -> 340, too tight 196 -> 172. Older scores in results.txt are on the old check.

**Next:** fit the plate from the LiDAR scan where there is one (Tools/junction_plates.py already does it in Python: 99% of the
tarmac within 15 cm of one plane), so the junction is where the real one is; then slip lanes and ramps, forks, dual-road ends.

## What I need corrected

1. ~~Slow urban ramps: 30 or 40 km/h?~~ Answered: 30 (40 where there is room).
2. ~~Ramps leaving a ring~~ Answered: nothing in the way, follow the map; something in the way, run straight until there is
   clearance, then turn (section 1).
3. Is a 4 m central island right for the small rings, or are Monaco's mostly "painted" mini-roundabouts?
4. The numbers marked [source] should be read against the full guides: DMRB CD 116 (UK), the FHWA Roundabouts Informational
   Guide (NCHRP 672), and AASHTO's Green Book (ramps), which I couldn't reach in full.

## Sources

- [DMRB CD 116, Geometric design of roundabouts](https://www.standardsforhighways.co.uk/tses/attachments/7b5ea157-9b3e-4774-9781-7d1656e83338) (front matter only was readable)
- [FHWA Roundabouts Informational Guide](https://www.fhwa.dot.gov/publications/research/safety/00067/000679.pdf) and [NCHRP 672](https://nap.nationalacademies.org/read/22914/chapter/7)
- [Delaware DOT, Roundabout Design Criteria Form](https://deldot.gov/Business/drc/pdfs/highway/DelDOT_Roundabout_Design_Criteria_Form.pdf)
- [South Carolina DOT, Roundabout Criteria](https://www.scdot.org/business/pdf/I85/RoadwayDesign/Roundabout_Criteria.pdf)
- [Tennessee DOT, standard drawing RD01-TS-9](https://www.tdot.tn.gov/PublicDocuments/DesignDivision/drawings/engr_library/design/StdDrwgEng/AEM/Current/RD01TS9.pdf)
- [Florida DOT, design standard index 526](https://www.fdot.gov/docs/default-source/content-docs/roadway/ds/18/idx/00526.pdf) (taper rates)
- [USF, Selecting optimal deceleration-lane lengths at freeway diverge areas](https://digitalcommons.usf.edu/cutr_facpub/50)
- `docs/ROAD_RESEARCH.md` (SANRAL Geometric Design Guide, CSIR Red Book)
- [DMRB CD 123, Geometric design of at-grade priority and signal-controlled junctions, v2.1.0](https://www.standardsforhighways.co.uk/tses/attachments/962a81c1-abda-4424-96c9-fe4c2287308c) (read in full; clause numbers approximate)
- AASHTO Green Book (not read directly), as quoted by [PDHonline C805](https://pdhonline.com/courses/c805/c805content.pdf), [Kentucky Highway Design Manual ch. 900](https://transportation.ky.gov/Highway-Design/Highway%20Design%20Manual/Ch.900.pdf) and [TxDOT Roadway Design Manual 13.10.1](https://www.txdot.gov/manuals/des/rdw/chapter-13--intersections/13-10-additional-intersection-design-consideration/13-10-1-minimum-turning-radii.html)
- [City of Cape Town, Standards and Guidelines for Roads and Stormwater v3.0 (2022)](https://www.capetown.gov.za/_documents/resource.capetown.gov.za/documentcentre/Documents/Procedures,%20guidelines%20and%20regulations/Standards_Guidelines_Roads_and_Stormwater.pdf), section 3.3.8 and Table 3-8
- [Neighbourhood Planning and Design Guide (Red Book, 2019), Section I](https://www.ukesa.info/download/GqUMY7zpdKCfVIbcOWouhRNQgxk6sDLm/REDBOOK_Section_I_Transportation_v1.pdf)
