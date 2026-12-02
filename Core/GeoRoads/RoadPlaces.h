// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The road builder's middle, in the order an engineer works. Once the map is read (RoadNetwork.h), every place in it is TAGGED
// from the map as drawn, before anything is moved: what each junction is (a roundabout, a ramp's end, on a dual road, a T-junction,
// a crossroads, a slip lane, a fork...), what part each road plays (a dual road's half, a ring, a ramp, a slip lane) and its
// sharpest bend. Then the roads are LAID flat, each by its tags: dual carriageways as one road with a median (RoadCarriageways.h),
// roundabouts round and sized for their roads, the streets straightened (RoadAlign.h; tunnels laid to flow, bends on arcs), ramps
// in their own lane (RoadRamps.h). A place whose shape clearly fits a template is built to it; one that fits none (a ring in the
// open with its roads in tunnels; a fork; five roads meeting at different levels) keeps the general method: a template never bends
// a strange place out of shape. Only then are the heights solved, once, up and down only (RoadHeights.h), with each template's
// height rule in the solve. Every map's load logs its tags and how much of it the templates built. The recipes are
// docs/JUNCTION_RECIPES.md, the plan docs/ROAD_BUILDER_PLAN.md.

#pragma once

#include "RoadCarriageways.h"
#include "RoadGraph.h"
#include "RoadNetwork.h"

namespace georoads
{
	/** The steepest a roundabout's ring built to its template may be anywhere round it (fraction): a roundabout is built on a
	 *  level plateau, the roads joining it landing on it (docs/JUNCTION_RECIPES.md 2). Its ground measured (LiDAR) is the truth instead */
	constexpr float RingGrade = 0.02f;

	/** Tags the map as drawn, before anything is laid; moves nothing. Every junction with what it is (RoadNode::Place), every road
	 *  with its part (RoadEdge::Role) and its sharpest bend (RoadEdge::Bend). A roundabout's ring first, then a ramp's end, then a
	 *  junction on a dual road (Dual: FindCarriageways on this graph); three or four roads on one level by their shape (T-junction,
	 *  crossroads, slip lane, fork, no road through; a T-junction's or crossroads' side roads marked to give way); the rest are roads
	 *  on different levels meeting, or five roads or more. Logs the count of each */
	void TagPlaces(RoadGraph& Graph, const DualRoads& Dual, const LogFn& Log);

	/** A tag's name, as the road dumps and the tag sheet (Tools/road_tags.py) have it */
	const char* PlaceName(PlaceKind Kind);
	const char* RoleName(RoadRole Role);
	const char* BendName(BendKind Kind);

	/** Lays the tagged map flat, in order: dual roads as one road (the junctions it makes tagged by it), roundabouts, the streets
	 *  straightened (bAlign: as designed alignments, the new builder), ramps' own lanes. Edges and nodes are replaced; before any
	 *  height is solved. Logs how much the templates built; returns how many places were built from a template. */
	int32_t LayRoads(RoadGraph& Graph, const DualRoads& Dual, bool bDriveLeft, bool bAlign, const ParallelForFn& ParallelFor, const LogFn& Log, const WorkStore& LaidStreets = WorkStore());
}
