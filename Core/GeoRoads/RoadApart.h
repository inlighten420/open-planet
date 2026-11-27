// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The levels, from above (docs/ROAD_RESTART_AUDIT.md, 2026-11-21): two roads stay apart sideways until they are apart
// in height. Where one road runs along another with their tarmac overlapping, they are either one surface (within half a
// metre in height: RoadHeights ties them) or one over the other (a vehicle's height and a deck apart: RoadStacks). In
// between there is nothing they can be: half a metre to five apart on the same spot is a hole, a step or a ceiling at
// windscreen height, whatever any height rule does. The map draws it wherever a ramp, a slip lane or a tunnel leaves a
// road in a narrow V and climbs or dives beside it: its line is traced down the middle of the pair, when the real one
// moves out sideways first, runs beside the road while it gains its height, and only then crosses.
//
// The rule: along such a stretch the lesser road (a tunnel before a road in the open, then the smaller class, then the
// narrower) is moved sideways, away from the other, until their edges are a wall's width apart; eased in and out along
// it, never at its own ends (its junctions stay), never more than MaxShift. Where the two lines truly cross at such a
// height, or it would take more than MaxShift, it is left and counted: the layout's fault, for the editor.
// The heights go with the road (each point keeps the height it had at its distance along).

#pragma once

#include "RoadGraph.h"

namespace georoads
{
	/** Runs on the final heights, before the junctions are built (RoadPlates.h: they read the roads' lines). Adds points
	 *  along a road (every metre) where it moves. Returns how many roads were moved. With the new road stack for now
	 */
	int32_t PartRoads(RoadGraph& Graph, const LogFn& Log);
}
