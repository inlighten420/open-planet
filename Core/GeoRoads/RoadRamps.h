// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The ramp template (docs/JUNCTION_RECIPES.md 4). A ramp is DETECTED, not repaired: a one-way road that leaves, or arrives at, a
// more important road's junction in a narrow V with it (within 35 degrees), whatever the map drew or tagged. It is built as a real
// one is: its own lane opening out of its carriageway (laid with the places, before any height is solved), then level beside its
// carriageway before it climbs or falls away (once the heights are solved).

#pragma once

#include "RoadGraph.h"

#include <vector>

namespace georoads
{
	/** Every ramp's own lane. The map often draws one squeezed against its carriageway, its lane lying over the carriageway's. A real
	 *  ramp opens out from the carriageway like a gore (the wedge where it splits off) and is soon its own road beside it: from the
	 *  junction it is moved out, easing in over 40 m (15 m for one tagged on another level: it leaves the carriageway's height at once),
	 *  until its lane edge is a gore's width (1 m) from the carriageway's (never into a road that is in the way: then it is left as
	 *  mapped), and eases back to its own far junction, which stays. Lines only. Returns how many ramps were shaped. */
	int32_t ShapeRamps(RoadGraph& Graph, const LogFn& Log);

	/** Every ramp's heights, once the network's are solved: a ramp that changes level (its layer, tunnel or bridge differs from the
	 *  road it leaves or joins, and it is not on measured ground) runs beside that road, as high as it is there, for as long as it can
	 *  afford (up to 12 m) and then rises or falls evenly to its far end (up or down is read from the heights), where that keeps it under
	 *  14%; else the solved heights stay. Returns how many ramps were laid. */
	int32_t LevelRampHeights(RoadGraph& Graph, const LogFn& Log);

	/** A junction where an off-ramp (Road) leaves its road (bOff), or an on-ramp joins it */
	struct RampJunction { int32_t Node; int32_t Road; bool bOff; };

	/** Every junction where a ramp leaves or joins its road, one per ramp end: told from the shape of the map (the tagger's), or
	 *  bTagged, only those of roads tagged as ramps (as every other ramp step: where the dual roads' build has moved a ramp's junction) */
	std::vector<RampJunction> RampJunctions(const RoadGraph& Graph, bool bTagged = false);
}
