// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// Roads as designed alignments (docs/ROAD_ALIGNMENT_PLAN.md). The map's line is a sketch of a designed road: points traced
// from a photo, a few metres off, with a corner at every point. Each street (its pieces joined through the junctions where
// the same road carries on) is laid as the smoothest line that stays within a corridor round the map's line and never turns
// tighter than a car can. Straights, arcs and the transitions between them come out of that by themselves.

#pragma once

#include "RoadGraph.h"

namespace georoads
{
	/**
	 *  Lays every street's line as its designed alignment, in place, by its tags (RoadPlaces.h TagPlaces: run after them, and after
	 *  the dual roads and roundabouts are laid). Junctions (three roads or more, and every tagged one: a ramp's end) stay within half
	 *  a metre of where the map has them and keep their positions; a node between two pieces of one street moves onto the laid line.
	 *  A street turns no tighter than its design speed allows (RoadDesign MinRadius) unless the map's own line does (its bend tag:
	 *  a hairpin keeps a car's limit); a tunnel, drawn from memory, may move further from the map's line. Roundabout rings are left to
	 *  their template, which makes them round. Pieces too short to fit (under 8 m as a street) keep the map's line. Safe on a
	 *  worker thread.
	 *
	 *  With a Store the laid lines are kept: the next load of the same roads (the same lines, limits and holds going in, laid by
	 *  the same build of this file) reads them back instead of laying them again, and comes out the same to the last bit.
	 */
	void AlignRoads(RoadGraph& Graph, const ParallelForFn& ParallelFor, const LogFn& Log, const WorkStore& Store = WorkStore());
}
