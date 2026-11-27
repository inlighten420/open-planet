// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The road's space: what every builder keeps clear. A vehicle's space along each road, tunnel or not: its middle and
// both wheel lines, from just over the tarmac to a vehicle's height. One test for all of them (the owner, 2026-11-21:
// "should we do the same with anything that's over the road, whether it's ground or you name it, rocks, buildings,
// bushes, trees?"), so a thing in a road's way is found the same way whatever made it, and counted in one line a map.
//
// The first rule is still not to make a thing there at all: plants are not planted within a road's edge and 2.5 m
// (Vegetation.cpp), a building is cut round the road through it (Buildings.cpp), the ground is laid as a corridor along
// it (Terrain.cpp). This is the check on those rules: what it lists is a rule that leaks.

#pragma once

#include "RoadMesh.h"

#include <string>
#include <vector>

namespace geomesh
{
	struct RoadSpaceReport
	{
		int32_t Places = 0;		// stretches of road with something in their space
		int32_t Across = 0;		// triangles met going along the road (a wall across it)
		int32_t Over = 0;		// triangles met going up from it (a roof or a sheet too low over it)
		std::string Where;		// the first ten: the road and where (m, the piece's own)

		/** Each place: the road, where along it, one triangle it met there and whether going along (a wall) or up (a roof) */
		struct Place
		{
			int32_t Edge = -1, Triangle = -1;
			georoads::Vec2 At;
			float RoadHeight = 0.0f;
			bool bAcross = false;
		};
		std::vector<Place> List;
	};

	/** Every road driven through a set of triangles (Corners: three a triangle). OutInTheWay: 1 for each triangle a road's
	 *  space passes through.
	 *  From: how far over the tarmac the space starts (cm; under it, below 0: a thing coming up through the road from under it) */
	RoadSpaceReport DriveRoadSpace(const RoadGraph& Graph, const std::vector<geoground::Vec3f>& Corners, std::vector<uint8_t>& OutInTheWay, float From = -40.0f);
}
