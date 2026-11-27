#pragma once

// The small geometry every road pass needs, in one place: the grid's cell key, which way a road leaves a junction.
// (Each pass had its own copy: 14 of the key, 3 of the direction. Clean-up, 2026-11-22: docs/CONSOLIDATION_PLAN.md step 3.)

#include "RoadGraph.h"

#include <cmath>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace georoads
{
	/** One number for a grid cell, for a hash map of what lies in each cell */
	inline uint64_t CellKey(int64_t X, int64_t Y)
	{
		return (static_cast<uint64_t>(static_cast<uint32_t>(X)) << 32) | static_cast<uint32_t>(Y);
	}

	/** The grid cell a coordinate falls in, given already divided by the cell's size */
	inline int32_t CellFloor(double V) { return static_cast<int32_t>(std::floor(V)); }

	/** The direction a road leaves a node in: to its first point Reach (cm) or more away in a straight line, or its far end.
	 *  (RoadPlaces.cpp keeps its own for now: it measures Reach along the road, which differs on a sharp bend.) */
	inline Vec2 Leaving(const RoadGraph& Graph, int32_t EdgeIndex, int32_t Node, double Reach = 1000.0)
	{
		const RoadEdge& Edge = Graph.Edges[static_cast<size_t>(EdgeIndex)];
		const size_t N = Edge.Points.size();
		if (N < 2)
		{
			return Vec2(0.0, 0.0);
		}
		const bool bForward = Edge.StartNode == Node;
		const Vec2 From = Edge.Points[bForward ? 0 : N - 1];
		Vec2 To = From;
		for (size_t k = 1; k < N; ++k)
		{
			To = Edge.Points[bForward ? k : N - 1 - k];
			if (Distance(From, To) >= Reach)
			{
				break;
			}
		}
		return (To - From).Normal();
	}

	/** Pieces of roads' middle lines by where they are, to find the ones near a point. A piece is any struct with the two
	 *  ends A and B (each pass adds what it needs to know there: heights, a floor and a roof, a half width) */
	template <typename Piece>
	struct PieceGrid
	{
		double Cell = 1500.0;
		std::vector<Piece> Pieces;
		std::unordered_map<uint64_t, std::vector<int32_t>> Cells;

		void Add(const Piece& P, double Reach)
		{
			const int32_t Index = static_cast<int32_t>(Pieces.size());
			Pieces.push_back(P);
			for (int32_t X = CellFloor((std::min(P.A.X, P.B.X) - Reach) / Cell); X <= CellFloor((std::max(P.A.X, P.B.X) + Reach) / Cell); ++X)
			{
				for (int32_t Y = CellFloor((std::min(P.A.Y, P.B.Y) - Reach) / Cell); Y <= CellFloor((std::max(P.A.Y, P.B.Y) + Reach) / Cell); ++Y)
				{
					Cells[CellKey(X, Y)].push_back(Index);
				}
			}
		}

		static double Along(const Piece& P, const Vec2& Where, double& OutDistance)
		{
			const Vec2 AB = P.B - P.A;
			const double Length2 = AB.SizeSquared();
			const double T = Length2 > 1.0 ? std::clamp(Dot(Where - P.A, AB) / Length2, 0.0, 1.0) : 0.0;
			OutDistance = Distance(P.A + AB * T, Where);
			return T;
		}

		/** The piece nearest a point (every piece, if none is registered near it) */
		const Piece* Nearest(const Vec2& Where, double& OutT, double& OutDistance) const
		{
			const Piece* Best = nullptr;
			OutDistance = std::numeric_limits<double>::max();
			auto Try = [&](const Piece& P)
			{
				double Distance = 0.0;
				const double T = Along(P, Where, Distance);
				if (Distance < OutDistance)
				{
					OutDistance = Distance;
					OutT = T;
					Best = &P;
				}
			};
			const auto Found = Cells.find(CellKey(CellFloor(Where.X / Cell), CellFloor(Where.Y / Cell)));
			if (Found != Cells.end())
			{
				for (const int32_t Index : Found->second)
				{
					Try(Pieces[size_t(Index)]);
				}
			}
			if (!Best)
			{
				for (const Piece& P : Pieces)
				{
					Try(P);
				}
			}
			return Best;
		}
	};
}
