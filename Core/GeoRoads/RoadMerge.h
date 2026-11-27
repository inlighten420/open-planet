// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The on-ramp and the off-ramp: one algorithm for the place where a ramp joins a road or leaves it in a narrow V
// (PlaceKind::OnRamp, OffRamp), as the roundabout and the T-junction have theirs. The owner, 2026-11-21: "we have solved
// on-ramps in other areas ... we might even need to make a separate on-ramp algorithm".
//
// Before it a ramp's heights were whatever the general solve left. Where a ramp comes up from under a road and joins it
// 40 m on (Monaco's Tunnel Dorsale), that was one of two answers by the luck of the solve: the ramp level with the road
// by the time their tarmac met, or 2 m under it there, a step along the lane, with the road itself pulled down a metre
// at the join to meet it.
//
// The rules, in this order:
//   1. The road through keeps its own line. Across the join its heights are laid as if the ramp were not there. It never
//      dips or humps for a ramp.
//   2. Where the ramp's tarmac lies on the road's, the ramp is at the road's height: from the join back to the place
//      where its edge is clear of the road's edge. There they are one surface.
//   3. From there back to where the ramp next meets another road (or MaxBack along it) the ramp is laid again: the
//      gentlest line there is that still keeps a vehicle's room under every road it passes under and over every road it
//      passes over. A string pulled tight between its two ends, under those ceilings and over those floors.
// A ramp that never gets clear of the road, or has no length to ease over, is left and counted.

#pragma once

#include "RoadGraph.h"

namespace georoads
{
	/** Runs on the final heights, before the roads are parted and the junctions built. Returns how many ramps were laid. */
	int32_t MergeRamps(RoadGraph& Graph, const LogFn& Log);
}
