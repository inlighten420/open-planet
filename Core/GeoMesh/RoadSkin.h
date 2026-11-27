// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// One skin: the drivable road surface of an area as one piece per level, not stitched from parts
// (docs/ROAD_RESTART_AUDIT.md, step 2). Three steps that can't leave a seam:
//   1. outline: every road swept to its width and merged, per level; gaps under 3 m between roads at about the same
//      height paved; each junction's corners rounded to its kerb radius (using only the roads that meet there);
//   2. mesh: the outline filled with triangles (its edge every metre, a 2 m grid inside);
//   3. height: one height per spot per level, from the roads near it, blended by class and closeness, only between roads
//      at about the same height there. The same whoever asks.
// A level: the roads on the ground joined at their nodes; each bridge (its pieces end to end) one; each tunnel one.

#pragma once

#include "RoadMesh.h"

namespace geomesh
{
	/** Replaces the road surfaces (Out.Roads) and their skirts (Out.Skirts) with one skin per level. Markings, junction
	 *  areas and counts are left as BuildRoads made them. Each triangle is tagged with the road nearest it and goes in that
	 *  road's surface kind */
	void BuildSkin(const RoadGraph& Graph, RoadMeshes& Out, const MeshOptions& Options);
}
