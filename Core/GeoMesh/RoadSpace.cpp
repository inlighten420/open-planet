// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadSpace.h"
#include "GeoRoads/RoadGeometry.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace geomesh
{
	using georoads::RoadEdge;
	using georoads::Vec2;
	using geoground::Vec3f;

	namespace
	{
		using georoads::CellKey;
		using georoads::CellFloor;

		struct ShellTriangle
		{
			Vec3f A, B, C;
			bool bInTheWay = false;
		};
	}

	RoadSpaceReport DriveRoadSpace(const RoadGraph& Graph, const std::vector<Vec3f>& Corners, std::vector<uint8_t>& OutInTheWay, float From)
	{
		std::vector<ShellTriangle> Shell(Corners.size() / 3);
		for (size_t t = 0; t < Shell.size(); ++t)
		{
			Shell[t] = { Corners[t * 3], Corners[t * 3 + 1], Corners[t * 3 + 2] };
		}
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		auto P3 = [](const Vec2& XY, float Z) { return Vec3f(float(XY.X), float(XY.Y), Z); };
		int32_t WallsInWay = 0, RoofsInWay = 0, PlacesInWay = 0;
		std::string Where;
		std::vector<RoadSpaceReport::Place> List;
			constexpr double CheckCell = 500.0, CheckStep = 200.0;
			const float Under = From; constexpr float Tall = 300.0f, Chest = 120.0f;	// (from 40 cm under the tarmac: a roof coming up through a road from below is in the way too)	// (from 3 cm: a sheet lying a hand over the tarmac is in the way too)	// (cm over the tarmac: the space's foot and top, and where a wall is met)
			std::unordered_map<uint64_t, std::vector<int32_t>> Cells;
			for (int32_t t = 0; t < int32_t(Shell.size()); ++t)
			{
				const ShellTriangle& T = Shell[size_t(t)];
				for (int32_t X = CellFloor(std::min({ T.A.X, T.B.X, T.C.X }) / CheckCell); X <= CellFloor(std::max({ T.A.X, T.B.X, T.C.X }) / CheckCell); ++X)
				{
					for (int32_t Y = CellFloor(std::min({ T.A.Y, T.B.Y, T.C.Y }) / CheckCell); Y <= CellFloor(std::max({ T.A.Y, T.B.Y, T.C.Y }) / CheckCell); ++Y)
					{
						Cells[CellKey(X, Y)].push_back(t);
					}
				}
			}
			// does the line from P to Q pass through the triangle?
			auto Through = [](const ShellTriangle& T, const Vec3f& P, const Vec3f& Q)
			{
				const Vec3f E1 = T.B - T.A, E2 = T.C - T.A, D = Q - P;
				const Vec3f H = geoground::Cross(D, E2);
				const float Det = geoground::Dot(E1, H);
				if (std::abs(Det) < 1.0e-6f)
				{
					return false;
				}
				const Vec3f S = P - T.A;
				const float U = geoground::Dot(S, H) / Det;
				if (U < 0.0f || U > 1.0f)
				{
					return false;
				}
				const Vec3f QV = geoground::Cross(S, E1);
				const float V = geoground::Dot(D, QV) / Det;
				if (V < 0.0f || U + V > 1.0f)
				{
					return false;
				}
				const float Along = geoground::Dot(E2, QV) / Det;
				return Along >= 0.0f && Along <= 1.0f;
			};
			int32_t LastTriangle = -1;
			bool bLastWall = false;
			auto Try = [&](const Vec3f& P, const Vec3f& Q, bool bWall)
			{
				bool bHit = false;
				for (int32_t X = CellFloor(std::min(P.X, Q.X) / CheckCell); X <= CellFloor(std::max(P.X, Q.X) / CheckCell); ++X)
				{
					for (int32_t Y = CellFloor(std::min(P.Y, Q.Y) / CheckCell); Y <= CellFloor(std::max(P.Y, Q.Y) / CheckCell); ++Y)
					{
						const auto Found = Cells.find(CellKey(X, Y));
						if (Found == Cells.end())
						{
							continue;
						}
						for (const int32_t t : Found->second)
						{
							ShellTriangle& T = Shell[size_t(t)];
							if (Through(T, P, Q))
							{
								if (!T.bInTheWay)
								{
									T.bInTheWay = true;
									(bWall ? WallsInWay : RoofsInWay) += 1;
								}
								bHit = true;
								LastTriangle = t;
								bLastWall = bWall;
							}
						}
					}
				}
				return bHit;
			};
			for (int32_t E = 0; E < NumEdges; ++E)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				if (Edge.Points.size() < 2 || Edge.Heights.size() != Edge.Points.size())
				{
					continue;
				}
				bool bWasHit = false;
				double Since = CheckStep;
				Vec2 Last = Edge.Points[0];
				float LastHeight = Edge.Heights[0];
				Vec2 LastSide(0.0, 0.0);
				for (size_t i = 0; i < Edge.Points.size(); ++i)
				{
					Since += i > 0 ? georoads::Distance(Edge.Points[i - 1], Edge.Points[i]) : 0.0;
					if (Since < CheckStep && i + 1 < Edge.Points.size())
					{
						continue;
					}
					Since = 0.0;
					const Vec2 Dir = (Edge.Points[std::min(i + 1, Edge.Points.size() - 1)] - Edge.Points[i > 0 ? i - 1 : 0]).Normal();
					const Vec2 Side(-Dir.Y, Dir.X);
					bool bHit = false;
					for (const double Off : { 0.0, -0.7, 0.7 })
					{
						const Vec2 At = Edge.Points[i] + Side * (Edge.HalfWidth * Off);
						bHit = Try(P3(At, Edge.Heights[i] + Under), P3(At, Edge.Heights[i] + Tall), false) || bHit;
						if (i > 0)
						{
							const Vec2 From = Last + LastSide * (Edge.HalfWidth * Off);
							bHit = Try(P3(From, LastHeight + Chest), P3(At, Edge.Heights[i] + Chest), true) || bHit;
						}
					}
					if (bHit && !bWasHit)
					{
						++PlacesInWay;
						List.push_back({ E, LastTriangle, Edge.Points[i], Edge.Heights[i], bLastWall });
						if (PlacesInWay <= 10)
						{
							Where += georoads::Format("%s%s (%s) x %.0f y %.0f m", Where.empty() ? "" : "; ", Edge.Name.empty() ? "unnamed" : Edge.Name.c_str(), Edge.Highway.c_str(),
								Edge.Points[i].X / 100.0, Edge.Points[i].Y / 100.0);
						}
					}
					bWasHit = bHit;
					Last = Edge.Points[i];
					LastHeight = Edge.Heights[i];
					LastSide = Side;
				}
			}
				OutInTheWay.assign(Shell.size(), 0);
		for (size_t t = 0; t < Shell.size(); ++t)
		{
			OutInTheWay[t] = Shell[t].bInTheWay ? 1 : 0;
		}
		RoadSpaceReport Report;
		Report.Places = PlacesInWay;
		Report.Across = WallsInWay;
		Report.Over = RoofsInWay;
		Report.Where = Where;
		Report.List = std::move(List);
		return Report;
	}
}
