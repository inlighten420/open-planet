// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The junction builder (docs/JUNCTION_RECIPES.md section 6): a junction is built once, as one place, and every road that
// meets it is locked onto it. A real junction is a flat, tilted plate (Monaco's scan: 99% of the tarmac of 633 junctions
// within 15 cm of one plane), so that is what is built:
//   1. the whole area: the junction's points (one junction drawn as several is one place, RoadMeet.h JunctionGroups) and
//      each road out to its mouth, where its tarmac is clear of every other road's;
//   2. its type, from its tag (RoadPlaces.h TagPlaces): the type picks who is built here. So far T-junctions and crossroads;
//   3. one plate: the plane nearest every road's heights inside the area, bigger roads counting for more, the road
//      through most; its tilt across the road through held to what a junction's platform may lean;
//   4. every road locked onto it: up to its mouth its heights are the plate's; past it, the difference eases out over a
//      landing, starting at the plate's own slope, so the road leaves the plate without a step or a kink.
// A road that can't be locked within the rules (no room to land gently) is left as it was and counted; a junction that
// isn't one plate (a road in a tunnel or on a bridge, a road running along another, roads too far apart in height) is
// left to the older rule (RoadMeet.h) and counted. Nothing is repaired afterwards.
// The one skin (GeoMesh/RoadSkin.h) takes its height from the plate inside the area, so the surface there is one plane.
//

#pragma once

#include "RoadGraph.h"

namespace georoads
{
	/** The most a junction's plate may lean across the road through it, and across a side road (a side road's lean is the road
	 *  through's slope, so the second is how far a steep main street is eased at each side turning: RoadPlates.cpp has the
	 *  measurements). The height solve holds each road's first stretch at a junction to the same two, so the roads arrive
	 *  already shaped for their plate (RoadHeights.cpp) */
	constexpr double PlateLean = 0.06;
	constexpr double PlateLeanSide = 0.075;

	/**
	 *  Builds the junctions' plates on the final heights (after the solve, before the road surfaces). Fills Graph.Plates and
	 *  each locked road's plate and mouth; adds points along a road (every metre) where its heights change.
	 *  OutPlated (per node): the junctions built as a plate. Returns how many.
	 */
	int32_t BuildJunctionPlates(RoadGraph& Graph, std::vector<uint8_t>& OutPlated, const LogFn& Log);
}
