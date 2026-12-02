# Open-Planet 0.3.0 (early)

The real world to drive, walk, fly and build in, made from open map data. This is the big road update: the way the
game builds roads, junctions and tunnels has been rebuilt from the ground up.

**A note from me.** It's been a while since the last update, as I've been busy with work. The main job this time was
solving how the roads are generated, including tunnels and underground roads. We split the hard parts up (roads,
junctions, bends, tunnels) and worked on each one by itself: whenever something was a challenge, we isolated it and
fixed it on its own. That has really helped.

**Windows.** Unzip anywhere and run Open-Planet.exe: nothing to install. Windows may warn that it's an unknown app:
click More info, then Run anyway.

## Already have 0.2 and downloaded maps?

Keep them, don't download them again. Unzip 0.3.0 over your old Open-Planet folder (your "data" folder isn't touched),
or unzip it somewhere new: it finds the maps your last version downloaded. The roads are rebuilt from them the first time
you load each place, so the first load of a place takes a little longer. "KEEP YOUR MAPS.txt" in the zip has the details.

Playing with friends: everyone should be on 0.3.0, so you all drive the same roads.

## What's new

**Roads**
- Roads are built from templates, the way real roads are designed: a roundabout is laid out as a roundabout, and a
  T-junction or crossroads as one level plate of tarmac that every road meets cleanly.
- Dual carriageways are built as one road with two sides, so the two halves stay level with each other.
- Bends are laid as smooth arcs instead of the kinks they are drawn with on the map.
- On- and off-ramps run level beside the main road first, then break away onto their own line, as real slip roads do.
- Forks where roads split onto different levels climb or dive smoothly instead of tearing apart.
- The road surface is one continuous skin, with no gaps or steps where pieces of road meet.

**Tunnels**
- Each tunnel road gets its own tube that fits it. Where tunnels meet, split or run side by side, they share one space
  with walls only where there is rock: no more roofs and walls hanging into other roads.
- Tunnel mouths end cleanly on a straight line, and tunnels have lamps.
- Two tunnel tubes next to each other are treated as two roads, so they can pass over and under each other properly.

**Painted lines**
- Lines stop where a junction starts, and the road through a T-junction, crossroads or roundabout keeps its lines across.
- Give-way lines are painted where the road gives way, including at almost every roundabout entry.

**Ground and buildings**
- The far-off land no longer pokes up over roads in deep cuttings while the area around you loads.
- Hills cover tunnels properly, with no tunnels sticking out of the ground.
- Buildings are cut around roads and tunnels at every height, including buildings on hillsides.
- Faster loading of the ground in steep places.

**Road editor (F2)**
- Shift+click picks a road without moving it (it turns cyan; X clears the picks). Ctrl+C then copies a report on the
  picked roads, so you can send us exactly which roads look wrong.

## Known issues

- A few places in very tight cities (Monaco is the hardest test) still have small tunnel and road glitches. If you
  find one, press F12 for a picture, then F6 to send it to us.
- Painted lines at slip roads and forks are next on the list.

## Help fix the world (no coding needed)

Found a road that's wrong, or something broken? F2 opens the road editor, F12 takes a picture, F4 records; then press
**F6** to send it to us. The whole guide: **CONTRIBUTING.md** on our GitHub page.
