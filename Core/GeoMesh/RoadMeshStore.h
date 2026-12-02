// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The road surfaces and lines of a piece of the world, kept between loads. Building them is the slowest step of every load
// (the skin, the junction sheets, the painted lines); what comes out is plain meshes, so a place visited before reads them
// back instead. Only ever used when made from the very same roads by the very same build of the game: a number worked out
// from every road, junction and plate going in, the options and the build is kept with the meshes and checked on the way back.

#pragma once

#include "RoadMesh.h"

#include <cstdint>
#include <string>
#include <vector>

namespace geomesh
{
	/** One number for everything the road meshes are built from: every node, road and junction plate of the graph, whole
	 *  (their heights to the last bit), the options that change the meshes, and CodeMark (which build of the game this is) */
	uint64_t RoadMeshMark(const RoadGraph& Graph, const MeshOptions& Options, const std::string& CodeMark);

	/** The meshes as bytes, Mark with them. Packed without loss (what is read back is the same to the last bit): a flat
	 *  triangle's three equal normals kept once, each corner's index as its difference from its place, then zstd at its
	 *  quickest level, the six meshes each on its own (ParallelFor, when given). Empty if they could not be packed */
	std::vector<uint8_t> PackRoadMeshes(const RoadMeshes& Meshes, uint64_t Mark, const georoads::ParallelForFn& ParallelFor);

	/** False (Out left empty) unless the bytes are whole and were packed with this Mark */
	bool UnpackRoadMeshes(const std::vector<uint8_t>& Bytes, uint64_t Mark, RoadMeshes& Out, const georoads::ParallelForFn& ParallelFor);
}
