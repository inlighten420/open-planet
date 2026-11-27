// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// Side roads meet the main road (docs/ROAD_RESTART_AUDIT.md, the junction check: Tools/junction_check.py). At a junction the
// main road keeps its own heights straight through; each side road, where it lies on the main road's tarmac, takes the main
// road's height there, then eases back to its own heights over a landing. Each road solved on its own line disagreed with the
// road it meets about how high the shared tarmac is (Monaco: 43 junctions over 0.5 m), and the surface could only blend
// between them: holes, slits and jolts.

#pragma once

#include "RoadGraph.h"

namespace georoads
{
	/**
	 *  At every junction of three roads or more on one level: its main road is the two arms of the most important pair that carries
	 *  on most nearly straight (its class first). Every other arm (not a ring, a ramp, a tunnel or a bridge, on the same layer) is
	 *  a side road: from the junction out to where it leaves the main road's width, its heights are the main road's there (its
	 *  nearest point); then the difference eases out (a smooth curve that starts at the slope it had and ends level with the
	 *  road's own) over a landing of at least 20 m, longer where the difference is bigger, at most to the side road's middle when
	 *  its far end is a junction too. A side road whose arm lies on the main road more than 40 m (a gore: the ramp template's
	 *  job) or that is over MaxApart from it where it leaves it (not one level: the layout's fault) is left as it was.
	 *  Points are added along the side road (every metre) where its heights change. Runs on the final heights, after any stored
	 *  solve is read back or stored. Returns how many side roads were met.
	 *  Plated (per node): junctions already built as one plate (RoadPlates.h), left alone.
	 */
	int32_t MeetMainRoads(RoadGraph& Graph, const LogFn& Log, const std::vector<uint8_t>* Plated = nullptr);

	/** The junctions as places: every point where three roads or more meet on one level (not on a ring, not levels meeting;
	 *  Junction, per node), grouped where the map drew one junction as several points (two joined by a road shorter than the
	 *  widths of their other roads: InsideEdge, per road). Each group is one place */
	void JunctionGroups(const RoadGraph& Graph, std::vector<std::vector<int32_t>>& Groups, std::vector<uint8_t>& InsideEdge, std::vector<uint8_t>& Junction);
}
