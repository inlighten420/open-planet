// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// Gives the whole road network its heights in one go, so slopes flow smoothly through every join and junction.

#pragma once

#include "RoadGraph.h"

#include <vector>

namespace georoads
{
	struct HeightOptions
	{
		/** "Land" style: roads follow the land the way the real ones do, only short bumps from the height data are cut.
		 *  Otherwise ("rules") they are held to the legal design grades with cuttings and embankments. */
		bool bFollowLand = true;

		/** UK roads: the speed limit alone sets the design speed */
		bool bUK = false;

		/** Clip every road to its grade limit (off only to compare with the old behaviour) */
		bool bGradeLimit = true;

		/** Rounds of "solve, check the rules, tighten where they're broken" (1 = no rule rounds) */
		int32_t RuleRounds = 1;

		/** A place to follow through the solve (world cm): the log gives its nearest junction's height after each step (the road
		 *  lab's GEODRIVE_WATCH=lat,lon) */
		bool bWatch = false;
		Vec2 Watch;

		/** The most the stacked roads (bridges, tunnels, levels) may take to solve (s). A solve is stored and read back next
		 *  time (Piece: Cache/roads), so it can take what a big interchange needs once */
		double StackBudget = 4.0;

		/** The host's job system (empty: plain threads) and log (empty: quiet) */
		ParallelForFn ParallelFor;
		LogFn Log;
	};

	/** When the road code was built (every source file that shapes the roads): a stored solve from another build is never
	 *  used */
	std::string RoadsBuildStamp();

	/**
	 *  Each road point is pulled towards its measured ground height (Data, cm) and, more strongly, kept on a smooth
	 *  curve: sudden changes of slope are penalised along every road and straight through every node where roads
	 *  continue, sized by road class (a trunk road curves gently over hundreds of metres, a track may follow the
	 *  ground closely). Bridge and tunnel points have no ground height of their own, so they span between their ends.
	 *  Then every road is clipped to its legal grade (within an earthworks budget), and bridges are lifted to clear the
	 *  roads they cross.
	 *
	 *  Points[e] / Data[e]: each edge's points from start node to end node and their measured heights.
	 *  Out[e] receives the solved heights, and every node's Height is set. Safe on a worker thread.
	 */
	void SolveHeights(RoadGraph& Graph, const std::vector<std::vector<Vec2>>& Points, const std::vector<std::vector<float>>& Data,
		std::vector<std::vector<float>>& Out, const HeightOptions& Options);
}
