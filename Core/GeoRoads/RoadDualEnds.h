// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// A merge recipe: a dual carriageway ending into one two-way road.
//
// The map draws the end of a dual carriageway as its two one-way halves coming together at a point, usually within 10 to
// 20 m. Built as drawn, a road 20 m wide (the dual carriageway as one road, RoadCarriageways.h) reached the 11 m road it
// becomes through two stubs a few metres long: a funnel, four lanes' lines pinched into two inside a car's length.
// A real road does it over a hundred metres or more: the carriageways close up, the median narrows to a nose, the lanes
// run out. So where both halves of a dual road's end reach ONE junction close by, with one two-way road carrying on from
// it, the stubs are taken out and the dual road runs to that junction itself. The two are then one road changing width,
// and the width change is eased as every other is (RoadNetwork's tapers: its length by the road's speed, lying where
// there is road for it), the median's lines and the lanes' keeping their share of the narrowing road.
//
// One of the merge recipes (Tools/merge_census.py counts the kinds: 103 of these in Cape Town's 12 km, 42 in London's).

#pragma once

#include "RoadGraph.h"

namespace georoads
{
	/** Every dual road end whose two halves meet again at one junction within 40 m, a two-way road carrying on: the halves'
	 *  stubs removed, the dual road run to the junction. After the dual carriageways are laid (LayCarriageways), before the
	 *  tapers and anything that reads the roads' numbers (roads and junctions are renumbered). Returns how many. */
	int32_t JoinDualEnds(RoadGraph& Graph, const LogFn& Log);
}
