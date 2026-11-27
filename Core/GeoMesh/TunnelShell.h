// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The tunnel shell: what you see from inside a tunnel. One closed shell for each set of tunnel roads that join
// underground, not a tube for each road.
//
// A tube for each road had to leave its walls and roof out wherever another road ran near (a junction underground, a
// roundabout, a tunnel beside it), and nothing closed what was left out: from inside you saw the underside of the
// world, the sea and the buildings from below ("when you go underground in a tunnel, you just see through the world":
// the owner, 2026-11-21). Three steps that cannot leave a hole:
//   1. outline: every tunnel road of the set swept to its width and merged into one shape, as the road skin is;
//   2. roof: the whole shape filled, at the roof height of the road nearest each point;
//   3. walls: round the whole outline (and round what stands inside it: a roundabout's middle, the rock between two
//      bores), floor to roof. A wall is left open only where a road that is not part of the set comes through it at the
//      floor's height: that is a mouth, or a side road coming in. A tunnel road that just ends gets its end wall.
// And its lamps: a fitting under the roof over the middle of each road every LampStep, as a real tunnel has. The fitting
// glows by itself (the buildings' shader); the game puts real lights at the few nearest the camera.

#pragma once

#include "RoadMesh.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace geomesh
{
	/** Adds the shells of the graph's tunnel roads to Mesh (double-sided: seen from inside and out). GroundHeight: the
	 *  ground over a point (cm), which the roof stays under. Returns how many tunnel roads were shelled.
	 *  OutLamps: where each lamp's light is (cm); OutLampCorners: the fittings' corners in Mesh, first and one past the last,
	 *  for their colour. */
	int32_t BuildTunnelShells(const RoadGraph& Graph, const std::function<float(const georoads::Vec2&)>& GroundHeight, MeshData& Mesh,
		const std::function<void(const std::string&)>& Log, std::vector<geoground::Vec3f>* OutLamps = nullptr,
		std::vector<std::pair<size_t, size_t>>* OutLampCorners = nullptr, std::vector<std::pair<size_t, size_t>>* OutFloorCorners = nullptr,
		int32_t* OutInTheWay = nullptr);
}
