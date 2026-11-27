// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// Dual carriageways built as one road. The map draws a divided road as two one-way lines, one each way, a few metres apart;
// a real one is a single slab of tarmac with a median down its middle. So where two such lines run side by side, they are
// recognised as one road and replaced by it: one two-way road along the middle of the two, as wide as both and the gap
// between them, its median the gap, its lanes each half's. Where they part (the gap grows past a median's width, a building
// or another road is between them) it splits back into the two lines in a Y. Side streets that met either half meet the one
// road, and a street crossing both halves crosses it at one junction. Halves left as two (too short, or parting) are made to
// fit the space between their lines. The dual road template of the frame (RoadPlaces.h).

#pragma once

#include "RoadGraph.h"
#include "RoadNetwork.h"

#include <memory>
#include <vector>

namespace georoads
{
	/** The dual carriageways found in the map, before any is built */
	struct DualRoads
	{
		std::vector<uint8_t> bHalf;	// each road: part of it is a half of one
		std::vector<uint8_t> bOn;	// each junction: on a stretch found (on either half, or where it ends)
		std::shared_ptr<const void> Found;	// how the halves pair, for LayCarriageways (only while the graph is as it was)
	};

	/** Finds the dual carriageways in the graph; changes nothing. Land (optional) has the buildings: none may stand in the median */
	DualRoads FindCarriageways(const RoadGraph& Graph, const OsmData* Land, bool bDriveLeft);

	/** Builds each dual carriageway found as one road (edges and nodes are replaced; heights must not be solved yet), and fits the
	 *  halves left as two to the space between them. Returns how many were built. */
	int32_t LayCarriageways(RoadGraph& Graph, const DualRoads& Dual, bool bDriveLeft, const LogFn& Log);
}
